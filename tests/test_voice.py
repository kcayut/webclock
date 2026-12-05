import io
from pathlib import Path
import socket
import tempfile
import unittest
from unittest.mock import patch
import wave

from flask import Request

import app as clock
from webclock.services import voice
from webclock.services.auth_service import AuthService
from webclock.services.storage import revision


def wav(rate=16000):
    stream = io.BytesIO()
    with wave.open(stream, 'wb') as recording:
        recording.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        recording.writeframes(b'\x00\x00' * 160)
    return stream.getvalue()


class VoiceSettingsTest(unittest.TestCase):
    base = 'https://localhost'
    url = 'tcp://192.168.10.20:10300'

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        auth = AuthService(self.root / 'auth.json')
        auth.setup('admin', 'administrator test password', enable_managed=True)
        auth.create_account('member', 'member test password')
        for fixture in (patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
                        patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
                        patch.dict(clock.app.config, SECRET_KEY=auth.session_secret()),
                        patch.dict('os.environ', {'WEBCLOCK_HA_APP': '0', 'XDG_CACHE_HOME': folder.name})):
            fixture.start()
            self.addCleanup(fixture.stop)
        self.admin, self.member, self.anonymous = [clock.app.test_client() for _ in range(3)]
        for client, name, password in ((self.admin, 'admin', 'administrator test password'),
                                       (self.member, 'member', 'member test password')):
            response = self.post(client, '/login', json={'username': name, 'password': password})
            self.assertEqual(response.status_code, 200)

    def post(self, client, path, **kwargs):
        token = client.get('/api/csrf', base_url=self.base).json['csrf_token']
        headers = {'X-CSRF-Token': token, **kwargs.pop('headers', {})}
        return client.post(path, base_url=self.base, headers=headers, **kwargs)

    def external(self, url=None):
        return {'provider': 'external', 'url': url or self.url}

    def transcribe(self, recording, config=None):
        return self.post(self.admin, '/api/voice/test?language=zh', data=recording,
                         content_type='audio/wav', headers={'X-Voice-Revision': revision(config or self.external())})

    @patch.object(voice, 'wyoming')
    def test_admin_and_csrf_required_before_connecting(self, backend):
        for client, code in ((self.member, 403), (self.anonymous, 401)):
            self.assertEqual(self.post(client, '/api/voice', json=self.external()).status_code, code)
            self.assertEqual(client.get('/api/voice', base_url=self.base).status_code, code)
        missing = self.admin.post('/api/voice', json=self.external(), base_url=self.base)
        self.assertEqual(missing.status_code, 403)
        cross = self.post(self.admin, '/api/voice', json=self.external(), headers={'Origin': 'https://other.invalid'})
        self.assertEqual(cross.status_code, 403)
        with patch.object(Request, '_load_form_data', side_effect=AssertionError('read unauthorized upload')):
            missing = self.admin.post('/api/voice/test', data=wav(), base_url=self.base,
                                      content_type='multipart/form-data; boundary=voice')
        self.assertEqual(missing.status_code, 403)
        backend.assert_not_called()

    @patch.object(voice, 'wyoming')
    def test_external_address_and_audio_validation_precede_forwarding(self, backend):
        for address in ('https://192.168.10.20:10300', 'tcp://169.254.169.254:80', 'tcp://8.8.8.8:10300',
                        'tcp://lan.example:10300', 'tcp://name@192.168.10.20:10300', 'tcp://192.168.10.20:10300/test'):
            response = self.post(self.admin, '/api/voice', json=self.external(address))
            self.assertEqual(response.json['code'], 'invalid_address', address)
        backend.assert_not_called()
        self.assertEqual(self.post(self.admin, '/api/voice', json=self.external()).status_code, 200)
        backend.assert_called_once_with(self.url)
        backend.reset_mock()
        for recording in (b'not audio', wav(rate=8000), wav()[:-2]):
            response = self.transcribe(recording)
            self.assertEqual(response.json['code'], 'invalid_audio')
        backend.assert_not_called()

    @patch.object(voice, 'wyoming')
    def test_stale_server_and_revoked_session_prevent_forwarding(self, backend):
        newer = self.external('tcp://192.168.10.21:10300')
        self.assertEqual(self.post(self.admin, '/api/voice', json=newer).status_code, 200)
        backend.reset_mock()
        self.assertEqual(self.transcribe(wav()).json['code'], 'settings_changed')

        with self.admin.session_transaction(base_url=self.base) as session:
            token = session['admin_token']
        auth = clock.auth_service()
        with patch.object(voice, 'wav_pcm', side_effect=AssertionError('processed revoked upload')):
            class RevokedStream(io.BytesIO):
                def readinto(self, data):
                    auth.logout(token)
                    return super().readinto(data)

            recording = wav()
            response = self.post(self.admin, '/api/voice/test?language=zh', data=recording, content_type='audio/wav',
                                 headers={'X-Voice-Revision': revision(newer)},
                                 environ_overrides={'wsgi.input': RevokedStream(recording)})
        self.assertEqual(response.status_code, 403)
        backend.assert_not_called()

    @patch('webclock.api.voice.Thread')
    def test_preparing_local_model_blocks_configuration_changes(self, worker):
        response = self.post(self.admin, '/api/voice', json={'provider': 'local'})
        self.assertEqual(response.json['status'], 'preparing')
        worker.return_value.start.assert_called_once_with()
        response = self.post(self.admin, '/api/voice', json={'provider': 'off'})
        self.assertEqual(response.status_code, 409)

    @patch.object(voice, 'wyoming', return_value='明天早上七點')
    def test_external_upload_returns_text_without_persisting_it(self, backend):
        self.assertEqual(self.post(self.admin, '/api/voice', json=self.external()).status_code, 200)
        files_before = sorted(self.root.iterdir())
        recording = wav()
        response = self.transcribe(recording)
        self.assertEqual(response.json['text'], '明天早上七點')
        self.assertEqual(response.headers['Cache-Control'], 'no-store')
        self.assertEqual(files_before, sorted(self.root.iterdir()))
        backend.assert_called_with(self.url, voice.wav_pcm(recording), 'zh')
        self.assertEqual(self.post(self.admin, '/api/voice', json={'provider': 'off'}).json['status'], 'off')
        response = self.post(self.admin, '/api/voice/test')
        self.assertEqual(response.json['code'], 'not_ready')

    def test_wyoming_reads_packed_streaming_events_and_final_transcript(self):
        client, server = socket.socketpair()
        with client, server, patch.object(voice.socket, 'create_connection', return_value=client):
            server.sendall(voice.event_bytes('info', {'asr': [{'name': 'Whisper'}]}))
            server.sendall(voice.event_bytes('transcript-start')
                           + voice.event_bytes('transcript-chunk', {'text': '測試'})
                           + voice.event_bytes('transcript-stop')
                           + voice.event_bytes('transcript', {'text': '測試'}))
            self.assertEqual(voice.wyoming(self.url, voice.wav_pcm(wav()), 'zh'), '測試')
