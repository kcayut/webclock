"""Authorization of managed and self-mode update commands."""
from pathlib import Path
import hashlib
import tempfile
import unittest
from unittest.mock import patch

import app as clock
from webclock.api import updates
from webclock.services.auth_service import AuthService


class UpdatesApiTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.auth = AuthService(self.root / 'auth.json')
        self.auth.setup('admin', 'administrator test password', enable_managed=True)
        self.auth.create_account('member', 'member test password')
        for change in (patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
                       patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
                       patch.dict(clock.app.config, SECRET_KEY=self.auth.session_secret()),
                       patch.dict('os.environ', {'WEBCLOCK_HA_APP': '0'})):
            change.start()
            self.addCleanup(change.stop)
        self.admin, self.member, self.anonymous = [clock.app.test_client() for _ in range(3)]
        self.call(self.admin, '/login', 'POST', dict(username='admin', password='administrator test password'))
        self.call(self.member, '/login', 'POST', dict(username='member', password='member test password'))
        helper = patch.object(updates, 'updater_request', return_value=dict(ok=True, status=dict(
            supported=True, current_version='1.1.0', channel='stable', auto_update=True,
            state='idle', update_available=True, latest_version='1.2.0')))
        self.helper = helper.start()
        self.addCleanup(helper.stop)

    def call(self, client, path='/api/updates', method='GET', data=None, headers=None):
        headers = dict(headers or {})
        if method != 'GET':
            headers['X-CSRF-Token'] = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        return client.open(path, method=method, json=data, headers=headers, base_url='https://localhost')

    def test_admin_can_check_configure_and_install_only_fixed_fields(self):
        self.assertTrue(self.call(self.admin).json['writable'])
        for path, action, data in (
                ('check', 'check', {}),
                ('settings', 'configure', dict(channel='beta', auto_update=False)),
                ('install', 'install', dict(expected_version='1.2.0'))):
            response = self.call(self.admin, '/api/updates/' + path, 'POST', data)
            self.assertEqual(response.status_code, 200, response.text)
            self.helper.assert_called_with(action, **data)
        self.assertEqual(self.call(self.admin).headers['Cache-Control'], 'no-store')

    def test_anonymous_members_and_cross_origin_never_reach_helper(self):
        for client, expected in ((self.anonymous, 401), (self.member, 403)):
            self.assertEqual(self.call(client).status_code, expected)
            self.assertEqual(self.call(client, '/api/updates/install', 'POST',
                                       dict(expected_version='1.2.0')).status_code, expected)
        self.assertEqual(self.call(self.admin, headers={'Origin': 'https://other.invalid'}).status_code, 403)
        self.helper.assert_not_called()

    def test_csrf_and_invalid_values_never_reach_helper(self):
        self.assertEqual(self.admin.post('/api/updates/check', json={}, base_url='https://localhost').status_code, 403)
        for path, data in (
                ('check', dict(url='https://other.invalid/payload')),
                ('settings', dict(channel='main', auto_update=True)),
                ('settings', dict(channel='stable', auto_update='true')),
                ('install', dict(expected_version=['1.2.0'])),
                ('install', dict(expected_version='1.2.0', command='sudo anything'))):
            self.assertEqual(self.call(self.admin, '/api/updates/' + path, 'POST', data).status_code, 400)
        self.helper.assert_not_called()

    def test_self_mode_cannot_trigger_machine_changes(self):
        self.helper.return_value['status']['project_path'] = '/home/private-account/webclock'
        with patch.object(AuthService, 'mode', return_value='self'):
            response = self.call(self.anonymous)
            self.assertFalse(response.json['writable'])
            self.assertNotIn('project_path', response.json)
            self.assertEqual(response.json['reason'], 'self_update_unavailable')
            self.helper.reset_mock()
            response = self.call(self.anonymous, '/api/updates/install', 'POST', dict(expected_version='1.2.0'))
            self.assertEqual(response.status_code, 403)
            self.helper.assert_not_called()

    def test_self_browser_can_check_and_install_with_host_key(self):
        key = 'test-only-host-generated-random-key'
        digest = hashlib.sha256(key.encode()).hexdigest()
        with patch.object(AuthService, 'mode', return_value='self'), patch.dict(
                'os.environ', WEBCLOCK_SELF_UPDATE_KEY_SHA256=digest):
            self.helper.return_value['status']['project_path'] = '/private'
            state = self.call(self.anonymous).json
            self.assertTrue(state['writable'] and state['self_updates'])
            self.assertNotIn('project_path', state)
            self.assertNotIn(digest, str(state))
            bare = self.call(self.anonymous, '/api/updates/check', 'POST', {}).json
            self.assertTrue(0 < bare['self_check_in'] <= 60)
            self.helper.assert_called_with('check')
            with patch.dict('os.environ', WEBCLOCK_DOCKER='1'):
                self.helper.return_value['status'].update(update_provider='docker', github_retry_at=0)
                cached = self.call(self.anonymous, '/api/updates/check', 'POST', {}).json
                self.assertEqual(cached['github_retry_in'], 0)
                self.assertTrue(0 < cached['self_check_in'] <= 60)
            self.helper.assert_called_with('status')
            self.helper.reset_mock()
            install = '/api/updates/install'
            data = dict(expected_version='1.2.0')
            for headers in ({}, {'X-WebClock-Update-Key': 'wrong'},
                            {'Origin': 'https://other.invalid', 'X-WebClock-Update-Key': key}):
                self.assertEqual(self.call(self.anonymous, install, 'POST', data, headers).status_code, 403)
            headers = {'X-WebClock-Update-Key': key}
            self.assertEqual(self.anonymous.post(install, json=data, headers=headers).status_code, 403)
            self.assertEqual(self.call(self.anonymous, '/api/updates/settings', 'POST',
                                       dict(channel='beta', auto_update=True), headers).status_code, 403)
            self.helper.assert_not_called()
            self.assertEqual(self.call(self.anonymous, install, 'POST', data, headers).status_code, 200)
            self.helper.assert_called_with('install', **data)

    def test_self_key_never_overrides_platform_provider(self):
        headers = {'X-WebClock-Update-Key': 'test-key'}
        install = '/api/updates/install'
        with patch.object(AuthService, 'mode', return_value='self'), patch.dict(
                'os.environ', WEBCLOCK_SELF_UPDATE_KEY_SHA256=hashlib.sha256(b'test-key').hexdigest()):
            with patch.object(updates, 'platform_managed', return_value=True):
                response = self.call(self.anonymous, install, 'POST', dict(expected_version='1.2.0'), headers)
                self.assertEqual((response.status_code, response.json['code']), (409, 'unsupported'))
                self.helper.assert_not_called()
            with patch.dict('os.environ', WEBCLOCK_DOCKER='1'):
                response = self.call(self.anonymous, install, 'POST', dict(expected_version='1.2.0'), headers)
                self.assertEqual((response.status_code, response.json['code']), (409, 'provider_mismatch'))
                self.helper.assert_called_once_with('status')

    def test_docker_github_deadline_on_status_and_rejected_command(self):
        state = self.helper.return_value['status']
        state.update(update_provider='docker', state='failed', error='github_rate_limited',
                     github_retry_at=1045.2, next_check=9999, project_path='/private/project')
        with patch.dict('os.environ', WEBCLOCK_DOCKER='1'), patch.object(updates, 'time', wraps=updates.time) as clock_time:
            clock_time.time.return_value = 1000
            self.assertEqual(self.call(self.admin).json['github_retry_in'], 46)
            self.helper.return_value.update(ok=False, error='github_retry_later')
            for path, data in [('check', {}), ('install', dict(expected_version='1.2.0'))]:
                rejected = self.call(self.admin, '/api/updates/' + path, 'POST', data)
                self.assertEqual((rejected.status_code, rejected.json['code']), (409, 'github_retry_later'))
                self.assertEqual(rejected.json['status']['github_retry_in'], 46)
            with patch.object(AuthService, 'mode', return_value='self'):
                self.assertNotIn('project_path', self.call(self.anonymous).json)
            clock_time.time.return_value = 1046
            self.assertEqual(self.call(self.admin).json['github_retry_in'], 0)

    def test_ha_never_uses_bare_metal_helper(self):
        # HA App requests also require ingress; exercise the shared platform check directly.
        with patch.object(updates, 'platform_managed', return_value=True):
            response = self.call(self.admin)
            self.assertFalse(response.json['supported'])
            self.assertEqual(response.json['reason'], 'unsupported')
            self.assertEqual(self.call(self.admin, '/api/updates/check', 'POST', {}).status_code, 409)
            self.helper.assert_not_called()

    def test_missing_helper_is_an_explicit_setup_state(self):
        self.helper.side_effect = FileNotFoundError()
        with patch.object(updates, 'CONFIG_PATH', str(self.root / 'missing.json')):
            response = self.call(self.admin)
        self.assertEqual(response.status_code, 200)
        self.assertFalse(response.json['supported'])
        self.assertEqual(response.json['reason'], 'not_configured')
        self.assertEqual(self.call(self.admin, '/api/updates/check', 'POST', {}).status_code, 503)

    def test_restarting_helper_is_temporary_not_a_setup_state(self):
        self.helper.side_effect = ConnectionRefusedError()
        (self.root / 'updater.json').write_text('{}')
        with patch.object(updates, 'CONFIG_PATH', str(self.root / 'updater.json')):
            response = self.call(self.admin)
        self.assertEqual(response.status_code, 503)
        self.assertEqual(response.json['error'], 'updater_unavailable')

    def test_busy_helper_is_a_conflict(self):
        self.helper.return_value = dict(ok=False, status={}, error='busy')
        response = self.call(self.admin, '/api/updates/install', 'POST', dict(expected_version='1.2.0'))
        self.assertEqual(response.status_code, 409)
        self.assertEqual(response.json['error'], 'busy')

    def test_docker_with_helper_reports_docker_installation_type_and_provider(self):
        self.helper.return_value['status']['update_provider'] = 'docker'
        self.helper.return_value['status']['project_path'] = '/srv/custom-clock'
        with patch.dict('os.environ', {'WEBCLOCK_DOCKER': '1', 'WEBCLOCK_HA_APP': '0'}):
            response = self.call(self.admin)
            self.assertEqual(response.status_code, 200)
            data = response.json
            self.assertEqual(data['installation_type'], 'docker')
            self.assertEqual(data['update_provider'], 'docker')
            self.assertTrue(data['supported'])
            self.assertTrue(data['writable'])
            self.assertEqual(data['project_path'], '/srv/custom-clock')

    def test_docker_cannot_send_commands_to_bare_metal_worker(self):
        self.helper.return_value['status']['update_provider'] = 'systemd'
        with patch.dict('os.environ', {'WEBCLOCK_DOCKER': '1'}):
            self.assertFalse(self.call(self.admin).json['writable'])
            self.helper.reset_mock()
            response = self.call(self.admin, '/api/updates/install', 'POST', {'expected_version': '1.2.0'})
            self.assertEqual(response.status_code, 409)
            self.helper.assert_called_once_with('status')

    def test_docker_returns_running_version_and_temporary_helper_outage(self):
        self.helper.return_value['status'].update(update_provider='docker', current_version='99.0.0')
        with patch.dict('os.environ', {'WEBCLOCK_DOCKER': '1'}):
            self.assertEqual(self.call(self.admin).json['current_version'], updates.__version__)
            (self.root / 'configured').write_text('docker')
            self.helper.side_effect = FileNotFoundError()
            with patch.object(updates, 'SOCKET_PATH', str(self.root / 'control.sock')):
                self.assertEqual(self.call(self.admin).status_code, 503)

    def test_docker_without_helper_reports_not_configured(self):
        self.helper.side_effect = FileNotFoundError()
        with patch.dict('os.environ', {'WEBCLOCK_DOCKER': '1', 'WEBCLOCK_HA_APP': '0'}):
            with patch.object(updates, 'CONFIG_PATH', str(self.root / 'missing.json')):
                response = self.call(self.admin)
                self.assertEqual(response.status_code, 200)
                data = response.json
                self.assertEqual(data['installation_type'], 'docker')
                self.assertEqual(data['update_provider'], 'docker')
                self.assertFalse(data['supported'])
                self.assertEqual(data['reason'], 'not_configured')

    def test_ha_app_reports_supervisor_provider_and_management_url(self):
        with patch.object(updates, 'platform_info', return_value={
            'installation_type': 'ha_app',
            'update_provider': 'supervisor',
            'management_url': '/config/updates',
        }):
            response = self.call(self.admin)
            self.assertEqual(response.status_code, 200)
            data = response.json
            self.assertEqual(data['installation_type'], 'ha_app')
            self.assertEqual(data['update_provider'], 'supervisor')
            self.assertEqual(data['management_url'], '/config/updates')
            self.assertFalse(data['supported'])
            self.assertEqual(data['reason'], 'unsupported')


if __name__ == '__main__':
    unittest.main()
