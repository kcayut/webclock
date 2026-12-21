from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from scripts.prepare_sound_rollback import prepare
from webclock.services.schedule_service import read_schedules, save_schedules
from webclock.services.storage import load_json, save_json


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
