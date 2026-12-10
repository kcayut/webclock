"""Manage speech recognition and inspect recent device recordings in memory."""
from base64 import b64encode
from collections import OrderedDict, deque
from dataclasses import dataclass
from datetime import datetime, timezone
import os
import re
import subprocess
from threading import BoundedSemaphore, Event, Lock, Thread
import time
from uuid import uuid4

from flask import Blueprint, Response, abort, g, jsonify, render_template, request
from requests import RequestException

from webclock.csrf import same_origin
from webclock.services import voice, voice_actions, voice_providers, voice_tts
from webclock.services.schedule_service import TAIPEI
from webclock.services.storage import load_json, revision, save_json, storage_lock
from webclock.translations.voice import VOICE_TEXT


_ZH_CLOCK = r'(?:桌鐘|桌钟|裝置|装置|時鐘)'
_JA_CLOCK = r'(?:時計|端末|デバイス)'
_EN_CLOCK = r'(?:(?:desk )?clock|device)'
_SELF_CLOCKS = {'這台', '這一台', '這台桌鐘', 'this clock', 'this device', 'この時計', 'この端末'}


def clock_pattern(english, chinese, japanese):
    return rf'\b(?:on|to|for) (?:the )?{english}\b|(?:在|給|给|到|讓|让)\s*{chinese}|{japanese}(?:に|で|へ)'


_CLOCK_MENTION = re.compile(clock_pattern(
    rf'(?!the {_EN_CLOCK}\b|this |my )[^。！？!?]{{1,100}}? {_EN_CLOCK}',
    rf'[^。！？!?]{{0,100}}?{_ZH_CLOCK}', _JA_CLOCK,
))


def names_clock(text, candidate):
    name = re.escape(candidate)
    english = name if re.search(rf'\b{_EN_CLOCK}$', candidate) else rf"{name}(?:'s)? {_EN_CLOCK}"
    chinese = name if re.search(rf'{_ZH_CLOCK}$', candidate) else rf'{name}\s*的?{_ZH_CLOCK}'
    japanese = name if re.search(rf'{_JA_CLOCK}$', candidate) else rf'{name}の?{_JA_CLOCK}'
    return re.search(clock_pattern(english, chinese, japanese), text)


class VoiceSettingsChanged(Exception):
    pass


@dataclass
class FeedbackReceipt:
    revision: str
    language: str
    stamp: tuple | None
    expires: float
    time_text: str = ''
    generating: bool = False
    response: dict | None = None


_FEEDBACK_LABELS = {
    'alarm.create': ('Alarm set.', '已設定鬧鐘。', 'アラームを設定しました。'),
    'calendar.create': ('Event saved.', '已新增行事曆。', '予定を追加しました。'),
    'reminder.create': ('Reminder saved.', '已新增提醒。', 'メモを追加しました。'),
    'sound.stop': ('Sound stopped.', '已停止聲響。', '音を止めました。'),
    'timer.start': ('Timer started.', '倒數已開始。', 'タイマーを開始しました。'),
}
_FEEDBACK_DEFAULT = ('Done.', '已執行。', '完了しました。')


def register_voice(app, auth, context, upload_window, owner_directory, providers_path, *,
                   item_execute=None, targets_provider=None):
    api = Blueprint('voice', __name__)
    test_lock = Lock()
    feedback_slots = BoundedSemaphore(2)
    preparations = {}
    recordings = deque(maxlen=8)
    turns = OrderedDict()
    waiting = {}
    connected_clocks = {}
    pending_commands = {}
    backend_errors = (OSError, ValueError, RecursionError, subprocess.SubprocessError)

    def owner():
        return g.owner_id or auth().owner_id()

    def settings_path():
        return owner_directory(owner()) / voice.SETTINGS_FILENAME

    def cache_path():
        return voice.local_cache(settings_path().parent)

    def settings():
        value = load_json(settings_path(), {'provider': 'off'})
        if value in ({'provider': 'off'}, {'provider': 'local'}, {'provider': 'configured'}):
            return value
        if isinstance(value, dict) and set(value) == {'provider', 'url'} and value['provider'] == 'external':
            voice.external_address(value['url'])
            return value
        raise ValueError('invalid_voice_settings')

    def file_stamp(path):
        try:
            info = path.stat()
        except FileNotFoundError:
            return None
        return info.st_ino, info.st_mtime_ns, info.st_ctime_ns, info.st_size

    def settings_stamp():
        return file_stamp(settings_path()), file_stamp(providers_path())

    def settings_revision(config, stamp):
        return revision(config) if stamp is None else revision([config, stamp])

    def model_settings():
        try:
            return voice_providers.load(providers_path()), False
        except (OSError, ValueError, RecursionError):
            return dict.fromkeys(voice_providers.PATHS, voice_providers.OFF), True

    def error(code, status):
        return jsonify(code=code), status

    def recording_scope():
        return (settings_path(), g.diagnostic_scope, owner())

    def clock_key(device_id):
        return recording_scope(), device_id

    def voice_target(device, label, text, *, accepts_target, title):
        own = {'id': device['device_id'], 'identity_revision': device['identity_revision']}
        name = voice_actions.normalized_phrase(label or '')
        transcript = voice_actions.target_phrase(text, title)
        if name in _SELF_CLOCKS and name in transcript:
            name = ''
        if not name and not _CLOCK_MENTION.search(transcript):
            return own
        targets = targets_provider(device) if targets_provider else []
        marked = [(target, candidate) for target in targets
                  if (candidate := voice_actions.normalized_phrase(target['name'])) and names_clock(transcript, candidate)]
        if len(marked) > 1:
            return None
        if marked:
            target, candidate = marked[0]
            if not name and accepts_target:
                return None
            if not name or name == candidate or (candidate in name and names_clock(transcript, name)):
                return target
        if not name and any(phrase in transcript for phrase in _SELF_CLOCKS):
            return own
        return None

    def prune_remote(now):
        for key, (expires, _) in tuple(connected_clocks.items()):
            if expires <= now:
                connected_clocks.pop(key)
        for key, job in tuple(pending_commands.items()):
            if job['expires'] <= now:
                job['progress']['status'] = 'expired'
                pending_commands.pop(key)

    def queue_timer(target, device, command, progress):
        now = time.monotonic()
        prune_remote(now)
        key = clock_key(target['id'])
        if connected_clocks.get(key, (0, None))[1] != target['identity_revision']:
            return 'target_offline'
        if key in pending_commands:
            return 'target_busy'
        pending_commands[key] = dict(command=command, progress=progress, expires=now + 10,
                                     expires_at_ms=int(time.time() * 1000) + 10000,
                                     target_revision=target['identity_revision'],
                                     source_id=device['device_id'], source_revision=device['identity_revision'],
                                     stamp=settings_stamp())
        if key in waiting:
            waiting[key].set()
        return 'queued'

    def dispatch_action(decision, device, text, turn_id, clip_id, spoken_at, language, deferred_feedback,
                        verify_current, tts):
        action = decision['action']
        arguments = dict(decision['arguments'])
        target = voice_target(device, arguments.pop('target', None), text,
                              accepts_target=action in voice_actions.ITEM_ACTIONS or action == 'timer.start',
                              title=arguments.get('title'))
        if target is None:
            return {'intent': 'clarify'}
        local = target['id'] == device['device_id']

        def run_local():
            if not local:
                return {'intent': 'unsupported'}
            return {'intent': 'call', 'command': {'action': action, 'arguments': arguments}}

        def save_item():
            if item_execute is None:
                return {'intent': 'unsupported'}
            try:
                item = item_execute(action, arguments, text, device, turn_id, spoken_at, language, target_id=target['id'])
            except ValueError as exc:
                return {'intent': getattr(exc, 'code', 'clarify')}
            except OSError:
                return {'intent': 'save_failed'}
            return {'intent': 'saved', 'item': item}

        def start_timer():
            if local:
                return run_local()
            if 'duration_seconds' not in arguments:
                return {'intent': 'clarify'}
            handoff = dict(id=clip_id, voice_id=turn_id, version=1, action=action, arguments=arguments)
            progress = {'action': action, 'status': 'pending', 'target_id': target['id']}
            intent = queue_timer(target, device, handoff, progress)
            if intent == 'queued':
                return {'intent': intent, 'remote': progress, 'execution_identity': target['identity_revision']}
            return {'intent': intent}

        def speak_time():
            if not local:
                return {'intent': 'unsupported'}
            time_text = voice_tts.time_text(datetime.now(TAIPEI), language)
            if deferred_feedback:
                return {'intent': 'answered', 'time_text': time_text}
            verify_current()
            with upload_window():
                try:
                    speech = voice_tts.synthesize(time_text, language, backend=tts)
                except (RequestException, OSError, ValueError) as exc:
                    app.logger.warning('Voice time synthesis failed (%s)', type(exc).__name__)
                    speech = None
            verify_current()
            if not speech:
                return {'intent': 'tts_unavailable'}
            return {'intent': 'call', 'command': {'action': action, 'arguments': {'pcm_b64': b64encode(speech).decode('ascii')}}}

        handlers = dict.fromkeys(voice_actions.ITEM_ACTIONS, save_item)
        handlers.update({'timer.start': start_timer, 'clock.speak_time': speak_time})
        return handlers.get(action, run_local)()

    def resolve_action(text, actions, sources, can_stop, started, spoken_at, verify_current, llm):
        if can_stop:
            matched, command = voice_actions.stop_phrase(text, sources)
            if matched:
                return {'kind': 'stop', 'command': command}
        if sources or not actions or time.monotonic() - started >= 8:
            return None
        decision = voice_actions.basic_decision(text, actions)
        if decision is not None:
            return decision
        model_actions = {key: schema for key, schema in actions.items() if key != 'display.confirm'}
        if not model_actions:
            return None
        verify_current()
        with upload_window():
            try:
                decision = voice_actions.model_decision(text, model_actions, spoken_at, backend=llm)
            except (RequestException, OSError, ValueError, RecursionError) as exc:
                app.logger.warning('Voice command parsing failed (%s)', type(exc).__name__)
                decision = {'kind': 'model_unavailable'}
        verify_current()
        return decision

    def recent_recordings():
        scope = recording_scope()
        return [clip for clip in reversed(recordings) if clip[0] == scope]

    def authorize_owner():
        if g.deployment_mode == 'managed' and not auth().is_admin(owner()):
            abort(403)

    @api.before_request
    def authorize():
        if not same_origin():
            abort(403)
        authorize_owner()

    @api.after_request
    def private(response):
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.app_errorhandler(VoiceSettingsChanged)
    def changed_settings(_error):
        return error('settings_changed', 409)

    @api.errorhandler(OSError)
    @api.errorhandler(ValueError)
    def storage_error(_error):
        return error('voice_settings_unavailable', 503)

    def snapshot():
        stamp = settings_stamp()
        config = settings()
        models, invalid = model_settings()
        if settings_stamp() != stamp:
            raise VoiceSettingsChanged
        provider = config['provider']
        status = provider
        if provider == 'local':
            cache = cache_path()
            status = preparations.get(cache) or ('ready' if voice.local_ready(cache) else 'not_ready')
        details = {}
        for role in voice_providers.PATHS:
            backend = models.get(role)
            if invalid:
                details[role] = {'status': 'invalid'}
            elif backend:
                details[role] = {'provider': backend.provider, 'model': backend.model, 'status': backend.status()}
            else:
                prefix = 'WEBCLOCK_VOICE_' + role.upper()
                model = os.getenv(prefix + '_MODEL') if role != 'stt' and os.getenv(prefix + '_URL') else None
                details[role] = {'provider': 'legacy', 'model': model, 'status': 'configured'} if model else {'status': 'unset'}
        if provider == 'configured':
            status = 'configured_ready' if details['stt']['status'] == 'configured' else 'configured_unavailable'
        return dict(config, status=status, revision=settings_revision(config, stamp[1]), models=details,
                    model_config_invalid=invalid)

    def prepare(cache):
        status = None
        try:
            voice.prepare_local(cache)
        except backend_errors as exc:
            status = 'prepare_failed'
            app.logger.warning('Voice model preparation failed (%s)', type(exc).__name__)
        with storage_lock:
            preparations[cache] = status

    @api.get('/admin/voice')
    def page():
        view = context()
        return render_template('voice.html', **view, voice_text=VOICE_TEXT[view['language']], voice_languages=VOICE_TEXT)

    @api.get('/api/voice/config-example/<example>')
    def config_example(example):
        if example not in voice_providers.EXAMPLES:
            abort(404)
        response = jsonify(voice_providers.EXAMPLES[example])
        response.headers['Content-Disposition'] = f'attachment; filename="{voice_providers.FILENAME}"'
        return response

    @api.get('/api/voice')
    def status():
        return jsonify(snapshot())

    @api.get('/api/voice/recordings')
    def history():
        return jsonify(recordings=[metadata for _, metadata, _, _, _ in recent_recordings()])

    @api.get('/api/voice/recordings/<clip_id>')
    def playback(clip_id):
        for _, metadata, wav, _, _ in recent_recordings():
            if metadata['id'] == clip_id:
                response = Response(wav, mimetype='audio/wav', headers={'X-Content-Type-Options': 'nosniff'})
                return response.make_conditional(request, accept_ranges=True, complete_length=len(wav))
        abort(404)

    @api.post('/api/voice')
    def configure():
        config = request.get_json(silent=True)
        if not isinstance(config, dict):
            return error('invalid_request', 400)
        cache = cache_path()
        if preparations.get(cache) == 'preparing' or (config != {'provider': 'off'} and test_lock.locked()):
            return error('busy', 409)
        if config.get('provider') == 'external' and set(config) == {'provider', 'url'}:
            previous = settings()
            try:
                voice.external_address(config['url'])
            except ValueError:
                return error('invalid_address', 400)
            with test_lock:
                try:
                    with upload_window():
                        voice.wyoming(config['url'])
                except backend_errors:
                    return error('recognizer_unavailable', 502)
                authorize()
                if settings() != previous:
                    return error('settings_changed', 409)
                save_json(settings_path(), config)
        elif config in ({'provider': 'off'}, {'provider': 'local'}, {'provider': 'configured'}):
            if config['provider'] == 'configured':
                stamp = settings_stamp()
                state = snapshot()
                if request.headers.get('X-Voice-Revision') != state['revision'] or settings_stamp() != stamp:
                    return error('settings_changed', 409)
                if state['models']['stt']['status'] != 'configured':
                    return error('configured_unavailable', 400)
            save_json(settings_path(), config)
            if config['provider'] == 'off':
                for clip in recent_recordings():
                    recordings.remove(clip)
            if config['provider'] == 'local' and not voice.local_ready(cache):
                preparations[cache] = 'preparing'
                Thread(target=prepare, args=(cache,), daemon=True).start()
        else:
            return error('invalid_request', 400)
        return jsonify(snapshot())

    def receive_recording(device_name=None):
        device = getattr(g, 'device_identity', None) if device_name is not None else None
        authorize_owner()
        initial_settings_stamp = settings_stamp()
        config = settings()
        provider = config['provider']
        models, _ = model_settings()
        if settings_stamp() != initial_settings_stamp:
            raise VoiceSettingsChanged
        stt = models.get('stt') if provider == 'configured' else None
        cache = cache_path()
        if provider == 'off':
            return error('not_ready', 409)
        if provider == 'local' and not voice.local_ready(cache):
            return error('not_ready', 409)
        if provider == 'configured' and (stt is None or stt.status() != 'configured'):
            return error('not_ready', 409)
        turn_id = request.headers.get('X-WebClock-Voice-Id') if device is not None else None
        manifest = request.headers.get('X-WebClock-Actions') if device is not None else None
        sources, actions, can_stop = set(), {}, False
        language_out = request.headers.get('X-WebClock-Voice-Language', 'zh') if device is not None else 'zh'
        if language_out not in voice.LANGUAGES:
            return error('invalid_language', 400)
        if manifest is not None:
            try:
                actions, can_stop = voice_actions.catalogue(manifest)
                sources = voice_actions.sound_context(request.headers.get('X-WebClock-Sound'))
            except ValueError:
                return error('invalid_actions', 400)
        deferred_feedback = manifest is not None and 'feedback.show@1' in manifest[2:].split(',')
        if device is not None and request.method == 'GET':
            return jsonify(status='ready', action_protocol=1) if manifest is not None else jsonify(status='ready')
        if manifest is not None and not voice_actions.VOICE_ID.fullmatch(turn_id or ''):
            return error('invalid_actions', 400)
        if device is None and request.headers.get('X-Voice-Revision') != settings_revision(config, initial_settings_stamp[1]):
            return error('settings_changed', 409)
        language = request.args.get('language')
        if (request.mimetype != 'audio/wav'
                or (language not in voice.LANGUAGES and (device is None or language is not None))):
            return error('invalid_request', 400)
        if test_lock.locked():
            return error('busy', 409)

        def verify_current():
            if device is None:
                authorize()
            elif g.device_identity != device:
                abort(403)
            else:
                authorize_owner()
            if settings_stamp() != initial_settings_stamp or settings() != config:
                raise VoiceSettingsChanged

        with upload_window():
            recording = request.stream.read(voice.MAX_WAV_BYTES + 1)
        verify_current()
        try:
            pcm = voice.wav_pcm(recording)
        except ValueError:
            return error('invalid_audio', 400)
        turn = None
        started = time.monotonic()
        spoken_at = datetime.now(TAIPEI)
        if manifest is not None:
            while turns and next(iter(turns.values())) <= started:
                turns.popitem(last=False)
            turn = (recording_scope(), device['identity_revision'], turn_id)
            if turn in turns:
                return error('voice_request_replayed', 409)
            if len(turns) >= 256:
                return error('busy', 409)
        if test_lock.locked():
            return error('busy', 409)
        with test_lock:
            if turn is not None:
                turns[turn] = started + 75
            received = datetime.now(timezone.utc).isoformat(timespec='seconds')
            text, failure = '', None
            with upload_window():
                try:
                    if provider == 'external':
                        text = voice.wyoming(config['url'], pcm, language)
                    elif stt is not None:
                        if stt.provider == 'wyoming':
                            text = voice.wyoming(stt.url, pcm, language)
                        else:
                            text = voice_providers.transcribe(stt, pcm, language)
                    else:
                        text = voice.transcribe_local(cache, recording, language)
                except backend_errors:
                    failure = 'recognizer_unavailable'
            verify_current()

        command = intent = result_item = feedback_id = answer = None
        if device is not None:
            text = text[:2000]
            clip_id = uuid4().hex
            outcome = {}
            if manifest is not None and text and not failure:
                decision = resolve_action(text, actions, sources, can_stop, started, spoken_at,
                                          verify_current, models.get('llm'))
                if decision is not None:
                    kind = decision['kind']
                    if kind == 'stop':
                        command = decision['command']
                        outcome = {'intent': 'call' if command else 'no_sound', 'command': command}
                    elif kind != 'call':
                        outcome = {'intent': kind}
                    elif time.monotonic() - started >= 12:
                        outcome = {'intent': 'expired'}
                    else:
                        outcome = dispatch_action(decision, device, text, turn_id, clip_id, spoken_at, language_out,
                                                  deferred_feedback, verify_current, models.get('tts'))
            command, intent = outcome.get('command'), outcome.get('intent')
            result_item, remote = outcome.get('item'), outcome.get('remote')
            execution_identity = outcome.get('execution_identity', device['identity_revision'])
            if command and time.monotonic() - started >= (6 if sources else 12):
                command, intent = None, 'expired'
            metadata = dict(id=clip_id, device_id=device['device_id'], device_name=device_name,
                            received_at=received, duration_ms=len(pcm) // 32, text=text, code=failure)
            if command:
                command.update(id=clip_id, voice_id=turn_id, version=1)
                metadata['command'] = {'action': command['action'], 'status': 'pending'}
            if remote:
                metadata['command'] = remote
            if result_item:
                metadata['item'] = result_item
            if intent:
                metadata['intent'] = intent
            answer = outcome.get('time_text')
            receipt = None
            if deferred_feedback and (command or remote or result_item or answer):
                receipt = FeedbackReceipt(device['identity_revision'], language_out, initial_settings_stamp,
                                          time.monotonic() + 30, answer or '')
                feedback_id = clip_id
            recordings.append((recording_scope(), metadata, recording, execution_identity, receipt))
        if failure:
            return error(failure, 502)
        result = dict(text=text, elapsed_ms=round((time.monotonic() - started) * 1000), provider=provider)
        if command:
            result['command'] = command
        if intent:
            result['intent'] = intent
        if result_item:
            result['item'] = result_item
        if feedback_id:
            result['feedback_id'] = feedback_id
        if answer:
            result['answer'] = answer
        return jsonify(result)

    def pending():
        authorize_owner()
        if request.method != 'GET':
            return '', 204
        device = g.device_identity
        manifest = request.headers.get('X-WebClock-Actions', '')
        if targets_provider is None or manifest != '1 timer.start@1':
            return error('invalid_actions', 400)
        if settings()['provider'] == 'off':
            return error('not_ready', 409)
        key = clock_key(device['device_id'])
        now = time.monotonic()
        prune_remote(now)
        if key in waiting or len(waiting) >= 128 or (key not in connected_clocks and len(connected_clocks) >= 128):
            return error('busy', 409)
        connected_clocks[key] = (now + 25, device['identity_revision'])
        if key not in pending_commands:
            waiting[key] = event = Event()
            try:
                with upload_window():
                    event.wait(10)
            finally:
                waiting.pop(key, None)
        authorize_owner()
        if g.device_identity != device or settings()['provider'] == 'off':
            return error('not_ready', 409)
        prune_remote(time.monotonic())
        job = pending_commands.pop(key, None)
        if job is not None:
            if (job['target_revision'] == device['identity_revision'] and job['stamp'] == settings_stamp()
                    and any(target['id'] == job['source_id'] and target['identity_revision'] == job['source_revision']
                            for target in targets_provider(device))):
                return jsonify(command=job['command'], expires_at_ms=job['expires_at_ms'])
            job['progress']['status'] = 'expired'
        return '', 204

    def receive_result():
        authorize_owner()
        if request.content_length is None or request.content_length > 512:
            return error('invalid_result', 400)
        value = request.get_json(silent=True)
        if (not isinstance(value, dict) or set(value) - {'id', 'status', 'seconds', 'phase', 'stage', 'round'}
                or not isinstance(value.get('id'), str) or not voice_actions.VOICE_ID.fullmatch(value['id'])
                or value.get('status') not in ('applied', 'invalid_state', 'expired')):
            return error('invalid_result', 400)
        if ('seconds' in value and (type(value['seconds']) is not int or not 0 <= value['seconds'] <= 2**32 - 1)
                or 'round' in value and (type(value['round']) is not int or not 1 <= value['round'] <= 4)
                or 'stage' in value and value['stage'] not in ('focus', 'short_break', 'long_break')
                or 'phase' in value and value['phase'] not in ('ready', 'running', 'paused', 'finished')):
            return error('invalid_result', 400)
        device = g.device_identity
        for _, metadata, _, identity_revision, _ in recent_recordings():
            command = metadata.get('command')
            if (metadata['id'] == value['id'] and command and identity_revision == device['identity_revision']
                    and command.get('target_id', metadata['device_id']) == device['device_id']):
                result = {key: val for key, val in value.items() if key != 'id'}
                if command['status'] == 'pending':
                    command.update(result)
                elif any(command.get(key) != val for key, val in result.items()):
                    return error('result_changed', 409)
                return jsonify(status='received')
        return error('not_found', 404)

    def receive_feedback(clip_id):
        authorize_owner()
        if request.method == 'HEAD':
            return '', 204
        if not voice_actions.VOICE_ID.fullmatch(clip_id):
            return error('not_found', 404)
        record = next((row for row in recent_recordings() if row[1]['id'] == clip_id), None)
        if record is None:
            return error('not_found', 404)
        _, metadata, _, _, receipt = record
        device = g.device_identity
        if (receipt is None or metadata['device_id'] != device['device_id']
                or receipt.revision != device['identity_revision']):
            return error('not_found', 404)

        def current():
            authorize_owner()
            return (g.device_identity == device and settings_stamp() == receipt.stamp
                    and time.monotonic() < receipt.expires and record in recordings)

        models, _ = model_settings()
        if not current():
            return error('not_found', 404)
        command, item = metadata.get('command'), metadata.get('item')
        if command and command['status'] == 'pending':
            return '', 202
        if command and command['status'] != 'applied':
            return error('not_found', 404)
        if receipt.response is not None:
            return jsonify(receipt.response)
        if receipt.generating:
            return '', 202

        facts = {key: value for key, value in (command or item or {}).items()
                 if key in ('action', 'phase', 'stage', 'round', 'seconds', 'starts_at', 'ends_at', 'due_date', 'repeat')}
        fallback = receipt.time_text or _FEEDBACK_LABELS.get(facts['action'], _FEEDBACK_DEFAULT)[
            ('en', 'zh', 'ja').index(receipt.language)]
        phrase, pcm = fallback, None
        if not feedback_slots.acquire(blocking=False):
            return '', 202
        receipt.generating = True
        try:
            if not receipt.time_text:
                with upload_window():
                    try:
                        phrase = voice_actions.model_feedback(facts, receipt.language, fallback, backend=models.get('llm'))
                    except (RequestException, OSError, ValueError, RecursionError) as exc:
                        app.logger.warning('Voice feedback text unavailable (%s)', type(exc).__name__)
                if not current():
                    return error('not_found', 404)
            with upload_window():
                try:
                    pcm = voice_tts.synthesize(phrase, receipt.language, backend=models.get('tts'))
                except (RequestException, OSError, ValueError) as exc:
                    app.logger.warning('Voice feedback audio unavailable (%s)', type(exc).__name__)
            if not current():
                return error('not_found', 404)
            receipt.response = {'text': phrase}
            if pcm:
                receipt.response['pcm_b64'] = b64encode(pcm).decode('ascii')
            return jsonify(receipt.response)
        finally:
            receipt.generating = False
            feedback_slots.release()

    @api.post('/api/voice/test')
    def transcribe():
        return receive_recording()

    app.register_blueprint(api)
    app.extensions['webclock_device_voice'] = receive_recording
    app.extensions['webclock_device_voice_result'] = receive_result
    app.extensions['webclock_device_voice_pending'] = pending
    app.extensions['webclock_device_voice_feedback'] = receive_feedback
