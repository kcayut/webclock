"""Manage speech recognition and inspect recent device recordings in memory."""
from collections import OrderedDict, deque
from datetime import datetime, timezone
import subprocess
from threading import Lock, Thread
import time
from uuid import uuid4

from flask import Blueprint, Response, abort, g, jsonify, render_template, request
from requests import RequestException

from webclock.csrf import same_origin
from webclock.services import voice, voice_actions
from webclock.services.storage import load_json, revision, save_json, storage_lock
from webclock.translations.voice import VOICE_TEXT


def register_voice(app, auth, context, upload_window, owner_directory):
    api = Blueprint('voice', __name__)
    test_lock = Lock()
    preparations = {}
    recordings = deque(maxlen=8)
    turns = OrderedDict()
    backend_errors = (OSError, ValueError, RecursionError, subprocess.SubprocessError)

    def owner():
        return g.owner_id or auth().owner_id()

    def settings_path():
        return owner_directory(owner()) / voice.SETTINGS_FILENAME

    def cache_path():
        return voice.local_cache(settings_path().parent)

    def settings():
        value = load_json(settings_path(), {'provider': 'off'})
        if value in ({'provider': 'off'}, {'provider': 'local'}):
            return value
        if isinstance(value, dict) and set(value) == {'provider', 'url'} and value['provider'] == 'external':
            voice.external_address(value['url'])
            return value
        raise ValueError('invalid_voice_settings')

    def settings_stamp():
        try:
            info = settings_path().stat()
        except FileNotFoundError:
            return None
        return info.st_ino, info.st_mtime_ns

    def error(code, status):
        return jsonify(code=code), status

    def recording_scope():
        return (settings_path(), g.diagnostic_scope, owner())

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

    @api.errorhandler(OSError)
    @api.errorhandler(ValueError)
    def storage_error(_error):
        return error('voice_settings_unavailable', 503)

    def snapshot():
        config = settings()
        provider = config['provider']
        status = provider
        if provider == 'local':
            cache = cache_path()
            status = preparations.get(cache) or ('ready' if voice.local_ready(cache) else 'not_ready')
        return dict(config, status=status, revision=revision(config))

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

    @api.get('/api/voice')
    def status():
        return jsonify(snapshot())

    @api.get('/api/voice/recordings')
    def history():
        return jsonify(recordings=[metadata for _, metadata, _, _ in recent_recordings()])

    @api.get('/api/voice/recordings/<clip_id>')
    def playback(clip_id):
        for _, metadata, wav, _ in recent_recordings():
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
        elif config in ({'provider': 'off'}, {'provider': 'local'}):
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
        config = settings()
        provider = config['provider']
        cache = cache_path()
        if provider == 'off':
            return error('not_ready', 409)
        if provider == 'local' and not voice.local_ready(cache):
            return error('not_ready', 409)
        initial_settings_stamp = settings_stamp()
        turn_id = request.headers.get('X-WebClock-Voice-Id') if device is not None else None
        manifest = request.headers.get('X-WebClock-Actions') if device is not None else None
        sources, actions, can_stop = set(), {}, False
        if manifest is not None:
            try:
                actions, can_stop = voice_actions.catalogue(manifest)
                sources = voice_actions.sound_context(request.headers.get('X-WebClock-Sound'))
            except ValueError:
                return error('invalid_actions', 400)
        if device is not None and request.method == 'GET':
            return jsonify(status='ready', action_protocol=1) if manifest is not None else jsonify(status='ready')
        if manifest is not None and not voice_actions.VOICE_ID.fullmatch(turn_id or ''):
            return error('invalid_actions', 400)
        if device is None and request.headers.get('X-Voice-Revision') != revision(config):
            return error('settings_changed', 409)
        language = request.args.get('language')
        if (request.mimetype != 'audio/wav'
                or (language not in voice.LANGUAGES and (device is None or language is not None))):
            return error('invalid_request', 400)
        if test_lock.locked():
            return error('busy', 409)

        def verify_scope():
            if device is None:
                authorize()
            elif g.device_identity != device:
                abort(403)
            else:
                authorize_owner()

        with upload_window():
            recording = request.stream.read(voice.MAX_WAV_BYTES + 1)
        verify_scope()
        if settings_stamp() != initial_settings_stamp or settings() != config:
            return error('settings_changed', 409)
        try:
            pcm = voice.wav_pcm(recording)
        except ValueError:
            return error('invalid_audio', 400)
        turn = None
        started = time.monotonic()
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
                    else:
                        text = voice.transcribe_local(cache, recording, language)
                except backend_errors:
                    failure = 'recognizer_unavailable'
            verify_scope()
            if settings_stamp() != initial_settings_stamp or settings() != config:
                return error('settings_changed', 409)

        command = None
        intent = None
        if device is not None:
            text = text[:2000]
            if manifest is not None and text and not failure:
                matched, command = voice_actions.stop_phrase(text, sources) if can_stop else (False, None)
                if matched:
                    intent = 'call' if command else 'no_sound'
                elif not sources and actions and time.monotonic() - started < 8:
                    decision = voice_actions.basic_decision(text, actions)
                    if decision is None:
                        with upload_window():
                            try:
                                decision = voice_actions.model_decision(text, actions)
                            except (RequestException, OSError, ValueError, RecursionError) as exc:
                                app.logger.warning('Voice command parsing failed (%s)', type(exc).__name__)
                                decision = {'kind': 'model_unavailable'}
                        verify_scope()
                        if settings_stamp() != initial_settings_stamp or settings() != config:
                            return error('settings_changed', 409)
                    if decision:
                        intent = decision['kind']
                        if intent == 'call':
                            command = {'action': decision['action'], 'arguments': decision['arguments']}
                if command and time.monotonic() - started >= (6 if sources else 12):
                    command, intent = None, 'expired'
            clip_id = uuid4().hex
            metadata = dict(id=clip_id, device_id=device['device_id'], device_name=device_name,
                            received_at=received, duration_ms=len(pcm) // 32, text=text, code=failure)
            if command:
                command.update(id=clip_id, voice_id=turn_id, version=1)
                metadata['command'] = {'action': command['action'], 'status': 'pending'}
            if intent:
                metadata['intent'] = intent
            recordings.append((recording_scope(), metadata, recording, device['identity_revision']))
        if failure:
            return error(failure, 502)
        result = dict(text=text, elapsed_ms=round((time.monotonic() - started) * 1000), provider=provider)
        if command:
            result['command'] = command
        if intent:
            result['intent'] = intent
        return jsonify(result)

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
        for _, metadata, _, identity_revision in recent_recordings():
            if (metadata['id'] == value['id'] and metadata['device_id'] == device['device_id']
                    and identity_revision == device['identity_revision'] and metadata.get('command')):
                command = metadata['command']
                result = {key: val for key, val in value.items() if key != 'id'}
                if command['status'] == 'pending':
                    command.update(result)
                elif any(command.get(key) != val for key, val in result.items()):
                    return error('result_changed', 409)
                return jsonify(status='received')
        return error('not_found', 404)

    @api.post('/api/voice/test')
    def transcribe():
        return receive_recording()

    app.register_blueprint(api)
    app.extensions['webclock_device_voice'] = receive_recording
    app.extensions['webclock_device_voice_result'] = receive_result
