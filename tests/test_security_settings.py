"""Listener changes preserve credentials, require HTTPS authorization and roll back."""
from hashlib import sha256
import json
from pathlib import Path
from subprocess import TimeoutExpired
import tempfile
import time
from unittest import TestCase
from unittest.mock import Mock, patch

from dotenv import dotenv_values
from flask import Flask, g, jsonify

from scripts import install_check, local_tls, security_settings, update_clock
from scripts.updater_service import Updater
from webclock.api.groups import groups_api
from webclock.api.management import desk_connection
from webclock.api.security import register_security
from webclock.csrf import register_csrf
from webclock.services import security_activity
from webclock.services.auth_service import AuthService
from webclock.services.device_access_service import DeviceAccessService
from webclock.services.device_service import DeviceService


class SecuritySettingsTest(TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.project = Path(folder.name)
        vendor = self.project / 'static/vendor'
        vendor.mkdir(parents=True)
        (vendor / 'qrcode.js').write_text('// test')
        self.env = self.project / '.env'
        self.journal = self.project / update_clock.SECURITY_ROLLBACK
        self.ca = self.project / 'tls/local'
        local_tls.create(self.project, '192.168.1.20', 443)
        self.env.write_text(
            'PORT=443\n  WEBCLOCK_TLS_CERT=tls/local/cert.pem\n'
            '  WEBCLOCK_TLS_KEY=tls/local/key.pem\nWEBCLOCK_UPDATE_HOST=192.168.1.20\n'
            'WEBCLOCK_UPDATE_CA=tls/local/ca.pem\nWEBCLOCK_ALLOW_HTTP=0\nDEVICE_API_TOKEN=example\n')

    def test_only_the_https_listener_matching_the_local_ca_can_supply_a_desk_profile(self):
        app = Flask(__name__)
        config = {'WEBCLOCK_TLS_CERT': str(self.ca / 'cert.pem'), 'WEBCLOCK_UPDATE_CA': str(self.ca / 'ca.pem')}
        with patch.dict('os.environ', config, clear=True):
            with app.test_request_context('/schedules', base_url='https://192.168.1.20'):
                self.assertEqual(desk_connection(), json.loads((self.ca / 'pairing.json').read_text()))
                with patch.dict('os.environ', {'WEBCLOCK_HA_APP': '1'}):
                    self.assertIsNone(desk_connection())
                with patch.dict('os.environ', {'WEBCLOCK_UPDATE_CA': str(self.ca / 'key.pem')}):
                    self.assertIsNone(desk_connection())
            for origin in ('http://192.168.1.20', 'https://192.168.1.21', 'https://192.168.1.20/api/hassio_ingress/secret'):
                with app.test_request_context('/schedules', base_url=origin):
                    self.assertIsNone(desk_connection())
        with patch.dict('os.environ', {}, clear=True), app.test_request_context('/', base_url='https://clock.example'):
            self.assertEqual(desk_connection(), {'url': 'https://clock.example'})

    def test_usb_pairing_follows_a_verified_intermediate_to_the_root(self):
        from datetime import datetime, timedelta, timezone
        import base64
        from cryptography import x509
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec

        def issue(host, issuer=None):
            name = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, host)])
            key = ec.generate_private_key(ec.SECP256R1())
            parent, signer = (issuer[0].subject, issuer[1]) if issuer else (name, key)
            now = datetime.now(timezone.utc)
            ca = not host.endswith('.local')
            builder = (x509.CertificateBuilder().subject_name(name).issuer_name(parent).public_key(key.public_key())
                       .not_valid_before(now - timedelta(days=1)).not_valid_after(now + timedelta(days=1))
                       .serial_number(x509.random_serial_number())
                       .add_extension(x509.BasicConstraints(ca, None), True)
                       .add_extension(x509.KeyUsage(not ca, False, False, False, False, ca, ca, False, False), True)
                       .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), False)
                       .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(signer.public_key()), False))
            if not ca:
                builder = builder.add_extension(x509.SubjectAlternativeName([x509.DNSName(host)]), False)
            return builder.sign(signer, hashes.SHA256()), key

        root = issue('Test root')
        intermediate = issue('Test intermediate', root)
        leaf = issue('clock.local', intermediate)
        chain = self.project / 'chain.pem'
        ca = self.project / 'root.pem'
        ca.write_bytes(root[0].public_bytes(serialization.Encoding.PEM))
        chain.write_bytes(b''.join(cert.public_bytes(serialization.Encoding.PEM) for cert, _ in (leaf, intermediate)))
        with patch.dict('os.environ', {'WEBCLOCK_TLS_CERT': str(chain), 'WEBCLOCK_UPDATE_CA': str(ca)}, clear=True), \
                Flask(__name__).test_request_context('/', base_url='https://clock.local'):
            self.assertEqual(base64.b64decode(desk_connection()['ca']), root[0].public_bytes(serialization.Encoding.DER))
            chain.write_bytes(leaf[0].public_bytes(serialization.Encoding.PEM))
            self.assertIsNone(desk_connection())

    def payload(self, mode, **values):
        return dict({'mode': mode, 'source': 'existing', 'http_port': 80, 'hostname': '',
                     'confirm_http': True, 'confirm_identity': False, 'material': None,
                     'revision': security_settings.status(self.project)['revision']}, **values)

    def select(self, mode, **values):
        changes = security_settings.plan(self.project, dotenv_values(self.env), self.payload(mode, **values))
        install_check.save_tls_environment(self.project, changes)

    def test_dual_http_https_preserve_identity_and_device_state(self):
        state = self.project / 'webclock_state'
        state.mkdir()
        pairing = state / 'device-access.json'
        pairing.write_bytes(b'paired-device-state')
        before = {file.name: file.read_bytes() for file in self.ca.iterdir()}
        url = security_settings.status(self.project)['https_url']
        self.select('dual')
        self.assertEqual(install_check.configuration(self.project)['management_http_port'], 80)
        self.assertEqual(security_settings.status(self.project)['https_url'], url)
        self.assertEqual(dotenv_values(self.env)['WEBCLOCK_ALLOW_HTTP'], '0')
        self.select('http')
        self.assertEqual(dotenv_values(self.env)['PORT'], '80')
        self.assertEqual(dotenv_values(self.env)['WEBCLOCK_ALLOW_HTTP'], '1')
        self.assertNotIn('WEBCLOCK_TLS_CERT', dotenv_values(self.env))
        self.assertNotIn('WEBCLOCK_TLS_KEY', dotenv_values(self.env))
        self.assertEqual(dotenv_values(self.env)['DEVICE_API_TOKEN'], 'example')
        self.assertEqual(security_settings.status(self.project)['mode'], 'http')
        self.assertIn('BEGIN CERTIFICATE', security_settings.public_ca(self.project))
        self.select('dual')
        self.assertEqual(dotenv_values(self.env)['WEBCLOCK_ALLOW_HTTP'], '0')
        self.select('https')
        self.assertEqual(security_settings.status(self.project)['https_url'], url)
        self.assertEqual(dotenv_values(self.env)['WEBCLOCK_TLS_CERT'], 'tls/local/cert.pem')
        self.assertEqual({file.name: file.read_bytes() for file in self.ca.iterdir()}, before)
        self.assertEqual(pairing.read_bytes(), b'paired-device-state')

    def test_pairing_port_promoted_without_changes_to_profile(self):
        self.env.write_text('PORT=5000\nWEBCLOCK_PAIRING_PORT=8443\n'
                            'WEBCLOCK_PAIRING_HOST=192.168.1.20\nWEBCLOCK_PAIRING_CERT=tls/local/cert.pem\n'
                            'WEBCLOCK_PAIRING_KEY=tls/local/key.pem\nWEBCLOCK_PAIRING_CA=tls/local/ca.pem\n')
        self.assertTrue(security_settings.status(self.project)['legacy_pairing'])
        self.select('dual', http_port=5000)
        current = dotenv_values(self.env)
        self.assertEqual(current['PORT'], '8443')
        self.assertEqual(current['WEBCLOCK_MANAGEMENT_HTTP_PORT'], '5000')
        self.assertNotIn('WEBCLOCK_PAIRING_PORT', current)
        self.assertEqual(security_settings.status(self.project)['https_url'], 'https://192.168.1.20:8443')

    def test_cannot_promote_listener_updating_its_bind_address(self):
        self.env.write_text('HOST=127.0.0.1\nPORT=5000\nWEBCLOCK_PAIRING_PORT=8443\n'
                            'WEBCLOCK_PAIRING_HOST=192.168.1.20\nWEBCLOCK_PAIRING_CERT=tls/local/cert.pem\n'
                            'WEBCLOCK_PAIRING_KEY=tls/local/key.pem\nWEBCLOCK_PAIRING_CA=tls/local/ca.pem\n')
        with self.assertRaisesRegex(ValueError, 'listener_address_conflict'):
            self.select('dual', http_port=5000)

    def test_import_requires_confirmation_and_invalid_pem_leaves_no_key_files(self):
        payload = self.payload('https', source='import', hostname='192.168.1.20',
                               material={'certificate': 'junk', 'key': 'junk', 'ca': ''})
        with self.assertRaisesRegex(ValueError, 'identity_confirmation_required'):
            security_settings.plan(self.project, dotenv_values(self.env), payload)
        payload['confirm_identity'] = True
        with self.assertRaisesRegex(ValueError, 'invalid_tls'):
            security_settings.plan(self.project, dotenv_values(self.env), payload)
        self.assertEqual(list((self.project / 'tls').glob('security-*')), [])

    def test_first_tls_identity_rejects_an_unavailable_local_address(self):
        self.env.write_text('PORT=5000\n')
        with patch.object(local_tls, 'validate_lan_binding', side_effect=OSError('address unavailable')):
            with self.assertRaisesRegex(ValueError, 'invalid_local_address'):
                self.select('dual', source='generate', hostname='192.168.1.20')
        self.assertEqual(self.env.read_text(), 'PORT=5000\n')
        self.assertEqual(list(self.ca.parent.glob('security-*')), [])

    def test_failed_new_listener_restores_original_environment(self):
        original = self.env.read_bytes()
        with patch.object(security_settings, 'assert_service'), patch.object(security_settings, 'check_service_environment'), \
             patch.object(update_clock, 'run') as run, \
             patch.object(security_settings, 'verify', side_effect=[ValueError('port busy'), None]):
            with self.assertRaisesRegex(ValueError, 'change_reverted'):
                security_settings.apply(self.project, self.journal, self.payload('http'))
        self.assertEqual(self.env.read_bytes(), original)
        self.assertFalse(self.journal.exists())
        self.assertEqual([call.args[0][1] for call in run.call_args_list], ['stop', 'start', 'stop', 'start'])

    def test_confirmation_uses_candidate_revision_inside_lock(self):
        original = self.env.read_bytes()
        self.journal.write_bytes(original)
        old = security_settings.status(self.project)['revision']
        self.select('dual')
        with patch.object(security_settings, 'assert_service'), patch.object(security_settings, 'verify') as verify:
            with self.assertRaisesRegex(ValueError, 'configuration_changed'):
                security_settings.worker(self.project, self.journal, 'confirm', {'revision': old})
            verify.assert_not_called()
            with self.assertRaisesRegex(RuntimeError, 'pending security settings'):
                update_clock.update(self.project)
            current = security_settings.status(self.project)['revision']
            security_settings.worker(self.project, self.journal, 'confirm', {'revision': current})
        self.assertFalse(self.journal.exists())

    def test_worker_defers_release_checks_and_reverts_expired_change(self):
        (self.project / 'VERSION').write_text('1.8.13')
        worker = Updater(self.project, self.project / 'updater.json')
        self.journal.write_bytes(self.env.read_bytes())
        self.assertEqual(worker.dispatch({'action': 'check'})['error'], 'security_change_pending')
        worker.security_deadline = time.monotonic() - 1
        worker.security_result = 'awaiting_confirmation'
        self.assertEqual(worker.dispatch({'action': 'security_confirm', 'revision': 'old'})['error'], 'confirmation_expired')
        with patch.object(worker, 'start_security_change', side_effect=lambda *_: worker.stopped.set()) as schedule:
            worker.scheduler()
        schedule.assert_called_once_with('revert', {})

    def test_worker_reports_interrupted_operations_without_retrying_the_change(self):
        (self.project / 'VERSION').write_text('1.8.13')
        worker = Updater(self.project, self.project / 'updater.json')
        with patch.object(worker, 'security_command', side_effect=[TimeoutExpired('worker', 145), {}]) as command:
            worker.security_change('apply', {'mode': 'dual', 'activity_scope': 'self:owner'})
        self.assertEqual(worker.security_result, 'security_change_failed')
        self.assertEqual(command.call_args.args, ('apply', {'mode': 'dual', 'activity_scope': 'self:owner',
                                                            '_interrupted': True}))
        self.assertEqual(command.call_count, 2)

    def test_interrupted_confirmation_retains_scope_after_the_journal_is_removed(self):
        (self.project / 'VERSION').write_text('1.8.13')
        self.journal.write_bytes(update_clock.SECURITY_SCOPE_HEADER + b'managed:initiator\n' + self.env.read_bytes())
        worker = Updater(self.project, self.project / 'updater.json')

        def run(action, payload):
            if not payload.get('_interrupted'):
                self.journal.unlink()
                raise TimeoutExpired('worker', 145)
            return security_settings.worker(self.project, self.journal, action, payload)

        with patch.object(worker, 'security_command', side_effect=run):
            worker.security_change('confirm', {'revision': 'test'})
        directory = self.project / 'webclock_state'
        path = security_activity.database_path(directory, directory / 'manual_notes.json')
        event, = security_activity.recent(path, 'managed:initiator')
        self.assertEqual((event['action'], event['result']), ('connection_confirm', 'interrupted'))

    def test_host_records_automatic_restore_and_failed_changes_without_private_payload(self):
        directory = self.project / 'webclock_state'
        scope = f'self:{AuthService(directory / "auth.json").owner_id()}'
        self.journal.write_bytes(update_clock.SECURITY_SCOPE_HEADER + scope.encode() + b'\n' + self.env.read_bytes())
        with patch.object(security_settings, 'change', side_effect=[None, ValueError('cert key data')]):
            security_settings.worker(self.project, self.journal, 'revert', {})
            with self.assertRaises(ValueError):
                security_settings.worker(self.project, self.journal, 'apply',
                                         {'mode': 'dual', 'source': 'import', 'material': {'key': 'secret'}})
        path = security_activity.database_path(directory, directory / 'manual_notes.json')
        first, second = security_activity.recent(path, scope)
        self.assertEqual((first['action'], first['result'], first['target']), ('certificate_import', 'failed', 'dual'))
        self.assertEqual((second['actor'], second['result']), ('automatic', 'reverted'))
        self.assertNotIn('secret', json.dumps(first))
        self.assertNotIn('cert key data', json.dumps(first))

    def test_journal_restores_original_env_and_keeps_transaction_scope(self):
        directory = self.project / 'webclock_state'
        path = security_activity.database_path(directory, directory / 'manual_notes.json')
        original = self.env.read_bytes()
        scope = 'managed:initiator'
        with patch.object(security_settings, 'assert_service'), patch.object(security_settings, 'verify'), \
                patch.object(security_settings, 'check_service_environment'), patch.object(update_clock, 'run'):
            security_settings.worker(self.project, self.journal, 'apply', self.payload('http', activity_scope=scope))
            security_settings.worker(self.project, self.journal, 'revert', {})
        self.assertEqual(self.env.read_bytes(), original)
        self.assertEqual([record['result'] for record in security_activity.recent(path, scope)], ['reverted', 'pending'])
        self.assertEqual(security_activity.recent(path, 'managed:someone-else'), [])

    def test_activity_avoids_notes_and_caps_each_owner_independently(self):
        notes = self.project / 'security-activity.sqlite3-journal'
        notes.write_text('reminders')
        path = security_activity.database_path(self.project, notes)
        self.assertEqual(path.name, 'security-events.sqlite3')
        with patch.object(security_activity, 'RETAIN_LIMIT', 2):
            for owner, target in [('one', 'old'), ('two', 'retained'), ('one', 'new'), ('one', 'newest')]:
                security_activity.record(path, 'managed:' + owner, 'admin', 'invite_close', 'succeeded', target)
        self.assertEqual([row['target'] for row in security_activity.recent(path, 'managed:one')], ['newest', 'new'])
        self.assertEqual([row['target'] for row in security_activity.recent(path, 'managed:two')], ['retained'])
        self.assertEqual(notes.read_text(), 'reminders')


class SecurityApiTest(TestCase):
    def setUp(self):
        app = Flask(__name__)
        self.client = app.test_client()
        self.mode = 'self'
        self.user = 'admin'
        self.auth = Mock()
        self.auth.is_admin.side_effect = lambda owner: owner == 'admin'
        self.auth.list_accounts.return_value = [{'owner_id': 'admin', 'username': 'tester'}]

        @app.before_request
        def scope():
            g.deployment_mode = self.mode
            g.owner_id = self.user

        register_csrf(app)
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)
        devices = Mock()
        devices.path = self.directory / 'devices.json'
        devices.transport_summary.return_value = dict(https_online=1, https_known=2, unknown_devices=1)
        self.clock = 1000
        self.access = DeviceAccessService(self.directory / 'device-access.json', 's' * 43,
                                          lambda value: value, lambda: {}, lambda: {},
                                          clock=lambda: self.clock)
        app.register_blueprint(groups_api(lambda: self.access, lambda: g.owner_id))
        self.devices = devices
        register_security(app, lambda: self.auth, lambda: {}, lambda: self.devices, lambda **kwargs: self.access,
                          lambda: self.directory / 'manual_notes.json')

        @app.post('/api/v2/device/token/join')
        def join():
            return jsonify(identity={'device_id': 'paired-clock', 'owner_id': 'invitation-owner'}), 201
        self.change = dict(mode='http', source='existing', hostname='', material=None, http_port=80,
                           confirm_http=True, confirm_identity=False, revision='0' * 64,
                           credential='test-only-configuration-key')
        env = patch.dict('os.environ', WEBCLOCK_SELF_UPDATE_KEY_SHA256=sha256(self.change['credential'].encode()).hexdigest())
        self.addCleanup(env.stop)
        env.start()
        host = patch('webclock.api.security.updater_request', return_value={'ok': True, 'status': {'mode': 'dual'}})
        self.updater = host.start()
        self.addCleanup(host.stop)

    def post(self, action='apply', base='https://localhost', origin=None, data=None):
        token = self.client.get('/api/csrf', base_url=base).json['csrf_token']
        return self.client.post('/api/security/' + action, base_url=base, json=data or self.change,
                                headers={'X-CSRF-Token': token, 'Origin': origin or base})

    def test_http_and_cross_origin_cannot_apply(self):
        self.assertEqual(self.post(base='http://localhost').status_code, 403)
        self.assertEqual(self.post(origin='https://other.test').status_code, 403)
        self.assertEqual(self.post(data=dict(self.change, credential='wrong')).status_code, 403)
        self.updater.assert_not_called()

    def test_secure_apply_strips_browser_key_before_forwarding(self):
        self.assertEqual(self.post().status_code, 202)
        self.updater.assert_called_once()
        self.assertEqual(self.updater.call_args.args, ('security_apply',))
        self.assertNotIn('credential', self.updater.call_args.kwargs)

    def test_managed_requires_admin_reauthentication(self):
        self.mode = 'managed'
        self.user = 'member'
        self.assertEqual(self.post().status_code, 403)
        self.updater.assert_not_called()
        self.user = 'admin'
        self.assertEqual(self.post().status_code, 202)
        self.auth.verify_admin.assert_called_once_with('tester', self.change['credential'], '127.0.0.1')

    def test_status_counts_online_https_and_unknown_older_devices(self):
        response = self.client.get('/api/security', base_url='http://localhost')
        self.assertEqual((response.json['https_online'], response.json['https_known'],
                          response.json['unknown_devices']), (1, 2, 1))
        self.assertFalse(response.json['writable'])
        self.assertEqual(self.client.get('/api/security/ca', base_url='http://localhost').status_code, 403)

    def test_http_lan_rejects_public_and_forwarded_requests(self):
        with patch.dict('os.environ', WEBCLOCK_LAN_HTTP='1'):
            forwarded = self.client.get('/api/security', headers={'X-Forwarded-For': '192.168.1.30'})
            public = self.client.get('/api/security', environ_overrides={'REMOTE_ADDR': '1.2.3.4'})
        self.assertEqual((forwarded.status_code, public.status_code), (403, 403))
        self.updater.assert_not_called()

    def test_report_uses_server_observation(self):
        with tempfile.TemporaryDirectory() as folder:
            service = DeviceService(Path(folder) / 'devices.json')
            service.register({'id': 'clock1', 'name': 'Desk clock'})
            service.report({'id': 'clock1'}, secure=True)
            with self.assertRaisesRegex(ValueError, 'Invalid device status fields'):
                service.report({'id': 'clock1', 'last_transport': 'https'})
            service.report({'id': 'clock1'}, secure=False)
            service.register({'id': 'clock2', 'name': 'Second clock'})
            with patch('webclock.services.device_service._now', return_value='2020-01-01T00:00:00+00:00'):
                service.report({'id': 'clock2'}, secure=True)
            service.register({'id': 'clock3', 'name': 'Older clock'})
            self.assertEqual(service.transport_summary({'clock1', 'clock2', 'clock3', 'unreported'}, exclude=None),
                             dict(https_online=1, https_known=2, unknown_devices=2))
            self.assertEqual(service.transport_summary({'clock1'}, exclude={'clock2'}),
                             dict(https_online=1, https_known=1, unknown_devices=1))
            self.assertNotIn('last_transport', service.list()[0])

    def test_invites_are_owner_scoped_cancel_with_revision_and_record_safe_activity(self):
        base = 'https://localhost'
        group = self.access.create_group('admin', {'name': 'Living room'})
        other = self.access.create_group('other', {'name': 'Other room'})
        self.access.create_invite('other', other['id'])
        code = self.access.create_invite('admin', group['id'])['code']
        security = self.client.get('/api/security', base_url=base).json
        invite, = security['invites']
        self.assertEqual((invite['group_name'], invite['remaining']), ('Living room', 5))
        self.assertNotIn(code, json.dumps(security))
        self.assertNotIn('code_digest', json.dumps(security))
        self.access.create_invite('admin', group['id'])
        csrf = self.client.get('/api/csrf', base_url=base).json['csrf_token']

        def cancel(revision):
            return self.client.delete(invite['cancel_url'], base_url=base,
                                      headers={'X-CSRF-Token': csrf, 'If-Match': f'"{revision}"'})

        self.assertEqual(cancel(invite['revision']).status_code, 412)
        updated, = self.client.get('/api/security', base_url=base).json['invites']
        self.assertEqual(cancel(updated['revision']).status_code, 200)
        final = self.client.get('/api/security', base_url=base)
        self.assertEqual(final.headers['Cache-Control'], 'no-store')
        self.assertEqual(final.json['invites'], [])
        self.assertEqual([(row['action'], row['result'], row['target_name']) for row in final.json['activity']],
                         [('invite_close', 'succeeded', 'Living room'), ('invite_close', 'failed', 'Living room')])
        self.user = 'other'
        scoped = self.client.get('/api/security', base_url=base).json
        self.assertEqual([row['group_name'] for row in scoped['invites']], ['Other room'])
        self.assertEqual(scoped['activity'], [])
        self.clock += 601
        self.assertEqual(self.client.get('/api/security', base_url=base).json['invites'], [])

    def test_overview_does_not_depend_on_the_host_worker(self):
        self.updater.return_value = {'ok': False, 'error': 'unsupported', 'status': {}}
        response = self.client.get('/api/security')
        self.assertFalse(response.json['available'])
        self.assertEqual(response.json['https_online'], 1)
        self.assertEqual(response.json['invites'], [])
        self.assertEqual(response.json['activity'], [])

    def test_malformed_device_observations_do_not_hide_recovery_controls(self):
        self.devices = DeviceService(self.directory / 'devices.json')
        self.devices.path.write_text('{"clock":null}')
        response = self.client.get('/api/security', base_url='https://localhost')
        self.assertEqual(response.status_code, 200)
        self.assertIsNone(response.json['https_online'])
        self.assertTrue(response.json['writable'])

    def test_pairing_activity_uses_the_owner_from_the_confirmed_invitation(self):
        base = 'https://localhost'
        csrf = self.client.get('/api/csrf', base_url=base).json['csrf_token']
        response = self.client.post('/api/v2/device/token/join', base_url=base, json={},
                                    headers={'X-CSRF-Token': csrf})
        self.assertEqual(response.status_code, 201)
        self.assertEqual(self.client.get('/api/security', base_url=base).json['activity'], [])
        self.user = 'invitation-owner'
        event, = self.client.get('/api/security', base_url=base).json['activity']
        self.assertEqual((event['action'], event['target']), ('device_join', 'paired-clock'))
