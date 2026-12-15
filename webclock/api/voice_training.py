"""One recording per explicit submission. Never dispatch actions from the training channel."""
from base64 import b64decode
from hashlib import sha256
import os
import subprocess
from threading import Timer
import time
from uuid import uuid4

from flask import Response, abort, g, jsonify, request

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
        return sessions.get(key)

    def capability(identity):
        recent = next((clip for clip in recent_recordings() if clip.identity_revision == identity['identity_revision']), None)
        file, key = current(identity)
        last = reports.get(file)
        if last and last[0] == key and last[1] == (recent and recent.metadata['id']):
            return last[2], True
        if recent is None:
            return voice_actions.rlcd_catalogue(), False
        return (voice_actions.catalogue(recent.manifest) if recent.manifest else ({}, False)), True

    # Only durable training data belongs here. Never restore a ticket, upload, timer or live session.
    fields = ('index', 'count', 'total', 'done', 'clips', 'checks', 'words', 'samples', 'takes',
              'hashes', 'stamp', 'phase', 'error')

    def checkpoint(session, recording=None, **changes):
        state = {k: changes.get(k, session[k]) for k in fields}
        training.save_progress(session['file'], state, recording)
        session.update(changes)

    def valid_name(name):
        return isinstance(name, str) and name.strip() and len(name) <= 48 and name.isprintable()

    def take_hash(kind, raw):
        return sha256(raw[993:] if kind in training.WORDS else raw).hexdigest()

    def summary(profile):
        row = {k: profile[k] for k in ('name', 'id', 'created', 'lessons', 'total', 'engine', 'remote')}
        clips = profile.get('clips')
        if clips is None:
            # Older profiles have one replay in each word packet.
            clips = {kind: [dict(id=profile['id'] + '-' + kind, ms=b64decode(raw)[996] * 32)]
                     for kind, raw in profile['words'].items()}
        return dict(row, version=profile['version'], parent=profile.get('parent'),
                    clips=clips, removable=bool(profile.get('clips')), checks=profile.get('checks', {}),
                    word_engine=profile.get('word_engine', 'DTW' if profile['words'] else ''))

    @api.get('/api/voice/training/<device>/audio/<clip_id>')
    def training_audio(device, clip_id):
        if not request.is_secure:
            abort(403)
        identity = target(device)
        if not identity:
            abort(404)
        file, _ = current(identity)
        data = training.load(file)
        for record in [data.get('practice', {}), *data['profiles']]:
            if 'clips' not in record and 'id' in record:
                for kind, encoded in record['words'].items():
                    if clip_id == record['id'] + '-' + kind:
                        packet = b64decode(encoded, validate=True)
                        if not voice_phrases.valid_sample(packet, kind):
                            abort(404)
                        return audio(training.word_wave(packet[2983:2983 + 256 * packet[996]]))
            for kind, clips in record.get('clips', {}).items():
                for clip in clips:
                    if clip['id'] == clip_id:
                        try:
                            raw = training.read_clip(file, clip)
                        except FileNotFoundError:
                            abort(404)
                        return audio(training.word_wave(raw[993:]) if kind in training.WORDS else
                                     training.pcm_wave(raw, maximum=training.MAX_PCM))
        abort(404)

    def audio(wav):
        response = Response(wav, mimetype='audio/wav', headers={'Cache-Control': 'private, no-store',
                                                               'X-Content-Type-Options': 'nosniff'})
        return response.make_conditional(request, accept_ranges=True, complete_length=len(wav))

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
        paused = data.get('practice') if not session else None
        resume = paused['done'] if paused else 0
        if session:
            progress = {k: session[k] for k in ('id', 'name', 'lessons', 'index', 'count', 'total', 'busy',
                                                'error', 'last', 'done', 'phase', 'checks', 'clips')}
            progress['listening'] = bool(session['ticket'] and session.get('capture') != 'ready'
                                         and time.monotonic() < session['deadline'])
            if stamp != session['stamp']:
                progress['error'] = 'training_changed'
        return jsonify(revision=revision([g.diagnostic_scope, identity, stamp, data.get('active'),
                                          [(p['id'], bool(p.get('clips'))) for p in data['profiles']],
                                          data.get('draft'), session and session['id'],
                                          (data.get('practice') or {}).get('clips'),
                                          (data.get('practice') or {}).get('phase')]),
                       draft=data.get('draft'), resume=resume, paused=bool(paused), error=paused['error'] if paused else '',
                       clips=paused['clips'] if paused else {}, checks=paused['checks'] if paused else {},
                       lessons=lessons, reported=reported, engine=engine, remote=bool(os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')),
                       active=data['active'], confirmed=data.get('confirmed', {}), transfers=word_status(identity, data['active']),
                       profiles=[summary(p) for p in data['profiles']],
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
        if op == 'reload' and not session:
            data = training.load(file)
            if data.get('practice'):
                return error('different_plan')
            if len(data['profiles']) >= 12:
                return error('capacity')
            profile = next((p for p in data['profiles'] if p['id'] == value.get('id')), None)
            if not profile or not profile.get('clips'):
                return error('no_training_audio')
            if profile['model'] and (profile['engine'] != state['engine'] or profile['remote'] != state['remote']):
                return error('training_changed')
            clips = profile['clips']
            lessons, hashes, samples = [], [], {}
            try:
                with upload_window():
                    for lesson in profile['lessons']:
                        kind = lesson['id']
                        rows = training.accepted(clips, kind)
                        if len(rows) < 2:
                            return error('no_training_audio')
                        lessons.append(dict(lesson, repeat=len(rows)))
                        for c in rows:
                            raw = training.read_clip(file, c)
                            if kind in training.WORDS:
                                voice_phrases.validate_take(raw, kind)
                            else:
                                parsed = training.parse(kind, c['text'])
                                if not parsed or parsed[1] != training.parse(kind, lesson['text'])[1]:
                                    return error('training_changed')
                                samples.setdefault(kind, []).append(parsed[0])
                            hashes.append(take_hash(kind, raw))
            except (OSError, ValueError):
                return error('no_training_audio')
            if (target(device) != identity or current(identity) != (file, key)
                    or view(identity).get_json()['revision'] != state['revision']):
                return error('settings_changed')
            # Do not write the snapshot from before the unlocked read over a new device receipt.
            data = training.load(file)
            data['draft'] = dict(name=profile['name'], lessons=lessons, parent=profile['version'])
            data['practice'] = dict(training.next_step(lessons, clips, 0), clips=clips, samples=samples,
                                    hashes=hashes, checks=profile.get('checks', {}), words={}, stamp=source()[1])
            save_json(file, data)
        elif op == 'start' and not session:
            name, plan = value.get('name'), value.get('lessons')
            if len(state['profiles']) >= 12 or len(sessions) >= 8:
                return error('capacity')
            if not valid_name(name):
                return error('invalid_request', 400)
            data = training.load(file)
            paused = data.get('practice')
            parent = paused and data['draft'].get('parent')
            base = {l['id']: l['text'] for l in data['draft']['lessons']
                    if paused['clips'].get(l['id'])} if parent else {}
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
                kept = len(training.accepted(paused['clips'], lesson)) if lesson in base else 0
                limit = 8 if lesson not in base or (lesson not in training.WORDS and state['remote']) else training.MAX_WORD_TAKES
                if (type(count) is not int or not max(2, kept) <= count <= limit or not isinstance(text, str)
                        or not text.strip() or len(text) > 48 or not text.isprintable()):
                    return error('invalid_request', 400)
                if lesson in training.WORDS:
                    if (count < 4 and lesson not in base) or any(l['text'] == text.strip() for l in lessons):
                        return error('invalid_request', 400)
                elif not state['engine'] or text != training.LESSONS[lesson][0]:
                    return error('training_source')
                lessons.append(dict(id=lesson, repeat=count, text=text.strip()))
            draft = dict(name=name.strip(), lessons=lessons)
            state_engine, stamp = source()
            if parent:
                if not base.items() <= {l['id']: l['text'] for l in lessons}.items():
                    return error('different_plan')
                draft['parent'] = parent
                paused.update(training.next_step(lessons, paused['clips'], 0))
                # An edited command can already meet its new goal without another upload.
                paused['samples'] = {k: [training.parse(k, c['text'])[0] for c in training.accepted(paused['clips'], k)]
                                     for k in base if k not in training.WORDS}
            elif paused and data['draft']['lessons'] != lessons:
                return error('different_plan')
            if paused and paused['stamp'] != stamp and any(l['id'] not in training.WORDS for l in lessons):
                return error('training_changed')
            if parent or data.get('draft') != draft:
                data['draft'] = draft
                save_json(file, data)
            state = paused or dict(index=0, count=0, total=sum(l['repeat'] for l in lessons),
                                   error='', done=0, takes=[], hashes=[], clips={}, checks={},
                                   words={}, samples={}, phase='record')
            state.update(file=file, busy=False, last='', ticket='', stamp=stamp, engine=state_engine)
            open_session(key, dict(state, **draft, id=uuid4().hex))
        elif op in ('remove_take', 'fit_now'):
            data = training.load(file)
            progress = data.get('practice')
            if not progress or session and (session['busy'] or state['session']['listening']):
                return error('busy')
            lessons = data['draft']['lessons']
            if op == 'remove_take':
                kind = value.get('kind')
                if not isinstance(kind, str):
                    return error('invalid_request', 400)
                clips = progress['clips']
                rows = clips.get(kind, [])
                clip = next((c for c in rows if c['id'] == value.get('clip_id')), None)
                if not clip:
                    return error('settings_changed')
                rows.remove(clip)
                if not rows:
                    del clips[kind]
                try:
                    if not clip.get('issue'):
                        progress['hashes'].remove(take_hash(kind, training.read_clip(file, clip)))
                        for field in ('words', 'checks', 'samples'):
                            progress[field].pop(kind, None)
                        if kind in training.WORDS:
                            for check in progress['checks'].values():
                                check.pop('conflicts', None)
                        index = progress['index']
                        extra = progress['phase'] == 'record' and progress['count'] >= lessons[index]['repeat']
                        progress.update(training.next_step(lessons, clips, index, extra))
                    training.retire_clips(file, data, {kind: [clip]})
                except (OSError, ValueError):
                    if session:
                        close(key)
                    return error('save_failed')
                if session:
                    if progress['index'] != session['index']:
                        session['ticket'] = ''
                    session.update(progress, last='')
            else:
                if len(data['profiles']) >= 12 or not session and len(sessions) >= 8:
                    return error('capacity')
                engine, stamp = source()
                if stamp != progress['stamp'] and any(l['id'] not in training.WORDS for l in lessons):
                    return error('training_changed')
                if not any(len(training.accepted(progress['clips'], l['id'])) >= 2 for l in lessons):
                    return error('need_takes')
                paused = not session
                if paused:
                    if data['draft'].get('parent') and 'name' in value:
                        name = value['name']
                        if not valid_name(name):
                            return error('invalid_request', 400)
                        data['draft']['name'] = name.strip()
                    session = dict(progress, **data['draft'], id=uuid4().hex, file=file, ticket='', last='',
                                   engine=engine, stamp=stamp)
                    open_session(key, session)
                session['busy'] = True
                try:
                    if not advance(identity, key, session, early=True):
                        return error('settings_changed')
                    if session['error'] == 'trainer_failed':
                        return error('trainer_failed')
                finally:
                    session['busy'] = False
                    if paused and get(key) is session:
                        close(key)
        elif op == 'cancel' and session and value.get('id') == session['id']:
            close(key)
        elif op == 'discard' and not session:
            data = training.load(file)
            previous = data.pop('practice', None)
            if not previous:
                return error('settings_changed')
            training.finish_draft(data)
            training.retire_clips(file, data, previous['clips'])
        elif op in ('extend', 'retry') and session and not session['busy'] and value.get('id') == session['id']:
            if session['stamp'] != source()[1]:
                return error('training_changed')
            if op == 'extend' and session['phase'] == 'review':
                kind = value.get('kind')
                if kind not in training.WORDS or kind not in session['checks']:
                    return error('invalid_request', 400)
                count = session['checks'][kind]['count']
                if count >= training.MAX_WORD_TAKES:
                    return error('take_limit')
                index = next(i for i, lesson in enumerate(session['lessons']) if lesson['id'] == kind)
                checkpoint(session, index=index, count=count, total=session['total']+1, phase='record', error='')
            elif op == 'retry' and session['phase'] == 'fit':
                session['busy'] = True
                try:
                    if not advance(identity, key, session):
                        return error('settings_changed')
                finally:
                    session['busy'] = False
            else:
                return error('settings_changed')
        elif op == 'purge':
            data = training.load(file)
            profile = next((p for p in data['profiles'] if p['id'] == value.get('id')), None)
            if not profile or not profile.get('clips'):
                return error('settings_changed')
            # Each installed packet already contains one playable clip. Keep it and the model intact.
            training.retire_clips(file, data, profile.pop('clips'))
        elif op in ('activate', 'delete') and not session:
            data = training.load(file)
            profile = next((p for p in data['profiles'] if p['id'] == value.get('id')), None)
            if not profile:
                return error('wake_target')
            if op == 'delete':
                if profile['id'] == data['active']:
                    return error('active_profile')
                data['profiles'].remove(profile)
                training.retire_clips(file, data, profile.get('clips', {}))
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

    def advance(identity, key, session, early=False):
        # The last upload was committed before training. A retry needs no microphone or device ticket.
        file = session['file']
        kind = session['lessons'][session['index']]['id']
        words, checks = session['words'].copy(), session['checks'].copy()
        final = early or session['done'] == session['total']
        clips = session['clips']
        selected = session
        if early:
            groups = {k: training.accepted(clips, k) for k in clips}
            included = {k for k, rows in groups.items() if len(rows) >= 2}
            selected = dict(session, lessons=[dict(l, repeat=len(groups[l['id']])) for l in session['lessons']
                                              if l['id'] in included],
                            clips={k: clips[k] for k in included}, total=sum(len(groups[k]) for k in included),
                            samples={k: [training.parse(k, c['text'])[0] for c in groups[k]]
                                     for k in included if k not in training.WORDS})
            words, checks = {}, {}

        def current_session():
            return (get(key) is session and target(identity['device_id']) == identity
                    and source()[1] == session['stamp'])

        try:
            model = {}
            with upload_window():
                issue = ''
                if early:
                    selected['remaining_hashes'] = [take_hash(k, training.read_clip(file, c))
                                                    for k in groups if k not in included for c in groups[k]]
                recordings = {}
                for word in training.WORDS:
                    if word in selected['clips'] and (final or word == kind):
                        rows = [training.read_clip(file, c) for c in training.accepted(clips, word)]
                        recordings[word] = rows
                        if early or word == kind or word not in words:
                            words[word], checks[word] = training.word_model(word, rows, len(rows))
                if final:
                    if len(words) == 2:
                        for word, other in (('wake', 'stop'), ('stop', 'wake')):
                            mixed = voice_phrases.conflicts(b64decode(words[other]), other, recordings[word])
                            checks[word] = dict(checks[word], conflicts=mixed)
                        if (any(r['conflicts'] for r in checks.values()) or
                                voice_phrases.similar_words(b64decode(words['wake']), b64decode(words['stop']))):
                            issue = 'too_similar'
                    if not issue and any(not r['ready'] or 4*r['hits'] < 3*r['count'] for r in checks.values()):
                        issue = 'word_review'
                    if not issue and selected['samples']:
                        if not all(training.valid_lesson(k, rows) for k, rows in selected['samples'].items()):
                            issue = 'validation_failed'
                        else:
                            model = training.fit(selected['samples'])
            if not current_session():
                return False
            if not final:
                checkpoint(session, words=words, checks=checks,
                           **training.next_step(session['lessons'], clips, session['index']))
            elif issue:
                phase = 'review' if session['done'] == session['total'] else 'record'
                checkpoint(session, words=words, checks=checks, phase=phase, error=issue)
            else:
                training.store(file, dict(selected, words=words, checks=checks), model)
                session['error'] = ''
                close(key)
        except (OSError, ValueError, subprocess.SubprocessError, RecursionError):
            if not current_session():
                return False
            session['error'] = 'trainer_failed'
        return True

    def receive():
        authorize_owner()
        identity = g.device_identity
        if target(identity['device_id']) != identity:
            return error('wake_target', 403)
        file, key = current(identity)
        session = get(key)
        if not session or session['busy'] or session['phase'] != 'record' or source()[1] != session['stamp']:
            return error('settings_changed')
        lesson = session['lessons'][session['index']]
        kind = lesson['id']
        def prepare(capture):
            current_kind = session['lessons'][session['index']]['id']
            token = (current_kind[0] if current_kind in training.WORDS else 'c') + uuid4().hex
            session.update(ticket=token, capture=capture, deadline=time.monotonic()+(60 if capture else 25),
                           part=0, partial='', pcm=b'', stt_failed=False)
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
        finishing = session['count'] + 1 >= lesson['repeat'] or session['done'] + 1 == session['total']
        try:
            with upload_window():
                raw = request.stream.read(256001)
            if not valid():
                return error('settings_changed')
            issue = ''
            samples, takes = session['samples'].copy(), session['takes']
            if kind in training.WORDS:
                try:
                    voice_phrases.validate_take(raw, kind)
                except ValueError:
                    session['error'] = 'bad_take'
                    return error('bad_take', 422)
                session['last'] = ''
                digest = take_hash(kind, raw)
                if digest in session['hashes']:
                    issue = 'duplicate'
            else:
                if len(session['pcm']) + len(raw) > training.MAX_PCM or len(raw) < 3840 or len(raw) % 2:
                    return error('invalid_audio', 400)
                part_text = None if session['stt_failed'] else transcribe(raw)
                text = session['partial'] + (part_text or '')
                if not valid():
                    return error('settings_changed')
                raw = session['pcm'] + raw
                if more:
                    session.update(partial=text[:97], stt_failed=part_text is None, pcm=raw, part=part+1, ticket=ticket,
                                   deadline=time.monotonic()+60, capture='recording')
                    return '', 202
                session['pcm'] = b''
                digest = take_hash(kind, raw)
                if part_text is None:
                    issue = 'training_source'
                elif digest in session['hashes']:
                    issue = 'duplicate'
                session['last'] = text[:96]
                parsed = training.parse(kind, text) if len(text) <= 96 else None
                expected = training.parse(kind, lesson['text'])
                if not parsed or parsed[1] != expected[1]:
                    issue = issue or 'mismatch'
                elif not issue:
                    takes = takes + [parsed[0]]
                    if finishing:
                        if training.valid_lesson(kind, takes):
                            samples[kind] = takes
                        else:
                            issue = 'validation_failed'
            clips = session['clips'].copy()
            previous = clips.get(kind, [])
            if issue and sum(bool(c.get('issue')) for c in previous) >= 32:
                session['error'] = 'take_limit'
                return error('take_limit', 422)
            ms = (len(raw)-993) // 8 if kind in training.WORDS else len(raw) // 32
            clip = dict(id=uuid4().hex, ms=ms)
            if kind in training.WORDS:
                clip['quiet'] = voice_phrases.quiet(raw[993:])
            if session['last']:
                clip['text'] = session['last']
            if issue:
                clip['issue'] = issue
            clips[kind] = previous + [clip]
            if issue:
                checkpoint(session, (clip['id'], raw), clips=clips, error=issue)
                return error(issue, 422)
            checkpoint(session, (clip['id'], raw), clips=clips, samples=samples, takes=takes,
                       count=session['count']+1, done=session['done']+1, hashes=session['hashes']+[digest],
                       phase='fit' if finishing else 'record', error='')
            if finishing and not advance(identity, key, session):
                return error('settings_changed')
            if get(key) is session and session['phase'] == 'record':
                following = session['lessons'][session['index']]['id']
                if mode and (following in training.WORDS or following in session['actions']):
                    return '', 204, {'X-WebClock-Next-Ticket': prepare('ready')}
            return '', 204
        except (OSError, subprocess.SubprocessError, ValueError, RecursionError):
            if not valid():
                return error('settings_changed')
            session['error'] = 'save_failed'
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
