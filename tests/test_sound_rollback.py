from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from scripts.prepare_sound_rollback import prepare
from webclock.services.control_service import ControlError, read_control_requests
from webclock.services.schedule_service import read_schedules, save_schedules, validate_schedule
from webclock.services.storage import load_json, revision, save_json


class RollbackTests(unittest.TestCase):
    def test_preserve_new_and_edited_alarms_and_owners(self):
        with TemporaryDirectory() as folder:
            state, old = Path(folder) / 'state', Path(folder) / 'old'
            owner = Path('owners') / ('a' * 32)
            for scope in (Path('.'), owner):
                root = state / scope
                save_json(root / 'settings.json', {'default_alarm_sound': 'webclock', 'time_format': '24h'})
                save_schedules(root, [dict(id='existing', name='Wake', time='07:00', browser_sound='silent')])
                edited = dict(read_schedules(root)[0], time='08:00')
                save_schedules(root, [edited, dict(id='new', name='New', time='09:00', browser_sound='webclock')])
            self.assertEqual(prepare(state, old), 4)
            for scope in (Path('.'), owner):
                rows = load_json(state / scope / 'schedules.json', [])
                self.assertEqual(rows[1]['browser_sound'], 'webclock')
                self.assertEqual(rows[0]['time'], '08:00')
                rows[1]['browser_sound'] = 'bell'
                self.assertEqual(load_json(old / scope / 'schedules.json', []), rows)
                self.assertEqual(load_json(old / scope / 'settings.json', {}),
                                 {'default_alarm_sound': 'bell', 'time_format': '24h'})
            with self.assertRaises(FileExistsError):
                prepare(state, old)

    def test_mobile_receipt_matches_converted_alarm_and_keeps_retry_identity(self):
        with TemporaryDirectory() as folder:
            state, old = Path(folder) / 'state', Path(folder) / 'old'
            key = 'a' * 64
            row = validate_schedule(dict(id='ctl_' + key[:48], name='Morning', time='07:00', browser_sound='webclock'))
            save_schedules(state, [row])
            response = dict(schedule=row, revision=revision(row), next_occurrence=None, next_occurrence_status='ready')
            record = dict(owner_id='owner', client_id='phone', kind='schedules', item_id=row['id'],
                          fingerprint='b' * 64, candidate=row, response=response)
            path = state / 'control-requests.json'
            save_json(path, {key: record})
            prepare(state, old)
            converted = read_control_requests(old)[key]
            self.assertEqual(converted['candidate'], read_schedules(old)[0])
            self.assertEqual(converted['fingerprint'], record['fingerprint'])
            self.assertEqual(load_json(path, {})[key], record)
            row['browser_sound'] = 'future-tone'
            save_json(path, {key: record})
            with self.assertRaises(ControlError):
                read_control_requests(state)
            response['revision'] = revision(row)
            save_json(path, {key: record})
            self.assertEqual(read_control_requests(state)[key], record)

    def test_reject_pending_or_linked_state(self):
        with TemporaryDirectory() as folder:
            state, old = Path(folder) / 'state', Path(folder) / 'old'
            save_json(state / 'schedules.json', [])
            save_json(state / 'desk-operations-pending.json', {})
            with self.assertRaises(ValueError):
                prepare(state, old)
            (state / 'desk-operations-pending.json').unlink()
            (state / 'settings.json').symlink_to(old)
            with self.assertRaises(ValueError):
                prepare(state, old)
            self.assertFalse(old.exists())
