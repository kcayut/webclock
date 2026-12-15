"""One recording per explicit submission. Never dispatch actions from the training channel."""
from base64 import b64decode
from hashlib import sha256
import os
import subprocess
from threading import Timer
import time
from uuid import uuid4

from flask import g, jsonify, request

from webclock.services import voice_actions, voice_phrases, voice_training as training
from webclock.services.storage import revision, save_json, storage_lock


def register_training(app, api, paired_devices, recent_recordings, recording_scope, authorize_owner,
                      upload_window, source, transcribe, queue_words, word_status):
    sessions = {}
    reports = {}
    ttl = 1800

    def error(code, status=409):
        return jsonify(code=code), status

    def target(device):
        if not device:
            return None
        pair = next(paired_devices(device), None)
        return pair[1] if pair else None

    def current(identity):
        file = training.path(recording_scope()[0].parent, identity)
        key = (recording_scope(), identity['identity_revision'])
        return file, key

    def close(key):
        sessions.pop(key)['timer'].cancel()

    def open_session(key, state):
        def expire():
            with storage_lock:
                if sessions.get(key) is state:
                    if state['until'] > time.monotonic():
                        open_session(key, state)
                    else:
                        close(key)
        deadline = state.setdefault('until', time.monotonic() + ttl)
        timer = Timer(max(0, deadline - time.monotonic()), expire)
        timer.daemon = True
        state['timer'] = timer
        sessions[key] = state
        timer.start()

    def get(key):
        if key in sessions and sessions[key]['until'] <= time.monotonic():
            close(key)
        session = sessions.get(key)
        if session and not session.get('paused'):
            return session

    def capability(identity):
        recent = next((clip for clip in recent_recordings() if clip.identity_revision == identity['identity_revision']), None)
        file, key = current(identity)
        last = reports.get(file)
        if last and last[0] == key and last[1] == (recent and recent.metadata['id']):
            return last[2], True
        if recent is None:
            return voice_actions.rlcd_catalogue(), False
        return (voice_actions.catalogue(recent.manifest) if recent.manifest else ({}, False)), True

    def view(identity):
        file, key = current(identity)
        data = training.load(file)
        session = get(key)
        (actions, can_stop), reported = capability(identity)
        lessons = [dict(id=k, text=prompt, trainable=True) for k, (prompt, _) in training.LESSONS.items()
                   if k in training.WORDS or k in actions]
        lessons.extend(dict(id=k, text=v, trainable=False) for k, v in training.EXTRA.items()
                       if k in actions or k == 'sound.stop' and can_stop)
        engine, stamp = source()
        progress = None
        paused = sessions.get(key) if not session else None
        resume = paused['done'] if paused and paused['stamp'] == stamp else 0
        if session:
            progress = {k: session[k] for k in ('id', 'name', 'lessons', 'index', 'count', 'total', 'busy',
                                                'error', 'last', 'done')}
            progress['listening'] = bool(session['ticket'] and session.get('capture') != 'ready'
                                         and time.monotonic() < session['deadline'])
            if stamp != session['stamp']:
                progress['error'] = 'training_changed'
        return jsonify(revision=revision([g.diagnostic_scope, identity, stamp, data.get('active'),
                                          [p['id'] for p in data['profiles']], data.get('draft'), session and session['id']]),
                       draft=data.get('draft'), resume=resume,
                       lessons=lessons, reported=reported, engine=engine, remote=bool(os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')),
                       active=data['active'], confirmed=data.get('confirmed', {}), transfers=word_status(identity, data['active']),
                       profiles=[dict({k: p[k] for k in ('name', 'id', 'created', 'lessons', 'total', 'engine', 'remote')},
                                      word_engine=p.get('word_engine', 'DTW' if p['words'] else ''))
                                 for p in data['profiles']],
                       session=progress)

    @api.route('/api/voice/training/<device>', methods=['GET', 'POST'])
    def training_plan(device):
        if not request.is_secure:
            return error('wake_https', 403)
        identity = target(device)
        if not identity:
            return error('wake_target')
        if request.method != 'POST':
            return view(identity)
        if not request.is_json or not request.content_length or request.content_length > 8192:
            return error('invalid_request', 400)
        value = request.get_json()
        if not isinstance(value, dict):
            return error('invalid_request', 400)
        state = view(identity).get_json()
        if request.headers.get('X-Voice-Revision') != state['revision']:
            return error('settings_changed')
        file, key = current(identity)
        session = get(key)
        op = value.get('op')
        if op == 'start' and not session:
            name, plan = value.get('name'), value.get('lessons')
            active = sum(not item.get('paused') for item in sessions.values())
            if len(state['profiles']) >= 12 or active >= 8 or (key not in sessions and len(sessions) >= 16):
                return error('capacity')
            if not isinstance(name, str) or not name.strip() or len(name) > 48 or not name.isprintable():
                return error('invalid_request', 400)
            available = {x['id'] for x in state['lessons'] if x['trainable']}
            if not isinstance(plan, list) or not 1 <= len(plan) <= len(available):
                return error('invalid_request', 400)
            lessons = []
            for row in plan:
                if not isinstance(row, dict) or not isinstance(row.get('id'), str) or row['id'] not in available:
                    return error('invalid_request', 400)
                lesson = row['id']
                available.remove(lesson)
                count = row.get('repeat')
                text = row.get('text')
                if (type(count) is not int or not 2 <= count <= 8 or not isinstance(text, str)
                        or not text.strip() or len(text) > 48 or not text.isprintable()):
                    return error('invalid_request', 400)
                if lesson in training.WORDS:
                    if count < 4 or any(l['text'] == text.strip() for l in lessons):
                        return error('invalid_request', 400)
                elif not state['engine'] or text != training.LESSONS[lesson][0]:
                    return error('training_source')
                lessons.append(dict(id=lesson, repeat=count, text=text.strip()))
            data = training.load(file)
            draft = dict(name=name.strip(), lessons=lessons)
            if data.get('draft') != draft:
                data['draft'] = draft
                save_json(file, data)
            stamp = source()[1]
            paused = sessions.get(key)
            if paused:
                close(key)
            if paused and paused['done'] and paused['lessons'] == lessons and paused['stamp'] == stamp:
                # A fresh identity invalidates uploads still running when the user cancelled.
                next_session = dict(paused, paused=False, ticket='', busy=False, last='', error='')
            else:
                next_session = dict(file=file, index=0, count=0, total=sum(l['repeat'] for l in lessons),
                                    busy=False, error='', last='', done=0, ticket='', takes=[], hashes=set(),
                                    words={}, samples={}, stamp=stamp, engine=state['engine'])
            open_session(key, dict(next_session, **draft, id=uuid4().hex))
        elif op == 'cancel' and session and value.get('id') == session['id']:
            if session['done']:
                session.update(paused=True, ticket='', partial='', part=0)
            else:
                close(key)
        elif op in ('activate', 'delete') and not session:
            data = training.load(file)
            profile = next((p for p in data['profiles'] if p['id'] == value.get('id')), None)
            if not profile:
                return error('wake_target')
            if op == 'delete':
                if profile['id'] == data['active']:
                    return error('active_profile')
                data['profiles'].remove(profile)
                save_json(file, data)
            else:
                words = {kind: b64decode(encoded, validate=True) for kind, encoded in profile['words'].items()}
                if any(not voice_phrases.valid_sample(payload, kind) for kind, payload in words.items()):
                    return error('wake_invalid')
                data['active'] = profile['id']
                data['confirmed'] = {}
                if not queue_words(identity, words, profile['id'], lambda: save_json(file, data)):
                    return error('busy')
        elif op == 'disable' and not session:
            data = training.load(file)
            data['active'] = ''
            data['confirmed'] = {}
            queue_words(identity, {}, '', lambda: save_json(file, data))
        else:
            return error('settings_changed')
        return view(identity)

    def receive():
        authorize_owner()
        identity = g.device_identity
        if target(identity['device_id']) != identity:
            return error('wake_target', 403)
        file, key = current(identity)
        session = get(key)
        if not session or session['busy'] or source()[1] != session['stamp']:
            return error('settings_changed')
        lesson = session['lessons'][session['index']]
        kind = lesson['id']
        def prepare(capture):
            current_kind = session['lessons'][session['index']]['id']
            token = (current_kind[0] if current_kind in training.WORDS else 'c') + uuid4().hex
            session.update(ticket=token, capture=capture, deadline=time.monotonic()+(60 if capture else 25),
                           part=0, partial='', chain=b'')
            return token

        mode = request.headers.get('X-WebClock-Training', '')
        ticket = request.headers.get('X-WebClock-Voice-Id', '')
        now = time.monotonic()
        if request.method == 'GET':
            if mode not in ('', 'ready', 'recording'):
                return error('invalid_request', 400)
            if ticket or mode == 'recording':
                # Renew only the take this device opened. Never move captured audio to a new plan.
                if (not ticket or not mode or not session.get('capture') or ticket != session['ticket']
                        or now >= session['deadline'] or session.get('part')):
                    return error('settings_changed')
                session.update(capture=mode, deadline=now+60)
                if mode == 'recording':
                    session['until'] = now + ttl
                return jsonify(ticket=ticket, manual=True)
            try:
                actions, can_stop = voice_actions.catalogue(request.headers.get('X-WebClock-Actions', ''))
            except ValueError:
                return error('invalid_actions', 400)
            if len(reports) >= 100 and file not in reports:
                reports.pop(next(iter(reports)))
            latest = next((clip for clip in recent_recordings() if clip.identity_revision == identity['identity_revision']), None)
            reports[file] = (key, latest and latest.metadata['id'], (actions, can_stop))
            if kind not in training.WORDS and kind not in actions:
                session['error'] = 'not_advertised'
                return error('not_advertised')
            if not mode:
                session['error'] = ''
            session['actions'] = set(actions)
            return jsonify(ticket=prepare(mode), manual=bool(mode))
        if request.method != 'POST' or not ticket or ticket != session['ticket'] or now >= session['deadline']:
            return error('settings_changed')
        part = session['part']
        more = mode == f'more-{part}'
        if session['capture']:
            if (not more and mode != f'end-{part}') or (more and kind in training.WORDS):
                return error('settings_changed')
        elif mode:
            return error('invalid_request', 400)
        session['ticket'] = ''
        session['until'] = now + ttl
        if request.mimetype != 'application/octet-stream' or not request.content_length or request.content_length > 256000:
            return error('invalid_audio', 400)

        def valid():
            return (get(key) is session and g.device_identity == identity and target(identity['device_id']) == identity
                    and source()[1] == session['stamp'])

        session.update(busy=True, error='')
        finishing = session['count'] + 1 == lesson['repeat']
        try:
            with upload_window():
                raw = request.stream.read(256001)
            if not valid():
                return error('settings_changed')
            digest = sha256(session['chain'] + raw).digest()
            if digest in session['hashes']:
                session['error'] = 'duplicate'
                return error('duplicate', 422)
            samples, words = session['samples'].copy(), session['words'].copy()
            if kind in training.WORDS:
                takes = session['takes'] + [raw]
                with upload_window():
                    payload = training.word_model(kind, takes, lesson['repeat'])
                    if payload:
                        words[kind] = payload
                        if len(words) == 2 and voice_phrases.similar_words(b64decode(words['wake']), b64decode(words['stop'])):
                            session['error'] = 'too_similar'
                            raise ValueError
                if not valid():
                    return error('settings_changed')
                session['last'] = ''
            else:
                text = session['partial'] + transcribe(raw)
                if not valid():
                    return error('settings_changed')
                if more and len(text) <= 96:
                    session.update(partial=text, chain=digest, part=part+1, ticket=ticket,
                                   deadline=time.monotonic()+60, capture='recording')
                    return '', 202
                session['last'] = text[:96]
                parsed = training.parse(kind, text) if len(text) <= 96 else None
                expected = training.parse(kind, lesson['text'])
                if not parsed or parsed[1] != expected[1]:
                    session['error'] = 'mismatch'
                    return error('mismatch', 422)
                takes = session['takes'] + [parsed[0]]
                if finishing:
                    if not training.valid_lesson(kind, takes):
                        session.update(error='validation_failed', done=session['done']-session['count'], count=0, takes=[])
                        return error('validation_failed', 422)
                    samples[kind] = takes
            if finishing and session['index'] + 1 == len(session['lessons']):
                try:
                    with upload_window():
                        model = training.fit(samples) if samples else {}
                except (OSError, subprocess.SubprocessError, ValueError, RecursionError):
                    session['error'] = 'trainer_failed'
                    raise
                if not valid():
                    return error('settings_changed')
                training.store(file, dict(session, words=words), model)
                close(key)
            else:
                session.update(words=words, samples=samples, takes=[] if finishing else takes,
                               index=session['index']+int(finishing), count=0 if finishing else session['count']+1,
                               done=session['done']+1)
                session['hashes'].add(digest)
                following = session['lessons'][session['index']]['id']
                if mode and (following in training.WORDS or following in session['actions']):
                    return '', 204, {'X-WebClock-Next-Ticket': prepare('ready')}
            return '', 204
        except (OSError, subprocess.SubprocessError, ValueError, RecursionError) as exc:
            if not valid():
                return error('settings_changed')
            mismatch = kind in training.WORDS and isinstance(exc, ValueError)
            session['error'] = session['error'] or ('wake_mismatch' if mismatch else 'training_source')
            if session['error'] in ('wake_mismatch', 'too_similar') and finishing:
                session.update(done=session['done']-session['count'], count=0, takes=[])
                if session['error'] == 'wake_mismatch':
                    session['error'] = 'validation_failed'
            return error(session['error'], 422)
        finally:
            session['busy'] = False

    def cancel_device(file):
        reports.pop(file, None)
        for key, state in list(sessions.items()):
            if state['file'] == file:
                close(key)

    app.extensions['webclock_device_training'] = receive
    return cancel_device
