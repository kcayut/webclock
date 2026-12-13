"""A/B round trips exercise real HTTP scopes, cold backups and device credentials."""
from copy import deepcopy
from pathlib import Path
from unittest.mock import patch
import os
import tempfile
import unittest

import app as clock
from webclock.services.auth_service import AuthService
from webclock.services.storage import save_json, load_json
from webclock.services.device_access_service import _RATE_WINDOWS


PASSWORD = 'administrator test password'
MEMBER_PASSWORD = 'member private password'


class ModeSpacesTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        self.root = self.folder / 'state'
        self.auth = AuthService(self.root / 'auth.json')
        self.auth.setup('admin', PASSWORD, enable_managed=True)
        self.a = self.auth.owner_id()
        self.b = self.auth.create_account('member', MEMBER_PASSWORD)['owner_id']
        for change in [patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
                       patch.object(clock, 'ROOT', self.folder),
                       patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
                       patch.object(clock, 'ICAL_URL', ''),
                       patch.dict(clock.display_settings, clock.DEFAULT_SETTINGS, clear=True),
                       patch.dict(clock.app.config, SECRET_KEY=self.auth.session_secret()),
                       patch.object(clock.requests, 'get', side_effect=AssertionError('Unexpected private polling'))]:
            change.start()
            self.addCleanup(change.stop)
        _RATE_WINDOWS.clear()
        self.clients = [clock.app.test_client() for _ in range(3)]
        self.admin, self.member, self.anonymous = self.clients
        self.login(self.admin, 'admin', PASSWORD)
        self.login(self.member, 'member', MEMBER_PASSWORD)

    def call(self, client, path, method='GET', data=None, **kwargs):
        headers = kwargs.pop('headers', {})
        base = getattr(self, 'base', 'https://localhost')
        if method not in ('GET', 'HEAD'):
            csrf = client.get('/api/csrf', base_url=base).json['csrf_token']
            headers = dict(headers, **{'X-CSRF-Token': csrf})
        return client.open(path, method=method, base_url=base, json=data, headers=headers, **kwargs)

    def login(self, client, username, password):
        result = self.call(client, '/login', 'POST', dict(username=username, password=password))
        self.assertEqual(result.status_code, 200, result.text)

    def preview(self, client, owner, mode='self'):
        result = self.call(client, '/api/mode/preview', 'POST',
                           dict(mode=mode, primary_owner_id=owner, username='admin', password=PASSWORD))
        self.assertEqual(result.status_code, 200, result.text)
        return result.json

    def switch(self, client, owner, mode='self', preview=None, **choices):
        preview = preview or self.preview(client, owner, mode)
        data = dict(mode=mode, primary_owner_id=owner, username='admin', password=PASSWORD,
                    revision=preview['revision'], generation=preview['generation'], confirm_shared=True, **choices)
        return self.call(client, '/api/mode/switch', 'POST', data)

    def group_device(self, client):
        group = self.call(client, '/api/v1/groups/initialize', 'POST', {})
        self.assertEqual(group.status_code, 200, group.text)
        invite = self.call(client, '/api/v1/groups/' + group.json['id'] + '/invite', 'POST', {})
        device = clock.app.test_client()
        prepared = self.call(device, '/api/v2/device/join/prepare', 'POST', {})
        joined = self.call(device, '/api/v2/device/join', 'POST',
                           dict(attempt_id=prepared.json['attempt_id'], code=invite.json['code']))
        self.assertEqual(joined.status_code, 201, joined.text)
        return device, joined.json['identity']

    def note(self, client, text):
        data = dict(version=1, settings=dict(clock.DEFAULT_SETTINGS, brightness=0, time_format='12h'),
                    notes=[dict(id=7, text=text, due_date='', enabled=True)])
        result = self.call(client, '/api/backup', 'POST', data)
        self.assertEqual(result.status_code, 200, result.text)

    def memo_form(self, client, path='/add', **values):
        csrf = self.call(client, '/api/csrf').json['csrf_token']
        return client.post(path, data=dict(csrf_token=csrf, **values), base_url='https://localhost')

    def test_public_and_paired_memos_use_live_audiences_and_independent_sessions(self):
        for client, audience, text in [(self.admin, 'public', 'lobby'), (self.admin, 'paired', 'A only'),
                                        (self.member, 'paired', 'B only')]:
            self.assertEqual(self.memo_form(client, audience=audience, note_text=text).status_code, 302)
        # New devices join after creation. Login by itself never grants a display identity.
        ad, _ = self.group_device(self.admin)
        bd, _ = self.group_device(self.member)
        path = '/api/v2/device/display'
        a = self.call(ad, path)
        self.assertEqual([x['text'] for x in a.json['events']], ['lobby', 'A only'])
        self.assertEqual([x['text'] for x in self.call(bd, path).json['events']], ['lobby', 'B only'])
        for client in (self.anonymous, self.admin, self.member):
            self.assertEqual(set(self.call(client, '/api/time').json), {'server_timestamp'})
            for endpoint in ('/api/time?memos=1', '/api/status'):
                data = self.call(client, endpoint)
                key = 'public_memos' if endpoint.startswith('/api/time') else 'events'
                self.assertEqual(data.json[key], [dict(text='lobby', time='')])
                self.assertEqual(data.headers['Cache-Control'], 'no-store')
                self.assertIsNone(data.json.get('next_event'))
                self.assertFalse(set(data.json) - {'server_timestamp', key, 'next_event'})
        typed = self.call(self.anonymous, '/api/status', headers={'X-WebClock-Event-Kinds': '1'})
        self.assertEqual(typed.json['events'], [dict(text='lobby', time='', kind='reminder')])
        self.assertEqual(self.memo_form(self.admin, '/toggle/1').status_code, 302)
        self.assertEqual(self.call(self.anonymous, '/api/time?memos=1').json['public_memos'], [])
        updated = self.call(ad, path, headers={'If-None-Match': a.headers['ETag']})
        self.assertEqual([x['text'] for x in updated.json['events']], ['A only'])
        self.assertEqual(self.memo_form(self.admin, '/toggle/1').status_code, 302)
        version = self.call(self.admin, '/admin').text.split('name="note_revision" value="', 1)[1].split('"', 1)[0]
        self.assertEqual(self.memo_form(self.admin, '/schedule/1', audience='paired', note_text='private',
                                        note_revision=version).status_code, 302)
        self.assertEqual(self.call(self.anonymous, '/api/status').json['events'], [])
        self.assertEqual([x['text'] for x in self.call(bd, path).json['events']], ['B only'])
        self.assertEqual([x['text'] for x in self.call(ad, path).json['events']], ['private', 'A only'])

    def test_public_memo_requires_active_admin_including_backup_and_role_changes(self):
        self.assertNotIn('name="audience" value="public"', self.call(self.member, '/admin').text)
        self.assertIn('name="audience" value="public"', self.call(self.admin, '/admin').text)
        self.assertEqual(self.memo_form(self.member, audience='public', note_text='blocked').status_code, 400)
        self.assertEqual(self.memo_form(self.anonymous, audience='public', note_text='blocked').status_code, 302)
        payload = self.call(self.member, '/api/backup').json
        payload['notes'] = [dict(id=1, text='blocked', audience='public', targets=dict(group_ids=[], device_ids=[]))]
        self.assertEqual(self.call(self.member, '/api/backup', 'POST', payload).status_code, 400)
        self.auth.update_account(self.b, role='admin')
        self.login(self.member, 'member', MEMBER_PASSWORD)
        self.assertEqual(self.memo_form(self.member, audience='public', note_text='allowed').status_code, 302)
        self.assertEqual(self.call(self.anonymous, '/api/time?memos=1').json['public_memos'], [dict(text='allowed', time='')])
        self.auth.update_account(self.b, role='member')
        self.login(self.member, 'member', MEMBER_PASSWORD)
        self.assertEqual(self.call(self.anonymous, '/api/time?memos=1').json['public_memos'], [])
        self.assertEqual(self.memo_form(self.member, '/toggle/1').status_code, 403)
        self.assertIn('data-memo-audience="inactive"', self.call(self.member, '/admin').text)
        backup = self.call(self.member, '/api/backup').json
        self.assertEqual(self.call(self.member, '/api/backup', 'POST', backup).status_code, 200)
        backup['notes'][0]['text'] = 'forged'
        self.assertEqual(self.call(self.member, '/api/backup', 'POST', backup).status_code, 400)
        self.assertEqual(self.call(self.anonymous, '/api/time?memos=1').json['public_memos'], [])

    def test_round_trip_retains_ids_preferences_and_dormant_device_owner(self):
        self.note(self.admin, 'A private')
        self.note(self.member, 'B private')
        ad, ai = self.group_device(self.admin)
        bd, bi = self.group_device(self.member)
        self.assertEqual(ai['owner_id'], self.a)
        self.assertEqual(bi['owner_id'], self.b)
        for device, label in ((ad, 'A private'), (bd, 'B private')):
            result = self.call(device, '/api/v2/device/display')
            self.assertEqual(result.status_code, 200, result.text)
            self.assertEqual([row['text'] for row in result.json['events']], [label])
        b_bytes = (self.root / 'owners' / self.b / 'manual_notes.json').read_bytes()
        old_csrf = self.member.get('/api/csrf', base_url='https://localhost').json['csrf_token']
        preview = self.preview(self.admin, self.a)
        self.assertEqual({row['owner_id']: row['active'] for row in preview['spaces']}, {self.a: True, self.b: False})
        self.assertEqual(preview['public_content'], [])
        result = self.switch(self.admin, self.a, preview=preview)
        self.assertEqual(result.status_code, 200, result.text)
        backup = self.folder / '.webclock-mode-backups-state' / result.json['backup_id']
        self.assertEqual(backup.stat().st_mode & 0o777, 0o700)
        self.assertTrue((backup / 'data/state/owners' / self.b / 'manual_notes.json').exists())
        self.assertEqual(self.call(bd, '/api/v2/device/display').status_code, 403)
        self.assertEqual(self.call(ad, '/api/v2/device/display').status_code, 200)
        exported = self.call(self.anonymous, '/api/backup')
        self.assertIn('A private', exported.text)
        self.assertNotIn('B private', exported.text)
        stale = self.member.post('/api/control', base_url='https://localhost', json={'brightness': 99},
                                 headers={'X-CSRF-Token': old_csrf})
        self.assertEqual(stale.status_code, 403)
        self.note(self.anonymous, 'A edited in self')
        result = self.switch(self.anonymous, self.a, 'managed')
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(self.call(self.member, '/api/backup').status_code, 401)
        self.login(self.member, 'member', MEMBER_PASSWORD)
        self.login(self.admin, 'admin', PASSWORD)
        self.assertIn('A edited in self', self.call(self.admin, '/api/backup').text)
        self.assertIn('B private', self.call(self.member, '/api/backup').text)
        self.assertEqual((self.root / 'owners' / self.b / 'manual_notes.json').read_bytes(), b_bytes)
        self.assertEqual(self.call(bd, '/api/v2/device/identity').json['identity']['device_id'], bi['device_id'])
        self.assertEqual(self.call(bd, '/api/v2/device/display').json['settings']['brightness'], 0)
        self.assertEqual(self.call(self.member, '/api/control').json['settings']['time_format'], '12h')

    def test_select_member_as_primary_does_not_change_role_or_merge_spaces(self):
        self.note(self.admin, 'A secret')
        self.note(self.member, 'B content')
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        self.assertIn('B content', self.call(self.anonymous, '/api/backup').text)
        self.assertNotIn('A secret', self.call(self.anonymous, '/api/backup').text)
        self.note(self.anonymous, 'B self edit')
        self.assertEqual(self.switch(self.anonymous, self.b, 'managed').status_code, 200)
        self.login(self.member, 'member', MEMBER_PASSWORD)
        self.assertIn('B self edit', self.call(self.member, '/api/backup').text)
        self.assertEqual(self.auth.state()['accounts'][self.b]['role'], 'member')
        self.assertEqual(self.call(self.member, '/api/accounts').status_code, 403)
        self.assertEqual(self.call(self.member, '/mode').status_code, 403)

    def test_web_setup_requires_host_code_https_and_single_use(self):
        path = self.folder / 'fresh' / 'settings.json'
        with patch.object(clock, 'SETTINGS_FILE', str(path)), patch.object(clock, 'NOTES_FILE', str(path.with_name('manual_notes.json'))):
            fresh = clock.auth_service()
            browser = clock.app.test_client()
            self.assertEqual(self.call(browser, '/setup').status_code, 200)
            csrf = browser.get('/api/csrf').json['csrf_token']
            self.assertEqual(browser.post('/setup', json={'code': 'wrong'}, headers={'X-CSRF-Token': csrf}).status_code, 403)
            issued = fresh.issue_setup_code()
            data = dict(code=issued['code'], username='first', password=PASSWORD)
            self.assertEqual(self.call(browser, '/setup', 'POST', dict(data, code='wrong')).status_code, 403)
            result = self.call(browser, '/setup', 'POST', data)
            self.assertEqual(result.status_code, 201, result.text)
            self.assertEqual(self.call(browser, '/setup', 'POST', data).status_code, 409)
            self.assertEqual(fresh.mode(), 'managed')
            self.assertNotIn(issued['code'], fresh.path.read_text())

    def test_first_setup_reviews_old_devices_and_closes_invites_without_retiring_tokens(self):
        path = self.folder / 'first-setup' / 'settings.json'
        with patch.object(clock, 'SETTINGS_FILE', str(path)), patch.object(clock, 'NOTES_FILE', str(path.with_name('manual_notes.json'))):
            browser = clock.app.test_client()
            fresh = clock.auth_service()
            code = fresh.issue_setup_code()['code']
            owner = fresh.owner_id()
            self.note(browser, 'Before setup')
            screen, who = self.group_device(browser)
            url = '/api/v1/groups/' + who['group_id'] + '/invite'
            invite = self.call(browser, url, 'POST', {}).json
            client = self.call(browser, '/api/v1/control-clients', 'POST',
                               dict(name='Self token', scopes=['events:read'])).json['client']
            headers = {'Authorization': 'Bearer ' + client['token']}
            page = self.call(browser, '/setup')
            self.assertIn('id="mode-code"', page.text)
            self.assertNotIn('id="mode-purpose-review"', page.text)
            direct = dict(username='admin', password=PASSWORD, code=code)
            bypass = self.call(browser, '/setup', 'POST', direct)
            self.assertEqual((bypass.status_code, bypass.json['code']), (409, 'setup_review_required'))
            csrf = self.call(browser, '/api/csrf').json['csrf_token']
            form = browser.post('/setup', data=dict(direct, csrf_token=csrf), base_url='https://localhost')
            self.assertIn('id="mode-code"', form.text)
            self.assertNotIn(code, form.text)
            self.assertFalse(fresh.state()['accounts'])
            values = dict(mode='managed', primary_owner_id=owner, username='admin', password=PASSWORD, setup_code=code)
            preview_url = '/api/mode/preview'
            self.assertEqual(self.call(browser, preview_url, 'POST', dict(values, setup_code='bad')).status_code, 403)
            response = self.call(browser, preview_url, 'POST', values)
            self.assertEqual(response.status_code, 200, response.text)
            view = response.json
            self.assertEqual(len(view['inventory']), 2)
            self.assertNotIn('Before setup', str(view))
            self.assertNotIn(client['token'], str(view))
            self.assertNotIn(code, str(view))
            self.assertFalse(fresh.state()['accounts'])
            self.assertEqual(self.call(browser, '/api/mode/review', 'POST', values).status_code, 409)
            self.assertEqual(self.call(browser, '/api/mode/switch', 'POST', dict(values,
                revision=view['revision'], generation=view['generation'], username='other')).status_code, 409)
            self.assertFalse(fresh.state()['accounts'])
            values.update(revision=view['revision'], generation=view['generation'],
                          decisions={'device:' + who['device_id']: dict(state='paused')})
            result = self.call(browser, '/api/mode/switch', 'POST', values)
            self.assertEqual(result.status_code, 200, result.text)
            self.assertEqual(result.json['totals']['paused'], 2)
            self.assertEqual(self.call(screen, '/api/v2/device/retention').json['state'], 'paused')
            self.assertEqual(self.call(browser, '/api/v1/control/identity', headers=headers).json['code'], 'sync_paused')
            self.login(browser, 'admin', PASSWORD)
            self.assertEqual(self.call(browser, url).json['invite']['status'], 'closed')
            outsider = clock.app.test_client()
            prepared = self.call(outsider, '/api/v2/device/join/prepare', 'POST', {})
            denied = self.call(outsider, '/api/v2/device/join', 'POST',
                               dict(attempt_id=prepared.json['attempt_id'], code=invite['code']))
            self.assertEqual(denied.json['code'], 'invalid_invitation')
            self.assertEqual(self.switch(browser, owner).status_code, 200)
            self.assertEqual(self.call(browser, '/api/v1/control/identity', headers=headers).status_code, 200)
            self.assertEqual(self.call(screen, '/api/v2/device/retention').json['state'], 'paused')

    def test_host_setup_also_invalidates_old_invitations(self):
        path = self.folder / 'first-cli' / 'settings.json'
        with patch.object(clock, 'SETTINGS_FILE', str(path)), patch.object(clock, 'NOTES_FILE', str(path.with_name('manual_notes.json'))):
            browser = clock.app.test_client()
            group = self.call(browser, '/api/v1/groups/initialize', 'POST', {}).json
            url = '/api/v1/groups/' + group['id'] + '/invite'
            self.assertEqual(self.call(browser, url, 'POST', {}).json['status'], 'active')
            clock.auth_service().setup('admin', PASSWORD, enable_managed=True)
            self.login(browser, 'admin', PASSWORD)
            self.assertEqual(self.call(browser, url).json['invite']['status'], 'closed')

    def test_http_opt_in_keeps_setup_code_and_mode_confirmation_requirements(self):
        self.base = 'http://localhost'
        with patch.dict(os.environ, WEBCLOCK_ALLOW_HTTP='1', WEBCLOCK_HA_APP='0'):
            browser = clock.app.test_client()
            self.login(browser, 'admin', PASSWORD)
            self.assertEqual(self.switch(browser, self.a).status_code, 200)
            self.assertEqual(self.switch(browser, self.a, mode='managed').status_code, 200)
            path = self.folder / 'http-fresh' / 'settings.json'
            with patch.object(clock, 'SETTINGS_FILE', str(path)), \
                    patch.object(clock, 'NOTES_FILE', str(path.with_name('manual_notes.json'))):
                fresh = clock.auth_service()
                browser = clock.app.test_client()
                code = fresh.issue_setup_code()['code']
                data = dict(code=code, username='first', password=PASSWORD)
                self.assertEqual(self.call(browser, '/setup', 'POST', dict(data, code='wrong')).status_code, 403)
                self.assertEqual(self.call(browser, '/setup', 'POST', data).status_code, 201)
                self.assertEqual(self.call(browser, '/setup', 'POST', data).status_code, 409)

    def test_resume_does_not_replay_current_minute_alarm(self):
        from datetime import datetime
        from webclock.services.display_service import browser_alarm_payload
        from webclock.services.schedule_service import TAIPEI, validate_schedule
        now = datetime(2026, 10, 8, 8, 30, 30, tzinfo=TAIPEI)
        row = validate_schedule({'name': 'Missed', 'time': '08:30'})
        before = browser_alarm_payload([row], clock.holiday_service, now)
        self.assertTrue(before['alarms'])
        after = browser_alarm_payload([row], clock.holiday_service, now, not_before=int(now.timestamp() * 1000))
        self.assertEqual(after['alarms'], [])

    def test_old_pending_can_prepare_again_under_new_primary(self):
        device = clock.app.test_client()
        old = self.call(device, '/api/v2/device/join/prepare', 'POST', {})
        self.assertEqual(old.status_code, 201)
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        self.assertIn(self.call(device, '/api/v2/device/identity').status_code, (401, 403))
        fresh = self.call(device, '/api/v2/device/join/prepare', 'POST', {})
        self.assertEqual(fresh.status_code, 201, fresh.text)
        self.assertNotEqual(old.json['attempt_id'], fresh.json['attempt_id'])
        self.assertEqual(self.call(device, '/api/v2/device/identity').json['status'], 'pending')

    def test_preview_counts_legacy_source_without_publishing_its_url(self):
        with patch.object(clock, 'ICAL_URL', 'https://private.invalid/secret-feed'):
            preview = self.preview(self.admin, self.a)
        a = next(row for row in preview['spaces'] if row['owner_id'] == self.a)
        b = next(row for row in preview['spaces'] if row['owner_id'] == self.b)
        self.assertEqual((a['sources'], a['private_urls']), (1, 1))
        self.assertEqual((b['sources'], b['private_urls']), (0, 0))
        self.assertNotIn('secret-feed', str(preview))

    def test_stale_preview_and_backup_failure_do_not_switch(self):
        preview = self.preview(self.admin, self.a)
        self.note(self.member, 'Concurrent change')
        self.assertEqual(self.switch(self.admin, self.a, preview=preview).status_code, 409)
        before = self.auth.path.read_bytes()
        with patch('scripts.backup_clock.create_backup', side_effect=OSError('disk full')):
            self.assertEqual(self.switch(self.admin, self.a).status_code, 500)
        self.assertEqual(self.auth.path.read_bytes(), before)
        self.assertEqual(self.auth.mode(), 'managed')

    def test_preview_tracks_audience_changes_without_disclosing_content(self):
        self.note(self.member, 'B legacy')
        self.memo_form(self.member, audience='paired', note_text='B paired')
        self.memo_form(self.admin, audience='public', note_text='A public')
        self.memo_form(self.admin, audience='public', note_text='A paused')
        self.memo_form(self.admin, '/toggle/2')
        directory = self.root / 'owners' / self.b
        save_json(directory / 'schedules.json', [
            dict(id='old', name='old', enabled=True),
            dict(id='targeted', targets=dict(group_ids=['room'], device_ids=[])),
            dict(id='ctl_' + '1' * 48), dict(id='retired', type='announcement')])
        preview = self.preview(self.admin, self.b)
        self.assertEqual(preview['public_content'], [dict(owner_id=self.a, before=1, after=0)])
        self.assertEqual(preview['shared_content'], dict(owner_id=self.b, reminders=1, sources=0,
                                                         schedules=1, calendar_targets=0))
        self.assertEqual(len(load_json(directory / 'schedules.json', [])), 4)
        for private in ('B legacy', 'B paired', 'A public', 'A paused'):
            self.assertNotIn(private, str(preview))
        save_json(directory / 'schedules.json', [])
        save_json(directory / 'calendar.json', dict(sources=[], local_display_enabled=False))
        self.assertEqual(self.preview(self.admin, self.b)['shared_content']['reminders'], 0)
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        self.memo_form(self.anonymous, audience='public', note_text='B broadcast')
        back = self.preview(self.anonymous, self.b, 'managed')
        self.assertCountEqual(back['public_content'], [dict(owner_id=self.a, before=0, after=1),
                                                      dict(owner_id=self.b, before=1, after=0)])

    def test_heartbeat_does_not_expire_preview_but_content_and_access_changes_do(self):
        self.note(self.admin, 'before')
        preview = self.preview(self.admin, self.a)
        self.note(self.admin, 'after')
        self.assertEqual(self.switch(self.admin, self.a, preview=preview).json['code'], 'preview_changed')
        preview = self.preview(self.admin, self.a)
        device, identity = self.group_device(self.admin)
        self.assertEqual(self.switch(self.admin, self.a, preview=preview).json['code'], 'preview_changed')
        preview = self.preview(self.admin, self.a)
        report = self.call(device, '/api/v2/device/status', 'POST',
                           dict(device_type='browser', capabilities={'display': True}))
        self.assertEqual(report.status_code, 200, report.text)
        self.login(self.member, 'member', MEMBER_PASSWORD)
        result = self.switch(self.admin, self.a, preview=preview)
        self.assertEqual(result.status_code, 200, result.text)
        data = self.folder / '.webclock-mode-backups-state' / result.json['backup_id'] / 'data/state'
        self.assertIn(identity['device_id'], load_json(data / 'devices.json', {}))

    def test_same_mode_is_rejected_before_backup_or_session_rotation(self):
        data = dict(mode='managed', primary_owner_id=self.b, password=PASSWORD)
        with patch('scripts.backup_clock.create_backup') as backup:
            for path in ('preview', 'switch'):
                result = self.call(self.admin, '/api/mode/' + path, 'POST', data)
                self.assertEqual((result.status_code, result.json['code']), (409, 'mode_unchanged'))
            backup.assert_not_called()
        self.assertEqual(self.auth.owner_id(), self.a)
        self.assertEqual(self.call(self.member, '/api/backup').status_code, 200)

    def test_role_labels_navigation_and_initial_setup_follow_authorization(self):
        admin = self.call(self.admin, '/admin').text
        member = self.call(self.member, '/admin').text
        self.assertIn('data-i18n="management_role_admin"', admin)
        self.assertIn('data-i18n="management_role_member"', member)
        self.assertIn('title="member">member</bdi>', member)
        self.assertIn('data-management-link="integrations"', member)
        for item, path in [('voice', '/admin/voice'), ('updates', '/updates'), ('security', '/security'),
                           ('diagnostic-logs', '/admin/diagnostics/logs'), ('mode', '/mode')]:
            self.assertIn('data-management-link="' + item + '"', admin)
            self.assertNotIn('data-management-link="' + item + '"', member)
            self.assertEqual(self.call(self.member, path).status_code, 403)
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        shared = self.call(self.anonymous, '/mode').text
        self.assertIn('data-i18n="management_role_self"', shared)
        self.assertNotIn('title="member"', shared)
        self.assertIn('id="mode-form"', shared)
        self.assertNotIn('id="mode-confirm"', shared)
        self.assertNotIn('href="/setup"', shared)
        with patch.object(clock, 'SETTINGS_FILE', str(self.folder / 'fresh' / 'settings.json')):
            fresh = self.call(self.anonymous, '/mode').text
            self.assertNotIn('id="mode-form"', fresh)
            self.assertIn('href="/setup"', fresh)

    def test_program_and_mobile_grants_pause_and_resume_after_a_round_trip(self):
        path = '/api/v1/control-clients'
        issued = self.call(self.member, path, 'POST', dict(name='Desk', scopes=['events:read']))
        self.assertEqual(issued.status_code, 201)
        phone = self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='Phone')).json['client']
        def listing(client):
            return self.call(client, path).json['clients']
        self.assertEqual(listing(self.admin), [])
        self.assertEqual(len(listing(self.member)), 2)
        self.assertFalse(any(row.get('mode_changed') for row in listing(self.member)))
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        self.assertTrue(all(row['mode_changed'] for row in listing(self.anonymous)))
        self.assertEqual(self.switch(self.anonymous, self.b, 'managed').status_code, 200)
        self.login(self.member, 'member', MEMBER_PASSWORD)
        rows = listing(self.member)
        self.assertEqual(len(rows), 2)
        self.assertFalse(any(row.get('mode_changed') for row in rows))
        for endpoint, client in [('/api/v1/mobile/me', phone), ('/api/v1/control/identity', issued.json['client'])]:
            response = self.call(self.anonymous, endpoint, headers={'Authorization': 'Bearer ' + client['token']})
            self.assertEqual(response.status_code, 200, response.text)
        self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='New phone'))
        self.assertEqual([row['name'] for row in listing(self.member) if not row.get('mode_changed')],
                         ['Desk', 'Phone', 'New phone'])

    def test_retention_only_accepts_bound_credentials_and_current_reports(self):
        device, identity = self.group_device(self.member)
        device_path, phone_path = '/api/v2/device/retention', '/api/v1/mobile/retention'
        phone = self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='Phone')).json['client']
        program = self.call(self.member, '/api/v1/control-clients', 'POST',
                            dict(name='HA', scopes=['events:read'])).json['client']
        phone_headers = {'Authorization': 'Bearer ' + phone['token']}
        program_headers = {'Authorization': 'Bearer ' + program['token']}
        browser_token = device.get_cookie('webclock_device', path='/api/v2/device').value
        native_headers = {'Authorization': 'Bearer ' + browser_token}
        for url, headers in ((device_path, {}), (device_path, phone_headers), (phone_path, native_headers),
                             (phone_path, program_headers)):
            self.assertEqual(self.call(self.admin, url, headers=headers).status_code, 401)
        current = self.call(device, device_path).json
        self.assertEqual((current['state'], current['device_id']), ('active', identity['device_id']))
        report = dict(state='active', revision=current['revision'], counts=dict(memos=1, display=1))
        self.assertEqual(device.post(device_path, json=report, base_url='https://localhost').status_code, 403)
        self.assertEqual(self.anonymous.post(device_path, json=report, base_url='https://localhost',
                                            headers=native_headers).status_code, 200)
        for counts in (dict(alarms=True), dict(display=2), dict(alarms=-1), dict(url='private'), []):
            self.assertEqual(self.call(device, device_path, 'POST', dict(report, counts=counts)).status_code, 400)
        self.assertEqual(self.switch(self.admin, self.a).status_code, 200)
        for url, headers, method in (('/api/v2/device/identity', native_headers, 'GET'),
                                     ('/api/v2/device/alarm-sync', native_headers, 'GET'),
                                     ('/api/v1/mobile/alarms', phone_headers, 'POST'),
                                     ('/api/v1/mobile/me', phone_headers, 'GET'),
                                     ('/api/v1/control/events', program_headers, 'GET'),
                                     ('/api/v1/control/events', program_headers, 'POST')):
            response = self.call(self.anonymous, url, method, headers=headers)
            self.assertEqual((response.status_code, response.json['code']), (403, 'sync_paused'), url)
        self.assertEqual(self.call(device, device_path, 'POST', report).status_code, 409)
        for url, who, headers in ((device_path, device, {}), (phone_path, self.anonymous, phone_headers)):
            view = self.call(who, url, headers=headers).json
            self.assertEqual((view['state'], view['owner_id']), ('paused', self.b))
            self.assertEqual(set(view) - {'device_id', 'client_id'},
                {'owner_id', 'server_timestamp', 'revision', 'state', 'keep', 'public_memos'})
            paused = dict(state='paused', revision=view['revision'], counts=dict(alarms=2))
            self.assertEqual(self.call(who, url, 'POST', paused, headers=headers).json, dict(status='acknowledged'))
        self.assertEqual(self.switch(self.anonymous, self.a, 'managed').status_code, 200)
        self.assertEqual(self.call(device, device_path).json['state'], 'active')
        self.assertEqual(self.call(self.anonymous, phone_path, headers=phone_headers).json['state'], 'active')
        self.assertEqual(self.call(self.anonymous, phone_path, 'POST', paused, headers=phone_headers).status_code, 409)

    def review(self, client, preview=None, **choices):
        data = dict(username='admin', password=PASSWORD, **choices)
        if preview is None:
            response = self.call(client, '/api/mode/review', 'POST', data)
            self.assertEqual(response.status_code, 200, response.text)
            return response.json
        data.update(generation=preview['generation'], revision=preview['revision'])
        return self.call(client, '/api/mode/review/apply', 'POST', data)

    def test_retained_subset_reports_and_explicit_recovery_without_new_pairing(self):
        self.note(self.member, 'secret text')
        device, identity = self.group_device(self.member)
        key = 'device:' + identity['device_id']
        path = '/api/v2/device/retention'
        old = self.call(device, path).json
        preview = self.preview(self.admin, self.a)
        row = preview['inventory'][0]
        self.assertEqual((row['key'], row['owner_id'], row['recommended']), (key, self.b, 'paused'))
        self.assertEqual(row['assigned']['memos'], 1)
        self.assertIsNone(row['counts'])
        self.assertNotIn('secret text', str(preview))
        self.assertNotIn('credential_digest', str(preview))
        ack = dict(state=old['state'], revision=old['revision'], counts=dict(display=1, memos=1))
        self.assertEqual(self.call(device, path, 'POST', ack).status_code, 200)
        self.assertEqual(self.preview(self.admin, self.a)['inventory'][0]['counts'], ack['counts'])
        pause = {key: dict(state='paused', keep=['memos'], public_memos=False)}
        with patch('scripts.backup_clock.create_backup') as backup:
            for changes, code in (({key: dict(state='active')}, 'invalid_decisions'),
                                  ({key: dict(keep=['keys'])}, 'invalid_decisions'),
                                  ({'device:forged': {}}, 'invalid_decisions'),
                                  (pause, 'clear_confirmation_required')):
                result = self.switch(self.admin, self.a, preview=preview, decisions=changes)
                self.assertEqual(result.json['code'], code)
            backup.assert_not_called()
        response = self.switch(self.admin, self.a, preview=preview, decisions=pause, confirm_clear=True)
        self.assertEqual(response.status_code, 200, response.text)
        self.assertEqual(response.json['totals']['paused'], 1)
        status = self.call(device, path).json
        self.assertEqual((status['state'], status['keep'], status['public_memos']), ('paused', ['memos'], False))
        view = self.review(self.anonymous)
        self.assertTrue(view['inventory'][0]['pending'])
        self.assertEqual(view['history'][0]['backup_id'], response.json['backup_id'])
        ack.update(state='paused', revision=status['revision'])
        self.assertEqual(self.call(device, path, 'POST', ack).status_code, 400)
        for incomplete in ({}, dict(memos=1)):
            self.assertEqual(self.call(device, path, 'POST', dict(ack, counts=incomplete)).status_code, 400)
        self.assertTrue(self.review(self.anonymous)['inventory'][0]['pending'])
        ack['counts'] = dict(memos=1, display=0)
        self.assertEqual(self.call(device, path, 'POST', ack).status_code, 200)
        self.assertFalse(self.review(self.anonymous)['inventory'][0]['pending'])
        self.assertEqual(self.switch(self.anonymous, self.a, 'managed',
                                     decisions={key: dict(state='paused')}).status_code, 200)
        self.login(self.admin, 'admin', PASSWORD)
        self.assertEqual(self.call(device, '/api/v2/device/display').json['code'], 'sync_paused')
        view = self.review(self.admin)
        self.assertEqual(view['inventory'][0]['recommended'], 'paused')
        resumed = self.review(self.admin, view, decisions={key: dict(state='active')})
        self.assertEqual(resumed.status_code, 200, resumed.text)
        self.assertEqual(self.call(self.admin, '/api/accounts').status_code, 200)
        self.assertEqual(self.auth.state()['generation'], view['generation'])
        self.assertIn('secret text', self.call(device, '/api/v2/device/display').text)
        self.assertEqual(self.review(self.admin, view, decisions=pause).json['code'], 'preview_changed')

    def test_revoke_waits_for_clear_and_cannot_be_reactivated_by_a_round_trip(self):
        device, identity = self.group_device(self.member)
        phone = self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='Phone')).json['client']
        api = self.call(self.member, '/api/v1/control-clients', 'POST',
                        dict(name='HA', scopes=['events:read'])).json['client']
        phone_headers = {'Authorization': 'Bearer ' + phone['token']}
        api_headers = {'Authorization': 'Bearer ' + api['token']}
        preview = self.preview(self.admin, self.a)
        self.assertNotIn(phone['token'], str(preview))
        self.assertEqual({r['kind'] for r in preview['inventory']}, {'api', 'mobile', 'device'})
        revoke = {item['key']: dict(state='revoked') for item in preview['inventory']}
        result = self.switch(self.admin, self.a, preview=preview, decisions=revoke, confirm_clear=True)
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(self.call(self.anonymous, '/api/v1/control/events', headers=api_headers).json['code'],
                         'sync_revoked')
        view = self.review(self.anonymous)
        self.assertEqual(sum(r['pending'] for r in view['inventory']), 2)
        for client, path, endpoint, headers in ((self.anonymous, '/api/v1/mobile/', 'me', phone_headers),
                                                (device, '/api/v2/device/', 'identity', {})):
            self.assertEqual(self.call(client, path + endpoint, headers=headers).json['code'], 'sync_revoked')
            status = self.call(client, path + 'retention', headers=headers).json
            self.assertEqual((status['state'], status['keep'], status['public_memos']), ('revoked', [], False))
            ack = dict(state='revoked', revision=status['revision'], counts=dict(alarms=1))
            self.assertEqual(self.call(client, path + 'retention', 'POST', ack, headers=headers).status_code, 400)
            ack['counts'] = dict(alarms=0)
            self.assertEqual(self.call(client, path + 'retention', 'POST', ack, headers=headers).status_code, 200)
            self.assertEqual(self.call(client, path + 'retention', headers=headers).status_code, 401)
            self.assertEqual(self.call(client, path + endpoint, headers=headers).status_code, 401)
        view = self.preview(self.anonymous, self.a, 'managed')
        self.assertTrue(all(r['locked'] and not r['pending'] for r in view['inventory']))
        self.assertEqual(sum(bool(r['cleared_at']) for r in view['inventory']), 2)
        activate = {'device:' + identity['device_id']: dict(state='active')}
        self.assertEqual(self.switch(self.anonymous, self.a, 'managed', view, decisions=activate).json['code'],
                         'invalid_decisions')
        self.assertEqual(self.switch(self.anonymous, self.a, 'managed', view).status_code, 200)
        self.assertEqual(self.call(device, '/api/v2/device/identity').status_code, 401)
        self.assertEqual(self.call(self.anonymous, '/api/v1/mobile/me', headers=phone_headers).status_code, 401)
        self.assertEqual(self.call(self.anonymous, '/api/v1/control/events', headers=api_headers).status_code, 403)

    def test_review_requires_admin_password_and_never_changes_mode_or_owner(self):
        self.assertEqual(self.call(self.member, '/api/mode/review', 'POST', dict(password=PASSWORD)).status_code, 403)
        self.assertEqual(self.call(self.admin, '/api/mode/review', 'POST', dict(password='wrong')).status_code, 401)
        device, who = self.group_device(self.admin)
        view = self.review(self.admin)
        self.assertEqual(self.review(self.admin, view, mode='self', primary_owner_id=self.b,
                                     decisions={'device:' + who['device_id']: dict(state='paused')}).status_code, 200)
        self.assertEqual((self.auth.mode(), self.auth.owner_id()), ('managed', self.a))
        self.assertEqual(self.call(device, '/api/v2/device/display').json['code'], 'sync_paused')
        self.assertEqual(self.call(self.member, '/api/control').status_code, 200)

    def test_account_password_role_and_disabling_only_sign_out_the_affected_account(self):
        api = '/api/accounts/' + self.b
        old = self.auth.state()
        new_password = 'test new passphrase'
        for changes in (dict(role='admin'), dict(password=new_password)):
            self.assertEqual(self.call(self.admin, api, 'PATCH', changes).status_code, 401)
        result = self.call(self.admin, api, 'PATCH', dict(current_password=PASSWORD, role='admin'))
        self.assertEqual(result.status_code, 200, result.text)
        self.assertFalse(result.json['signed_out'])
        self.assertEqual(self.call(self.member, '/api/control').status_code, 401)
        self.login(self.member, 'member', MEMBER_PASSWORD)
        self.assertEqual(self.call(self.member, '/api/accounts').status_code, 200)
        result = self.call(self.member, api, 'PATCH', dict(current_password=MEMBER_PASSWORD, role='member'))
        self.assertEqual(result.status_code, 200, result.text)
        self.assertTrue(result.json['signed_out'])
        self.assertEqual(self.call(self.member, '/api/accounts').status_code, 401)
        self.assertEqual(self.call(self.admin, api, 'PATCH',
                                   dict(current_password=PASSWORD, password=new_password)).status_code, 200)
        self.login(self.member, 'member', new_password)
        self.assertEqual(self.call(self.member, '/api/accounts').status_code, 403)
        self.assertEqual(self.call(self.admin, api, 'PATCH', dict(enabled=False)).status_code, 200)
        self.assertEqual(self.call(self.member, '/api/control').status_code, 401)
        self.assertEqual(self.call(self.admin, '/api/accounts').status_code, 200)
        for field in ('generation', 'session_secret', 'invite_secret'):
            self.assertEqual(self.auth.state()[field], old[field])

    def test_password_change_rechecks_current_password_and_preserves_other_identities(self):
        device, _ = self.group_device(self.member)
        other = clock.app.test_client()
        self.login(other, 'member', MEMBER_PASSWORD)
        path = '/api/account/password'
        change = dict(current_password=MEMBER_PASSWORD, new_password='new passphrase for member')
        self.assertEqual(self.call(self.member, path, 'POST', dict(change, owner_id=self.a)).status_code, 400)
        self.assertEqual(self.call(self.member, path, 'POST', dict(change, current_password='wrong')).status_code, 401)
        self.assertEqual(self.call(self.member, path, 'POST', change).status_code, 200)
        for client in (self.member, other):
            self.assertEqual(self.call(client, '/api/control').status_code, 401)
        self.assertEqual(self.call(self.admin, '/api/accounts').status_code, 200)
        self.assertEqual(self.call(device, '/api/v2/device/display').status_code, 200)
        self.login(self.member, 'member', change['new_password'])
        self.assertEqual(self.call(self.member, '/api/control').status_code, 200)
        self.assertEqual(self.switch(self.admin, self.a).status_code, 200)
        self.assertEqual(self.call(self.anonymous, path, 'POST', change).status_code, 409)

    def test_manual_pause_survives_ineligible_edits_and_paused_phone_can_revoke_itself(self):
        device, identity = self.group_device(self.member)
        key = 'device:' + identity['device_id']
        phone = self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='Phone')).json['client']
        headers = {'Authorization': 'Bearer ' + phone['token']}
        change = {key: dict(state='paused')}
        self.assertEqual(self.review(self.admin, self.review(self.admin), decisions=change).status_code, 200)
        self.assertEqual(self.switch(self.admin, self.a).status_code, 200)
        change[key]['keep'] = ['memos']
        self.assertEqual(self.review(self.anonymous, self.review(self.anonymous),
                                     decisions=change, confirm_clear=True).status_code, 200)
        self.assertEqual(self.call(self.anonymous, '/api/v1/mobile/auth/revoke', 'POST', {},
                                   headers=headers).status_code, 200)
        self.assertEqual(self.switch(self.anonymous, self.a, 'managed').status_code, 200)
        self.assertEqual(self.call(device, '/api/v2/device/display').json['code'], 'sync_paused')
        self.assertEqual(self.call(device, '/api/v2/device/retention').json['keep'], ['memos'])
        self.assertEqual(self.call(self.anonymous, '/api/v1/mobile/me', headers=headers).status_code, 401)

    def test_leave_and_restore_preserve_unconfirmed_clears_without_granting_access(self):
        from scripts.backup_clock import invalidate_restored_authorization
        from webclock.services.portable_backup import _paths, BackupError
        from scripts.update_clock import protected_paths
        for notes in (self.root / 'retention-reports.json', self.root / 'retention-reports.json' / 'notes.json'):
            with self.assertRaises(BackupError):
                _paths(self.root, notes)
            with self.assertRaises(RuntimeError):
                protected_paths(self.folder, (self.root, notes))
        device, identity = self.group_device(self.member)
        phone = self.call(self.member, '/api/v1/mobile/auth/token', 'POST', dict(name='Phone')).json['client']
        key = 'device:' + identity['device_id']
        view = self.review(self.admin)
        self.assertEqual(self.review(self.admin, view, decisions={key: dict(state='revoked')},
                                     confirm_clear=True).status_code, 200)
        self.assertEqual(self.call(device, '/api/v2/device/leave', 'POST', {}).status_code, 200)
        pending = next(row for row in self.review(self.admin)['inventory'] if row['key'] == key)
        self.assertTrue(pending['detached'])
        self.assertIsNone(pending['cleared_at'])
        self.assertNotIn('scope_changed_at', self.auth.state())
        before = self.auth.state()
        invalidate_restored_authorization(self.root, before)
        self.assertNotEqual(self.auth.state()['control_secret'], before['control_secret'])
        self.login(self.admin, 'admin', PASSWORD)
        rows = {row['key']: row for row in self.review(self.admin)['inventory']}
        self.assertEqual(rows[key]['current'], 'revoked')
        self.assertTrue(rows[key]['detached'])
        self.assertEqual(rows['client:' + phone['id']]['current'], 'retired')
        self.assertEqual(self.call(self.anonymous, '/api/v1/mobile/me',
                         headers={'Authorization': 'Bearer ' + phone['token']}).status_code, 401)
        self.assertEqual(self.switch(self.admin, self.a).status_code, 200)
        self.assertIn(key, self.auth.state()['mode_policy'])

    def test_clear_ack_requires_explicit_zero_counts_for_reported_data(self):
        device, identity = self.group_device(self.admin)
        key = 'device:' + identity['device_id']
        path = '/api/v2/device/retention'
        state = self.call(device, path).json
        ack = dict(state='active', revision=state['revision'], counts=dict(memos=1, alarms=2))
        self.assertEqual(self.call(device, path, 'POST', ack).status_code, 200)
        self.assertEqual(self.review(self.admin, self.review(self.admin), decisions={key: dict(state='revoked')},
                                     confirm_clear=True).status_code, 200)
        state = self.call(device, path).json
        for counts in ({}, dict(alarms=0), dict(memos=1, alarms=0)):
            ack.update(state='revoked', revision=state['revision'], counts=counts)
            self.assertEqual(self.call(device, path, 'POST', ack).status_code, 400)
        ack['counts'] = dict(alarms=0, memos=0)
        self.assertEqual(self.call(device, path, 'POST', ack).status_code, 200)
        row = self.review(self.admin)['inventory'][0]
        self.assertEqual(row['counts'], ack['counts'])
        self.assertTrue(row['reported_current'] and row['cleared_at'])

    def test_browser_retention_metadata_is_scoped_and_public_memos_stay_separate(self):
        from datetime import datetime, timedelta, timezone
        now = datetime(2026, 4, 1, 23, 30, tzinfo=timezone(timedelta(hours=8)))
        self.assertIsNone(clock.memo_visible_until(dict(due_date=''), now))
        for row, minutes in ((dict(due_date='2026-04-01'), 30),
                             (dict(display_mode='daily', display_start='23:00', display_end='01:00'), 90),
                             (dict(display_start='2026-04-01T23:00', display_end='2026-04-02T08:00'), 510)):
            self.assertEqual(clock.memo_visible_until(row, now), int((now + timedelta(minutes=minutes)).timestamp() * 1000))
        self.note(self.member, 'private')
        self.memo_form(self.admin, audience='public', note_text='public')
        device, _ = self.group_device(self.member)
        path = '/api/v2/device/'
        plain = self.call(device, path + 'display')
        self.assertNotIn('retention_revision', plain.json)
        self.assertNotIn('visible_until', plain.json['events'][-1])
        headers = {'X-WebClock-Retention': '1', 'X-WebClock-Event-Kinds': '1', 'If-None-Match': plain.headers['ETag']}
        display = self.call(device, path + 'display', headers=headers)
        self.assertEqual(display.status_code, 200)
        self.assertIn('X-WebClock-Retention', display.vary)
        self.assertEqual([ev.get('audience') for ev in display.json['events']], [None, 'paired'])
        self.assertEqual([ev['text'] for ev in display.json['events']], ['public', 'private'])
        self.assertIsNone(display.json['events'][1]['visible_until'])
        version = self.call(device, path + 'retention').json['revision']
        self.assertEqual(display.json['retention_revision'], version)
        alarms = self.call(device, path + 'browser-alarms', headers=headers)
        self.assertEqual(alarms.json['retention_revision'], version)

    def test_clock_can_detect_mode_without_upgrading_a_rejected_credential(self):
        path = '/api/v2/device/identity'
        header = 'X-WebClock-Deployment-Mode'
        self.assertEqual(self.call(self.anonymous, path).headers[header], 'managed')
        with patch.dict(os.environ, WEBCLOCK_ALLOW_HTTP='0'):
            insecure = self.anonymous.get(path, base_url='http://localhost')
            self.assertEqual((insecure.status_code, insecure.json['code']), (403, 'https_required'))
            self.assertEqual(insecure.headers[header], 'managed')
        self.assertEqual(self.switch(self.admin, self.b).status_code, 200)
        self.assertEqual(self.call(self.anonymous, path).headers[header], 'self')
        display = self.call(self.anonymous, path, environ_overrides={'webclock.surface': 'display'})
        self.assertEqual(display.headers[header], 'managed')
        self.anonymous.set_cookie('webclock_device', 'invalid', path='/api/v2/device')
        self.assertEqual(self.call(self.anonymous, path).headers[header], 'restricted')

    def test_preview_counts_normalized_legacy_alarms_without_writing(self):
        from webclock.services.schedule_service import read_legacy_schedules
        rows = [dict(id='null', name='Null', time='10:00', targets=None),
                dict(id='empty', name='Empty', time='11:00', targets=dict(group_ids=[], device_ids=[])),
                dict(id='room', name='Room', time='12:00', targets=dict(group_ids=['room'], device_ids=[]))]
        save_json(self.root / 'schedules.json', rows)
        shared = self.preview(self.admin, self.a)['shared_content']
        self.assertEqual(shared['schedules'], 2)
        self.assertEqual(shared['schedules'], len(read_legacy_schedules(self.root)))
        self.assertEqual(load_json(self.root / 'schedules.json', []), rows)

    def test_member_crud_and_partial_import_stay_inside_space(self):
        self.note(self.admin, 'A hidden')
        self.note(self.member, 'B hidden')
        archive = self.call(self.member, '/api/backup').json
        self.assertEqual(archive['owner_id'], self.b)
        self.assertEqual(self.call(self.admin, '/api/backup', 'POST', archive).status_code, 400)
        self.assertIn('A hidden', self.call(self.admin, '/api/backup').text)
        self.assertEqual(self.call(self.member, '/api/backup', 'POST', archive).status_code, 200)
        a_group = self.call(self.admin, '/api/v1/groups', 'POST', {'name': 'A group'}).json
        self.assertEqual(self.call(self.member, '/api/v1/groups/' + a_group['id']).status_code, 404)
        self.assertNotIn('A hidden', self.call(self.member, '/admin').text)
        created = self.call(self.member, '/api/v1/schedules', 'POST', {'name': 'B alarm', 'time': '08:00'})
        self.assertEqual(created.status_code, 201, created.text)
        self.assertEqual(self.call(self.admin, '/api/v1/schedules').json['schedules'], [])
        self.assertEqual(self.call(self.member, '/api/mode/preview', 'POST',
            dict(mode='self', primary_owner_id=self.b, password=MEMBER_PASSWORD)).status_code, 403)
        self.assertEqual(self.auth.mode(), 'managed')


if __name__ == '__main__':
    unittest.main()
