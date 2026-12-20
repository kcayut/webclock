"""Command-aware Docker fixtures; these are not real Docker/HA deployment tests."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
import os
from pathlib import Path
import re
import shutil
import ssl
import subprocess
import tempfile
import unittest
from unittest.mock import call, patch
import urllib.error

from scripts import docker_update as module
from scripts.release_versions import API_URL, REPOSITORY, discover_release

OLD = 'sha256:' + '1' * 64
NEW = 'sha256:' + '2' * 64


def github_error(status, **headers):
    return urllib.error.HTTPError(API_URL, status, 'private', headers, io.BytesIO(b'private'))


def release_page(version, more=False):
    base = REPOSITORY + '/releases/download/v' + version + '/'
    assets = [{'name': name, 'state': 'uploaded', 'size': 1, 'browser_download_url': base + name}
              for name in ('webclock-' + version + '.tar.gz', 'SHA256SUMS')]
    page = io.BytesIO(json.dumps([{'tag_name': 'v' + version, 'prerelease': False, 'draft': False,
                                  'published_at': '2026-12-01', 'assets': assets}]).encode())
    page.headers = {'Link': '<https://private/>; rel="next"'} if more else {}
    page.status = 200
    return page


class DockerFixture:
    def __init__(self, project):
        self.project = project
        self.image_id = OLD
        self.running = True
        self.restart_policy = 'always'
        self.calls = []
        self.fail_pull = False
        self.fail_start = False
        self.bad_health = False
        self.mutate = False
        self.wrong_labels = False
        self.wrong_arch = False
        self.extra_service = False
        self.other_writer = False
        self.security_options = []
        self.missing = False
        self.remove_on_failure = False
        self.endpoint = 'unix:///var/run/docker.sock'
        self.actual_environment = self.environment()
        self.applied_compose = (self.project / 'docker-compose.yml').read_bytes()

    def environment(self):
        _, env = module.parse_env_file(self.project / '.env')
        return {**env, 'NOTES_FILE': '/app/webclock_state/manual_notes.json'}

    def mounts(self):
        return [{'Type': 'bind', 'Source': str(self.project / name), 'Destination': target, 'RW': rw}
                for target, (name, rw) in module.MOUNTS.items()]

    def container(self):
        return {'Id': 'container', 'Image': self.image_id, 'State': {'Running': self.running},
                'HostConfig': {'RestartPolicy': {'Name': self.restart_policy}},
                'RestartCount': 0, 'Mounts': self.mounts(),
                'Config': {'Env': [key + '=' + value for key, value in self.actual_environment.items()],
                           'Labels': {'com.docker.compose.project': 'other' if self.wrong_labels else 'webclock',
                                      'com.docker.compose.service': 'webclock',
                                      'com.docker.compose.project.working_dir': str(self.project),
                                      'com.docker.compose.project.config_files': str(self.project / 'docker-compose.yml')}},
                'NetworkSettings': {'Ports': {'5000/tcp': [{'HostIp': '0.0.0.0', 'HostPort': '18500'}]}}}

    def reference(self):
        return re.search(r'(?m)^\s+image:\s*(\S+)', (self.project / 'docker-compose.yml').read_text())[1]

    def config(self):
        services = {'webclock': {'image': self.reference(), 'environment': self.environment(),
                    'command': None, 'entrypoint': None,
                    'restart': self.configured_restart(),
                    'ports': [{'target': 5000, 'published': '18500'}],
                    'volumes': [{'type': 'bind', 'source': m['Source'], 'target': m['Destination'],
                                 'read_only': not m['RW']} for m in self.mounts()]}}
        if self.extra_service:
            services['other'] = {'image': 'busybox'}
        return {'name': 'webclock', 'services': services}

    def configured_restart(self):
        match = re.search(r'(?m)^\s+restart:\s*(\S+)', (self.project / 'docker-compose.yml').read_text())
        return match[1].strip('"') if match else 'always'

    def restart_daemon(self):
        if self.restart_policy == 'always':
            self.running = True

    def health(self, **kwargs):
        if not self.running or (self.bad_health and self.image_id == NEW):
            return None
        return {'status': 'ok', 'deployment_mode': 'self', 'version': '1.1.0' if self.image_id == OLD else '1.2.0'}

    def run(self, cmd, **kwargs):
        self.calls.append((cmd, kwargs))
        args = cmd[1:]
        if args[:1] == ['--host']:
            args = args[2:]
        output = ''
        if args[:2] == ['context', 'inspect']:
            output = [{'Endpoints': {'docker': {'Host': self.endpoint}}}]
        elif args[:1] == ['compose']:
            pos = next(i for i, item in enumerate(args) if item in ('config', 'ps', 'stop', 'up'))
            action = args[pos]
            if action == 'config':
                output = self.config()
            elif action == 'ps':
                output = '' if self.missing else 'container\n'
            elif action == 'stop':
                self.running = False
            elif action == 'up':
                compose = (self.project / 'docker-compose.yml').read_bytes()
                recreate = self.missing or compose != self.applied_compose or self.environment() != self.actual_environment
                self.missing = False
                reference = self.reference()
                self.image_id = NEW if reference == NEW else OLD
                self.actual_environment = self.environment()
                self.running = True
                if recreate:
                    self.restart_policy = self.configured_restart()
                self.applied_compose = compose
                if self.image_id == NEW:
                    if self.mutate:
                        (self.project / 'webclock_state' / 'control-clients.json').write_text('{"revoked": true}')
                    if self.fail_start:
                        self.missing = self.remove_on_failure
                        self.running = not self.missing
                        raise subprocess.CalledProcessError(1, cmd, stderr='private output')
        elif args[:1] == ['update']:
            self.restart_policy = args[1].split('=', 1)[1]
        elif args[:2] == ['image', 'inspect']:
            image_id = NEW if args[2] in (NEW, module.REPOSITORY + ':1.2.0') else OLD
            output = [{'Id': image_id, 'Os': 'linux', 'Architecture': 'arm64' if self.wrong_arch and image_id == NEW else 'amd64',
                       'Config': {'Labels': {'org.opencontainers.image.source': 'https://github.com/kcayut/webclock',
                                            'org.opencontainers.image.version': '1.2.0' if image_id == NEW else '1.1.0'}}}]
        elif args[:1] == ['inspect']:
            output = [self.container()]
            if self.other_writer:
                output.append({'Id': 'second', 'Mounts': self.mounts()})
        elif args[:1] == ['pull']:
            if self.fail_pull:
                raise subprocess.CalledProcessError(1, cmd, stderr='private output')
        elif args[:1] == ['info']:
            output = self.security_options
        elif args[:1] == ['ps']:
            output = 'container\n' if self.running else ''
            if self.other_writer:
                output += 'second\n'
        else:
            raise AssertionError('Unexpected Docker command: ' + repr(args))
        return subprocess.CompletedProcess(cmd, 0, json.dumps(output) if not isinstance(output, str) else output, '')


class DockerUpdateTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.project = Path(temporary.name).resolve()
        (self.project / 'docker-compose.yml').write_text('services:\n  webclock:\n    image: ghcr.io/kcayut/webclock:1.1.0\n')
        (self.project / '.env').write_text('# keep\nWEBCLOCK_VERSION=1.1.0\nWEBCLOCK_HTTP_PORT=18500\n')
        (self.project / '.env').chmod(0o640)
        (self.project / 'VERSION').write_text('1.1.0\n')
        for name, _ in module.MOUNTS.values():
            path = self.project / name
            if name.endswith('.json'):
                path.write_text('[]')
            else:
                path.mkdir()
        (self.project / 'webclock_state' / 'control-clients.json').write_text('{"revoked": false}')
        self.engine = DockerFixture(self.project)
        self.updater = module.DockerUpdater(self.project, runner=self.engine.run)
        self.addCleanup(self.updater.unlock)
        patcher = patch.object(self.updater, '_check_health', side_effect=self.engine.health)
        patcher.start()
        self.addCleanup(patcher.stop)
        patcher = patch.object(module.release_versions, 'discover_release', return_value={
            'latest_version': '1.2.0', 'update_available': True, 'prerelease': False})
        self.release = patcher.start()
        self.addCleanup(patcher.stop)
        patcher = patch.object(module.time, 'sleep')
        self.sleep = patcher.start()
        self.addCleanup(patcher.stop)

    def update(self):
        return self.updater.update(expected_version='1.2.0')

    def assert_failed(self, recovered=None):
        with self.assertRaises(module.DockerUpdateError) as error:
            self.update()
        self.assertIs(error.exception.rollback_succeeded, recovered)
        return error.exception

    def cli(self, *arguments):
        stdout, stderr = io.StringIO(), io.StringIO()
        with patch.object(module.sys, 'argv', ['docker_update.py', *arguments]), \
             patch.object(module, 'DockerUpdater', return_value=self.updater), \
             redirect_stdout(stdout), redirect_stderr(stderr):
            result = module.main()
        self.assertNotIn('private', stdout.getvalue() + stderr.getvalue())
        return result, stdout.getvalue(), stderr.getvalue()

    def assert_before_transaction(self):
        self.assertTrue(self.engine.running)
        self.assertEqual(self.engine.image_id, OLD)
        self.assertFalse(any(action in cmd for cmd, _ in self.engine.calls
                             for action in ('pull', 'stop', 'up', 'update')))
        self.assertFalse(self.updater.journal_file.exists())
        self.assertIsNone(self.updater._lock_fd)

    def test_check_retries_only_failed_page_and_keeps_stdout_json(self):
        self.release.side_effect = discover_release
        responses = [release_page('1.3.0', more=True), github_error(503), release_page('1.2.0')]
        with patch('urllib.request.urlopen', side_effect=responses) as get:
            result, output, log = self.cli('--check')
        self.assertEqual(result, 0)
        self.assertEqual(json.loads(output)['latest_version'], '1.3.0')
        self.assertEqual([item.args[0].full_url for item in get.call_args_list],
                         [API_URL + '?per_page=100&page=' + page for page in ('1', '2', '2')])
        self.assertIn('stage=github_release error=github_http_error', log)
        self.assertRegex(log, r'elapsed_ms=\d+ page=2 http_status=503 retry_in_s=1')
        self.sleep.assert_called_once_with(1)
        self.assert_before_transaction()

    def test_update_retries_get_but_performs_only_one_transaction(self):
        self.release.side_effect = discover_release
        responses = [urllib.error.URLError(TimeoutError('private')),
                     github_error(429, **{'Retry-After': '4'}), release_page('1.2.0')]
        with patch('urllib.request.urlopen', side_effect=responses) as get:
            result, output, log = self.cli('--version', '1.2.0')
        self.assertEqual(result, 0)
        self.assertEqual(get.call_count, 3)
        self.assertEqual(self.sleep.call_args_list[:2], [call(1), call(4)])
        self.assertIn('github_network_error', log)
        self.assertIn('http_status=429 retry_in_s=4', log)
        self.assertEqual(output.splitlines().count('checking'), 1)
        for action in ('pull', 'stop', 'up'):
            self.assertEqual(sum(action in cmd for cmd, _ in self.engine.calls), 1)
        self.assertEqual(self.updater.read_journal()['step'], 'completed')

    @patch.object(module.time, 'time', return_value=10000)
    def test_successful_page_exhausting_quota_delays_or_blocks_next_page(self, now):
        self.release.side_effect = discover_release
        for delay in (3, 7200):
            first = release_page('1.2.0', more=True)
            first.headers.update({'X-RateLimit-Remaining': '0', 'X-RateLimit-Reset': str(10000 + delay)})
            with self.subTest(delay=delay), patch('urllib.request.urlopen',
                                                  side_effect=[first, release_page('1.3.0')]) as get:
                self.sleep.reset_mock()
                result, output, log = self.cli('--check')
                self.assertIn('http_status=200', log)
                self.assertIn('rate_remaining=0', log)
                if delay == 3:
                    self.assertEqual(result, 0)
                    self.assertEqual(json.loads(output)['latest_version'], '1.3.0')
                    self.sleep.assert_called_once_with(3)
                    self.assertEqual(get.call_count, 2)
                    self.assertTrue(get.call_args.args[0].full_url.endswith('&page=2'))
                else:
                    self.assertEqual((result, output), (1, ''))
                    self.assertIn('retry_after_s=7200', log)
                    self.sleep.assert_not_called()
                    get.assert_called_once()
                self.assert_before_transaction()

    def test_retry_budget_spans_pages_and_never_starts_a_partial_update(self):
        self.release.side_effect = discover_release
        responses = [TimeoutError(), release_page('1.2.0', more=True), github_error(502), github_error(504)]
        with patch('urllib.request.urlopen', side_effect=responses) as get:
            result, output, log = self.cli()
        self.assertEqual(result, 1)
        self.assertEqual(output, 'checking\n')
        self.assertEqual(get.call_count, 4)
        self.assertEqual(self.sleep.call_args_list, [call(1), call(2)])
        self.assertIn('http_status=504', log)
        self.assertIn('Update failed: github_http_error', log)
        self.assert_before_transaction()

    def test_wait_budget_never_shortens_retry_after(self):
        self.release.side_effect = discover_release
        responses = [github_error(503, **{'Retry-After': '10'}), github_error(429, **{'Retry-After': '6'})]
        with patch('urllib.request.urlopen', side_effect=responses) as get:
            result, _, log = self.cli()
        self.assertEqual(result, 1)
        self.assertEqual(get.call_count, 2)
        self.sleep.assert_called_once_with(10)
        self.assertIn('http_status=429 retry_after_s=6', log)
        self.assertIn('Update failed: github_rate_limited', log)
        self.assert_before_transaction()

    def test_wait_budget_includes_exact_boundary_and_logs_only_numeric_headers(self):
        self.release.side_effect = discover_release
        responses = [github_error(403, **{'Retry-After': '10', 'X-RateLimit-Remaining': '0',
                                          'X-Private': 'private'}),
                     github_error(503, **{'Retry-After': '5', 'X-RateLimit-Remaining': 'private'}),
                     release_page('1.2.0')]
        with patch('urllib.request.urlopen', side_effect=responses):
            result, _, log = self.cli('--check')
        self.assertEqual(result, 0)
        self.assertEqual(self.sleep.call_args_list, [call(10), call(5)])
        self.assertIn('http_status=403 retry_in_s=10 rate_remaining=0', log)
        self.assertEqual(log.count('rate_remaining='), 1)
        self.assert_before_transaction()

    def test_no_retry_for_invalid_data_forbidden_tls_or_long_limits(self):
        self.release.side_effect = discover_release
        for response, code in ((github_error(403), 'github_http_error'),
                               (github_error(429), 'github_rate_limited'),
                               (github_error(503, **{'Retry-After': '120'}), 'github_http_error'),
                               (ssl.SSLCertVerificationError('private'), 'github_tls_error'),
                               (io.BytesIO(b'private'), 'github_invalid_response'),
                               (io.BytesIO(b'{}'), 'github_invalid_response')):
            with self.subTest(code=code), patch('urllib.request.urlopen', side_effect=[response]) as get:
                result, _, log = self.cli()
                self.assertEqual(result, 1)
                self.assertIn('Update failed: ' + code, log)
                get.assert_called_once()
                self.sleep.assert_not_called()
                self.assert_before_transaction()

    def test_retry_cannot_bypass_expected_version(self):
        self.release.side_effect = discover_release
        with patch('urllib.request.urlopen', side_effect=[github_error(500), release_page('1.3.0')]):
            result, _, log = self.cli('--version', '1.2.0')
        self.assertEqual(result, 1)
        self.assertIn('Update failed: release_changed', log)
        self.assert_before_transaction()

    def test_local_preflight_errors_do_not_leak_or_trigger_release_lookup(self):
        for response, code in (
                (subprocess.CalledProcessError(17, ['private'], output='private', stderr='private'),
                 'docker_command_failed'),
                (subprocess.TimeoutExpired(['private'], 300, stderr='private'), 'docker_command_timeout'),
                (PermissionError(13, 'private'), 'docker_io_error'),
                (subprocess.CompletedProcess([], 0, stdout='private'), 'docker_invalid_response'),
                (subprocess.CompletedProcess([], 0, stdout='[]'), 'docker_invalid_response')):
            with self.subTest(code=code), patch.object(self.updater, 'runner', side_effect=[response]) as runner:
                result, _, log = self.cli()
                self.assertEqual(result, 1)
                self.assertIn('stage=docker_preflight error=' + code, log)
                self.assertIn('Update failed: ' + code, log)
                if code == 'docker_command_failed':
                    self.assertRegex(log, r'elapsed_ms=\d+ operation=context exit_code=17')
                runner.assert_called_once()
                self.release.assert_not_called()
                self.sleep.assert_not_called()
                self.assert_before_transaction()

    def test_failed_docker_commands_identify_the_operation_without_logging_arguments(self):
        for command, operation in (('config', 'compose_config'), ('image', 'image')):
            def fail(cmd, **kwargs):
                if command in cmd:
                    raise subprocess.CalledProcessError(1, cmd + ['private'], stderr='private')
                return self.engine.run(cmd, **kwargs)

            with self.subTest(command=command), patch.object(self.updater, 'runner', side_effect=fail):
                result, _, log = self.cli('--check')
                self.assertEqual(result, 1)
                self.assertIn('operation=' + operation + ' exit_code=1', log)
                self.assertNotIn(str(self.project), log)
                self.release.assert_not_called()
                self.assert_before_transaction()

    def test_local_validation_errors_keep_their_codes_without_retries(self):
        def blocked(code):
            result, _, log = self.cli()
            self.assertEqual(result, 1)
            self.assertIn('stage=docker_preflight error=' + code, log)
            self.release.assert_not_called()
            self.sleep.assert_not_called()
            self.assert_before_transaction()

        with patch.object(module.update_clock, 'update_tls_handler', side_effect=OSError('private')):
            blocked('invalid_tls')
        with patch.object(self.updater, '_check_health', return_value=dict(self.engine.health(), version='private')):
            blocked('invalid_version')
        with patch.object(self.engine, 'mounts', return_value=[]):
            blocked('unsupported_mounts')
        (self.project / '.docker-migration.json').write_text('private')
        blocked('invalid_migration')

    def test_success_pins_exact_image_without_rewriting_host_version(self):
        self.assertEqual(self.update(), 'updated')
        self.assertEqual(self.engine.reference(), NEW)
        self.assertEqual((self.project / 'VERSION').read_text(), '1.1.0\n')
        self.assertEqual(self.updater.read_journal()['step'], 'completed')
        self.assertEqual((self.project / '.env').stat().st_mode & 0o777, 0o640)
        self.assertEqual(self.updater.backup_dir.stat().st_mode & 0o777, 0o700)
        up = next(cmd for cmd, _ in self.engine.calls if 'up' in cmd)
        self.assertIn('--no-build', up)
        self.assertEqual(up[up.index('--pull') + 1], 'never')
        self.assertIn('--project-name', up)
        self.assertEqual(self.engine.restart_policy, 'always')

    def test_backup_failure_restores_restart_policy_even_without_container_recreation(self):
        original = (self.project / 'docker-compose.yml').read_bytes()
        with patch.object(self.updater, 'backup', side_effect=OSError('disk full')):
            self.assert_failed(True)
        self.assertEqual((self.project / 'docker-compose.yml').read_bytes(), original)
        self.assertEqual(self.engine.restart_policy, 'always')

    def test_explicit_command_overrides_including_empty_values_are_rejected(self):
        for key in ('command', 'entrypoint'):
            for value in ('', [], ['python', 'other.py']):
                with self.subTest(key=key, value=value):
                    config = self.engine.config()
                    config['services']['webclock'][key] = value
                    with patch.object(self.engine, 'config', return_value=config):
                        self.assertEqual(self.assert_failed().code, 'unsupported_compose')
        self.assertEqual(self.updater.preflight()['source_version'], '1.1.0')

    def test_copied_backup_is_verified_before_starting_the_new_image(self):
        copy = shutil.copy2
        def corrupt(source, target, *args, **kwargs):
            result = copy(source, target, *args, **kwargs)
            if Path(target).name == 'manual_notes.json':
                Path(target).write_text('corrupted copy')
            return result
        with patch.object(module.shutil, 'copy2', side_effect=corrupt):
            self.assert_failed(True)
        self.assertEqual(self.engine.image_id, OLD)
        self.assertEqual((self.project / 'manual_notes.json').read_text(), '[]')

    def test_live_write_during_backup_does_not_become_a_valid_snapshot(self):
        copy = shutil.copy2
        def change_after_copy(source, target, *args, **kwargs):
            result = copy(source, target, *args, **kwargs)
            if Path(source) == self.project / 'manual_notes.json':
                Path(source).write_text('[{"text":"new reminder"}]')
            return result
        with patch.object(module.shutil, 'copy2', side_effect=change_after_copy):
            self.assert_failed(True)
        self.assertEqual(self.engine.image_id, OLD)
        self.assertIn('new reminder', (self.project / 'manual_notes.json').read_text())

    def test_config_cutover_power_loss_can_recover_both_images(self):
        class PowerLoss(BaseException):
            pass
        for filename in ('docker-compose.yml', '.env'):
            for choice in ('current', 'previous'):
                with self.subTest(filename=filename, choice=choice):
                    case = DockerUpdateTest()
                    case.setUp()
                    write = module.atomic_write
                    def cut_power(path, *args, **kwargs):
                        write(path, *args, **kwargs)
                        if path == case.project / filename:
                            raise PowerLoss()
                    try:
                        with patch.object(module, 'atomic_write', side_effect=cut_power):
                            with self.assertRaises(PowerLoss):
                                case.update()
                        journal = case.updater.read_journal()
                        case.engine.restart_daemon()
                        self.assertFalse(case.engine.running)
                        result = case.updater.recover(choice, journal['op_id'], confirmed=True)
                        self.assertEqual(result, 'completed' if choice == 'current' else 'rolled_back')
                        self.assertEqual(case.engine.restart_policy, 'always')
                    finally:
                        case.doCleanups()

    def test_failed_image_stays_stopped_across_daemon_restart(self):
        self.engine.fail_start = self.engine.mutate = True
        self.assert_failed(False)
        self.assertEqual(self.engine.restart_policy, 'no')
        self.engine.restart_daemon()
        self.assertFalse(self.engine.running)

    def test_new_image_cannot_auto_restart_before_health_confirmation(self):
        observed = []
        def observe(phase):
            if phase == 'health_check':
                observed.append((self.engine.restart_policy, self.engine.configured_restart()))
        self.updater.update(expected_version='1.2.0', progress=observe)
        self.assertEqual(observed, [('no', 'no')])
        self.assertEqual(self.engine.restart_policy, 'always')

    def test_recovery_keeps_changed_data_and_requires_transaction_confirmation(self):
        self.engine.mutate = True
        self.engine.fail_start = True
        self.assert_failed(False)
        journal = self.updater.read_journal()
        operation = journal['op_id']
        state = (self.project / 'webclock_state/control-clients.json').read_bytes()
        for choice, op, confirmed in [('current', operation, False), ('current', 'wrong', True),
                                      ('previous', operation, True)]:
            with self.subTest(choice=choice, op=op), self.assertRaises(module.DockerUpdateError):
                self.updater.recover(choice, op, confirmed=confirmed)
        self.engine.fail_start = False
        self.engine.mutate = False
        self.assertEqual(self.updater.recover('current', operation, confirmed=True), 'completed')
        self.assertEqual(self.engine.image_id, NEW)
        self.assertEqual((self.project / 'webclock_state/control-clients.json').read_bytes(), state)
        self.assertTrue((self.project / '.docker-update-history' / (operation + '.json')).is_file())

    def test_recover_previous_refuses_modified_configuration(self):
        self.update()
        journal = self.updater.read_journal()
        journal['step'] = 'manual_recovery'
        self.updater.write_journal(journal)
        (self.project / '.env').write_text('WEBCLOCK_HTTP_PORT=18501\n')
        with self.assertRaises(module.DockerUpdateError) as error:
            self.updater.recover('previous', journal['op_id'], confirmed=True)
        self.assertEqual(error.exception.code, 'configuration_changed')
        self.assertTrue(self.engine.running)

    def test_recovery_previous_requires_unchanged_data_and_checks_health(self):
        self.update()
        journal = self.updater.read_journal()
        journal['step'] = 'starting'
        self.updater.write_journal(journal)
        self.engine.running = False
        self.assertEqual(self.updater.recover('previous', journal['op_id'], confirmed=True), 'rolled_back')
        self.assertTrue(self.engine.running)
        self.assertEqual(self.engine.image_id, OLD)

    def test_retention_preview_keeps_unresolved_unknown_and_latest_backup(self):
        self.update()
        latest = self.updater.read_journal()['op_id']
        for index, step in enumerate(('completed', 'rolled_back', 'manual_recovery')):
            operation = 'up-' + str(index) * 32
            path = self.updater.backup_dir / operation
            path.mkdir()
            (path / 'transaction.json').write_text(json.dumps({'op_id': operation, 'step': step}))
            os.utime(path, (index + 1, index + 1))
        preview = self.updater.prune_backups(1)
        self.assertFalse(preview['applied'])
        self.assertEqual(len(preview['remove']), 2)
        self.assertTrue(all((self.updater.backup_dir / name).exists() for name in preview['remove']))
        self.updater.prune_backups(1, confirmed=True)
        self.assertTrue((self.updater.backup_dir / latest).exists())
        self.assertTrue((self.updater.backup_dir / ('up-' + '2' * 32)).exists())
        self.assertGreater(self.updater.diagnose()['backup_bytes'], 0)
        with self.assertRaises(module.DockerUpdateError):
            self.updater.prune_backups(0, confirmed=True)

    def test_start_failure_recovers_original_image_and_never_copies_state(self):
        self.engine.fail_start = True
        self.assert_failed(True)
        self.assertEqual(self.engine.image_id, OLD)
        self.assertEqual(self.engine.reference(), OLD)
        self.assertTrue(self.engine.running)
        self.assertEqual(self.updater.read_journal()['step'], 'rolled_back')

    def test_failed_create_with_no_remaining_container_can_recover(self):
        self.engine.fail_start = self.engine.remove_on_failure = True
        self.assert_failed(True)
        self.assertEqual(self.engine.image_id, OLD)
        self.assertTrue(self.engine.running)

    def test_rootless_daemon_does_not_receive_updates(self):
        self.engine.security_options = ['name=rootless']
        self.assertEqual(self.assert_failed().code, 'unsupported_daemon')

    def test_new_revocation_and_schema_changes_force_manual_recovery(self):
        self.engine.fail_start = self.engine.mutate = True
        self.assert_failed(False)
        self.assertFalse(self.engine.running)
        self.assertEqual(json.loads((self.project / 'webclock_state/control-clients.json').read_text()), {'revoked': True})
        backup = Path(self.updater.read_journal()['backup_path'])
        self.assertEqual(json.loads((backup / 'webclock_state/control-clients.json').read_text()), {'revoked': False})
        before = list(self.engine.calls)
        self.assert_failed(False)
        self.assertEqual(self.engine.calls, before)

    def test_health_failure_rolls_back_if_data_unchanged(self):
        real_wait = self.updater.wait_for_health
        def wait(version, *args):
            if version == '1.2.0':
                raise module.DockerUpdateError('not healthy')
            return real_wait(version, *args)
        with patch.object(self.updater, 'wait_for_health', side_effect=wait):
            self.assert_failed(True)
        self.assertEqual(self.engine.image_id, OLD)

    def test_backup_failure_requires_verified_original_health(self):
        with patch.object(self.updater, 'backup', side_effect=OSError('disk full')):
            self.assert_failed(True)
        self.assertTrue(self.engine.running)
        self.assertEqual(self.engine.image_id, OLD)

    def test_backup_failure_with_failed_recovery_is_not_success(self):
        with patch.object(self.updater, 'backup', side_effect=OSError()), \
             patch.object(self.updater, 'wait_for_health', side_effect=RuntimeError()):
            self.assert_failed(False)
        self.assertFalse(self.engine.running)

    def test_pull_failure_never_stops_service(self):
        self.engine.fail_pull = True
        self.assert_failed()
        self.assertTrue(self.engine.running)
        self.assertFalse(any('stop' in cmd for cmd, _ in self.engine.calls))
        self.assertNotIn('private', self.updater.journal_file.read_text())

    def test_wrong_architecture_never_stops_service(self):
        self.engine.wrong_arch = True
        self.assert_failed()
        self.assertTrue(self.engine.running)

    def test_journal_write_failure_after_stop_still_recovers(self):
        real_write = self.updater.write_journal
        def write(data):
            if data['step'] == 'backed_up':
                raise OSError('disk full')
            real_write(data)
        with patch.object(self.updater, 'write_journal', side_effect=write):
            self.assert_failed(True)
        self.assertTrue(self.engine.running)

    def test_interrupted_or_corrupt_journal_blocks_new_transaction(self):
        for content in ('{broken', '{"step":"starting"}'):
            with self.subTest(content=content):
                self.updater.journal_file.write_text(content)
                self.assert_failed(False)
                self.assertEqual(self.engine.calls, [])

    def test_release_revalidated_even_with_version_argument(self):
        self.release.return_value['latest_version'] = '1.3.0'
        self.assertEqual(self.assert_failed().code, 'release_changed')
        self.assertFalse(any('pull' in cmd for cmd, _ in self.engine.calls))

    def test_changed_config_during_pull_does_not_stop_service(self):
        real_pull = self.updater.pull_image
        def pull(*args):
            result = real_pull(*args)
            with (self.project / '.env').open('a') as output:
                output.write('TZ=UTC\n')
            return result
        with patch.object(self.updater, 'pull_image', side_effect=pull):
            self.assert_failed()
        self.assertFalse(any('stop' in cmd for cmd, _ in self.engine.calls))

    def test_changed_config_after_backup_is_not_overwritten_by_rollback(self):
        backup = self.updater.backup
        def changing_backup(*args):
            result = backup(*args)
            with (self.project / '.env').open('a') as output:
                output.write('TZ=UTC\n')
            return result
        with patch.object(self.updater, 'backup', side_effect=changing_backup):
            self.assert_failed(False)
        self.assertIn('TZ=UTC', (self.project / '.env').read_text())
        self.assertFalse(self.engine.running)

    def test_env_preserves_comments_permissions_and_does_not_execute_values(self):
        env = self.project / '.env'
        env.write_text('# keep\nexport WEBCLOCK_VERSION = "1.1.0" # version\nSECRET=$(touch nope)\n')
        module.atomic_write(env, module.versioned_env(env.read_bytes(), '1.2.0'))
        self.assertIn('export WEBCLOCK_VERSION = 1.2.0 # version', env.read_text())
        self.assertIn('SECRET=$(touch nope)', env.read_text())
        self.assertEqual(env.stat().st_mode & 0o777, 0o640)
        self.assertFalse((self.project / 'nope').exists())

    def test_compose_overrides_and_extra_services_are_not_silently_ignored(self):
        override = self.project / 'docker-compose.override.yml'
        override.write_text('services: {}')
        self.assertEqual(self.assert_failed().code, 'unsupported_compose')
        self.assertEqual(self.engine.calls, [])
        override.unlink()
        self.engine.extra_service = True
        self.assertEqual(self.assert_failed().code, 'unsupported_compose')

    def test_wrong_project_and_shared_writers_are_rejected(self):
        self.engine.wrong_labels = True
        self.assertEqual(self.assert_failed().code, 'wrong_installation')
        self.engine.wrong_labels = False
        self.engine.other_writer = True
        self.assertEqual(self.assert_failed().code, 'shared_data')

    def test_remote_daemon_rejected(self):
        self.engine.endpoint = 'tcp://remote:2375'
        self.assertEqual(self.assert_failed().code, 'unsupported_daemon')

    def test_environment_cannot_override_version_or_context(self):
        with patch.dict(os.environ, WEBCLOCK_VERSION='evil', DOCKER_HOST='tcp://evil', COMPOSE_PROJECT_NAME='evil'):
            self.updater.preflight()
        for _, options in self.engine.calls:
            self.assertNotIn('DOCKER_HOST', options['env'])
            self.assertNotIn('COMPOSE_PROJECT_NAME', options['env'])
            self.assertNotIn('WEBCLOCK_VERSION', options['env'])

    def test_symlink_data_not_copied_or_followed(self):
        (self.project / 'webclock_state/private').symlink_to(self.project / '.env')
        with self.assertRaises(module.DockerUpdateError):
            self.updater.backup('test')
        self.assertFalse((self.updater.backup_dir / 'test').exists())

    def test_lock_is_exclusive_and_symlink_is_refused(self):
        self.updater.lock()
        another = module.DockerUpdater(self.project)
        with self.assertRaises(module.DockerUpdateError):
            another.lock()
        self.updater.unlock()
        self.updater.lock_file.unlink()
        self.updater.lock_file.symlink_to(self.project / '.env')
        with self.assertRaises(module.DockerUpdateError):
            self.updater.lock()

    def test_observer_cannot_abort_recovery(self):
        self.engine.fail_start = True
        with self.assertRaises(module.DockerUpdateError) as error:
            self.updater.update(progress=lambda phase: (_ for _ in ()).throw(RuntimeError()))
        self.assertTrue(error.exception.rollback_succeeded)

    def test_https_uses_container_ca_mapping_and_hostname(self):
        ca = self.project / 'tls/ca.pem'
        ca.write_text('test fixture')
        with (self.project / '.env').open('a') as output:
            output.write('WEBCLOCK_TLS_CERT=/app/tls/fullchain.pem\nWEBCLOCK_TLS_KEY=/app/tls/privkey.pem\n'
                         'WEBCLOCK_UPDATE_CA=/app/tls/ca.pem\nWEBCLOCK_UPDATE_HOST=clock.example\n')
        self.engine.actual_environment = self.engine.environment()
        with patch.object(module.update_clock, 'update_tls_handler', return_value='tls') as handler:
            self.updater.preflight()
        self.assertEqual(self.updater.health_url, 'https://127.0.0.1:18500/api/health')
        self.assertEqual(handler.call_args.args[1]['WEBCLOCK_UPDATE_CA'], str(ca))
        self.assertEqual(handler.call_args.args[1]['WEBCLOCK_UPDATE_HOST'], 'clock.example')


if __name__ == '__main__':
    unittest.main()
