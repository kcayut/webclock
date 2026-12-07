import json
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
from pathlib import Path
from types import SimpleNamespace
from threading import Barrier
from unittest.mock import patch

import app as clock
from webclock.services.event_service import save_events


class CalendarSettingsTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        for name, value in [('SETTINGS_FILE', str(self.root / 'settings.json')),
                            ('NOTES_FILE', str(self.root / 'notes.json')),
                            ('ICAL_URL', 'https://old.example/private.ics'),
                            ('calendar_feed_cache', {})]:
            item = patch.object(clock, name, value)
            item.start()
            self.addCleanup(item.stop)
        self.client = clock.app.test_client()
        self.client.environ_base['HTTP_X_CSRF_TOKEN'] = self.client.get('/api/csrf').json['csrf_token']

    def calendar_feed(self, components):
        payload = ('BEGIN:VCALENDAR\nVERSION:2.0\n' + components + 'END:VCALENDAR\n').replace('\n', '\r\n').encode()
        patcher = patch.object(clock.requests, 'get', return_value=SimpleNamespace(content=payload, raise_for_status=lambda: None))
        patcher.start()
        self.addCleanup(patcher.stop)
        clock.calendar_feed_cache.clear()

    def select_display(self, target, whole=False):
        result = self.client.patch('/api/calendar', json={'sources': [{'id': 'legacy', 'display_enabled': whole}],
                                                         'calendar_targets': [target]})
        self.assertEqual(result.status_code, 200, result.text)
        return result

    def status_on(self, value):
        now = datetime.fromisoformat(value)
        with patch.object(clock, 'get_local_now', return_value=now):
            response = self.client.get('/api/status')
        self.assertEqual(response.status_code, 200, response.text)
        return response.json

    def test_native_window_does_not_change_visibility_assignment(self):
        owner = clock.auth_service().ensure_initialized()['owner_id']
        self.client.post('/api/calendar', json={'sources': []})
        save_events(self.root, [dict(id='native', title='Assigned event', owner_id=owner, timezone='Asia/Tokyo',
            creator_client_id='test', start='2026-10-09T11:00:00+09:00', end='2026-10-09T12:00:00+09:00')])
        target = dict(source_id='webclock', uid='native', scope='occurrence', recurrence_id='')
        service = clock.group_service(read_only=True)
        group = service.create_group(owner, {'name': 'Assigned display', 'content': {'calendar_targets': [target]}})
        invite = service.create_invite(owner, group['id'])
        attempt = service.prepare(owner, 'display')
        service.join(owner, attempt['token'], attempt['attempt_id'], invite['code'], 'display')
        paired = clock.app.test_client()
        paired.set_cookie('webclock_device', attempt['token'], path='/api/v2/device')

        def window(minutes):
            return dict(target, display_window=dict(mode='relative', before_minutes=minutes, end='event_end'))

        def save_window(minutes):
            response = self.client.patch('/api/calendar', json={'calendar_target': window(minutes)})
            self.assertEqual(response.status_code, 200, response.text)
            return response.json

        at = '2026-10-09T09:30:00+08:00'
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat(at)):
            self.assertEqual([row['text'] for row in paired.get('/api/v2/device/display').json['events']], ['Assigned event'])
            self.assertEqual(save_window(5).get('calendar_targets', []), [])
            self.assertEqual(paired.get('/api/v2/device/display').json['events'], [])
            save_window(60)
            self.assertEqual([row['text'] for row in paired.get('/api/v2/device/display').json['events']], ['Assigned event'])
            self.assertEqual(self.client.get('/api/status').json['events'], [])

            absolute = dict(mode='absolute', start='2026-10-09T09:00', end='2026-10-09T09:45')
            response = self.client.patch('/api/calendar', json={'calendar_target': dict(target, display_window=absolute)})
            self.assertEqual(response.status_code, 200, response.text)
            stored, = clock.read_events(self.root)
            self.assertEqual(stored['display_window'], dict(mode='absolute', start='2026-10-09T10:00', end='2026-10-09T10:45'))
            item = self.client.get('/api/calendar/display-items').json['items'][0]
            self.assertEqual(item['target']['display_window'], absolute)
            self.assertTrue(item['visible'])
            self.assertEqual([row['text'] for row in paired.get('/api/v2/device/display').json['events']], ['Assigned event'])
            self.assertEqual(self.client.get('/api/status').json['events'], [])

            # An explicitly shared event remains selected, with the newest window after a visibility save.
            self.client.patch('/api/calendar', json={'calendar_targets': [window(5)]})
            save_window(60)
            saved = self.client.patch('/api/calendar', json={'local_display_enabled': False, 'subscription_targets': []})
            self.assertEqual(saved.json['calendar_targets'], [window(60)])
            self.assertEqual([row['text'] for row in self.client.get('/api/status').json['events']], ['Assigned event'])

    def test_native_absolute_window_rejects_unrepresentable_repeated_hour(self):
        owner = clock.auth_service().ensure_initialized()['owner_id']
        save_events(self.root, [dict(id='native', title='New York event', owner_id=owner, timezone='America/New_York',
            creator_client_id='test', start='2026-11-01T12:00:00-05:00', end='2026-11-01T13:00:00-05:00')])
        target = dict(source_id='webclock', uid='native', scope='occurrence', recurrence_id='',
                      display_window=dict(mode='absolute', start='2026-11-01T14:30', end='2026-11-01T14:45'))
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-11-01T14:00:00+08:00')):
            response = self.client.patch('/api/calendar', json={'calendar_target': target})
        self.assertEqual(response.status_code, 400)
        row, = clock.read_events(self.root)
        self.assertEqual(row['display_window'], {'mode': 'day'})

    def test_subscription_selection_keeps_latest_window_from_another_tab(self):
        target = dict(source_id='legacy', uid='event', scope='occurrence', recurrence_id='')
        old = dict(target, display_window={'mode': 'day'})
        self.select_display(old)
        latest = dict(target, display_window=dict(mode='relative', before_minutes=15, end='event_end'))
        self.assertEqual(self.client.patch('/api/calendar', json={'calendar_target': latest}).status_code, 200)
        result = self.client.patch('/api/calendar', json={'subscription_targets': [old],
            'sources': [{'id': 'legacy', 'display_enabled': True}]})
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(result.json['calendar_targets'], [latest])

    def test_subscription_selection_validates_total_with_native_targets(self):
        targets = [dict(source_id='webclock', uid=str(index), scope='occurrence') for index in range(1000)]
        self.assertEqual(self.client.patch('/api/calendar', json={'calendar_targets': targets}).status_code, 200)
        extra = dict(source_id='legacy', uid='existing', scope='occurrence')
        response = self.client.patch('/api/calendar', json={'subscription_targets': [extra]})
        self.assertEqual(response.status_code, 400)
        self.assertEqual(len(self.client.get('/api/calendar').json['calendar_targets']), 1000)

    def test_calendar_reads_take_storage_lock_before_settings_lock(self):
        instant = datetime.fromisoformat('2026-10-09T09:00:00+08:00')
        self.calendar_feed('BEGIN:VEVENT\nUID:meeting\nDTSTART:20261009T020000Z\nSUMMARY:Meeting\nEND:VEVENT\n')
        settings = clock.load_calendar_settings()
        notes_path = clock.notes_path()
        target = dict(source_id='legacy', uid='meeting', scope='occurrence', recurrence_id='')

        def storage_is_free():
            if not clock.storage_lock.acquire(blocking=False):
                return False
            clock.storage_lock.release()
            return True

        with ThreadPoolExecutor(max_workers=1) as observer, \
                patch.object(clock, 'settings_lock') as checked_settings_lock, \
                patch.object(clock, 'get_local_now', return_value=instant):
            def check_storage_lock():
                self.assertFalse(observer.submit(storage_is_free).result(timeout=2),
                                 'Calendar readers must acquire storage before settings, as writes do')
            checked_settings_lock.__enter__.side_effect = check_storage_lock
            self.assertEqual([event['text'] for event in clock.get_calendar_events()], ['Meeting'])
            self.assertEqual([row['id'] for row in clock.get_calendar_sources()], ['legacy'])
            selected = clock.calendar_selected_occurrence(target, settings, instant.tzinfo)
            self.assertEqual([event['text'] for event in selected], ['Meeting'])

            def reminder_path():
                check_storage_lock()
                return notes_path

            with patch.object(clock, 'notes_path', side_effect=reminder_path):
                self.assertEqual(clock.load_notes(), [])

    def test_selected_display_day_relative_boundaries_and_raw_alarm_time(self):
        self.calendar_feed('BEGIN:VEVENT\nUID:meeting\nDTSTART:20261009T020000Z\nDTEND:20261009T030000Z\nSUMMARY:Selected\nEND:VEVENT\n'
                           'BEGIN:VEVENT\nUID:other\nDTSTART:20261009T010000Z\nSUMMARY:Unselected\nEND:VEVENT\n')
        target = dict(source_id='legacy', uid='meeting', scope='occurrence', recurrence_id='')
        self.select_display(target)
        for moment, expected in [('2026-10-08T23:59:59+08:00', False), ('2026-10-09T00:00:00+08:00', True),
                                 ('2026-10-09T23:59:59+08:00', True), ('2026-10-10T00:00:00+08:00', False)]:
            self.assertEqual(bool(self.status_on(moment)['events']), expected, moment)
        target['display_window'] = dict(mode='relative', before_minutes=4320, end='event_end')
        self.select_display(target)
        for moment, expected in [('2026-10-06T09:59:59+08:00', False), ('2026-10-06T10:00:00+08:00', True),
                                 ('2026-10-09T10:59:59+08:00', True), ('2026-10-09T11:00:00+08:00', False)]:
            payload = self.status_on(moment)
            self.assertEqual(bool(payload['events']), expected, moment)
            self.assertNotIn('Unselected', json.dumps(payload))
        raw = clock.get_calendar_events(datetime.fromisoformat('2026-10-06T00:00:00+08:00'),
                                         datetime.fromisoformat('2026-10-10T00:00:00+08:00'), ['legacy'])
        self.assertEqual(next(item for item in raw if item['uid'] == 'meeting')['starts_at'],
                         int(datetime.fromisoformat('2026-10-09T10:00:00+08:00').timestamp() * 1000))

    def test_absolute_selection_finds_past_and_far_future_event_and_list_keeps_unresolved(self):
        self.calendar_feed('BEGIN:VEVENT\nUID:past\nDTSTART:20251001T020000Z\nSUMMARY:Past event\nEND:VEVENT\n'
                           'BEGIN:VEVENT\nUID:future\nDTSTART:20281001T020000Z\nSUMMARY:Future event\nEND:VEVENT\n')
        window = dict(mode='absolute', start='2026-10-06T09:00', end='2026-10-06T10:00')
        rules = [dict(source_id='legacy', uid=uid, scope='occurrence', recurrence_id='', display_window=window)
                 for uid in ('past', 'future', 'missing')]
        response = self.client.patch('/api/calendar', json={'sources': [{'id': 'legacy', 'display_enabled': False}],
                                                            'calendar_targets': rules})
        self.assertEqual(response.status_code, 200, response.text)
        for stamp, expected in [('2026-10-06T08:59:59+08:00', []),
                                ('2026-10-06T09:00:00+08:00', ['Past event', 'Future event']),
                                ('2026-10-06T10:00:00+08:00', [])]:
            self.assertEqual([item['text'] for item in self.status_on(stamp)['events']], expected)
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-06T08:00:00+08:00')):
            listed = self.client.get('/api/calendar/display-items')
        self.assertEqual(listed.status_code, 200, listed.text)
        self.assertEqual([item['text'] for item in listed.json['items']], ['Past event', 'Future event', 'missing'])
        self.assertFalse(any(item['visible'] for item in listed.json['items']))
        self.assertEqual(listed.json['items'][-1]['status'], 'missing')
        self.assertNotIn('private.ics', listed.text)

    def test_series_relative_reschedule_override_and_cancel_keep_stable_identity(self):
        self.calendar_feed('BEGIN:VEVENT\nUID:weekly\nDTSTART:20261009T020000Z\nRRULE:FREQ=WEEKLY;COUNT=3\nSUMMARY:Series\nEND:VEVENT\n'
                           'BEGIN:VEVENT\nUID:weekly\nRECURRENCE-ID:20261009T020000Z\nDTSTART:20261010T030000Z\nSUMMARY:Moved\nEND:VEVENT\n'
                           'BEGIN:VEVENT\nUID:weekly\nRECURRENCE-ID:20261016T020000Z\nSTATUS:CANCELLED\nEND:VEVENT\n')
        rule = dict(source_id='legacy', uid='weekly', scope='series', recurrence_id='',
                    display_window=dict(mode='relative', before_minutes=60, end='day_end'))
        self.select_display(rule)
        self.assertEqual(self.status_on('2026-10-10T09:59:59+08:00')['events'], [])
        self.assertEqual(self.status_on('2026-10-10T10:00:00+08:00')['events'], [{'text': 'Moved', 'time': '11:00'}])
        self.assertEqual(self.status_on('2026-10-16T09:30:00+08:00')['events'], [])
        original = '2026-10-09T02:00:00+00:00'
        once = dict(rule, scope='occurrence', recurrence_id=original,
                    display_window=dict(mode='absolute', start='2026-10-12T09:00', end='2026-10-12T10:00'))
        self.client.patch('/api/calendar', json={'calendar_targets': [rule, once]})
        self.assertEqual(self.status_on('2026-10-10T10:00:00+08:00')['events'], [])
        self.assertEqual([event['text'] for event in self.status_on('2026-10-12T09:00:00+08:00')['events']], ['Moved'])
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-06T08:00:00+08:00')):
            items = self.client.get('/api/calendar/display-items').json['items']
        self.assertEqual(len(items), 2)  # One series editor plus the explicit single override.
        self.assertEqual({item['target']['scope'] for item in items}, {'series', 'occurrence'})
        series_item = next(item for item in items if item['target']['scope'] == 'series')
        self.assertEqual(series_item['starts_at'], int(datetime.fromisoformat('2026-10-23T10:00:00+08:00').timestamp() * 1000))
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-10T10:00:00+08:00')):
            preview = self.client.get('/api/calendar/display-items').json['items']
        self.assertFalse(any(item['visible'] for item in preview))  # The first instance's override takes priority.
        self.assertEqual(next(item for item in items if item['target']['scope'] == 'occurrence')['target']['recurrence_id'], original)
        # The cancellation above deliberately has no DTSTART; exact absolute lookup stays empty.
        self.select_display(dict(once, recurrence_id='2026-10-16T02:00:00+00:00'))
        self.assertEqual(self.status_on('2026-10-12T09:00:00+08:00')['events'], [])
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-12T09:00:00+08:00')):
            missing = self.client.get('/api/calendar/display-items')
        self.assertEqual(missing.status_code, 200, missing.text)
        self.assertEqual(missing.json['items'][0]['status'], 'missing')

    def test_display_settings_atomic_legacy_preservation_and_partial_group_initialization(self):
        rule = dict(source_id='legacy', uid='meeting', scope='occurrence', recurrence_id='', display_window={'mode': 'day'})
        self.select_display(rule)
        before = (self.root / 'calendar.json').read_bytes()
        for window in ({'mode': 'relative', 'before_minutes': True, 'end': 'day_end'},
                       {'mode': 'relative', 'before_minutes': 525601, 'end': 'day_end'},
                       {'mode': 'absolute', 'start': '', 'end': ''},
                       {'mode': 'absolute', 'start': '2026-10-06T10:00', 'end': '2026-10-06T09:00'}):
            response = self.client.patch('/api/calendar', json={'calendar_targets': [dict(rule, display_window=window)]})
            self.assertEqual(response.status_code, 400)
            self.assertEqual((self.root / 'calendar.json').read_bytes(), before)
        with patch.object(clock, 'save_json', side_effect=OSError('disk full')):
            self.assertEqual(self.client.patch('/api/calendar', json={'calendar_targets': []}).status_code, 500)
        self.assertEqual((self.root / 'calendar.json').read_bytes(), before)
        self.client.post('/api/calendar', json={'url': 'https://changed.invalid/private'})
        self.assertEqual(clock.load_calendar_settings()['calendar_targets'], [rule])
        self.client.post('/api/calendar', json={'sources': clock.load_calendar_settings()['sources']})
        self.assertEqual(clock.load_calendar_settings()['calendar_targets'], [rule])
        with clock.app.test_request_context('/'):
            group = clock.group_service().initialize_owner('calendar-owner')
        self.assertEqual(group['content']['calendar_source_ids'], [])
        self.assertEqual(group['content']['calendar_targets'], [{key: value for key, value in rule.items() if key != 'display_window'}])
        self.client.post('/api/calendar', json={'sources': []})
        self.assertNotIn('calendar_targets', clock.load_calendar_settings())

    def test_all_day_end_zero_length_and_legacy_multiday_list_visibility(self):
        self.calendar_feed('BEGIN:VEVENT\nUID:allday\nDTSTART;VALUE=DATE:20261006\nDTEND;VALUE=DATE:20261008\nSUMMARY:All day\nEND:VEVENT\n'
                           'BEGIN:VEVENT\nUID:point\nDTSTART:20261005T155930Z\nSUMMARY:Point\nEND:VEVENT\n')
        target = dict(source_id='legacy', uid='allday', scope='occurrence', recurrence_id='',
                      display_window=dict(mode='relative', before_minutes=0, end='event_end'))
        self.select_display(target)
        self.assertEqual([event['text'] for event in self.status_on('2026-10-07T23:59:59+08:00')['events']], ['All day'])
        self.assertEqual(self.status_on('2026-10-08T00:00:00+08:00')['events'], [])
        self.select_display(dict(target, uid='point'))
        self.assertEqual([event['text'] for event in self.status_on('2026-10-06T00:00:00+08:00')['events']], ['Point'])
        self.assertEqual(self.status_on('2026-10-06T00:00:30+08:00')['events'], [])
        self.client.patch('/api/calendar', json={'calendar_targets': [], 'sources': [{'id': 'legacy', 'display_enabled': True}]})
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-07T09:00:00+08:00')):
            items = self.client.get('/api/calendar/display-items').json['items']
        self.assertTrue(next(item for item in items if item['text'] == 'All day')['visible'])

    def test_current_list_keeps_future_selections_and_clock_uses_complete_date_sort(self):
        self.calendar_feed('BEGIN:VEVENT\nUID:future\nDTSTART:20261007T010000Z\nSUMMARY:Tomorrow\nEND:VEVENT\n')
        self.select_display(dict(source_id='legacy', uid='future', scope='occurrence', recurrence_id='',
                                 display_window=dict(mode='relative', before_minutes=2880, end='day_end')))
        clock.save_note('Today noon', '2026-10-06 12:00')
        self.assertEqual([item['text'] for item in self.status_on('2026-10-06T09:00:00+08:00')['events']],
                         ['Today noon', 'Tomorrow'])
        with patch.object(clock, 'get_local_now', return_value=datetime.fromisoformat('2026-10-04T09:00:00+08:00')):
            result = self.client.get('/api/calendar/display-items')
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual([item['text'] for item in result.json['items']], ['Tomorrow'])
        self.assertFalse(result.json['items'][0]['visible'])
        with patch.object(clock.requests, 'get', side_effect=clock.requests.RequestException('private.ics')):
            clock.calendar_feed_cache.clear()
            failed = self.client.get('/api/calendar/display-items')
        self.assertEqual(failed.status_code, 503)
        self.assertNotIn('items', failed.json)
        self.assertNotIn('private.ics', failed.text)

    def test_save_reload_clear_legacy_and_private_responses(self):
        self.assertEqual(self.client.get('/api/calendar').json['url'], clock.ICAL_URL)
        url = 'webcal://p01-caldav.icloud.com/published/2/test-private-token'
        self.assertEqual(self.client.post('/api/calendar', json={'url': ' ' + url + ' '}).status_code, 200)
        saved = self.client.get('/api/calendar')
        self.assertEqual(saved.json['url'], url.replace('webcal:', 'https:'))
        self.assertEqual(saved.headers['Cache-Control'], 'no-store')
        self.assertNotIn('Access-Control-Allow-Origin', saved.headers)
        path = self.root / 'calendar.json'
        self.assertEqual(json.loads(path.read_text()), {key: saved.json[key] for key in ('sources', 'local_display_enabled')})
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        for endpoint in ['/', '/admin', '/api/backup']:
            self.assertNotIn('test-private-token', self.client.get(endpoint).text)
        with patch.object(clock, 'get_calendar_events', return_value=[]):
            self.assertNotIn('test-private-token', self.client.get('/api/status').text)
        self.assertEqual(self.client.post('/api/calendar', json={'url': ''}).status_code, 200)
        self.assertEqual(clock.get_calendar_url(), '')
        with patch.object(clock.requests, 'get') as fetch:
            self.assertEqual(clock.get_calendar_events(), [])
            fetch.assert_not_called()

    def test_invalid_input_cross_origin_and_write_failure_preserve_source(self):
        self.client.post('/api/calendar', json={'url': 'https://example.com/kept.ics'})
        original = (self.root / 'calendar.json').read_bytes()
        for value in [None, [], 1, 'file:///etc/passwd', 'javascript:alert(1)', 'https://',
                      'https://user:pass@example.com/x', 'https://example.com:bad/x',
                      'https://example.com:99999/x', 'https://example.com/x\nsecret',
                      'https://example.com/x#fragment', 'https://example.com/\\x', 'x' * 4097]:
            with self.subTest(value=value):
                self.assertEqual(self.client.post('/api/calendar', json={'url': value}).status_code, 400)
        self.assertEqual(self.client.post('/api/calendar', json={}).status_code, 400)
        for method in [self.client.get, self.client.post]:
            response = method('/api/calendar', headers={'Origin': 'https://another.example'}, json={'url': ''})
            self.assertEqual(response.status_code, 403)
            self.assertNotIn('Access-Control-Allow-Origin', response.headers)
        with patch.object(clock, 'save_json', side_effect=OSError('disk full')):
            cache_key = (str(self.root), 'https://example.com/kept.ics')
            clock.calendar_feed_cache[cache_key] = {'fetched_at': 1, 'calendar': None, 'queries': {}}
            self.assertEqual(self.client.post('/api/calendar', json={'url': ''}).status_code, 500)
        self.assertEqual(clock.get_calendar_url(), 'https://example.com/kept.ics')
        self.assertIn(cache_key, clock.calendar_feed_cache)
        self.assertEqual(clock.calendar_feed_cache[cache_key]['fetched_at'], 1)
        self.assertEqual((self.root / 'calendar.json').read_bytes(), original)

    def test_feed_switch_failure_midnight_and_timezone_do_not_reuse_wrong_events(self):
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        payload = (b'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\n'
                   b'DTSTART:20260930T020000Z\r\nSUMMARY:Meeting\r\nEND:VEVENT\r\n'
                   b'BEGIN:VEVENT\r\nSUMMARY:No start\r\nEND:VEVENT\r\n'
                   b'BEGIN:VEVENT\r\nDTSTART:20260930T020000Z\r\nSTATUS:CANCELLED\r\n'
                   b'SUMMARY:Cancelled\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n')
        response = SimpleNamespace(content=payload, raise_for_status=lambda: None)
        with patch.object(clock, 'get_local_now', return_value=now) as local_now, \
             patch.object(clock.requests, 'get', return_value=response) as fetch:
            self.assertEqual(clock.get_calendar_events()[0]['time'], '10:00')
            self.assertEqual(len(clock.get_calendar_events()), 1)
            self.assertEqual(fetch.call_count, 1)
            local_now.return_value = now.astimezone(timezone.utc)
            self.assertEqual(clock.get_calendar_events()[0]['time'], '02:00')
            self.assertEqual(fetch.call_count, 1)
            self.client.post('/api/calendar', json={'url': 'webcal://new.example/secret'})
            fetch.side_effect = clock.requests.RequestException('https://new.example/secret')
            with self.assertLogs(clock.app.logger, level='WARNING') as logs:
                self.assertEqual(clock.get_calendar_events(), [])
            self.assertNotIn('secret', ''.join(logs.output))
            fetch.assert_called_with('https://new.example/secret', timeout=(2, 3))
            fetch.side_effect = None
            for cached in clock.calendar_feed_cache.values():
                cached['fetched_at'] = 0
            self.assertTrue(clock.get_calendar_events())
            local_now.return_value += timedelta(days=1)
            fetch.side_effect = clock.requests.RequestException('offline')
            self.assertEqual(clock.get_calendar_events(), [])

    def test_recurring_icloud_events_exceptions_timezones_and_multiday(self):
        payload = '''BEGIN:VCALENDAR
VERSION:2.0
BEGIN:VEVENT
UID:weekly
DTSTART:20260923T020000Z
RRULE:FREQ=WEEKLY;COUNT=3
SUMMARY:Weekly
END:VEVENT
BEGIN:VEVENT
UID:excluded
DTSTART:20260923T030000Z
RRULE:FREQ=WEEKLY;COUNT=3
EXDATE:20260930T030000Z
SUMMARY:Excluded
END:VEVENT
BEGIN:VEVENT
UID:moved
DTSTART;TZID=Asia/Taipei:20260923T090000
RRULE:FREQ=WEEKLY;COUNT=3
SUMMARY:Original
END:VEVENT
BEGIN:VEVENT
UID:moved
RECURRENCE-ID;TZID=Asia/Taipei:20260930T090000
DTSTART;TZID=Asia/Taipei:20260930T103000
SUMMARY:Moved
END:VEVENT
BEGIN:VEVENT
UID:cancelled
DTSTART:20260923T040000Z
RRULE:FREQ=WEEKLY;COUNT=3
SUMMARY:Original cancelled
END:VEVENT
BEGIN:VEVENT
UID:cancelled
RECURRENCE-ID:20260930T040000Z
STATUS:CANCELLED
SUMMARY:Cancelled occurrence
END:VEVENT
BEGIN:VEVENT
UID:multiday
DTSTART;VALUE=DATE:20260929
DTEND;VALUE=DATE:20261002
SUMMARY:Trip
END:VEVENT
BEGIN:VEVENT
UID:floating
DTSTART:20260929T130000
RRULE:FREQ=DAILY;COUNT=2
SUMMARY:Floating
END:VEVENT
BEGIN:VEVENT
UID:extra-date
DTSTART:20260901T060000Z
RDATE:20260930T060000Z
SUMMARY:Extra date
END:VEVENT
END:VCALENDAR
'''.replace('\n', '\r\n').encode()
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock, 'get_local_now', return_value=now), \
             patch.object(clock.requests, 'get', return_value=SimpleNamespace(content=payload, raise_for_status=lambda: None)):
            events = {item['text']: item for item in clock.get_calendar_events()}
        self.assertEqual({text: event['time'] for text, event in events.items()}, {
            'Weekly': '10:00', 'Moved': '10:30', 'Trip': '', 'Floating': '13:00', 'Extra date': '14:00'})
        self.assertTrue(events['Trip']['all_day'])
        self.assertEqual(events['Trip']['start_date'], '2026-09-29')
        self.assertEqual(events['Trip']['end_date'], '2026-10-02')
        self.assertEqual(events['Moved']['starts_at'], int((now + timedelta(minutes=90)).timestamp() * 1000))
        self.assertTrue(events['Moved']['recurring'])
        self.assertEqual(events['Moved']['recurrence_id'], '2026-09-30T01:00:00+00:00')
        self.assertEqual(events['Weekly']['recurrence_id'], '2026-09-30T02:00:00+00:00')
        self.assertEqual(events['Floating']['recurrence_id'], '2026-09-30T13:00:00')
        self.assertTrue(events['Extra date']['recurring'])
        self.assertFalse(events['Trip']['recurring'])
        self.assertEqual(events['Trip']['recurrence_id'], '')

    def test_single_event_identity_survives_reschedule_and_timezone_query(self):
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        response = self.response()
        with patch.object(clock.requests, 'get', return_value=response):
            before = clock.get_calendar_events(now, now + timedelta(days=1))[0]
            response.content = response.content.replace(b'20260930T020000Z', b'20260930T040000Z')
            for cached in clock.calendar_feed_cache.values():
                cached['fetched_at'] = 0
            utc = now.astimezone(timezone.utc)
            after = clock.get_calendar_events(utc, utc + timedelta(days=1))[0]
        self.assertEqual((before['uid'], before['recurrence_id']), (after['uid'], after['recurrence_id']))
        self.assertEqual(after['recurrence_id'], '')
        self.assertFalse(after['recurring'])
        self.assertEqual(after['starts_at'] - before['starts_at'], 2 * 3600 * 1000)


    def source(self, source_id='', name='Work', url='https://calendar.example/work.ics', **values):
        return dict(id=source_id, name=name, provider='ics', url=url, **values)

    def response(self, title='Work', rule=''):
        text = ('BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:event-1\r\n'
                'DTSTART:20260930T020000Z\r\nSUMMARY:' + title + '\r\n' + rule +
                'END:VEVENT\r\nEND:VCALENDAR\r\n')
        return SimpleNamespace(content=text.encode(), raise_for_status=lambda: None)

    def test_multiple_sources_stable_ids_defaults_and_legacy_migration(self):
        original = self.client.get('/api/calendar').json
        self.assertEqual(original['sources'][0]['id'], 'legacy')
        self.assertTrue(original['local_display_enabled'])
        (self.root / 'calendar.json').write_text(json.dumps({'url': clock.ICAL_URL}))
        self.assertEqual(clock.get_calendar_sources(), original['sources'])
        sources = original['sources'] + [self.source(name='Family', url='webcal://p01.icloud.com/private')]
        saved = self.client.post('/api/calendar', json={'sources': sources}).json
        new_id = saved['sources'][1]['id']
        self.assertTrue(new_id)
        self.assertNotEqual(new_id, 'legacy')
        self.assertTrue(all(source['display_enabled'] for source in saved['sources']))
        saved['sources'][1].update(name='Renamed', url='https://p02.icloud.com/updated')
        saved.pop('status')
        self.assertEqual(self.client.post('/api/calendar', json=saved).status_code, 200)
        self.assertEqual(clock.get_calendar_sources()[1]['id'], new_id)
        self.assertEqual(json.loads((self.root / 'calendar.json').read_text())['sources'][1]['id'], new_id)
        # Older single-source clients retain the IDs and any later subscriptions.
        self.client.post('/api/calendar', json={'url': 'https://first.example/new'})
        self.assertEqual([item['id'] for item in clock.get_calendar_sources()], ['legacy', new_id])
        self.assertEqual(self.client.post('/api/calendar', json={'sources': []}).status_code, 200)
        self.assertEqual(clock.get_calendar_sources(), [])
        self.assertEqual(clock.get_calendar_url(), '')

    def test_display_patch_preserves_urls_and_local_alarm_data(self):
        saved = self.client.post('/api/calendar', json={'sources': [self.source()]}).json
        source = saved['sources'][0]
        self.client.post('/add', data={'note_text': 'Local appointment', 'note_date': '2026-09-30', 'note_time': '11:00'})
        response = self.client.patch('/api/calendar', json={
            'sources': [{'id': source['id'], 'display_enabled': False}], 'local_display_enabled': False})
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json['sources'][0]['url'], source['url'])
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock, 'get_local_now', return_value=now), \
             patch.object(clock.requests, 'get', return_value=self.response()) as fetch:
            self.assertEqual(clock.get_calendar_events(), [])
            fetch.assert_not_called()
            status = self.client.get('/api/status').json
            self.assertEqual(status['events'], [])
            self.assertIsNone(status['next_event'])
            events = clock.get_calendar_events(now, now + timedelta(days=1), [source['id'], 'local'])
            self.assertEqual({event['text'] for event in events}, {'Work', 'Local appointment'})
        self.assertEqual(len(clock.load_notes()), 1)
        self.assertNotIn(source['url'], json.dumps(status))

    def test_source_and_visibility_validation_preserves_saved_data(self):
        self.client.post('/api/calendar', json={'sources': [self.source('kept')]})
        original = (self.root / 'calendar.json').read_bytes()
        invalid_sources = [[self.source('local')], [self.source('bad id')], [self.source('x'), self.source('x')],
                           [self.source(name=' ')], [dict(self.source(), provider='other')],
                           [self.source(display_enabled='false')], [self.source(url='')],
                           [self.source() for _ in range(clock.MAX_CALENDAR_SOURCES + 1)]]
        for sources in invalid_sources:
            with self.subTest(sources=sources):
                self.assertEqual(self.client.post('/api/calendar', json={'sources': sources}).status_code, 400)
        for change in [{'sources': [{'id': 'missing', 'display_enabled': False}]},
                       {'sources': [{'id': 'kept', 'display_enabled': 0}]},
                       {'sources': [{'id': 'kept', 'display_enabled': True, 'url': 'https://changed.example'}]},
                       {'local_display_enabled': 'false'}]:
            self.assertEqual(self.client.patch('/api/calendar', json=change).status_code, 400)
        self.assertEqual((self.root / 'calendar.json').read_bytes(), original)
        self.assertEqual(self.client.patch('/api/calendar', headers={'Origin': 'https://other.example'},
                                          json={'local_display_enabled': False}).status_code, 403)

    def test_source_errors_do_not_hide_other_events_or_reuse_stale_feed(self):
        self.client.post('/api/calendar', json={'sources': [
            self.source('good', url='https://good.example/feed'), self.source('bad', url='https://bad.example/private')]})
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        def download(url, **kwargs):
            if 'bad.example' in url:
                raise clock.requests.RequestException('private secret URL')
            return self.response()
        with patch.object(clock, 'get_local_now', return_value=now), \
             patch.object(clock.requests, 'get', side_effect=download):
            with self.assertLogs(clock.app.logger, level='WARNING') as logs:
                events = clock.get_calendar_events()
            self.assertEqual([event['source_id'] for event in events], ['good'])
            self.assertNotIn('secret', ''.join(logs.output))
            self.assertEqual(self.client.get('/api/calendar').json['errors'], [{'id': 'bad', 'error': 'fetch_failed'}])
            for cached in clock.calendar_feed_cache.values():
                cached['fetched_at'] = 0
            with patch.object(clock.requests, 'get', side_effect=clock.requests.RequestException('offline')):
                self.assertEqual(clock.get_calendar_events(), [])

    def test_query_cache_reuses_feed_for_sources_ranges_and_timezones(self):
        self.client.post('/api/calendar', json={'sources': [self.source('one'), self.source('two')]})
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock.requests, 'get', return_value=self.response()) as fetch, \
             patch.object(clock.recurring_ical_events, 'of', wraps=clock.recurring_ical_events.of) as expand:
            first = clock.get_calendar_events(now, now + timedelta(days=2), ['one', 'two'])
            second = clock.get_calendar_events(now + timedelta(seconds=15), now + timedelta(days=2, seconds=15), ['one'])
            self.assertEqual({event['source_id'] for event in first}, {'one', 'two'})
            self.assertEqual(second[0]['time'], '10:00')
            self.assertEqual(expand.call_count, 1)
            self.assertEqual(fetch.call_count, 1)
            utc = now.astimezone(timezone.utc)
            self.assertEqual(clock.get_calendar_events(utc, utc + timedelta(days=1), ['one'])[0]['time'], '02:00')
            self.assertEqual(fetch.call_count, 1)
            for days in range(2, 8):
                clock.get_calendar_events(now, now + timedelta(days=days), ['one'])
            self.assertLessEqual(len(next(iter(clock.calendar_feed_cache.values()))['queries']), clock.MAX_CALENDAR_QUERY_CACHE)

    def test_distinct_feeds_download_concurrently_and_duplicate_urls_download_once(self):
        self.client.post('/api/calendar', json={'sources': [self.source('one'), self.source('duplicate'),
            self.source('two', url='https://second.example/feed')]})
        barrier = Barrier(2)
        def download(url, **kwargs):
            barrier.wait(timeout=2)
            return self.response()
        now = datetime(2026, 9, 30, 9, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock.requests, 'get', side_effect=download) as fetch:
            events = clock.get_calendar_events(now, now + timedelta(days=1))
        self.assertEqual({event['source_id'] for event in events}, {'one', 'duplicate', 'two'})
        self.assertEqual(fetch.call_count, 2)

    def test_half_open_overlap_and_invalid_query_bounds(self):
        now = datetime(2026, 9, 30, 10, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock.requests, 'get', return_value=self.response()):
            self.assertTrue(clock.get_calendar_events(now, now + timedelta(hours=1)))
            self.assertEqual(clock.get_calendar_events(now - timedelta(hours=1), now), [])
        for start, end in [(now.replace(tzinfo=None), now), (now, now), (now, now + timedelta(days=367))]:
            with self.assertRaises(ValueError):
                clock.get_calendar_events(start, end)

    def test_large_recurrence_rejected_before_expansion_and_failure_cached(self):
        now = datetime(2026, 9, 30, tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock.requests, 'get', return_value=self.response(rule='RRULE:FREQ=SECONDLY\r\n')), \
             patch.object(clock.recurring_ical_events, 'of') as expand:
            with self.assertLogs(clock.app.logger, level='WARNING'):
                self.assertEqual(clock.get_calendar_events(now, now + timedelta(days=366)), [])
            self.assertEqual(clock.get_calendar_events(now, now + timedelta(days=366)), [])
            expand.assert_not_called()
        self.assertEqual(self.client.get('/api/calendar').json['errors'], [{'id': 'legacy', 'error': 'event_limit'}])

    def test_local_reminder_timezone_daily_priority_range_and_all_day(self):
        notes = [
            dict(id=1, text='Floating permanent', due_date=''),
            dict(id=2, text='Daily', due_date='2020-01-01 01:00', display_mode='daily',
                 display_start='09:00', display_end='10:00', weekdays=[2]),
            dict(id=3, text='Range', due_date='', display_mode='range',
                 display_start='2026-09-30T11:00', display_end='2026-10-01T12:00'),
            dict(id=4, text='Date', due_date='2026-09-30'),
            dict(id=5, text='Hidden at due', due_date='2026-09-30 08:00', display_mode='range',
                 display_start='2026-09-30T11:00', display_end='2026-09-30T12:00'),
            dict(id=6, text='Disabled', due_date='2026-09-30 10:00', enabled=False),
        ]
        Path(clock.NOTES_FILE).write_text(json.dumps(notes))
        start = datetime(2026, 9, 30, tzinfo=timezone(timedelta(hours=8)))
        local_now = datetime(2026, 9, 30, 1, tzinfo=timezone.utc)
        with patch.object(clock, 'get_local_now', return_value=local_now):
            events = {event['text']: event for event in clock.get_calendar_events(start, start + timedelta(days=1), ['local'])}
            notes[1].update(display_start='09:30', display_end='10:30')
            Path(clock.NOTES_FILE).write_text(json.dumps(notes))
            moved = next(event for event in clock.get_calendar_events(start, start + timedelta(days=1), ['local'])
                         if event['uid'] == '2')
        self.assertEqual(set(events), {'Daily', 'Range', 'Date'})
        self.assertEqual(events['Daily']['time'], '17:00')
        self.assertTrue(events['Daily']['recurring'])
        self.assertEqual(events['Daily']['recurrence_id'], '2026-09-30')
        self.assertEqual(moved['recurrence_id'], events['Daily']['recurrence_id'])
        self.assertEqual(moved['starts_at'] - events['Daily']['starts_at'], 30 * 60 * 1000)
        self.assertFalse(events['Range']['recurring'])
        self.assertEqual(events['Range']['recurrence_id'], '')
        self.assertEqual(events['Range']['time'], '19:00')
        self.assertTrue(events['Date']['all_day'])
        self.assertEqual(events['Date']['starts_at'], int(datetime(2026, 9, 30, tzinfo=timezone.utc).timestamp() * 1000))


if __name__ == '__main__':
    unittest.main()
