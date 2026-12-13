"""Two authenticated browsers must never share private display data or ETags."""
from datetime import datetime, timedelta
from pathlib import Path
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

import app as clock
from webclock.services.auth_service import AuthService
from webclock.services.device_access_service import _RATE_WINDOWS


class ManagedDisplayTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.auth = AuthService(self.root / 'auth.json')
        self.auth.setup('owner', 'a-long-test-password', enable_managed_test=True)
        self.owner = self.auth.owner_id()
        for item in [patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
                     patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
                     patch.object(clock, 'ICAL_URL', ''),
                     patch.dict(clock.display_settings, clock.DEFAULT_SETTINGS, clear=True),
                     patch.dict(clock.app.config, SECRET_KEY=self.auth.session_secret()),
                     patch.object(clock.requests, 'get', side_effect=AssertionError('Unexpected network'))]:
            item.start()
            self.addCleanup(item.stop)
        _RATE_WINDOWS.clear()
        clock.save_json(self.root / 'calendar.json', {'local_display_enabled': True, 'sources': [
            dict(id=key, name=key, provider='ics', url='https://example.invalid/PRIVATE-' + key, display_enabled=True)
            for key in ('a', 'b')]})
        clock.save_json(self.root / 'manual_notes.json', [
            dict(id=1, text='note-a', due_date=''), dict(id=2, text='note-b', due_date='')])
        self.schedules = [dict(id=key, name='alarm-' + key, type='alarm', time='07:30', rule={},
                              enabled=True, skipped_occurrences=[], browser_sound='silent',
                              browser_volume=0, skip_holidays=False) for key in ('a', 'b')]
        clock.save_json(self.root / 'schedules.json', self.schedules)
        self.instant = datetime.fromisoformat('2026-10-05T06:00:00+08:00')
        dates = patch.object(clock, 'datetime', wraps=datetime)
        self.dates = dates.start()
        self.addCleanup(dates.stop)
        self.dates.now.side_effect = lambda zone: self.instant.astimezone(zone)

    def service(self):
        with clock.app.test_request_context('/'):
            return clock.group_service()

    def group(self, name, **extra):
        return self.service().create_group(self.owner, dict(name=name, **extra))

    def device(self, group, code=None):
        service = self.service()
        code = code or service.create_invite(self.owner, group['id'], 5)['code']
        attempt = service.prepare(self.owner, 'test-' + group['id'])
        joined = service.join(self.owner, attempt['token'], attempt['attempt_id'], code, 'test-' + group['id'])
        client = clock.app.test_client()
        client.set_cookie('webclock_device', attempt['token'], path='/api/v2/device')
        return client, joined['identity']

    def get(self, client, path='display', **kwargs):
        return client.get('/api/v2/device/' + path, base_url='https://localhost', **kwargs)

    def test_audio_is_limited_to_enabled_assigned_alarm(self):
        from webclock.services import ringtones
        data = ringtones.HEADER.pack(b'RIFF', 38, b'WAVE', b'fmt ', 16, 1, 1, 16000, 32000, 2, 16, b'data', 2) + bytes(2)
        key = ringtones.add(self.root, 'Private', data, self.root)['id']
        self.schedules[0].update(custom_sound=key)
        clock.save_json(self.root / 'schedules.json', self.schedules)
        a, _ = self.device(self.group('A', content={'schedule_ids': ['a']}))
        b, _ = self.device(self.group('B', content={'schedule_ids': ['b']}))
        self.assertEqual(self.get(a, 'ringtones/' + key).data, data)
        self.assertEqual(self.get(b, 'ringtones/' + key).status_code, 404)
        self.assertEqual(self.get(clock.app.test_client(), 'ringtones/' + key).status_code, 401)
        self.assertEqual(b.get('/api/ringtones/' + key, base_url='https://localhost').status_code, 401)
        self.assertEqual(b.get('/api/v1/ringtones/' + key, base_url='https://localhost').status_code, 401)
        self.schedules[0]['enabled'] = False
        clock.save_json(self.root / 'schedules.json', self.schedules)
        self.assertEqual(self.get(a, 'ringtones/' + key).status_code, 404)

    def test_targeted_reminder_form_persists_existing_group_targets(self):
        group = self.group('Targets')
        client = clock.app.test_client()
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        client.post('/login', base_url='https://localhost', data={
            'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': token})
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        response = client.post('/add', base_url='https://localhost', data={
            'csrf_token': token, 'note_text': 'targeted reminder', 'targets_present': '1',
            'target_group_ids': [group['id']], 'target_device_ids': []})
        self.assertEqual(response.status_code, 302)
        note = clock.load_notes()[-1]
        self.assertEqual(note['targets'], {'group_ids': [group['id']], 'device_ids': []})
        page = client.get('/admin', base_url='https://localhost').get_data(as_text=True)
        self.assertIn('data-target-groups="' + group['id'] + '"', page)
        self.assertIn('data-i18n="note_targets"', page)

    def test_targeted_reminders_are_delivered_only_to_matching_devices(self):
        group_a = self.group('A')
        group_b = self.group('B')
        client_a, _ = self.device(group_a)
        client_b, identity_b = self.device(group_b)
        clock.save_json(self.root / 'manual_notes.json', [
            dict(id=1, text='group-target', due_date='', targets={'group_ids': [group_a['id']], 'device_ids': []}),
            dict(id=2, text='device-target', due_date='', targets={'group_ids': [], 'device_ids': [identity_b['device_id']]}),
            dict(id=3, text='unassigned', due_date=''),
        ])
        self.assertEqual([event['text'] for event in self.get(client_a).json['events']], ['group-target'])
        self.assertEqual([event['text'] for event in self.get(client_b).json['events']], ['device-target'])
        self.assertNotIn('announcements', self.get(client_a).json)
        legacy = self.get(client_b)
        typed = self.get(client_b, headers={'X-WebClock-Event-Kinds': '1',
                                            'If-None-Match': legacy.headers['ETag']})
        self.assertEqual(typed.status_code, 200)
        self.assertIn('X-WebClock-Event-Kinds', typed.vary)
        self.assertEqual(typed.json['events'], [dict(text='device-target', time='', kind='reminder')])
        self.assertNotEqual(legacy.headers['ETag'], typed.headers['ETag'])

    def test_reminder_form_selects_offline_devices_and_keeps_explicit_recipients(self):
        group = self.group('Desk clocks')
        other_group = self.group('Other clocks')
        code = self.service().create_invite(self.owner, group['id'], 5)['code']
        included, first = self.device(group, code)
        excluded, second = self.device(group, code)
        other, third = self.device(other_group)
        client = clock.app.test_client()
        base = 'https://localhost'
        token = client.get('/api/csrf', base_url=base).json['csrf_token']
        client.post('/login', base_url=base, data={
            'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': token})
        token = client.get('/api/csrf', base_url=base).json['csrf_token']
        page = client.get('/admin', base_url=base).text.split('id="add-note-form"', 1)[1].split('</form>', 1)[0]
        for key, ids in (('group', [group['id'], other_group['id']]),
                         ('device', [row['device_id'] for row in (first, second, third)])):
            for identifier in ids:
                self.assertIn(f'name="target_{key}_ids" value="{identifier}"', page)
                self.assertNotIn(f'name="target_{key}_ids" value="{identifier}" checked', page)
        self.assertIn('name="audience" value="paired" checked', page)
        fields = dict(csrf_token=token, targets_present='1', targets_explicit='1', display_offset_minutes='480')
        response = client.post('/add', base_url=base, data=dict(
            fields, note_text='Whole group', target_group_ids=group['id'],
            target_device_ids=[first['device_id'], second['device_id']]))
        self.assertEqual(response.status_code, 302)
        response = client.post('/add', base_url=base, data=dict(
            fields, note_text='Only one clock', target_device_ids=[first['device_id']]))
        self.assertEqual(response.status_code, 302)
        response = client.post('/add', base_url=base, data=dict(fields, note_text='No recipient'))
        self.assertEqual(response.status_code, 400)
        response = client.post('/add', base_url=base, data=dict(fields, note_text='No recipient', confirm_no_targets='1'))
        self.assertEqual(response.status_code, 302)
        saved = {row['text']: row.get('targets') for row in clock.load_notes()}
        self.assertEqual(saved['Whole group'], {'group_ids': [group['id']], 'device_ids': []})
        self.assertEqual(saved['No recipient'], {'group_ids': [], 'device_ids': []})
        for display, expected in ((included, ['Whole group', 'Only one clock']),
                                  (excluded, ['Whole group']), (other, [])):
            self.assertEqual([event['text'] for event in self.get(display).json['events']], expected)

    def test_targeted_alarms_are_delivered_only_to_matching_devices(self):
        group_a = self.group('A')
        group_b = self.group('B')
        client_a, _ = self.device(group_a)
        client_b, identity_b = self.device(group_b)
        base = dict(name='alarm', type='alarm', time='07:30', rule={}, enabled=True,
                    skipped_occurrences=[], browser_sound='silent', browser_volume=0, skip_holidays=False)
        clock.save_json(self.root / 'schedules.json', [
            dict(base, id='group-target', targets={'group_ids': [group_a['id']], 'device_ids': []}),
            dict(base, id='device-target', targets={'group_ids': [], 'device_ids': [identity_b['device_id']]}),
            dict(base, id='unassigned'),
        ])
        self.assertEqual(self.get(client_a, 'browser-alarms').json['enabled_ids'], ['group-target'])
        self.assertEqual(self.get(client_b, 'browser-alarms').json['enabled_ids'], ['device-target'])

    def test_week_is_opt_in_and_includes_only_assigned_calendar_days(self):
        client_a, _ = self.device(self.group('Week A', content={'calendar_source_ids': ['a']}))
        client_b, _ = self.device(self.group('Week B', content={'calendar_source_ids': ['b']}))
        settings_file = self.root / 'calendar.json'
        settings = clock.load_json(settings_file, {})
        settings['calendar_targets'] = [dict(source_id='a', uid='second', scope='series', display_window={'mode': 'day'})]
        clock.save_json(settings_file, settings)
        day = self.instant.replace(day=6, hour=10)
        events = [
            clock.calendar_event('a', 'first', 'Private A', day, day + timedelta(days=1), False, self.instant),
            clock.calendar_event('a', 'second', 'Second A', day + timedelta(hours=1), day + timedelta(hours=2),
                                 False, self.instant),
            clock.calendar_event('b', 'first', 'Private B', day, day + timedelta(hours=1), False, self.instant),
        ]
        for source, date in [('a', 2), ('a', 28), ('b', 31)]:
            begins = day.replace(day=date)
            events.append(clock.calendar_event(source, f'outside-week-{date}', 'Outside week',
                                               begins, begins + timedelta(hours=1), False, self.instant))

        def lookup(start, end, source_ids):
            return [event for event in events if event['source_id'] in source_ids
                    and clock.calendar_event_overlaps(event, start, end)]

        with patch.object(clock, 'get_calendar_events', side_effect=lookup):
            normal = self.get(client_a)
            a = self.get(client_a, 'display?week=1', headers={'If-None-Match': normal.headers['ETag']})
            b = self.get(client_b, 'display?week=1')
            month_a = self.get(client_a, 'display?week=1&month=1', headers={'If-None-Match': a.headers['ETag']})
            month_b = self.get(client_b, 'display?month=1')
        self.assertNotIn('calendar_week', normal.json)
        self.assertNotIn('calendar_month', normal.json)
        self.assertNotIn('calendar_month', a.json)
        self.assertNotIn('Second A', normal.get_data(as_text=True))
        self.assertEqual(a.status_code, 200)
        self.assertEqual(len(a.json['calendar_week']), 7)
        self.assertEqual(a.json['calendar_week'][1], {'date': '2026-10-06', 'text': '10:00 Private A', 'count': 2})
        self.assertEqual(a.json['calendar_week'][2], {'date': '2026-10-07', 'text': 'Private A', 'count': 1})
        self.assertEqual(b.json['calendar_week'][1]['text'], '10:00 Private B')
        self.assertNotIn('Private B', a.get_data(as_text=True))
        self.assertNotIn('Private A', b.get_data(as_text=True))
        self.assertEqual(month_a.status_code, 200)
        self.assertEqual(month_a.json['calendar_month'], {'date': '2026-10-01',
                         'mask': sum(1 << (day - 1) for day in (2, 6, 7, 28))})
        self.assertEqual(month_a.json['calendar_week'], a.json['calendar_week'])
        self.assertEqual(month_b.json['calendar_month'], {'date': '2026-10-01', 'mask': (1 << 5) | (1 << 30)})
        self.assertNotIn('Outside week', month_a.get_data(as_text=True))

    def test_management_schedule_device_targets_require_existing_devices(self):
        group = self.group('A')
        _, identity = self.device(group)
        client = clock.app.test_client()
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        client.post('/login', base_url='https://localhost', data={
            'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': token})
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        base = dict(name='targeted alarm', type='alarm', time='07:30', rule={}, enabled=True)
        valid = dict(base, id='targeted',
                     targets={'group_ids': [], 'device_ids': [identity['device_id']]})
        response = client.post('/api/v1/schedules', base_url='https://localhost', json=valid,
                               headers={'X-CSRF-Token': token})
        self.assertEqual(response.status_code, 201, response.text)
        invalid = dict(base, id='invalid-target', targets={'group_ids': [], 'device_ids': ['missing-device']})
        response = client.post('/api/v1/schedules', base_url='https://localhost', json=invalid,
                               headers={'X-CSRF-Token': token})
        self.assertEqual(response.status_code, 400)

    def test_global_windows_use_management_zone_without_widening_group_grants(self):
        settings = clock.load_calendar_settings()
        rule = dict(source_id='a', uid='wanted', scope='occurrence', recurrence_id='',
                    display_window=dict(mode='absolute', start='2026-10-05T09:00', end='2026-10-05T10:00'))
        settings['calendar_targets'] = [rule]
        clock.save_json(self.root / 'calendar.json', settings)
        first = self.group('A', display_overrides={'timezone_offset': -5}, content={'calendar_targets': [
            {key: value for key, value in rule.items() if key != 'display_window'}]})
        second = self.group('B', content={'calendar_targets': [dict(source_id='a', uid='other', scope='series')]})
        a, _ = self.device(first)
        b, _ = self.device(second)
        event = dict(source_id='a', uid='wanted', recurrence_id='', text='Authorized', all_day=False,
                     starts_at=int(self.instant.replace(day=9, hour=9).timestamp() * 1000),
                     ends_at=int(self.instant.replace(day=9, hour=10).timestamp() * 1000))
        self.instant = self.instant.replace(hour=9, minute=30)
        with patch.object(clock, 'get_calendar_events', return_value=[]), \
                patch.object(clock, 'calendar_selected_occurrence', return_value=[event]):
            self.assertEqual([item['text'] for item in self.get(a).json['events']], ['Authorized'])
            self.assertEqual(self.get(b).json['events'], [])
            self.instant = self.instant.replace(hour=10, minute=0)
            self.assertEqual(self.get(a).json['events'], [])

    def test_display_rule_change_during_io_rejects_payload_and_etag(self):
        settings = clock.load_calendar_settings()
        settings['calendar_targets'] = [dict(source_id='a', uid='event', scope='series', display_window={'mode': 'day'})]
        clock.save_json(self.root / 'calendar.json', settings)
        group = self.group('A', content={'calendar_source_ids': ['a']})
        client, _ = self.device(group)
        def change(**kwargs):
            settings['calendar_targets'][0]['display_window'] = dict(mode='relative', before_minutes=60, end='day_end')
            clock.save_json(self.root / 'calendar.json', settings)
            return []
        with patch.object(clock, 'get_calendar_events', side_effect=change):
            response = self.get(client, headers={'If-None-Match': 'old-private-data'})
        self.assertEqual(response.status_code, 409)
        self.assertNotIn('ETag', response.headers)

    def test_item_assignment_requires_management_identity_csrf_and_owner_scope(self):
        group = self.group('Own')
        foreign = self.service().create_group('another-owner', {'name': 'Private foreign group'})
        url = '/api/v1/groups/assignments'
        body = {'item': {'kind': 'manual_note', 'id': 1}, 'group_ids': [group['id']]}
        client = clock.app.test_client()
        self.assertEqual(client.put(url, base_url='https://localhost', json=body).status_code, 401)
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        client.post('/login', base_url='https://localhost', data={
            'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': token})
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        before = (self.root / 'device-access.json').read_bytes()
        self.assertEqual(client.put(url, base_url='https://localhost', json=body).status_code, 403)
        self.assertEqual(client.put(url, base_url='https://localhost', json=body,
                                   headers={'X-CSRF-Token': token, 'Origin': 'https://other.invalid'}).status_code, 403)
        self.assertEqual(client.put(url, base_url='https://localhost', json=dict(body, group_ids=[foreign['id']]),
                                   headers={'X-CSRF-Token': token}).status_code, 404)
        self.assertEqual((self.root / 'device-access.json').read_bytes(), before)
        result = client.put(url, base_url='https://localhost', json=body, headers={'X-CSRF-Token': token})
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(result.json['assignment']['group_ids'], [group['id']])
        self.assertNotIn(foreign['id'], client.get(url, base_url='https://localhost').text)

    def test_calendar_assignment_rechecks_etag_scope_without_changing_linked_alarms(self):
        from webclock.services.schedule_service import validate_schedule
        linked = validate_schedule(dict(self.schedules[0], calendar_link={'source_ids': ['a'], 'mode': 'event', 'offset_minutes': 0}))
        clock.save_json(self.root / 'schedules.json', [linked])
        group = self.group('A', content={'calendar_source_ids': ['a'], 'schedule_ids': ['a']})
        other = self.group('B', content={'calendar_source_ids': ['a']})
        client, _ = self.device(group)
        target = dict(source_id='a', uid='weekly', scope='occurrence', recurrence_id='original')
        stamp = int(self.instant.replace(hour=9).timestamp() * 1000)
        events = [dict(source_id='a', uid=uid, recurrence_id='original', text=uid, time='09:00',
                       starts_at=stamp + offset, ends_at=stamp + offset + 60000, all_day=False, recurring=True)
                  for uid, offset in [('weekly', 0), ('unrelated', 3600000)]]
        with patch.object(clock, 'get_calendar_events', return_value=events):
            initial = self.get(client)
            self.assertEqual(len(initial.json['events']), 2)
            self.service().set_assignments(self.owner, {'item': {'kind': 'calendar', 'target': target}, 'group_ids': [other['id']]})
            changed = self.get(client, headers={'If-None-Match': initial.headers['ETag']})
            self.assertEqual(changed.status_code, 200)
            self.assertEqual([row['text'] for row in changed.json['events']], ['unrelated'])
            self.assertNotEqual(changed.headers['ETag'], initial.headers['ETag'])
            self.assertEqual(self.get(client, 'browser-alarms').json['alarms'][0]['starts_at'], stamp)
        def revoke_during_io(**kwargs):
            self.service().set_assignments(self.owner, {'item': {'kind': 'calendar', 'target': dict(target, uid='unrelated')},
                                                       'group_ids': [other['id']]})
            return events
        with patch.object(clock, 'get_calendar_events', side_effect=revoke_during_io):
            denied = self.get(client, headers={'If-None-Match': changed.headers['ETag']})
        self.assertEqual(denied.status_code, 409)
        self.assertNotIn('ETag', denied.headers)
        self.assertNotIn('unrelated', denied.text)

    def test_two_groups_filter_on_server_and_empty_means_empty(self):
        first = self.group('A', display_overrides={'brightness': 0, 'language': 'ja'},
                           content={'calendar_source_ids': ['a'], 'manual_note_ids': [1], 'schedule_ids': ['a']})
        second = self.group('B', content={'calendar_source_ids': ['b'], 'manual_note_ids': [2], 'schedule_ids': ['b']})
        a, identity = self.device(first)
        b, _ = self.device(second)
        queries = []

        def events(start, end, source_ids):
            queries.append(source_ids)
            return [dict(source_id=key, uid=key, text='calendar-' + key, time='09:00', starts_at=0) for key in source_ids]

        with patch.object(clock, 'get_calendar_events', side_effect=events):
            for client, suffix in ((a, 'a'), (b, 'b')):
                response = self.get(client)
                self.assertEqual(response.status_code, 200, response.text)
                self.assertEqual({row['text'] for row in response.json['events']}, {'calendar-' + suffix, 'note-' + suffix})
                self.assertEqual(self.get(client, 'browser-alarms').json['enabled_ids'], [suffix])
                self.assertNotIn('PRIVATE-', response.text)
                self.assertNotIn('Access-Control-Allow-Origin', response.headers)
            self.assertEqual(queries, [['a'], ['b']])
            self.assertEqual(self.get(a).json['settings']['brightness'], 0)
            self.assertEqual(self.get(a).json['identity'], identity)
            self.service().update_group(self.owner, first['id'], {'content': {
                'calendar_source_ids': [], 'manual_note_ids': [], 'schedule_ids': []}})
            queries.clear()
            payload = self.get(a).json
            self.assertEqual(payload['events'], [])
            self.assertIsNone(payload['next_event'])
            self.assertEqual(self.get(a, 'browser-alarms').json['alarms'], [])
            self.assertEqual(queries, [])

    def test_etags_cover_identity_effective_settings_and_content_not_heartbeats(self):
        group = self.group('A', content={'manual_note_ids': [1]})
        a, identity = self.device(group)
        b, _ = self.device(group)
        first = self.get(a)
        etag = first.headers['ETag']
        cached = self.get(a, headers={'If-None-Match': etag})
        self.assertEqual(cached.status_code, 304)
        self.assertEqual(cached.headers['X-WebClock-Identity-Revision'], identity['identity_revision'])
        self.assertEqual(int(cached.headers['X-WebClock-Lease-Expires-At']) - int(cached.headers['X-WebClock-Server-Timestamp']), 300000)
        self.assertEqual(self.get(b, headers={'If-None-Match': etag}).status_code, 200)
        self.service().update_group(self.owner, group['id'], {'name': 'Renamed'})
        self.assertEqual(self.get(a).headers['ETag'], etag)
        clock.device_service().register({'id': identity['device_id'], 'name': 'Observed name'})
        self.assertEqual(self.get(a).headers['ETag'], etag)
        clock.display_settings['brightness'] = 31
        changed = self.get(a)
        self.assertNotEqual(changed.json['config_revision'], first.json['config_revision'])
        clock.save_json(self.root / 'manual_notes.json', [dict(id=1, text='changed', due_date='')])
        self.assertNotEqual(self.get(a).json['schedule_revision'], first.json['schedule_revision'])
        self.service().update_group(self.owner, group['id'], {'enabled': False})
        denied = self.get(a, headers={'If-None-Match': etag})
        self.assertEqual(denied.status_code, 403)
        self.assertNotIn('ETag', denied.headers)

    def test_linked_alarm_dependency_is_independent_from_display_selection(self):
        linked = dict(self.schedules[0], calendar_link={'source_ids': ['a'], 'mode': 'event', 'offset_minutes': 0})
        from webclock.services.schedule_service import validate_schedule
        linked = validate_schedule(linked)
        clock.save_json(self.root / 'schedules.json', [linked])
        group = self.group('A', content={'schedule_ids': ['a'], 'calendar_targets': [
            dict(source_id='a', uid='display-only', scope='occurrence', recurrence_id='')]})
        client, _ = self.device(group)
        stamp = int(self.instant.replace(hour=9).timestamp() * 1000)

        def events(start, end, source_ids):
            self.assertEqual(source_ids, ['a'])
            return [dict(source_id='a', uid='event', text='Private linked event', starts_at=stamp,
                         ends_at=stamp, all_day=False, recurring=False, recurrence_id='')]

        with patch.object(clock, 'get_calendar_events', side_effect=events):
            payload = self.get(client).json
            self.assertEqual(payload['events'], [])
            self.assertEqual(len(self.get(client, 'browser-alarms').json['alarms']), 1)
            clock.save_json(self.root / 'calendar.json', {'sources': [], 'local_display_enabled': True})
            self.assertEqual(self.get(client, 'browser-alarms').json['alarms'], [])
            self.assertIsNone(self.get(client).json['next_event'])

    def test_display_timezone_does_not_change_alarm_timezone(self):
        self.schedules[0]['calendar_link'] = None
        clock.save_json(self.root / 'schedules.json', self.schedules)
        group = self.group('A', display_overrides={'timezone_offset': -5}, content={'schedule_ids': ['a']})
        client, _ = self.device(group)
        payload = self.get(client, 'browser-alarms').json
        self.assertEqual(payload['alarms'][0]['starts_at'], int(self.instant.replace(hour=7, minute=30).timestamp() * 1000))
        self.assertEqual(self.get(client).json['settings']['timezone_offset'], -5)

    def test_scope_change_during_calendar_io_rejects_old_result(self):
        group = self.group('A', content={'calendar_source_ids': ['a']})
        client, _ = self.device(group)

        def change(**kwargs):
            self.service().update_group(self.owner, group['id'], {'content': {'calendar_source_ids': []}})
            return [dict(text='must not escape', time='', starts_at=0)]

        with patch.object(clock, 'get_calendar_events', side_effect=change):
            response = self.get(client)
            self.assertEqual(response.status_code, 409)
            self.assertNotIn('must not escape', response.text)

    def test_calendar_target_filter_uses_source_uid_and_recurrence_not_labels(self):
        once = dict(source_id='a', uid='weekly', scope='occurrence', recurrence_id='original-slot', title='Old title')
        group = self.group('Selective', content={'calendar_targets': [once]})
        client, _ = self.device(group)
        def event(source, uid, slot, text, hour):
            return dict(source_id=source, uid=uid, recurrence_id=slot, text=text, time=str(hour) + ':00',
                        starts_at=int(self.instant.replace(hour=hour).timestamp() * 1000))
        rows = [event('a', 'other', '', 'Old title', 7), event('b', 'weekly', 'original-slot', 'Other source', 8),
                event('a', 'weekly', 'original-slot', 'Moved and renamed', 11),
                event('a', 'weekly', 'next-slot', 'Next weekly', 12)]
        with patch.object(clock, 'get_calendar_events', return_value=rows) as lookup:
            first = self.get(client)
            self.assertEqual(first.status_code, 200, first.text)
            self.assertEqual([row['text'] for row in first.json['events']], ['Moved and renamed'])
            self.assertEqual(first.json['next_event']['text'], 'Moved and renamed')
            self.assertNotIn('Other source', first.text)
            self.assertNotIn('Old title', first.text)
            self.assertEqual(lookup.call_args.kwargs['source_ids'], ['a'])
            self.service().update_group(self.owner, group['id'], {'content': {'calendar_targets': [dict(once, scope='series')]}})
            series = self.get(client, headers={'If-None-Match': first.headers['ETag']})
            self.assertEqual(series.status_code, 200)
            self.assertEqual([row['text'] for row in series.json['events']], ['Moved and renamed', 'Next weekly'])
            self.assertNotEqual(series.headers['ETag'], first.headers['ETag'])
            self.service().update_group(self.owner, group['id'], {'content': {
                'calendar_source_ids': ['b'], 'calendar_targets': [once]}})
            union = self.get(client)
            self.assertEqual({row['text'] for row in union.json['events']}, {'Other source', 'Moved and renamed'})
            self.assertEqual(lookup.call_args.kwargs['source_ids'], ['a', 'b'])
        # A cancelled/missing target never falls back to another event with the same label.
        with patch.object(clock, 'get_calendar_events', return_value=rows[:1]):
            payload = self.get(client).json
            self.assertEqual(payload['events'], [])
            self.assertIsNone(payload['next_event'])

    def test_real_feed_target_survives_move_and_rename_then_cancellation_hides_it(self):
        class FrozenDateTime(datetime):
            @classmethod
            def now(cls, zone=None):
                return cls(2026, 10, 5, 6, tzinfo=clock.TAIPEI).astimezone(zone)
        target = dict(source_id='a', uid='weekly', scope='occurrence',
                      recurrence_id='2026-10-05T02:00:00+00:00', title='Same label')
        group = self.group('Real feed', content={'calendar_targets': [target]})
        client, _ = self.device(group)
        master = 'BEGIN:VEVENT\nUID:weekly\nDTSTART:20261005T020000Z\nRRULE:FREQ=WEEKLY;COUNT=3\nSUMMARY:Same label\nEND:VEVENT\n'
        other = 'BEGIN:VEVENT\nUID:other\nDTSTART:20261005T010000Z\nSUMMARY:Same label\nEND:VEVENT\n'
        moved = 'BEGIN:VEVENT\nUID:weekly\nRECURRENCE-ID:20261005T020000Z\nDTSTART:20261005T030000Z\nSUMMARY:Moved title\nEND:VEVENT\n'
        cancelled = 'BEGIN:VEVENT\nUID:weekly\nRECURRENCE-ID:20261005T020000Z\nSTATUS:CANCELLED\nEND:VEVENT\n'
        for override, expected in ((moved, ['Moved title']), (cancelled, [])):
            content = ('BEGIN:VCALENDAR\nVERSION:2.0\n' + master + other + override + 'END:VCALENDAR\n').replace('\n', '\r\n').encode()
            with patch.object(clock, 'datetime', FrozenDateTime), patch.object(clock, 'calendar_feed_cache', {}), \
                    patch.object(clock.requests, 'get', return_value=SimpleNamespace(content=content, raise_for_status=lambda: None)):
                response = self.get(client)
            self.assertEqual(response.status_code, 200, response.text)
            self.assertEqual([row['text'] for row in response.json['events']], expected)
            if not expected:
                self.assertIsNone(response.json['next_event'])

    def test_target_source_deletion_during_io_rejects_old_etag_and_payload(self):
        target = dict(source_id='a', uid='weekly', scope='series')
        group = self.group('A', content={'calendar_targets': [target]})
        client, _ = self.device(group)
        row = dict(source_id='a', uid='weekly', text='private old event', time='', starts_at=0)
        with patch.object(clock, 'get_calendar_events', return_value=[row]):
            first = self.get(client)
        def remove(**kwargs):
            clock.save_json(self.root / 'calendar.json', {'sources': [], 'local_display_enabled': False})
            return [row]
        with patch.object(clock, 'get_calendar_events', side_effect=remove):
            response = self.get(client, headers={'If-None-Match': first.headers['ETag']})
        self.assertEqual(response.status_code, 409)
        self.assertNotIn('ETag', response.headers)
        self.assertNotIn(row['text'], response.text)

    def test_management_language_changes_session_only(self):
        client = clock.app.test_client()
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        client.post('/login', base_url='https://localhost', data={
            'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': token})
        token = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        before = dict(clock.display_settings)
        result = client.post('/api/management/language', base_url='https://localhost', json={'language': 'ja'},
                             headers={'X-CSRF-Token': token})
        self.assertEqual(result.status_code, 200)
        self.assertEqual(clock.display_settings, before)
        for invalid in ([], {}, None, True, 'zh-CN'):
            response = client.post('/api/management/language', base_url='https://localhost', json={'language': invalid},
                                   headers={'X-CSRF-Token': token})
            self.assertEqual(response.status_code, 400)
        self.assertIn('lang="ja"', client.get('/schedules', base_url='https://localhost').text)
        self.assertIn('var currentLanguage = "zh-TW";', client.get('/', base_url='https://localhost').text)

    def test_source_removed_during_io_cannot_return_old_events_or_304(self):
        group = self.group('A', content={'calendar_source_ids': ['a']})
        client, _ = self.device(group)
        event = dict(text='old source', time='', starts_at=0)
        with patch.object(clock, 'get_calendar_events', return_value=[event]):
            etag = self.get(client).headers['ETag']

        def remove(**kwargs):
            clock.save_json(self.root / 'calendar.json', {'sources': [], 'local_display_enabled': True})
            return [event]

        with patch.object(clock, 'get_calendar_events', side_effect=remove):
            response = self.get(client, headers={'If-None-Match': etag})
            self.assertEqual(response.status_code, 409)
            self.assertNotIn('ETag', response.headers)
            self.assertNotIn('old source', response.text)

    def test_managed_display_exposes_display_revision_and_style_updates_without_scope_jump(self):
        group = self.group('Styled room', display_overrides={'clock_style': 'flip', 'clock_theme': 'light'})
        client, _ = self.device(group)
        first = self.get(client)
        self.assertEqual(first.status_code, 200)
        self.assertEqual(first.headers['Cache-Control'], 'private, no-cache')
        self.assertEqual(first.headers['X-WebClock-Display-Revision'], clock.display_asset_revision())
        self.assertEqual(first.json['settings']['clock_style'], 'flip')
        self.assertEqual(first.json['settings']['clock_theme'], 'light')

        unchanged = self.get(client, headers={'If-None-Match': first.headers['ETag']})
        self.assertEqual(unchanged.status_code, 304)
        self.assertEqual(unchanged.headers['Cache-Control'], 'private, no-cache')
        self.assertEqual(unchanged.headers['X-WebClock-Display-Revision'], clock.display_asset_revision())

        self.service().update_group(self.owner, group['id'], {
            'display_overrides': {'clock_style': 'segment', 'clock_theme': 'dark'},
        })
        updated = self.get(client, headers={'If-None-Match': first.headers['ETag']})
        self.assertEqual(updated.status_code, 200)
        self.assertEqual(updated.json['settings']['clock_style'], 'segment')
        self.assertEqual(updated.json['settings']['clock_theme'], 'dark')


if __name__ == '__main__':
    unittest.main()
