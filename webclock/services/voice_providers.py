"""Load server-managed model endpoints for the three stages of desk-clock voice."""
from concurrent.futures import Future, TimeoutError as FutureTimeout
from dataclasses import dataclass
import io
import ipaddress
import json
import os
import re
from threading import BoundedSemaphore, Thread
from urllib.parse import urlsplit
import wave

import requests

from .voice import LANGUAGES, LOCAL_NETWORKS, SAMPLE_RATE, external_address


FILENAME = 'voice-providers.json'
STT_TIMEOUT = 10
STT_WORKERS = BoundedSemaphore(2)
PATHS = {'llm': 'chat/completions', 'stt': 'audio/transcriptions', 'tts': 'audio/speech'}
NATIVE = {
    'openai': ('https://api.openai.com/v1', 'OPENAI_API_KEY', PATHS),
    'deepseek': ('https://api.deepseek.com/v1', 'DEEPSEEK_API_KEY',
                 {'llm': 'chat/completions', 'stt': 'tools/asr', 'tts': 'tools/tts'}),
}
EXAMPLES = {
    'cloud': {
        'llm': {'provider': 'deepseek', 'model': 'deepseek-flash', 'api_key_env': 'DEEPSEEK_API_KEY'},
        'stt': {'provider': 'openai', 'model': 'gpt-transcribe', 'api_key_env': 'OPENAI_API_KEY'},
        'tts': {'provider': 'deepseek', 'api_key_env': 'DEEPSEEK_API_KEY', 'voices': {'zh': 'stella'}},
    },
    'local': {
        'llm': {'provider': 'ollama', 'base_url': 'http://127.0.0.1:11434', 'model': 'qwen2.5:0.5b-instruct'},
        'stt': {'provider': 'wyoming', 'url': 'tcp://127.0.0.1:10300', 'language': 'device'},
        'tts': {'provider': 'off'},
    },
}


def validate_url(url, *, authenticated=False):
    endpoint = urlsplit(url)
    if (any(char.isspace() for char in url) or '\\' in url or endpoint.scheme not in ('http', 'https')
            or not endpoint.hostname or endpoint.port == 0 or endpoint.username is not None
            or '?' in url or '#' in url or (authenticated and endpoint.scheme != 'https')):
        raise ValueError('Invalid voice backend URL')


@dataclass(frozen=True)
class Backend:
    provider: str
    url: str = ''
    model: str = ''
    key_env: str = ''
    voices: dict | None = None
    language: str | None = None

    def status(self):
        if self.provider == 'off':
            return 'off'
        return 'missing_key' if self.key_env and not os.getenv(self.key_env, '').strip() else 'configured'

    def headers(self):
        key = os.getenv(self.key_env, '').strip() if self.key_env else ''
        if self.key_env and not key:
            raise ValueError('Voice backend API key is missing')
        return {'Authorization': f'Bearer {key}'} if key else {}


OFF = Backend('off')


def validate_backend(role, config):
    if not isinstance(config, dict):
        raise ValueError('Invalid voice backend')
    provider = config.get('provider')
    if provider == 'off' and set(config) == {'provider'}:
        return OFF
    if role == 'stt' and provider == 'wyoming':
        if (set(config) - {'provider', 'url', 'language'} or 'url' not in config
                or ('language' in config and config['language'] not in (*LANGUAGES, 'device'))):
            raise ValueError('Invalid Wyoming configuration')
        external_address(config['url'])
        return Backend(provider, config['url'], language=config.get('language'))

    def field(name, default=''):
        value = config.get(name, default)
        if not isinstance(value, str) or not value or value != value.strip() or not value.isprintable():
            raise ValueError('Invalid voice backend field')
        return value

    allowed = {'provider', 'api_key_env'}
    if provider == 'ollama' and role == 'llm':
        allowed = {'provider', 'base_url'}
        base, path, key_env = field('base_url'), 'api/chat', ''
        if urlsplit(base).path not in ('', '/'):
            raise ValueError('Expected the root Ollama URL')
    elif provider == 'openai-compatible':
        allowed.add('base_url')
        base, path = field('base_url'), PATHS[role]
        key_env = field('api_key_env') if 'api_key_env' in config else ''
    elif isinstance(provider, str) and provider in NATIVE:
        base, default_key, paths = NATIVE[provider]
        path, key_env = paths[role], field('api_key_env', default_key)
    else:
        raise ValueError('Unsupported voice backend')
    if key_env and not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', key_env):
        raise ValueError('Invalid voice API key environment variable')
    validate_url(base, authenticated=bool(key_env))
    endpoint = urlsplit(base)
    if (endpoint.scheme == 'http' or provider == 'ollama') and endpoint.hostname != 'localhost':
        address = ipaddress.ip_address(endpoint.hostname)
        if not any(address in network for network in LOCAL_NETWORKS):
            raise ValueError('Expected a local voice backend')
    model = ''
    if provider != 'deepseek' or role == 'llm':
        allowed.add('model')
        model = field('model')
    voices = None
    if role == 'tts':
        allowed.add('voices')
        voices = config.get('voices', {})
        if (not isinstance(voices, dict) or set(voices) - set(LANGUAGES)
                or any(not isinstance(voice, str) or not voice.strip() or not voice.isprintable()
                       or (provider == 'deepseek' and voice not in ('stella', 'tide')) for voice in voices.values())):
            raise ValueError('Invalid voice selection')
    if set(config) - allowed:
        raise ValueError('Unknown voice backend field')
    return Backend(provider, base.rstrip('/') + '/' + path, model, key_env, voices)


def load(path):
    try:
        with path.open('rb') as source:
            data = source.read(65537)
    except FileNotFoundError:
        return {}
    if len(data) > 65536:
        raise ValueError('Voice configuration file is too large')
    config = json.loads(data)
    if not isinstance(config, dict) or set(config) - set(PATHS):
        raise ValueError('Unknown voice configuration section')
    return {role: validate_backend(role, value) for role, value in config.items()}


def unique_fields(pairs):
    value = dict(pairs)
    if len(value) != len(pairs):
        raise ValueError('Duplicate model field')
    return value


def parse_selection(data):
    selection = json.loads(data.decode('utf-8-sig'), object_pairs_hook=unique_fields)
    # Older downloadable examples spell out the native default. Never persist a key binding.
    if isinstance(selection, dict):
        for config in selection.values():
            if isinstance(config, dict) and 'api_key_env' in config:
                provider = config.get('provider')
                if isinstance(provider, str) and provider in NATIVE and config['api_key_env'] == NATIVE[provider][1]:
                    del config['api_key_env']
    web_models(selection)
    return selection


def web_models(selection):
    """A browser can choose native services or keyless LAN models, never an environment key or a cloud URL."""
    if not isinstance(selection, dict) or set(selection) - set(PATHS):
        raise ValueError('Invalid model selection')
    models = {}
    for role, config in selection.items():
        if not isinstance(config, dict) or 'api_key_env' in config:
            raise ValueError('Invalid model selection')
        backend = validate_backend(role, config)
        if role == 'stt' and backend.provider == 'off':
            raise ValueError('Disable transcription through the source setting')
        if len(backend.model) > 128 or any(len(v) > 64 for v in (backend.voices or {}).values()):
            raise ValueError('Model or voice name too long')
        if 'base_url' in config:
            endpoint = urlsplit(config['base_url'])
            if (len(config['base_url']) > 160 or '%' in config['base_url']
                    or endpoint.path.rstrip('/') not in ('', '/v1')):
                raise ValueError('Expected a local model endpoint')
            if endpoint.hostname != 'localhost':
                address = ipaddress.ip_address(endpoint.hostname)
                if not any(address in network for network in LOCAL_NETWORKS):
                    raise ValueError('Expected a local model endpoint')
        models[role] = backend
    return models


def read_response(url, *, limit, timeout=(2, 5), **options):
    body = bytearray()
    # Explicit auth prevents Requests from silently using the service account's .netrc.
    with requests.post(url, stream=True, timeout=timeout, allow_redirects=False,
                       auth=lambda request: request, **options) as response:
        if response.status_code != 200:
            raise ValueError('Voice backend request failed')
        for chunk in response.iter_content(chunk_size=4096):
            body.extend(chunk)
            if len(body) > limit:
                raise ValueError('Voice backend response too large')
    return body


def request_transcript(backend, pcm, language):
    data = {}
    if backend.provider == 'openai' and backend.model == 'gpt-transcribe':
        data['model'] = backend.model
        if language:
            data['languages[]'] = 'zh-tw' if language == 'zh' else language
    elif backend.provider != 'deepseek':
        data = {'model': backend.model, 'response_format': 'json'}
        if language:
            data['language'] = language
    wav = io.BytesIO()
    with wave.open(wav, 'wb') as audio:
        audio.setparams((1, 2, SAMPLE_RATE, 0, 'NONE', 'not compressed'))
        audio.writeframes(pcm)
    body = read_response(backend.url, headers=backend.headers(), limit=32768, timeout=(2, 8),
                         data=data, files={'file': ('speech.wav', wav.getvalue(), 'audio/wav')})
    result = json.loads(body)
    if not isinstance(result, dict) or not isinstance(result.get('text'), str):
        raise ValueError('Invalid voice transcription response')
    return result['text'].strip()


def transcribe(backend, pcm, language):
    # A slow HTTP stream can keep resetting socket timeouts. Keep it outside the shared recognition lock's deadline.
    if not STT_WORKERS.acquire(blocking=False):
        raise ValueError('Voice transcription is busy')
    result = Future()

    def run():
        try:
            result.set_result(request_transcript(backend, pcm, language))
        except Exception as error:
            result.set_exception(error)
        finally:
            STT_WORKERS.release()

    try:
        Thread(target=run, daemon=True).start()
    except RuntimeError:
        STT_WORKERS.release()
        raise ValueError('Could not start voice transcription') from None
    try:
        return result.result(timeout=STT_TIMEOUT)
    except FutureTimeout:
        raise ValueError('Voice transcription timed out') from None
