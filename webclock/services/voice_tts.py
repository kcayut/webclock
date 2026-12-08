"""Configure speech synthesis for short desk-clock responses."""
from array import array
import io
import os
import sys
from urllib.parse import urlsplit
import wave

import requests

from .voice import SAMPLE_RATE


MAX_SECONDS = 4
MAX_WAV_BYTES = MAX_SECONDS * 48_000 * 4 + 4096


def time_text(now, language):
    hour = now.hour % 12 or 12
    if language == 'zh':
        period = '凌晨' if now.hour < 6 else '早上' if now.hour < 12 else '下午' if now.hour < 18 else '晚上'
        return f'現在是{period}{hour}點{now.minute}分。' if now.minute else f'現在是{period}{hour}點整。'
    if language == 'ja':
        return f'ただいま、{"午前" if now.hour < 12 else "午後"}{hour}時{now.minute}分です。'
    return f'It is {hour}:{now.minute:02d} {"AM" if now.hour < 12 else "PM"}.'


def clock_pcm(recording):
    """Convert bounded 16-bit WAV to the speaker's mono 16 kHz PCM format."""
    try:
        with wave.open(io.BytesIO(recording), 'rb') as source:
            rate, channels = source.getframerate(), source.getnchannels()
            frames = source.getnframes()
            if (channels not in (1, 2) or source.getsampwidth() != 2 or not 8000 <= rate <= 48000
                    or not 0 < frames <= MAX_SECONDS * rate):
                raise ValueError('Invalid clock speech format')
            pcm = source.readframes(frames)
    except (EOFError, wave.Error) as exc:
        raise ValueError('Invalid clock speech WAV') from exc
    if len(pcm) != frames * channels * 2:
        raise ValueError('Incomplete clock speech WAV')
    if rate == SAMPLE_RATE and channels == 1:
        return pcm
    samples = array('h', pcm)
    if sys.byteorder == 'big':
        samples.byteswap()
    if channels == 2:
        samples = array('h', ((left + right) // 2 for left, right in zip(samples[::2], samples[1::2])))
    output = array('h')
    for index in range(max(1, frames * SAMPLE_RATE // rate)):
        before, weight = divmod(index * rate, SAMPLE_RATE)
        after = min(before + 1, frames - 1)
        output.append((samples[before] * (SAMPLE_RATE - weight) + samples[after] * weight) // SAMPLE_RATE)
    if sys.byteorder == 'big':
        output.byteswap()
    return output.tobytes()


def speak_time(now, language):
    url = os.getenv('WEBCLOCK_VOICE_TTS_URL')
    model = os.getenv('WEBCLOCK_VOICE_TTS_MODEL')
    if not url or not model:
        return None
    key = os.getenv('WEBCLOCK_VOICE_TTS_API_KEY')
    endpoint = urlsplit(url)
    if (endpoint.scheme not in ('http', 'https') or not endpoint.hostname or endpoint.username is not None
            or endpoint.password is not None or endpoint.fragment or endpoint.query or (key and endpoint.scheme != 'https')):
        raise ValueError('Invalid speech synthesis endpoint')
    headers = {'Authorization': f'Bearer {key}'} if key else {}
    voice = os.getenv(f'WEBCLOCK_VOICE_TTS_VOICE_{language.upper()}') or 'alloy'
    payload = {'model': model, 'voice': voice, 'input': time_text(now, language), 'response_format': 'wav'}
    data = bytearray()
    with requests.post(url, headers=headers, json=payload, stream=True, timeout=(2, 5), allow_redirects=False) as response:
        if response.status_code != 200:
            raise ValueError('Speech synthesis request failed')
        for chunk in response.iter_content(chunk_size=4096):
            data.extend(chunk)
            if len(data) > MAX_WAV_BYTES:
                raise ValueError('Speech synthesis response too large')
    return clock_pcm(data)
