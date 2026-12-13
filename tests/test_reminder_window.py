import json
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest.mock import patch

import app as clock


class ReminderWindowTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / 'manual_notes.json'
        settings_patch = patch.object(clock, 'SETTINGS_FILE', str(self.path.with_name('settings.json')))
        settings_patch.start()
        self.addCleanup(settings_patch.stop)
        notes_patch = patch.object(clock, 'NOTES_FILE', str(self.path))
        notes_patch.start()
        self.addCleanup(notes_patch.stop)
        calendar_patch = patch.object(clock, 'get_calendar_events', return_value=[])
        calendar_patch.start()
        self.addCleanup(calendar_patch.stop)
        self.client = clock.app.test_client()
        self.client.environ_base['HTTP_X_CSRF_TOKEN'] = self.client.get('/api/csrf').json['csrf_token']

    def note_version(self, note_id):
        dialog = self.client.get('/admin').text.split(f'id="edit-note-{note_id}"', 1)[1]
        return dialog.split('name="note_revision" value="', 1)[1].split('"', 1)[0]

    def test_pre_upgrade_recipient_form_cannot_widen_a_selection(self):
        targets = dict(device_ids=[], group_ids=['one'])
        clock.save_note('limited', '', targets=targets)
        for old in (dict(targets_present='1', target_group_ids=['one', 'two']),
                    dict(announcement='1', announcement_group_ids=['one', 'two']),
                    dict(targets_present='1', confirm_no_targets='1')):
            self.assertEqual(self.client.post('/schedule/1', data=old).status_code, 409)
            self.assertEqual(clock.load_notes()[0]['targets'], targets)

    def test_stale_form_cannot_republish_or_resume_a_changed_memo(self):
        clock.save_note('notice', '', audience='public')
        version = self.note_version(1)
        response = self.client.post('/schedule/1', data=dict(note_text='private', audience='paired', note_revision=version))
        self.assertEqual(response.status_code, 302)
        for values in ({}, dict(note_revision=version)):
            stale = self.client.post('/schedule/1', data=dict(note_text='stale', audience='public', **values))
            self.assertEqual(stale.status_code, 409)
            dialog = stale.text.split('id="edit-note-1"', 1)[1].split('</form>', 1)[0]
            self.assertIn('data-i18n="note_changed"', dialog)
            self.assertIn('readonly value="stale"', dialog)
            self.assertRegex(dialog, r'name="note_text"[^>]*value="private"')
            self.assertIn('name="audience" value="paired" checked', dialog)
            self.assertNotIn('name="audience" value="public" checked', dialog)
        self.assertEqual(self.client.get('/api/time?memos=1').json['public_memos'], [])
        self.assertEqual(clock.load_notes()[0]['text'], 'private')
        current = dict(note_revision=self.note_version(1))
        self.assertEqual(self.client.post('/toggle/1', data=current).status_code, 302)
        self.assertEqual(self.client.post('/toggle/1', data=current).status_code, 409)
        self.assertFalse(clock.load_notes()[0]['enabled'])

    def visible(self, local_time):
        now = datetime.fromisoformat(local_time).replace(tzinfo=timezone(timedelta(hours=8)))
        with patch.object(clock, 'get_local_now', return_value=now):
            response = self.client.get('/api/status')
        self.assertEqual(response.status_code, 200)
        return response.json['events']

    def test_successful_note_actions_open_current_list(self):
        for method, route, data in [
            ('POST', '/add', {'note_text': 'reminder'}),
            ('POST', '/schedule/1', {'note_text': 'edited'}),
            ('POST', '/toggle/1', {}),
            ('POST', '/delete/1', {}),
        ]:
            with self.subTest(route=route):
                response = self.client.open(route, method=method, data=data)
                self.assertEqual(response.status_code, 302)
                self.assertEqual(response.headers['Location'], '/admin#calendar-list')
        self.assertEqual(clock.load_notes(), [])

    def test_new_form_defaults_to_the_server_time_and_all_paired_devices(self):
        device = dict(id='living-room', name='Living room', group_id='home', group_name='Home',
                      online=True, enabled=True, group_enabled=True, rejoin_required=False)
        devices = [device, dict(device, id='offline', online=False), dict(device, id='paused', enabled=False),
                   dict(device, id='inactive-group', group_enabled=False), dict(device, id='unpaired', rejoin_required=True)]
        now = datetime.fromisoformat('2026-12-31T23:35:48+08:00')
        with patch.object(clock, 'get_local_now', return_value=now), \
             patch.object(clock.DeviceAccessService, 'list_devices', return_value=devices):
            page = self.client.get('/admin')
            self.assertEqual(page.status_code, 200)
            form = page.text.split('id="add-note-form"', 1)[1].split('</form>', 1)[0]
            for name, value in (('note_date', '2026-12-31'), ('note_time', '23:35'),
                                ('display_start', '2026-12-31T23:35'), ('display_end', '2027-01-01T00:00')):
                self.assertRegex(form, rf'name="{name}"[^>]*value="{value}"')
            self.assertIn('name="audience" value="paired" checked', form)
            self.assertIn('name="audience" value="public"', form)
            self.assertIn('data-memo-recipients hidden disabled', form)
            for identifier in ('living-room', 'offline', 'paused', 'inactive-group'):
                self.assertIn(f'name="target_device_ids" value="{identifier}"', form)
                self.assertNotRegex(form, rf'name="target_device_ids" value="{identifier}"\s+checked')
            self.assertNotIn('name="target_device_ids" value="unpaired"', form)

            error = self.client.post('/add', data={'note_text': 'draft', 'note_date': '2026-07-09',
                                                 'display_start': 'invalid', 'targets_present': '1'})
            self.assertEqual(error.status_code, 400)
            draft = error.text.split('id="add-note-form"', 1)[1].split('</form>', 1)[0]
            self.assertRegex(draft, r'name="note_date"[^>]*value="2026-07-09"')
            self.assertNotRegex(draft, r'name="target_device_ids" value="living-room"\s+checked')

    def test_existing_memos_preserve_delivery_and_drafts_when_edited(self):
        clock.save_note('legacy', '')
        clock.save_note('paired', '', audience='paired')
        clock.save_note('public', '', audience='public')
        clock.save_note('nobody', '', targets=dict(group_ids=[], device_ids=[]))
        page = self.client.get('/admin').text
        for key, name in enumerate(('legacy', 'paired', 'public', 'selected'), 1):
            form = page.split(f'id="edit-note-{key}"', 1)[1].split('</form>', 1)[0]
            self.assertIn(f'name="audience" value="{name}" checked', form)
            self.assertEqual('value="legacy"' in form, name == 'legacy')
            self.assertIn(f'data-memo-audience="{name}"', page)
        self.assertEqual(self.client.post('/schedule/1', data=dict(note_text='keep', audience='legacy',
                                                                 note_revision=self.note_version(1))).status_code, 302)
        self.assertNotIn('targets', clock.load_notes()[0])
        failed = self.client.post('/schedule/2', data=dict(note_text='draft', audience='public',
                                                           note_revision=self.note_version(2), display_start='bad'))
        self.assertEqual(failed.status_code, 400)
        draft = failed.text.split('id="edit-note-2"', 1)[1].split('</form>', 1)[0]
        self.assertIn('name="audience" value="public" checked', draft)
        self.assertEqual(clock.load_notes()[1]['audience'], 'paired')

    def test_retired_announcements_are_ignored(self):
        clock.save_json(self.path, [
            dict(id=1, text='retired notice', due_date='',
                 announcement_targets={'group_ids': [], 'device_ids': []},
                 expires_at='2026-09-10T10:00:00+08:00'),
            dict(id=2, text='kept reminder', due_date='')])
        self.assertEqual([note['text'] for note in clock.load_notes()], ['kept reminder'])
        self.assertNotIn('announcement_targets', self.path.read_text())
        self.assertNotIn('announcements', self.client.get('/api/status').json)
        self.assertNotIn(b'retired notice', self.client.get('/admin').data)

    def test_web_form_requires_confirmation_and_anchors_the_display_window(self):
        fields = dict(note_text='cross-zone reminder', display_offset_minutes='480', targets_present='1',
                      display_start='2026-09-10T23:35', display_end='2026-09-11T00:00')
        response = self.client.post('/add', data=fields)
        self.assertEqual(response.status_code, 400)
        self.assertIn('role="alert" data-i18n="note_confirm_no_targets"', response.text)
        self.assertEqual(clock.load_notes(), [])

        response = self.client.post('/add', data=dict(fields, confirm_no_targets='1'))
        self.assertEqual(response.status_code, 302)
        note, = clock.load_notes()
        self.assertEqual(note['display_offset_minutes'], 480)
        before = datetime.fromisoformat('2026-09-10T10:34-05:00')
        during = datetime.fromisoformat('2026-09-10T10:35-05:00')
        after = datetime.fromisoformat('2026-09-10T11:00-05:00')
        self.assertEqual(clock.next_note_time(note, before), during)
        self.assertFalse(clock.note_visible(note, before))
        self.assertTrue(clock.note_visible(note, during))
        self.assertFalse(clock.note_visible(note, after))

        failure = self.client.post('/schedule/1', data=dict(fields, note_revision=self.note_version(1), display_end=''))
        self.assertEqual(failure.status_code, 400)
        dialog = failure.text.split('id="edit-note-1"', 1)[1].split('</dialog>', 1)[0]
        self.assertIn('role="alert" data-i18n="window_error"', dialog)

    def test_cross_day_boundaries_and_storage(self):
        response = self.client.post('/add', data={
            'note_text': 'meeting', 'note_date': '2026-09-12', 'note_time': '10:00',
            'display_start': '2026-09-10T09:00', 'display_end': '2026-09-12T18:00',
        })
        self.assertEqual(response.status_code, 302)
        self.assertEqual(json.loads(self.path.read_text())[0]['display_end'], '2026-09-12T18:00')
        for moment, expected in [
            ('2026-09-10T08:59:59', []),
            ('2026-09-10T09:00:00', [{'text': 'meeting', 'time': '10:00'}]),
            ('2026-09-11T00:00:00', [{'text': 'meeting', 'time': '10:00'}]),
            ('2026-09-12T17:59:59', [{'text': 'meeting', 'time': '10:00'}]),
            ('2026-09-12T18:00:00', []),
        ]:
            with self.subTest(moment=moment):
                self.assertEqual(self.visible(moment), expected)
        self.assertEqual(len(clock.load_notes()), 1)

    def test_legacy_notes_and_clear_window(self):
        self.path.write_text(json.dumps([
            {'id': 1, 'text': 'always'},
            {'id': 2, 'text': 'today', 'due_date': '2026-09-10 18:00'},
            {'id': 3, 'text': 'tomorrow', 'due_date': '2026-09-11'},
        ]))
        self.assertEqual(self.visible('2026-09-10T08:00'), [
            {'text': 'today', 'time': '18:00'}, {'text': 'always', 'time': ''},
        ])
        self.assertEqual(self.client.post('/schedule/1', data={
            'display_start': '2026-09-11T09:00', 'display_end': '2026-09-11T10:00',
        }).status_code, 302)
        self.assertEqual(self.visible('2026-09-10T08:00'), [{'text': 'today', 'time': '18:00'}])
        self.assertEqual(self.client.post('/schedule/1', data={}).status_code, 302)
        self.assertEqual(len(self.visible('2026-09-10T08:00')), 2)
        self.assertEqual(self.client.post('/schedule/999', data={}).status_code, 404)
        self.assertEqual(len(clock.load_notes()), 3)

    def test_editing_the_text_preserves_the_legacy_window_timezone(self):
        start, end = '2026-09-10T09:00', '2026-09-10T10:00'
        clock.save_note('legacy', '', start, end)
        fields = dict(note_text='edited', display_start=start, display_end=end,
                      display_offset_minutes='480', confirm_no_targets='1')
        self.assertEqual(self.client.post('/schedule/1', data=fields).status_code, 302)
        self.assertNotIn('display_offset_minutes', clock.load_notes()[0])
        self.assertEqual(self.client.post('/schedule/1', data=dict(fields, display_end='2026-09-10T11:00')).status_code, 302)
        self.assertEqual(clock.load_notes()[0]['display_offset_minutes'], 480)

    def test_invalid_windows_preserve_data_and_draft(self):
        clock.save_note('existing', '')
        original = self.path.read_bytes()
        for start, end in [
            ('2026-09-10T09:00', ''), ('', '2026-09-10T10:00'),
            ('2026-09-10T09:00', '2026-09-10T09:00'),
            ('2026-09-10T10:00', '2026-09-10T09:00'),
            ('2026-02-30T09:00', '2026-09-10T10:00'),
            ('garbage', '2026-09-10T10:00'),
            ('2026-09-10T09:00+08:00', '2026-09-10T10:00'),
        ]:
            for route in ('/add', '/schedule/1'):
                with self.subTest(start=start, end=end, route=route):
                    response = self.client.post(route, data={
                        'note_text': 'draft kept', 'display_start': start, 'display_end': end,
                    })
                    self.assertEqual(response.status_code, 400)
                    self.assertIn(b'role="alert"', response.data)
                    if route == '/add':
                        self.assertIn(b'value="draft kept"', response.data)
                    self.assertEqual(self.path.read_bytes(), original)

    def test_configured_timezone_and_bad_stored_window(self):
        clock.save_note('morning', '', '2026-09-10T09:00', '2026-09-10T10:00')
        clock.save_note('invalid', '', 'invalid', '2026-09-10T10:00')
        instant = datetime(2026, 9, 10, 1, 30, tzinfo=timezone.utc)
        with patch.object(clock, 'datetime') as mocked_datetime:
            mocked_datetime.now.side_effect = lambda tz: instant.astimezone(tz)
            mocked_datetime.strptime = datetime.strptime
            with patch.dict(clock.display_settings, timezone_offset=8):
                self.assertEqual(self.client.get('/api/status').json['events'], [
                    {'text': 'morning', 'time': ''},
                ])
            with patch.dict(clock.display_settings, timezone_offset=0):
                self.assertEqual(self.client.get('/api/status').json['events'], [])

    def test_legacy_post_and_all_admin_languages(self):
        self.assertEqual(self.client.post('/add', data={'note_text': 'old client'}).status_code, 302)
        self.assertEqual(self.visible('2026-09-10T09:00'), [{'text': 'old client', 'time': ''}])
        for language in clock.SUPPORTED_LANGUAGES:
            with patch.dict(clock.display_settings, language=language):
                response = self.client.get('/admin')
                self.assertEqual(response.status_code, 200)
                for key in ('date_optional', 'note_datetime_hint', 'note_display_window', 'note_display_window_hint'):
                    self.assertIn(clock.UI_TRANSLATIONS[language][key].encode(), response.data)

    def test_daily_windows_including_overnight(self):
        response = self.client.post('/add', data={
            'note_text': 'daily', 'note_date': '2026-01-01',
            'display_mode': 'daily', 'display_start': '09:00', 'display_end': '18:00',
        })
        self.assertEqual(response.status_code, 302)
        for moment, shown in [
            ('2026-09-10T08:59:59', False), ('2026-09-10T09:00', True),
            ('2026-09-10T17:59:59', True), ('2026-09-10T18:00', False),
            ('2026-09-11T09:00', True),
        ]:
            with self.subTest(moment=moment):
                self.assertEqual(bool(self.visible(moment)), shown)
        self.assertEqual(self.client.post('/schedule/1', data={
            'display_mode': 'daily', 'display_start': '22:00', 'display_end': '06:00',
        }).status_code, 302)
        for moment, shown in [
            ('2026-09-10T21:59:59', False), ('2026-09-10T22:00', True),
            ('2026-09-11T00:00', True), ('2026-09-11T05:59:59', True),
            ('2026-09-11T06:00', False), ('2026-09-11T12:00', False),
        ]:
            with self.subTest(moment=moment):
                self.assertEqual(bool(self.visible(moment)), shown)
        page = self.client.get('/admin').data
        self.assertIn(b'type="time" name="display_start" value="22:00"', page)

    def test_reminder_targets_are_validated_deduplicated_and_saved(self):
        targets = {'group_ids': ['group-b', 'group-a'], 'device_ids': ['device-1']}
        note = clock.validate_note(dict(text='targeted', targets=targets))
        self.assertEqual(note['targets'], {'group_ids': ['group-a', 'group-b'], 'device_ids': ['device-1']})
        with self.assertRaises(ValueError):
            clock.validate_note(dict(text='targeted', targets=targets, expires_at='2026-09-10T10:00+08:00'))
        with self.assertRaises(ValueError):
            clock.validate_note(dict(text='targeted', targets=targets,
                                     announcement_targets={'group_ids': [], 'device_ids': []}))
        with patch.object(clock, 'validate_note_ownership'):
            with clock.app.test_request_context('/add', method='POST', data={
                    'note_text': 'targeted', 'targets_present': '1',
                    'target_group_ids': ['group-a'], 'target_device_ids': ['device-1']}):
                saved = clock.note_from_form()
        self.assertNotIn('announcement_targets', saved)
        self.assertEqual(saved['targets'], {'group_ids': ['group-a'], 'device_ids': ['device-1']})

    def test_broadcast_windows_hide_inactive_text_and_ignore_calendar_selection(self):
        clock.save_json(self.path.parent / 'calendar.json', dict(local_display_enabled=False, sources=[]))
        for scope in ('public', 'paired'):
            data = dict(note_text=scope, audience=scope, display_mode='daily', display_start='22:00',
                        display_end='06:00', weekdays_present='1', weekdays='3', display_offset_minutes='480')
            self.assertEqual(self.client.post('/add', data=data).status_code, 302)
        self.assertEqual(self.visible('2026-09-10T22:00'), [dict(text='public', time='')])
        self.assertEqual(self.visible('2026-09-11T05:59'), [dict(text='public', time='')])
        for time in ('2026-09-10T21:59', '2026-09-11T06:00', '2026-09-11T23:59'):
            self.assertEqual(self.visible(time), [])
        clock.save_note('legacy', '')
        self.assertNotIn('legacy', self.client.get('/api/time?memos=1').text)
        backup = self.client.get('/api/backup').json
        self.assertEqual(self.client.post('/api/backup', json=backup).status_code, 200)
        self.assertEqual(self.visible('2026-09-10T22:00'), [dict(text='public', time='')])
        self.assertEqual(self.client.post('/delete/1').status_code, 302)
        self.assertEqual(self.visible('2026-09-10T22:00'), [])

    def test_audience_cannot_be_implied_or_combined_with_private_targets(self):
        for form in [dict(audience='unknown'), dict(audience=['paired', 'public']),
                     dict(audience='selected'), dict(audience='legacy'), dict(audience='public', target_device_ids='A')]:
            self.assertEqual(self.client.post('/add', data=dict(note_text='bad', **form)).status_code, 400)
        with self.assertRaises(ValueError):
            clock.validate_note(dict(text='bad', audience='public', targets=dict(device_ids=['A'], group_ids=[])))
        with self.assertRaises(ValueError):
            clock.validate_note(dict(text='bad', audience='public'))
        self.assertEqual(self.client.post('/add', data=dict(note_text='public', audience='public')).status_code, 302)
        self.assertEqual(self.client.post('/schedule/1', data=dict(note_text='stale edit')).status_code, 400)
        self.assertEqual(self.client.get('/api/time?memos=1').json['public_memos'], [dict(text='public', time='')])
        self.assertEqual(self.client.post('/schedule/1', data=dict(audience='selected', confirm_no_targets='1',
                                                                  note_revision=self.note_version(1), note_text='empty')).status_code, 302)
        self.assertEqual(self.client.get('/api/time?memos=1').json['public_memos'], [])
        self.assertNotIn('audience', clock.load_notes()[0])

    def test_invalid_daily_windows_and_mode(self):
        clock.save_note('existing', '')
        original = self.path.read_bytes()
        for start, end in [('09:00', ''), ('', '18:00'), ('09:00', '09:00'),
                           ('24:00', '06:00'), ('9:00', '18:00'),
                           ('2026-09-10T09:00', '18:00')]:
            response = self.client.post('/schedule/1', data={
                'display_mode': 'daily', 'display_start': start, 'display_end': end,
            })
            self.assertEqual(response.status_code, 400)
            self.assertEqual(self.path.read_bytes(), original)
        self.assertEqual(self.client.post('/schedule/1', data={
            'display_mode': 'unknown',
        }).status_code, 400)
        self.assertEqual(self.path.read_bytes(), original)


if __name__ == '__main__':
    unittest.main()
