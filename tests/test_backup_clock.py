import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from scripts import backup_clock as backup


SCRIPT = Path(__file__).resolve().parents[1] / 'scripts/backup_clock.py'


class HostBackupTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        environment = patch.dict(os.environ, {}, clear=True)
        environment.start()
        self.addCleanup(environment.stop)

    def installation(self, name, external=False):
        project = self.root / name
        (project / 'webclock').mkdir(parents=True)
        (project / 'webclock/app.py').write_text('# test installation\n')
        values = {}
        if external:
            values = {'WEBCLOCK_STATE_DIR': str(self.root / (name + '-state')),
                      'NOTES_FILE': str(self.root / (name + '-notes.json'))}
        (project / '.env').write_text('DEVICE_API_TOKEN=test-only-secret\n' + ''.join(
            key + '=' + value + '\n' for key, value in values.items()))
        (project / 'manual_notes.json').write_text('[{"text":"legacy ' + name + '"}]')
        (project / 'webclock_state').mkdir()
        state, notes = backup.updater.data_layout(project, values, modular=True)
        state.mkdir(exist_ok=True)
        samples = {
            'settings.json': {'brightness': 0, 'night': {'enabled': True, 'brightness': 0}},
            'calendar.json': {'sources': [{'url': 'https://calendar.example.invalid/private-test'}]},
            'schedules.json': {'schema_version': 2, 'items': [
                {'id': name, 'browser_volume': 0, 'skip_next': True}]},
            'devices.json': {'devices': [{'id': name, 'enabled': True}]},
            'before-import.json': {'items': [{'id': 'before-' + name}]},
        }
        for filename, value in samples.items():
            (state / filename).write_text(json.dumps(value))
        (state / 'empty').mkdir()
        notes.write_text('[{"text":"current ' + name + '"}]')
        if external:
            (project / 'webclock_state/legacy-settings.json').write_text('{"brightness":0}')
        return project, values, backup.data_roots(project, values)

    def snapshot(self, roots):
        result = {}
        for role, path in roots.items():
            result[role] = None if not path.exists() else {
                item.relative_to(path).as_posix(): None if item.is_dir() else item.read_bytes()
                for item in [path, *path.rglob('*')]
            }
        return result

    def command(self, *arguments):
        return subprocess.run([sys.executable, str(SCRIPT), *map(str, arguments)],
                              cwd=self.root, text=True, capture_output=True)

    def test_roundtrip_to_another_installation_preserves_all_data_and_rollback(self):
        for external in (False, True):
            with self.subTest(external=external):
                project, values, roots = self.installation('source-' + str(external), external)
                target, target_values, target_roots = self.installation('target-' + str(external), external)
                original, previous = self.snapshot(roots), self.snapshot(target_roots)
                directory = self.root / ('backup-' + str(external))
                rollback = self.root / ('rollback-' + str(external))
                backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
                self.assertEqual(stat.S_IMODE(directory.stat().st_mode), 0o700)
                self.assertEqual(stat.S_IMODE((directory / 'manifest.json').stat().st_mode), 0o600)
                manifest = backup.verify_backup(directory)
                self.assertEqual(set(manifest['data']), set(roots))
                backup.restore_backup(directory, target_roots, rollback, target, target_values)
                restored = self.snapshot(target_roots)
                for role in roots:
                    if role != 'env':
                        self.assertEqual(restored[role], original[role])
                loaded = backup.configuration(target)
                self.assertEqual(loaded['DEVICE_API_TOKEN'], 'test-only-secret')
                self.assertEqual(backup.updater.data_layout(target, loaded, modular=True),
                                 backup.updater.data_layout(target, target_values, modular=True))
                self.assertEqual(self.snapshot(roots), original)
                self.assertEqual(self.snapshot({role: rollback / 'data' / role for role in roots}), previous)
                backup.verify_backup(rollback)
                self.assertEqual(list(self.root.rglob('.webclock-restore-*')), [])

    def test_configuration_precedence_has_no_environment_or_file_side_effects(self):
        project, values, roots = self.installation('configuration', True)
        original = self.snapshot(roots)
        os.environ['WEBCLOCK_STATE_DIR'] = 'environment-state'
        before = dict(os.environ)
        self.assertEqual(backup.configuration(project)['WEBCLOCK_STATE_DIR'], 'environment-state')
        loaded = backup.configuration(project, self.root / 'chosen-state', self.root / 'chosen-notes')
        self.assertEqual(loaded['WEBCLOCK_STATE_DIR'], str(self.root / 'chosen-state'))
        self.assertEqual(loaded['NOTES_FILE'], str(self.root / 'chosen-notes'))
        self.assertEqual(dict(os.environ), before)
        self.assertEqual(self.snapshot(roots), original)

    def test_host_backup_rejects_notes_aliasing_authorization_data(self):
        project, values, roots = self.installation('aliased-notes')
        before = self.snapshot(roots)
        for name in ('auth.json', 'device-access.json', 'owners/member/manual_notes.json'):
            with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, 'overlap'):
                backup.data_roots(project, dict(values, NOTES_FILE='webclock_state/' + name))
        self.assertEqual(self.snapshot(roots), before)

    def test_invalid_archive_is_rejected_before_target_writes(self):
        project, values, roots = self.installation('invalid')
        original = self.snapshot(roots)
        for corruption in ('hash', 'unknown-role', 'role-traversal', 'file-traversal', 'layout-traversal', 'symlink'):
            with self.subTest(corruption=corruption):
                directory = self.root / corruption
                rollback = self.root / (corruption + '-rollback')
                backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
                path = directory / 'manifest.json'
                manifest = json.loads(path.read_text())
                if corruption == 'hash':
                    (directory / 'data/default_state/settings.json').write_text('{}')
                elif corruption == 'symlink':
                    (directory / 'data/default_state/link').symlink_to(project / '.env')
                else:
                    if corruption == 'layout-traversal':
                        manifest['layout']['notes']['relative'] = '../outside'
                    elif corruption == 'file-traversal':
                        manifest['data']['default_state']['../outside'] = {'type': 'directory'}
                    else:
                        manifest['data']['unknown' if corruption == 'unknown-role' else '../outside'] = None
                    path.write_text(json.dumps(manifest))
                with patch.object(backup, 'copy_data') as copy, patch.object(backup.os, 'replace') as replace:
                    with self.assertRaises(ValueError):
                        backup.restore_backup(directory, roots, rollback, project, values)
                    copy.assert_not_called()
                    replace.assert_not_called()
                self.assertEqual(self.snapshot(roots), original)
                self.assertFalse(rollback.exists())

    def test_changed_nested_filenames_or_state_suffix_are_rejected_before_staging(self):
        project, values, roots = self.installation('layout')
        directory, rollback = self.root / 'layout-backup', self.root / 'layout-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
        original = self.snapshot(roots)
        for target_values in ({'NOTES_FILE': 'webclock_state/other-notes.json'},
                              {'WEBCLOCK_STATE_DIR': 'webclock_state/nested'}):
            with self.subTest(target_values=target_values):
                target_roots = backup.data_roots(project, target_values)
                self.assertEqual(set(target_roots), set(roots))
                with patch.object(backup, 'copy_data') as copy:
                    with self.assertRaisesRegex(ValueError, 'layout'):
                        backup.restore_backup(directory, target_roots, rollback, project, target_values)
                    copy.assert_not_called()
                self.assertEqual(self.snapshot(roots), original)
                self.assertFalse(rollback.exists())

    def test_symlink_and_overlapping_paths_cannot_be_backed_up(self):
        project, values, roots = self.installation('unsafe')
        directory = self.root / 'unsafe-backup'
        (project / 'webclock_state/link').symlink_to(project / '.env')
        with patch.object(backup, 'copy_data') as copy:
            with self.assertRaises(ValueError):
                backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
            copy.assert_not_called()
        self.assertFalse(directory.exists())
        with self.assertRaises(ValueError):
            backup.create_backup(project / 'webclock_state/backup', roots,
                                 backup.updater.data_layout(project, values, modular=True))
        self.assertFalse((project / 'webclock_state/backup').exists())

    def test_restore_rejects_target_symlink_before_staging(self):
        project, values, roots = self.installation('source-links', True)
        directory = self.root / 'links-backup'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
        notes = roots['notes']
        notes.unlink()
        notes.symlink_to(project / '.env')
        before = (project / '.env').read_bytes()
        with patch.object(backup, 'copy_data') as copy:
            with self.assertRaises((ValueError, RuntimeError)):
                backup.restore_backup(directory, roots, self.root / 'links-rollback', project, values)
            copy.assert_not_called()
        self.assertEqual((project / '.env').read_bytes(), before)
        self.assertTrue(notes.is_symlink())

    def test_replace_failure_rolls_back_every_changed_role_and_keeps_backup(self):
        project, values, roots = self.installation('replace-source')
        target, target_values, target_roots = self.installation('replace-target')
        directory, rollback = self.root / 'replace-backup', self.root / 'replace-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
        previous = self.snapshot(target_roots)
        real_replace = backup.os.replace

        def fail_once(source_path, target_path):
            if Path(source_path).name == 'incoming' and Path(target_path) == target_roots['default_state']:
                raise OSError('simulated replacement failure')
            return real_replace(source_path, target_path)

        with patch.object(backup.os, 'replace', side_effect=fail_once):
            with self.assertRaisesRegex(OSError, 'simulated'):
                backup.restore_backup(directory, target_roots, rollback, target, target_values)
        self.assertEqual(self.snapshot(target_roots), previous)
        self.assertEqual(self.snapshot({role: rollback / 'data' / role for role in roots}), previous)
        backup.verify_backup(rollback)
        self.assertEqual(list(self.root.rglob('.webclock-restore-*')), [])

    def test_copy_failure_never_replaces_original_data_or_leaves_partial_backup(self):
        project, values, roots = self.installation('copy')
        original = self.snapshot(roots)
        directory, rollback = self.root / 'copy-backup', self.root / 'copy-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
        real_copy = backup.copy_data
        for operation in ('staging', 'rollback', 'create'):
            with self.subTest(operation=operation):
                calls = 0

                def fail_copy(source, target):
                    nonlocal calls
                    calls += 1
                    if (operation != 'rollback' and calls == 2) or (operation == 'rollback' and rollback in target.parents):
                        raise OSError('simulated copy failure')
                    return real_copy(source, target)

                with patch.object(backup, 'copy_data', side_effect=fail_copy):
                    with self.assertRaisesRegex(OSError, 'simulated'):
                        if operation == 'create':
                            backup.create_backup(rollback, roots, backup.updater.data_layout(project, values, modular=True))
                        else:
                            backup.restore_backup(directory, roots, rollback, project, values)
                self.assertEqual(self.snapshot(roots), original)
                backup.verify_backup(directory)
                self.assertFalse(rollback.exists())
                self.assertEqual(list(self.root.rglob('.webclock-restore-*')), [])

    def test_interrupt_after_successful_rename_restores_present_and_absent_targets(self):
        project, values, roots = self.installation('interrupt-source')
        directory = self.root / 'interrupt-backup'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, modular=True))
        real_replace = backup.os.replace
        for missing in (False, True):
            with self.subTest(missing=missing):
                target, target_values, target_roots = self.installation('interrupt-target-' + str(missing))
                interrupted_target = target_roots['legacy_notes']
                if missing:
                    interrupted_target.unlink()
                previous = self.snapshot(target_roots)
                rollback = self.root / ('interrupt-rollback-' + str(missing))

                def interrupt_after_replace(source_path, target_path):
                    real_replace(source_path, target_path)
                    if ((missing and Path(source_path).name == 'incoming' and target_path == interrupted_target)
                            or (not missing and source_path == interrupted_target and Path(target_path).name == 'previous')):
                        raise KeyboardInterrupt('simulated interrupt after successful rename')

                with patch.object(backup.os, 'replace', side_effect=interrupt_after_replace):
                    with self.assertRaisesRegex(KeyboardInterrupt, 'successful rename'):
                        backup.restore_backup(directory, target_roots, rollback, target, target_values)
                self.assertEqual(self.snapshot(target_roots), previous)
                self.assertEqual(self.snapshot({role: rollback / 'data' / role for role in roots}), previous)
                backup.verify_backup(rollback)
                self.assertEqual(list(self.root.rglob('.webclock-restore-*')), [])

    def test_cli_requires_explicit_stop_and_restore_confirmation_and_honors_lock(self):
        project, values, roots = self.installation('cli')
        original = self.snapshot(roots)
        directory, rollback = self.root / 'cli-backup', self.root / 'cli-rollback'
        for arguments in (('create', directory), ('restore', directory, '--yes', '--rollback-dir', rollback),
                          ('restore', directory, '--stopped', '--rollback-dir', rollback),
                          ('restore', directory, '--stopped', '--yes')):
            with self.subTest(arguments=arguments):
                result = self.command(*arguments, '--project', project)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(self.snapshot(roots), original)
                self.assertFalse(directory.exists())
        with backup.installation_lock(project):
            result = self.command('create', directory, '--project', project, '--stopped')
            self.assertNotEqual(result.returncode, 0)
        self.assertFalse(directory.exists())
        result = self.command('create', directory, '--project', project, '--stopped')
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.command('verify', directory)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn('test-only-secret', result.stdout + result.stderr)

    def protect(self, project, values):
        from webclock.services.device_access_service import DeviceAccessService
        module = project / 'webclock/services/auth_service.py'
        module.parent.mkdir(exist_ok=True)
        module.write_text('AUTH_SCHEMA_VERSION = 1\nAUTH_MULTI_OWNER_VERSION = 1\nAUTH_RETENTION_VERSION = 1\n')
        state = backup.updater.data_layout(project, values, True)[0]
        auth = dict(version=1, mode='managed', owner_id='owner', username='admin', password_hash='scrypt:32768:8:1$' + 's' * 16 + '$' + 'a' * 128,
                    session_secret='s' * 43, invite_secret='i' * 43, generation=5,
                    sessions={'d' * 64: {'owner_id': 'owner', 'expires_at': 9999999999, 'generation': 5}})
        service = DeviceAccessService(state / 'device-access.json', lambda: auth['invite_secret'],
            lambda value: value, lambda: {}, lambda: {'schedules': [{'id': 'private'}]})
        group = service.create_group('owner', {'name': 'keep group', 'content': {'schedule_ids': ['private']}})
        service.create_invite('owner', group['id'])
        service.prepare('owner', 'backup-fixture')
        access = service._load()
        access['devices'] = {'device': dict(id='device', owner_id='owner', group_id=group['id'], enabled=True,
            status='active', credential_digest='d' * 64, credential_generation=3,
            created_at='2026-10-05T00:00:00+00:00', assignment_revision=1, rejoin_required=False)}
        for name, value in (('auth.json', auth), ('auth-required', {'version': 1, 'mode': 'managed'}),
                            ('device-access.json', access)):
            (state / name).write_text(json.dumps(value))
        return state, auth, access

    def test_managed_historical_restore_rotates_all_credentials_in_custom_state(self):
        project, values, roots = self.installation('protected-source', True)
        source_state, auth, access = self.protect(project, values)
        access['devices']['device']['display_overrides'] = {'brightness': 10}
        (source_state / 'device-access.json').write_text(json.dumps(access))
        retired = {'id': 'retired', 'owner_id': auth['owner_id'], 'credential_digest': 'b' * 64,
                   'acknowledged': False, 'record': {'name': 'Retired device', 'group_name': 'Desk',
                                                    'source': 'server', 'at': access['devices']['device']['created_at']}}
        (source_state / 'unpaired-devices.json').write_text(json.dumps({'retired': retired}))
        target, target_values, target_roots = self.installation('protected-target', True)
        state, _, _ = self.protect(target, target_values)
        directory, rollback = self.root / 'protected-backup', self.root / 'protected-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        # A newer target generation/revocation cannot be undone by historical bytes.
        latest = dict(auth, generation=20, sessions={})
        (state / 'auth.json').write_text(json.dumps(latest))
        backup.restore_backup(directory, target_roots, rollback, target, target_values)
        restored = json.loads((state / 'auth.json').read_text())
        self.assertEqual(restored['mode'], 'managed')
        self.assertEqual(restored['owner_id'], auth['owner_id'])
        self.assertEqual(restored['generation'], 21)
        self.assertEqual(restored['sessions'], {})
        self.assertNotEqual(restored['session_secret'], auth['session_secret'])
        self.assertNotEqual(restored['invite_secret'], auth['invite_secret'])
        self.assertNotEqual(restored['session_secret'], restored['invite_secret'])
        device_data = json.loads((state / 'device-access.json').read_text())
        self.assertEqual(device_data['groups'], access['groups'])
        self.assertTrue(device_data['invites'][next(iter(access['groups']))]['closed'])
        self.assertEqual(device_data['attempts'], {})
        device = device_data['devices']['device']
        self.assertFalse(device['enabled'])
        self.assertEqual(device['status'], 'revoked')
        self.assertIsNone(device['credential_digest'])
        self.assertEqual(device['credential_generation'], 4)
        self.assertEqual(device['display_overrides'], {'brightness': 10})
        self.assertTrue(device['rejoin_required'])
        unpaired = json.loads((state / 'unpaired-devices.json').read_text())
        self.assertEqual(unpaired, {'retired': dict(retired, credential_digest=None)})
        self.assertEqual((state / 'devices.json').read_bytes(), (source_state / 'devices.json').read_bytes())
        for name in ('auth.json', 'auth-required', 'device-access.json', 'unpaired-devices.json'):
            self.assertEqual(stat.S_IMODE((state / name).stat().st_mode), 0o600)
        self.assertEqual(json.loads((source_state / 'auth.json').read_text()), auth)
        from webclock.services.auth_service import AuthService
        self.assertEqual(AuthService(state / 'auth.json').mode(), 'managed')
        restarted = backup.DeviceAccessService(state / 'device-access.json', lambda: restored['invite_secret'],
            backup.validate_settings, lambda: {'night': dict(backup.DEFAULT_NIGHT)}, lambda: {})
        self.assertEqual(restarted._load(), device_data)

    def test_restore_preserves_optional_calendar_targets_and_legacy_group_content(self):
        project, values, roots = self.installation('calendar-selection')
        state, auth, access = self.protect(project, values)
        legacy = next(iter(access['groups'].values()))
        selective = dict(legacy, id='selective', name='Selective', content=dict(legacy['content'],
            calendar_targets=[dict(source_id='unavailable-source', uid='weekly', scope='occurrence',
                                   recurrence_id='2026-10-05T01:00:00+00:00', title='Saved selection')],
            calendar_exclusions=[dict(source_id='unavailable-source', uid='weekly', scope='series', recurrence_id='')]))
        access['groups']['selective'] = selective
        (state / 'device-access.json').write_text(json.dumps(access))
        directory, rollback = self.root / 'calendar-backup', self.root / 'calendar-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        backup.restore_backup(directory, roots, rollback, project, values)
        restarted = backup.DeviceAccessService(state / 'device-access.json', auth['invite_secret'],
            backup.validate_settings, lambda: {'night': dict(backup.DEFAULT_NIGHT)}, lambda: {})
        self.assertEqual(restarted._load()['groups'], access['groups'])
        self.assertNotIn('calendar_targets', restarted._load()['groups'][legacy['id']]['content'])

    def test_protected_target_rejects_legacy_backup_before_staging(self):
        project, values, roots = self.installation('legacy-source')
        target, target_values, target_roots = self.installation('managed-target')
        self.protect(target, target_values)
        directory, rollback = self.root / 'old-backup', self.root / 'old-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        previous = self.snapshot(target_roots)
        with patch.object(backup, 'copy_data') as copy:
            with self.assertRaisesRegex(RuntimeError, 'authorization state'):
                backup.restore_backup(directory, target_roots, rollback, target, target_values)
            copy.assert_not_called()
        self.assertEqual(self.snapshot(target_roots), previous)
        self.assertFalse(rollback.exists())

    def test_invalid_protection_floor_cannot_be_overwritten_by_backup(self):
        project, values, roots = self.installation('auth-invalid')
        state, auth, _ = self.protect(project, values)
        directory, rollback = self.root / 'auth-backup', self.root / 'auth-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        for contents in ('broken-private-secret', '', json.dumps(dict(auth, mode='self'))):
            (state / 'auth.json').write_text(contents)
            previous = self.snapshot(roots)
            with self.assertRaisesRegex(RuntimeError, 'authorization state') as error:
                backup.restore_backup(directory, roots, rollback, project, values)
            self.assertNotIn('broken-private-secret', str(error.exception))
            self.assertEqual(self.snapshot(roots), previous)
        (state / 'auth.json').unlink()
        with self.assertRaisesRegex(RuntimeError, 'authorization state'):
            backup.restore_backup(directory, roots, rollback, project, values)

    def test_restore_rejects_unknown_device_credential_fields_without_replacing_data(self):
        project, values, roots = self.installation('unknown-device')
        state, _, access = self.protect(project, values)
        access['devices']['device']['future_credential'] = 'must-never-resurrect'
        (state / 'device-access.json').write_text(json.dumps(access))
        directory, rollback = self.root / 'unknown-backup', self.root / 'unknown-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        previous = self.snapshot(roots)
        with self.assertRaisesRegex(ValueError, 'device authorization'):
            backup.restore_backup(directory, roots, rollback, project, values)
        self.assertEqual(self.snapshot(roots), previous)
        self.assertFalse(rollback.exists())
        self.assertEqual(list(self.root.rglob('.webclock-restore-*')), [])

    def test_backup_then_logout_then_restore_never_reactivates_real_session(self):
        from webclock.services.auth_service import AuthService
        project, values, roots = self.installation('real-session')
        module = project / 'webclock/services/auth_service.py'
        module.parent.mkdir(exist_ok=True)
        module.write_text('AUTH_SCHEMA_VERSION = 1\nAUTH_MULTI_OWNER_VERSION = 1\n')
        state = backup.updater.data_layout(project, values, True)[0]
        service = AuthService(state / 'auth.json')
        service.setup('admin', 'test-only-password-long', enable_managed_test=True)
        token = service.login('admin', 'test-only-password-long')['token']
        self.assertIsNotNone(service.authenticate(token))
        previous_secret = service.session_secret()
        directory, rollback = self.root / 'real-session-backup', self.root / 'real-session-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        service.logout(token)
        backup.restore_backup(directory, roots, rollback, project, values)
        restarted = AuthService(state / 'auth.json')
        self.assertEqual(restarted.mode(), 'managed')
        self.assertIsNone(restarted.authenticate(token))
        self.assertNotEqual(restarted.session_secret(), previous_secret)

    def test_real_join_then_backup_revoke_restore_never_revives_device_or_attempt(self):
        from webclock.services.auth_service import AuthService
        from webclock.services.device_access_service import AccessError, DeviceAccessService
        project, values, roots = self.installation('real-enrollment')
        state, auth, access = self.protect(project, values)
        service = DeviceAccessService(state / 'device-access.json', auth['invite_secret'],
            lambda data: data, lambda: {}, lambda: {'schedules': [{'id': 'private'}], 'calendar_source_ids': ['calendar']})
        group_id = next(iter(access['groups']))
        invitation = service.create_invite('owner', group_id)
        prepared = service.prepare('owner', 'browser')
        identity = service.join('owner', prepared['token'], prepared['attempt_id'],
                                invitation['code'], 'browser')['identity']
        self.assertEqual(service.authenticate(prepared['token'], 'owner'), identity)
        overrides = dict(manual_note_ids=[], schedule_ids=[], calendar_source_ids=[], calendar_exclusions=[],
                         calendar_targets=[dict(source_id='calendar', uid='series', scope='series', recurrence_id='')])
        settings = service.get_device_content('owner', identity['device_id'])
        service.update_device_content('owner', identity['device_id'],
                                      dict(content_overrides=overrides, revision=settings['revision']))
        notes_path = backup.updater.data_layout(project, values, True)[1]
        announcement = dict(id=1, text='Private notice', due_date='',
            announcement_targets=dict(group_ids=[group_id], device_ids=[identity['device_id']]),
            expires_at='2026-10-08T09:00:00+08:00')
        notes_path.write_text(json.dumps([announcement]))
        directory, rollback = self.root / 'enrollment-backup', self.root / 'enrollment-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        current = service._load()
        current['devices'][identity['device_id']].update(enabled=False, status='revoked',
            credential_digest=None, credential_generation=2, rejoin_required=True)
        backup.write_private_json(state / 'device-access.json', current)
        backup.restore_backup(directory, roots, rollback, project, values)
        restored_auth = AuthService(state / 'auth.json')
        restored = DeviceAccessService(state / 'device-access.json', restored_auth.invite_secret,
            lambda data: data, lambda: {}, lambda: {'schedules': [{'id': 'private'}]})
        with self.assertRaises(AccessError) as rejected:
            restored.authenticate(prepared['token'], 'owner')
        self.assertEqual(rejected.exception.code, 'device_authentication_required')
        with self.assertRaises(AccessError):
            restored.join('owner', prepared['token'], prepared['attempt_id'], invitation['code'], 'browser')
        final = restored._load()
        self.assertEqual(final['attempts'], {})
        self.assertEqual(final['devices'][identity['device_id']]['status'], 'revoked')
        self.assertIsNone(final['devices'][identity['device_id']]['credential_digest'])
        self.assertEqual(final['devices'][identity['device_id']]['content_overrides'], overrides)
        self.assertEqual(restored.get_device_content('owner', identity['device_id'])['content_overrides'], overrides)
        self.assertEqual(json.loads(notes_path.read_text()), [announcement])
        self.assertTrue(final['invites'][group_id]['closed'])
        self.assertEqual(final['groups'], access['groups'])
        self.assertGreater(invitation['remaining'], 1, 'The old code must have spare capacity before restore')
        replacement = restored.prepare('owner', 'fresh-browser')
        with self.assertRaises(AccessError) as rejected:
            restored.join('owner', replacement['token'], replacement['attempt_id'], invitation['code'], 'fresh-browser')
        self.assertEqual(rejected.exception.code, 'invalid_invitation')
        new_invitation = restored.create_invite('owner', group_id)
        new_identity = restored.join('owner', replacement['token'], replacement['attempt_id'],
                                     new_invitation['code'], 'fresh-browser')['identity']
        self.assertNotEqual(new_identity['device_id'], identity['device_id'])
        self.assertEqual(restored.authenticate(replacement['token'], 'owner'), new_identity)

    def test_custom_restore_also_invalidates_dormant_default_authorization(self):
        project, values, roots = self.installation('dormant', True)
        state, auth, _ = self.protect(project, values)
        dormant = project / 'webclock_state'
        (dormant / 'auth.json').write_text(json.dumps(auth))
        (dormant / 'auth-required').write_text(json.dumps({'version': 1, 'mode': 'managed'}))
        directory, rollback = self.root / 'dormant-backup', self.root / 'dormant-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        backup.restore_backup(directory, roots, rollback, project, values)
        for directory in (state, dormant):
            restored = json.loads((directory / 'auth.json').read_text())
            self.assertEqual(restored['sessions'], {})
            self.assertNotEqual(restored['session_secret'], auth['session_secret'])
            self.assertNotEqual(restored['invite_secret'], auth['invite_secret'])

    def test_restore_rejects_invalid_group_or_invite_schema_before_replacing_target(self):
        for name in ('display', 'invite'):
            project, values, roots = self.installation('invalid-' + name)
            state, _, access = self.protect(project, values)
            group_id = next(iter(access['groups']))
            if name == 'display':
                access['groups'][group_id]['display_overrides'] = {'brightness': 101}
            else:
                access['invites'][group_id]['code_digest'] = 'not-a-digest'
            (state / 'device-access.json').write_text(json.dumps(access))
            directory, rollback = self.root / (name + '-backup'), self.root / (name + '-rollback')
            backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
            before = self.snapshot(roots)
            with self.assertRaisesRegex(ValueError, 'device authorization'):
                backup.restore_backup(directory, roots, rollback, project, values)
            self.assertEqual(self.snapshot(roots), before)
            self.assertFalse(rollback.exists())

    def test_restore_retains_events_and_receipts_but_never_revives_program_tokens(self):
        from webclock.services.auth_service import AuthService
        from webclock.services.control_access_service import ControlAccessService
        from webclock.services.control_service import ControlService
        for mode in ('self', 'managed'):
            project, values, roots = self.installation('program-' + mode, external=True)
            state = backup.updater.data_layout(project, values, True)[0]
            if mode == 'managed':
                self.protect(project, values)
            auth = AuthService(state / 'auth.json')
            owner = auth.ensure_initialized()['owner_id']
            clients = ControlAccessService(state / 'control-clients.json', auth)
            issued = clients.create(owner, mode, {'name': 'HA', 'scopes': ['events:write']})
            client = clients.authenticate(issued['token'], owner, mode)
            ControlService(state, client, None, (), (), ()).create('events', {
                'request_id': 'calendar-one', 'event': {'title': 'Meeting',
                    'start': '2030-01-01T09:00:00+08:00', 'end': '2030-01-01T10:00:00+08:00'}})
            original = {name: (state / name).read_bytes()
                        for name in ('control-clients.json', 'control-requests.json', 'events.json')}
            directory, rollback = self.root / (mode + '-program-backup'), self.root / (mode + '-program-rollback')
            backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
            clients.revoke(owner, issued['id'])
            backup.restore_backup(directory, roots, rollback, project, values)
            restarted = ControlAccessService(state / 'control-clients.json', AuthService(state / 'auth.json'))
            self.assertIsNone(restarted.authenticate(issued['token'], owner, mode))
            for name, contents in original.items():
                self.assertEqual((state / name).read_bytes(), contents)
                self.assertNotIn(issued['token'].encode(), contents)
            fresh = restarted.create(owner, mode, {'name': 'Fresh HA', 'scopes': ['events:write']})
            self.assertIsNotNone(restarted.authenticate(fresh['token'], owner, mode))

    def test_restore_rejects_invalid_or_orphaned_program_state_without_replacing_data(self):
        from webclock.services.auth_service import AuthService
        cases = [('control-clients.json', {}), ('control-requests.json', {'bad': {}}),
                 ('events.json', [{}]), ('events.json', [])]
        for index, (name, value) in enumerate(cases):
            project, values, roots = self.installation('invalid-program-' + str(index))
            state = backup.updater.data_layout(project, values, True)[0]
            if index != 3:
                AuthService(state / 'auth.json').ensure_initialized()
            (state / name).write_text(json.dumps(value))
            directory, rollback = self.root / ('program-backup-' + str(index)), self.root / ('program-rollback-' + str(index))
            backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
            before = self.snapshot(roots)
            with self.subTest(name=name, orphan=index == 3), self.assertRaises(ValueError):
                backup.restore_backup(directory, roots, rollback, project, values)
            self.assertEqual(self.snapshot(roots), before)
            self.assertFalse(rollback.exists())

    def test_multi_account_restore_preserves_primary_and_dormant_data_and_invalidates_credentials(self):
        from webclock.services.auth_service import AuthService
        from webclock.services.control_access_service import ControlAccessService
        from webclock.services.control_service import ControlService
        password = 'test-only-password-long'
        for mode in ('managed', 'self'):
            with self.subTest(mode=mode):
                project, values, roots = self.installation('accounts-' + mode, external=True)
                state, _, _ = self.protect(project, values)
                auth = AuthService(state / 'auth.json')
                auth.reset_password(password)
                member = auth.create_account('member', password)['owner_id']
                deleted = auth.create_account('removed member', password)['owner_id']
                deleted_state = state / 'owners' / deleted
                deleted_state.mkdir(parents=True)
                (deleted_state / 'manual_notes.json').write_text('[{"id":1,"text":"retained deleted content"}]')
                auth.delete_account(deleted)
                member_state = state / 'owners' / member
                member_state.mkdir(parents=True)
                for name in ('settings.json', 'calendar.json', 'schedules.json'):
                    (member_state / name).write_bytes((state / name).read_bytes())
                (member_state / 'manual_notes.json').write_text('[{"id":1,"text":"member-only"}]')
                sessions = [auth.login(name, password, source=name)['token'] for name in ('admin', 'member')]
                if mode == 'self':
                    auth.switch_mode('self', member, admin_owner_id='owner', password=password,
                                     expected_generation=auth.state()['generation'], confirm_shared=True)
                clients = ControlAccessService(state / 'control-clients.json', auth)
                issued = clients.create(member, mode, {'name': 'member program', 'scopes': ['events:write']})
                client = clients.authenticate(issued['token'], member, mode)
                ControlService(member_state, client, None, (), (), ()).create('events', {
                    'request_id': 'member-event', 'event': {'title': 'Private meeting',
                        'start': '2030-01-01T09:00:00+08:00', 'end': '2030-01-01T10:00:00+08:00'}})
                original_auth = auth.state()
                original = {path.relative_to(state): path.read_bytes() for path in member_state.iterdir()}
                directory, rollback = self.root / (mode + '-accounts-backup'), self.root / (mode + '-accounts-rollback')
                backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
                clients.revoke(member, issued['id'])
                (member_state / 'manual_notes.json').write_text('[]')
                backup.restore_backup(directory, roots, rollback, project, values)
                restored = AuthService(state / 'auth.json')
                current = restored.state()
                self.assertEqual(current['mode'], mode)
                self.assertEqual(current['owner_id'], original_auth['owner_id'])
                self.assertEqual(current['data_owner_id'], 'owner')
                self.assertEqual(current['accounts'], original_auth['accounts'])
                self.assertFalse(current['accounts'][deleted]['enabled'])
                self.assertEqual((deleted_state / 'manual_notes.json').read_bytes(),
                    (directory / 'data/state/owners' / deleted / 'manual_notes.json').read_bytes())
                self.assertGreater(current['generation'], original_auth['generation'])
                self.assertEqual(current['sessions'], {})
                for token in sessions:
                    self.assertIsNone(restored.authenticate(token))
                self.assertIsNone(ControlAccessService(state / 'control-clients.json', restored).authenticate(
                    issued['token'], member, mode))
                for name, contents in original.items():
                    self.assertEqual((state / name).read_bytes(), contents)
                self.assertEqual((state / 'calendar.json').read_bytes(),
                                 (directory / 'data/state/calendar.json').read_bytes())
                self.assertEqual((state / 'auth-required').stat().st_mode & 0o777, 0o600)
                if mode == 'self':
                    self.assertEqual(current['explicit_self_generation'], current['generation'])
                    self.assertFalse(restored.owner_active('owner'))
                    self.assertTrue(restored.owner_active(member))

    def test_protected_self_rejects_pre_account_backup_before_staging(self):
        from webclock.services.auth_service import AuthService
        project, values, roots = self.installation('before-accounts')
        directory, rollback = self.root / 'before-accounts-backup', self.root / 'before-accounts-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        state, _, _ = self.protect(project, values)
        auth = AuthService(state / 'auth.json')
        auth.reset_password('test-only-password-long')
        auth.switch_mode('self', 'owner', admin_owner_id='owner', password='test-only-password-long',
                         expected_generation=auth.state()['generation'], confirm_shared=True)
        before = self.snapshot(roots)
        with patch.object(backup, 'copy_data') as copy, self.assertRaisesRegex(RuntimeError, 'authorization state'):
            backup.restore_backup(directory, roots, rollback, project, values)
        copy.assert_not_called()
        self.assertEqual(self.snapshot(roots), before)
        self.assertFalse(rollback.exists())

    def test_historical_restore_cannot_revive_first_setup_code(self):
        from webclock.services.auth_service import AuthError, AuthService
        project, values, roots = self.installation('setup-code')
        state = backup.updater.data_layout(project, values, True)[0]
        auth = AuthService(state / 'auth.json')
        issued = auth.issue_setup_code()
        directory, rollback = self.root / 'setup-code-backup', self.root / 'setup-code-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        backup.restore_backup(directory, roots, rollback, project, values)
        restored = AuthService(state / 'auth.json')
        self.assertIsNone(restored.state().get('setup_code'))
        with self.assertRaises(AuthError):
            restored.complete_setup(issued['code'], 'admin', 'test-only-password-long')

    def test_restore_rejects_invalid_program_data_in_dormant_owner_directory(self):
        from webclock.services.auth_service import AuthService
        project, values, roots = self.installation('invalid-member')
        state, _, _ = self.protect(project, values)
        auth = AuthService(state / 'auth.json')
        member = auth.create_account('member', 'test-only-password-long')['owner_id']
        member_state = state / 'owners' / member
        member_state.mkdir(parents=True)
        (member_state / 'events.json').write_text('[{}]')
        directory, rollback = self.root / 'invalid-member-backup', self.root / 'invalid-member-rollback'
        backup.create_backup(directory, roots, backup.updater.data_layout(project, values, True))
        before = self.snapshot(roots)
        with self.assertRaisesRegex(ValueError, 'program credentials'):
            backup.restore_backup(directory, roots, rollback, project, values)
        self.assertEqual(self.snapshot(roots), before)
        self.assertFalse(rollback.exists())


if __name__ == '__main__':
    unittest.main()
