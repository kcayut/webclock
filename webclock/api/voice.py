"""Manage the host's speech recognition and test it without saving recordings."""
import subprocess
from threading import Lock, Thread
import time

from flask import Blueprint, abort, g, jsonify, render_template, request

from webclock.csrf import same_origin
from webclock.services import voice
from webclock.services.storage import load_json, revision, save_json, storage_lock
from webclock.translations.voice import VOICE_TEXT


def register_voice(app, auth, context, upload_window):
    api = Blueprint('voice', __name__)
    test_lock = Lock()
    preparations = {}
    backend_errors = (OSError, ValueError, RecursionError, subprocess.SubprocessError)

    def settings_path():
        return auth().path.parent / voice.SETTINGS_FILENAME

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

    @api.before_request
    def authorize():
        if not same_origin() or (g.deployment_mode == 'managed' and not auth().is_admin(g.owner_id)):
            abort(403)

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

    @api.post('/api/voice')
    def configure():
        config = request.get_json(silent=True)
        if not isinstance(config, dict):
            return error('invalid_request', 400)
        cache = cache_path()
        if preparations.get(cache) == 'preparing' or test_lock.locked():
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
            if config['provider'] == 'local' and not voice.local_ready(cache):
                preparations[cache] = 'preparing'
                Thread(target=prepare, args=(cache,), daemon=True).start()
        else:
            return error('invalid_request', 400)
        return jsonify(snapshot())

    @api.post('/api/voice/test')
    def transcribe():
        config = settings()
        provider = config['provider']
        cache = cache_path()
        if provider == 'off' or (provider == 'local' and not voice.local_ready(cache)):
            return error('not_ready', 409)
        if request.headers.get('X-Voice-Revision') != revision(config):
            return error('settings_changed', 409)
        language = request.args.get('language')
        if request.mimetype != 'audio/wav' or language not in voice.LANGUAGES:
            return error('invalid_request', 400)
        if test_lock.locked():
            return error('busy', 409)
        with test_lock:
            with upload_window():
                recording = request.stream.read(voice.MAX_WAV_BYTES + 1)
            authorize()
            if settings() != config:
                return error('settings_changed', 409)
            try:
                pcm = voice.wav_pcm(recording)
            except ValueError:
                return error('invalid_audio', 400)
            try:
                with upload_window():
                    started = time.monotonic()
                    if provider == 'external':
                        text = voice.wyoming(config['url'], pcm, language)
                    else:
                        text = voice.transcribe_local(cache, recording, language)
                    duration = round((time.monotonic() - started) * 1000)
            except backend_errors:
                return error('recognizer_unavailable', 502)
            authorize()
            return jsonify(text=text, elapsed_ms=duration, provider=provider)

    app.register_blueprint(api)
