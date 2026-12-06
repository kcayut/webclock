"""Bounded WAV transcription through Wyoming or an optional local Whisper runtime."""
import hashlib
import io
import ipaddress
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
import wave


SAMPLE_RATE = 16000
MAX_WAV_BYTES = 980_000
LANGUAGES = ('zh', 'ja', 'en')
SETTINGS_FILENAME = 'voice-settings.json'
MODEL_REVISION = '536b0662742c02347bc0e980a01041f333bce120'
RUNTIME = 'faster-whisper==1.2.1'
MODEL_FILES = ('config.json', 'model.bin', 'tokenizer.json', 'vocabulary.txt')
LOCAL_NETWORKS = tuple(map(ipaddress.ip_network, (
    '10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', '127.0.0.0/8', 'fc00::/7', '::1/128',
)))


def external_address(url):
    if not isinstance(url, str) or len(url) > 90 or any(char.isspace() for char in url) or '%' in url:
        raise ValueError('invalid_address')
    try:
        parts = urlsplit(url)
        if (parts.scheme != 'tcp' or parts.username is not None or parts.path or parts.query
                or parts.fragment or parts.port is None or parts.port == 0):
            raise ValueError
        address = ipaddress.ip_address(parts.hostname)
    except ValueError as error:
        raise ValueError('invalid_address') from error
    if not any(address in network for network in LOCAL_NETWORKS):
        raise ValueError('invalid_address')
    return str(address), parts.port


def wav_pcm(recording):
    if len(recording) > MAX_WAV_BYTES:
        raise ValueError('invalid_audio')
    try:
        with wave.open(io.BytesIO(recording), 'rb') as source:
            if (source.getnchannels(), source.getsampwidth(), source.getframerate()) != (1, 2, SAMPLE_RATE):
                raise ValueError('invalid_audio')
            frames = source.getnframes()
            if not 0 < frames <= 30 * SAMPLE_RATE:
                raise ValueError('invalid_audio')
            pcm = source.readframes(frames)
    except (EOFError, wave.Error) as error:
        raise ValueError('invalid_audio') from error
    if len(pcm) != 2 * frames:
        raise ValueError('invalid_audio')
    return pcm


def event_bytes(kind, data=None, payload=b''):
    encoded = json.dumps(data).encode() if data else b''
    header = dict(type=kind, data_length=len(encoded), payload_length=len(payload))
    return json.dumps(header).encode() + b'\n' + encoded + payload


def receive_event(connection, buffer, deadline):
    def read(size):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError
        connection.settimeout(remaining)
        chunk = connection.recv(size)
        if not chunk:
            raise ValueError('invalid_wyoming_response')
        buffer.extend(chunk)

    while b'\n' not in buffer and len(buffer) < 2048:
        read(2048 - len(buffer))
    split = buffer.find(b'\n')
    if not 0 <= split < 2048:
        raise ValueError('invalid_wyoming_response')
    reply = json.loads(buffer[:split])
    del buffer[:split + 1]
    if not isinstance(reply, dict) or not isinstance(reply.get('type'), str):
        raise ValueError('invalid_wyoming_response')
    size = reply.get('data_length', 0)
    if type(size) is not int or not 0 <= size <= 32768 or reply.get('payload_length', 0) != 0:
        raise ValueError('invalid_wyoming_response')
    while len(buffer) < size:
        read(size - len(buffer))
    data = json.loads(buffer[:size]) if size else reply.get('data', {})
    del buffer[:size]
    if not isinstance(data, dict):
        raise ValueError('invalid_wyoming_response')
    return reply['type'], data


def wyoming(url, pcm=None, language=None):
    with socket.create_connection(external_address(url), timeout=3) as connection:
        buffer = bytearray()
        connection.sendall(event_bytes('describe'))
        kind, info = receive_event(connection, buffer, time.monotonic() + 4)
        if kind != 'info' or not isinstance(info.get('asr'), list) or not info['asr']:
            raise ValueError('invalid_wyoming_response')
        if pcm is None:
            return
        audio = dict(rate=SAMPLE_RATE, width=2, channels=1)
        events = bytearray(event_bytes('transcribe', {'language': language}) + event_bytes('audio-start', audio))
        for start in range(0, len(pcm), 8192):
            events.extend(event_bytes('audio-chunk', audio, pcm[start:start + 8192]))
        events.extend(event_bytes('audio-stop'))
        connection.settimeout(5)
        connection.sendall(events)
        deadline = time.monotonic() + 35
        for _ in range(256):
            kind, result = receive_event(connection, buffer, deadline)
            if kind == 'transcript' and isinstance(result.get('text'), str):
                return result['text'].strip()
            if kind not in ('transcript-start', 'transcript-chunk', 'transcript-stop'):
                break
        raise ValueError('invalid_wyoming_response')


def local_cache(state_directory):
    base = Path(os.environ.get('XDG_CACHE_HOME') or Path.home() / '.cache')
    key = hashlib.sha256(os.fsencode(state_directory.resolve())).hexdigest()[:16]
    return base / 'webclock' / 'voice' / key / f'{sys.implementation.cache_tag}-{MODEL_REVISION[:7]}-{RUNTIME}'


def runtime_python(cache):
    platform = 'Scripts/python.exe' if os.name == 'nt' else 'bin/python'
    return cache / 'runtime' / platform


def local_ready(cache):
    return runtime_python(cache).is_file() and all((cache / 'model' / name).is_file() for name in MODEL_FILES)


def run_worker(command, cache, *, recording=None, timeout):
    env = {key: value for key, value in os.environ.items() if key in (
        'PATH', 'HOME', 'SYSTEMROOT', 'SSL_CERT_FILE', 'SSL_CERT_DIR', 'LANG', 'LC_ALL',
    )}
    env.update(PIP_DISABLE_PIP_VERSION_CHECK='1', HF_HUB_DISABLE_TELEMETRY='1', HF_HOME=str(cache / 'hub'))
    if recording is not None:
        env['HF_HUB_OFFLINE'] = '1'
    return subprocess.run(command, input=recording, stdout=subprocess.PIPE if recording is not None else subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, cwd=cache, env=env, check=True, timeout=timeout).stdout


def prepare_local(cache):
    cache.mkdir(parents=True, exist_ok=True, mode=0o700)
    python = runtime_python(cache)
    if not python.is_file():
        run_worker([sys.executable, '-I', '-m', 'venv', str(cache / 'runtime')], cache, timeout=100)
    run_worker([str(python), '-I', '-m', 'pip', 'install', '--only-binary=:all:', RUNTIME], cache, timeout=240)
    with tempfile.TemporaryDirectory(dir=cache) as temporary:
        target = Path(temporary) / 'model'
        run_worker([str(python), '-I', str(Path(__file__).resolve()), 'prepare', str(target)], cache, timeout=900)
        target.rename(cache / 'model')


def transcribe_local(cache, recording, language):
    result = run_worker([str(runtime_python(cache)), '-I', str(Path(__file__).resolve()), 'transcribe',
                         str(cache / 'model'), language or 'auto'], cache, recording=recording, timeout=40)
    return json.loads(result).strip()


if __name__ == '__main__':
    from faster_whisper import WhisperModel, download_model

    operation, model_path, *arguments = sys.argv[1:]
    if operation == 'prepare':
        download_model('small', output_dir=model_path, revision=MODEL_REVISION)
        if not all((Path(model_path) / name).is_file() for name in MODEL_FILES):
            raise SystemExit('Incomplete Whisper model')
    elif operation == 'transcribe':
        import numpy as np

        model = WhisperModel(model_path, device='cpu', compute_type='int8', cpu_threads=2, local_files_only=True)
        pcm = wav_pcm(sys.stdin.buffer.read(MAX_WAV_BYTES + 1))
        samples = np.frombuffer(pcm, dtype='<i2').astype(np.float32) / 32768
        language = None if arguments[0] == 'auto' else arguments[0]
        segments, _ = model.transcribe(samples, language=language, beam_size=1)
        print(json.dumps(''.join(segment.text for segment in segments)))
