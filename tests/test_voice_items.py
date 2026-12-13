"""Persisted voice actions use owner-scoped stores and paired display grants."""

from datetime import datetime, timedelta
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import app as clock
from webclock.services import portable_backup
from webclock.services.auth_service import AuthService
from webclock.services.control_service import ControlError
from webclock.services.event_service import EVENTS_FILENAME, VOICE_EVENTS_FILENAME, read_events, validate_event
from webclock.services.voice_items import REMINDER_REQUESTS_FILENAME, VoiceItemError
from webclock.services.voice_time import VoiceTimeError


class VoiceItemsTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        auth = AuthService(self.root / 'auth.json')
        auth.setup('owner', 'voice items test password', enable_managed=True)
        self.owner = auth.owner_id()
        self.now = datetime(2026, 10, 5, 16, tzinfo=clock.TAIPEI)
        fixtures = (
            patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
            patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
            patch.object(clock, 'ICAL_URL', ''),
            patch.object(clock, 'get_local_now', return_value=self.now),
            patch.dict(clock.display_settings, clock.DEFAULT_SETTINGS, clear=True),
            patch.dict(clock.app.config, SECRET_KEY=auth.session_secret()),
            patch.dict('os.environ', {'WEBCLOCK_HA_APP': '0'}),
        )
        for fixture in fixtures:
            fixture.start()
            self.addCleanup(fixture.stop)
        self.access = clock.group_service(read_only=True)
        self.group = self.access.create_group(self.owner, {'name': 'Voice group'})
        self.source, self.source_token = self.pair(self.group, 'Bedroom')
        self.target, self.target_token = self.pair(self.group, 'Kitchen')

    def pair(self, group, name):
        invite = self.access.create_invite(self.owner, group['id'], 2)
        attempt = self.access.prepare(self.owner, str(self.root / name))
        joined = self.access.join(self.owner, attempt['token'], attempt['attempt_id'], invite['code'], str(self.root / name))
        identity = joined['identity']
        clock.device_service().register({'id': identity['device_id'], 'name': name})
        return identity, attempt['token']

    def execute(self, action, args, transcript, *, turn='a' * 32):
        with clock.app.test_request_context('/api/v2/device/voice', method='POST'):
            return clock.execute_voice_item(action, args, transcript, self.target, turn, self.now, 'zh')

    def display(self, token, path='display?week=1&month=1'):
        client = clock.app.test_client()
        response = client.get('/api/v2/device/' + path, base_url='https://localhost',
                              headers={'Authorization': 'Bearer ' + token})
        self.assertEqual(response.status_code, 200, response.text)
        return response.json

    def test_alarm_uses_one_date_and_is_idempotent(self):
        time = {'hour': 10, 'minute': 30}
        args = {'time': time, 'title': 'Voice kitchen alarm'}
        first = self.execute('alarm.create', args, '廚房設十點半鬧鐘')
        second = self.execute('alarm.create', args, '廚房設十點半鬧鐘')
        self.assertEqual(first, second)
        with self.assertRaisesRegex(ControlError, 'idempotency_conflict'):
            self.execute('alarm.create', dict(args, title='Different request'), '臥室設十點半鬧鐘')
        with self.assertRaisesRegex(VoiceItemError, 'target_unavailable'):
            self.execute('alarm.create', dict(args, target=self.source['device_id']), '臥室設十點半鬧鐘', turn='f' * 32)
        self.assertEqual(first['starts_at'], '2026-10-05T22:30:00+08:00')
        self.assertEqual([row['rule'] for row in clock.read_schedules(self.root)], [{'dates': ['2026-10-05']}])
        self.assertEqual(clock.read_legacy_schedules(self.root), [])
        self.assertEqual(self.display(self.source_token, 'alarm-sync')['schedules'], [])
        self.assertEqual(self.display(self.target_token, 'alarm-sync')['schedules'][0]['id'], first['item_id'])

        with self.assertRaises(VoiceTimeError):
            self.execute('alarm.create', dict(args, repeat='daily'), '廚房設十點半鬧鐘', turn='b' * 32)
        repeating = dict(args, time=dict(time, period='am'), repeat='daily')
        self.execute('alarm.create', repeating, '廚房每天早上十點半設鬧鐘', turn='c' * 32)
        self.assertEqual(clock.read_schedules(self.root)[-1]['rule'], {'weekdays': list(range(1, 8))})

    def test_repeating_alarm_skips_the_current_minute(self):
        self.now = self.now.replace(second=30)
        time = {'hour': 16, 'minute': 0, 'period': '24h'}
        result = self.execute('alarm.create', {'time': time}, '每天 16:00 響鬧鐘')
        stored, = clock.read_schedules(self.root)
        self.assertEqual(result['starts_at'], '2026-10-06T16:00:00+08:00')
        self.assertEqual(stored['skipped_occurrences'], ['2026-10-05T16:00:00+08:00'])
        self.assertEqual(self.display(self.target_token, 'alarm-sync')['schedules'][0]['skipped_occurrences'],
                         stored['skipped_occurrences'])
        projection = clock.browser_alarm_payload([stored], clock.holiday_service, self.now)
        self.assertEqual(projection['alarms'][0]['starts_at'], int(datetime.fromisoformat(result['starts_at']).timestamp() * 1000))

    def test_calendar_never_expands_to_other_displays_with_whole_source(self):
        args = {'title': 'Private voice event', 'time': {'hour': 18, 'minute': 0}}
        result = self.execute('calendar.create', args, '傍晚六點行事曆新增 Private voice event')
        self.assertEqual(self.execute('calendar.create', args, '傍晚六點行事曆新增 Private voice event'), result)
        with self.assertRaisesRegex(ControlError, 'idempotency_conflict'):
            self.execute('calendar.create', dict(args, title='Different request'), '臥室行事曆傍晚六點新增行程')
        with self.assertRaisesRegex(VoiceItemError, 'target_unavailable'):
            self.execute('calendar.create', dict(args, target=self.source['device_id']), '臥室行事曆傍晚六點新增行程', turn='f' * 32)
        regular = validate_event(dict(title='Public native event', owner_id=self.owner, creator_client_id='owner',
                                      start='2026-10-06T10:00:00+08:00', end='2026-10-06T11:00:00+08:00'))
        clock.save_events(self.root, clock.read_events(self.root) + [regular])
        broad = self.access.create_group(self.owner, {'name': 'Whole source',
            'content': {'calendar_source_ids': ['webclock']}})
        _, other_token = self.pair(broad, 'Other room')
        targeted = self.display(self.target_token)
        self.assertEqual(targeted['events'][0]['text'], 'Private voice event')
        self.assertEqual(targeted['calendar_week'][0]['text'], '18:00 Private voice event')
        self.assertEqual(targeted['calendar_month']['mask'], 1 << 4)
        self.assertEqual(self.display(self.source_token)['events'], [])
        other = self.display(other_token)
        self.assertEqual(other['events'], [])
        self.assertEqual(other['calendar_week'][0]['count'], 0)
        self.assertEqual(other['calendar_week'][1]['text'], '10:00 Public native event')
        self.assertEqual(other['calendar_month']['mask'], 1 << 5)

        query = dict(start=self.now.replace(hour=0), end=self.now + timedelta(days=1), source_ids=['webclock'])
        self.assertEqual({row['uid'] for row in clock.get_calendar_events(**query)}, {result['item_id'], regular['id']})
        self.assertEqual([row['uid'] for row in clock.display_calendar_lookup(**query)], [regular['id']])
        self.assertEqual([row['uid'] for row in clock.managed_calendar_events(**query, device_id=self.source['device_id'])],
                         [regular['id']])
        # The previous server reads only its regular file even with a whole-source grant.
        self.assertEqual(clock.load_json(self.root / EVENTS_FILENAME, []), [regular])
        self.assertEqual([row['id'] for row in clock.load_json(self.root / VOICE_EVENTS_FILENAME, [])], [result['item_id']])

    def test_portable_backup_restores_scoped_events_without_merging_stores(self):
        event = self.execute('calendar.create', {'title': 'Backed up voice event', 'time': {'hour': 18, 'minute': 0}},
                             '傍晚六點新增行程')
        self.execute('reminder.create', {'title': 'Backed up voice reminder'}, '新增提醒', turn='b' * 32)
        payload = portable_backup.capture(self.root, self.root / 'manual_notes.json', calendar={'sources': []},
                                          validate_content=clock.validate_backup_content)
        self.assertNotIn(EVENTS_FILENAME, payload['files'])
        self.assertEqual(payload['files'][VOICE_EVENTS_FILENAME][0]['id'], event['item_id'])
        destination = self.root / 'restore-target'
        restored = portable_backup.restore(payload, destination, destination / 'manual_notes.json', clock.validate_backup_content)
        self.assertEqual(restored['events'], 1)
        self.assertEqual(read_events(destination), read_events(self.root))
        self.assertFalse((destination / EVENTS_FILENAME).exists())
        self.assertEqual(clock.load_json(destination / REMINDER_REQUESTS_FILENAME, {}),
                         clock.load_json(self.root / REMINDER_REQUESTS_FILENAME, {}))

        payload['files'][EVENTS_FILENAME] = payload['files'].pop(VOICE_EVENTS_FILENAME)
        with self.assertRaises(portable_backup.BackupError):
            portable_backup.validate(payload, clock.validate_backup_content)

    def test_reminder_replay_rejects_retargeting_and_interrupted_writes(self):
        args = {'title': 'Remember the test'}
        first = self.execute('reminder.create', args, '廚房新增提醒')
        self.assertEqual(self.execute('reminder.create', args, '廚房新增提醒'), first)
        with self.assertRaisesRegex(ControlError, 'idempotency_conflict'):
            self.execute('reminder.create', dict(args, title='Different request'), '臥室新增提醒')
        with self.assertRaisesRegex(VoiceItemError, 'target_unavailable'):
            self.execute('reminder.create', dict(args, target=self.source['device_id']), '臥室新增提醒', turn='f' * 32)
        with self.assertRaisesRegex(ControlError, 'idempotency_conflict'):
            self.execute('alarm.create', {'time': {'hour': 18, 'minute': 0}}, '設傍晚六點鬧鐘')

        with patch.object(clock, 'save_device_reminder', side_effect=OSError), self.assertRaises(OSError):
            self.execute('reminder.create', args, '廚房新增提醒', turn='b' * 32)
        with self.assertRaisesRegex(ControlError, 'request_incomplete'):
            self.execute('reminder.create', args, '廚房新增提醒', turn='b' * 32)
        self.assertEqual(len(clock.load_notes()), 1)

    def test_all_day_reminder_and_revoked_target(self):
        self.execute('calendar.create', {'title': 'All day', 'time': {'day': 'tomorrow'}, 'all_day': True},
                     '明天全天行程')
        self.assertEqual([row['start'] for row in clock.read_events(self.root)], ['2026-10-06'])
        note = self.execute('reminder.create', {'title': 'Private reminder'}, '提醒事項 Private reminder', turn='b' * 32)
        self.assertEqual(note['due_date'], self.now.date().isoformat())
        self.assertEqual({row['text'] for row in self.display(self.target_token)['events']}, {'Private reminder'})
        self.assertEqual(self.display(self.source_token)['events'], [])

        with self.assertRaises(VoiceTimeError):
            self.execute('reminder.create', {'title': 'Repeating reminder'}, '每天提醒我', turn='c' * 32)
        with self.assertRaises(VoiceTimeError):
            self.execute('calendar.create', {'title': 'Beyond calendar', 'time': {'date': '9999-12-31'}, 'all_day': True},
                         '新增全天行程', turn='d' * 32)
        self.access.revoke(self.owner, self.target['device_id'])
        with self.assertRaisesRegex(VoiceItemError, 'target_unavailable'):
            self.execute('reminder.create', {'title': 'Should not save'}, '提醒事項', turn='e' * 32)
        self.assertEqual(len(clock.load_notes()), 1)
