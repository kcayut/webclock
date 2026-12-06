"""Manage speech recognition and inspect recent device recordings in memory."""
from collections import deque
from datetime import datetime, timezone
import subprocess
from threading import Lock, Thread
import time
from uuid import uuid4

from flask import Blueprint, Response, abort, g, jsonify, render_template, request

from webclock.csrf import same_origin
from webclock.services import voice
from webclock.services.storage import load_json, revision, save_json, storage_lock
from webclock.translations.voice import VOICE_TEXT


def register_voice(app, auth, context, upload_window, owner_directory):
    api = Blueprint('voice', __name__)
    test_lock = Lock()
    preparations = {}
    recordings = deque(maxlen=8)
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
        return jsonify(recordings=[metadata for _, metadata, _ in recent_recordings()])

    @api.get('/api/voice/recordings/<clip_id>')
    def playback(clip_id):
        for _, metadata, wav in recent_recordings():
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
        if device is not None and request.method == 'GET':
            return jsonify(status='ready')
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
        if settings() != config:
            return error('settings_changed', 409)
        try:
            pcm = voice.wav_pcm(recording)
        except ValueError:
            return error('invalid_audio', 400)
        if test_lock.locked():
            return error('busy', 409)
        with test_lock:
            received = datetime.now(timezone.utc).isoformat(timespec='seconds')
            started = time.monotonic()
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
            if settings() != config:
                return error('settings_changed', 409)
            duration = round((time.monotonic() - started) * 1000)
            if device is not None:
                text = text[:2000]
                metadata = dict(id=uuid4().hex, device_id=device['device_id'], device_name=device_name,
                                received_at=received, duration_ms=len(pcm) // 32,
                                text=text, code=failure)
                recordings.append((recording_scope(), metadata, recording))
            if failure:
                return error(failure, 502)
            return jsonify(text=text, elapsed_ms=duration, provider=provider)

    @api.post('/api/voice/test')
    def transcribe():
        return receive_recording()

    app.register_blueprint(api)
    app.extensions['webclock_device_voice'] = receive_recording
