"""Mobile credentials, optimistic edits and ordered device snapshot acknowledgements."""
from concurrent.futures import ThreadPoolExecutor
from datetime import date, datetime, timedelta
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from uuid import UUID

from werkzeug.test import Client
from werkzeug.wrappers import Response

import app as clock
from webclock.services.device_access_service import _RATE_WINDOWS


class MobileApiTest(unittest.TestCase):
    base = 'https://localhost'
    mobile = '/api/v1/mobile'
    sync = '/api/v2/device/alarm-sync'

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        for name, value in [('SETTINGS_FILE', root / 'settings.json'), ('NOTES_FILE', root / 'notes.json'),
                            ('ICAL_URL', '')]:
            change = patch.object(clock, name, str(value))
            change.start()
            self.addCleanup(change.stop)
        _RATE_WINDOWS.clear()
        self.addCleanup(_RATE_WINDOWS.clear)
        self.admin = clock.app.test_client()
        self.csrf = self.admin.get('/api/csrf', base_url=self.base).json['csrf_token']
        self.token = self.issue('mobile')

    def issue(self, name):
        response = self.admin.post(self.mobile + '/auth/token', base_url=self.base, json={'name': name},
                                   headers={'X-CSRF-Token': self.csrf})
        self.assertEqual(response.status_code, 201, response.json)
        self.assertEqual(response.headers['Cache-Control'], 'no-store')
        return response.json['client']['token']

    def call(self, path, method='GET', data=None, token=None, match=None, headers=None):
        supplied = {'Authorization': 'Bearer ' + (token or self.token), **(headers or {})}
        if match:
            supplied['If-Match'] = f'"{match}"'
        with clock.app.test_client() as client:
            return client.open(path, method=method, base_url=self.base, json=data, headers=supplied)

    def group(self, name='Bedroom'):
        response = self.call(self.mobile + '/groups', 'POST', {'name': name})
        self.assertEqual(response.status_code, 201, response.json)
        return response.json

    def join(self, group_id, collision=None, *, invite_code=None):
        if invite_code is None:
            invite_code = self.call(f'{self.mobile}/groups/{group_id}/invite', 'POST', {}).json['code']
        headers = {'X-WebClock-Client': 'native-v1'}
        prepared = clock.app.test_client().post('/api/v2/device/token/prepare', base_url=self.base,
                                                 json={}, headers=headers).json
        body = dict(attempt_id=prepared['attempt_id'], code=invite_code)
        if group_id is None:
            body['group_id'] = None
        if collision:
            with patch('webclock.services.device_access_service.uuid4',
                       side_effect=[UUID(collision), UUID('a' * 32)]) as allocator:
                response = self.call('/api/v2/device/token/join', 'POST', body, prepared['token'], headers=headers)
                self.assertEqual(allocator.call_count, 2)
        else:
            response = self.call('/api/v2/device/token/join', 'POST', body, prepared['token'], headers=headers)
        self.assertEqual(response.status_code, 201, response.json)
        return response.json['identity']['device_id'], prepared['token']

    def create_alarm(self, group_id, **changes):
        body = dict(request_id='stable-alarm-request', schedule=dict(name='Morning', time='07:30',
                    targets=dict(group_ids=[group_id], device_ids=[]), **changes))
        response = self.call(self.mobile + '/alarms', 'POST', body)
        self.assertEqual(response.status_code, 201, response.json)
        return response.json, body

    def test_credentials_are_explicit_and_incompatible_with_other_surfaces(self):
        path = self.mobile + '/me'
        with clock.app.test_client() as client:
            self.assertEqual(client.get(path, base_url=self.base).status_code, 401)
            self.assertEqual(client.post(self.mobile + '/auth/token', base_url=self.base,
                                         json={'name': 'Invalid'}).status_code, 403)
            insecure = client.get(path, base_url='http://localhost', headers={'Authorization': 'Bearer ' + self.token})
            self.assertEqual(insecure.json['code'], 'tls_required')
        self.assertEqual(self.call(path).status_code, 200)
        self.assertIs(self.call(self.mobile + '/targets').json['alarm_ring_duration'], True)
        self.assertEqual(self.call('/api/v1/control/identity').status_code, 401)
        self.assertEqual(self.call('/api/v2/device/identity').status_code, 401)
        token = self.admin.post('/api/v1/control-clients', base_url=self.base,
            json=dict(name='Program', scopes=['schedules:read']),
            headers={'X-CSRF-Token': self.csrf}).json['client']['token']
        self.assertEqual(self.call(path, token=token).status_code, 401)
        self.assertEqual(self.call(path, headers={'Origin': 'https://other.invalid'}).status_code, 403)
        self.assertEqual(self.call(self.mobile + '/auth/revoke', 'POST', {}).status_code, 200)
        self.assertEqual(self.call(path).status_code, 401)

    def test_pairing_listener_allows_mobile_enrollment_and_keeps_existing_access_checks(self):
        client = Client(clock.pairing_application, Response)
        base = 'https://192.168.50.20:8443'
        self.assertEqual(client.get('/admin', base_url=base).status_code, 404)
        self.assertEqual(client.get(self.mobile + '/targets', base_url=base).status_code, 401)
        self.assertEqual(client.post(self.mobile + '/auth/token', base_url=base,
                                     json={'name': 'Phone'}).status_code, 403)
        csrf = client.get('/api/csrf', base_url=base).json['csrf_token']
        linked = client.post(self.mobile + '/auth/token', base_url=base, json={'name': 'Phone'},
                             headers={'X-CSRF-Token': csrf})
        self.assertEqual(linked.status_code, 201, linked.json)
        bearer = {'Authorization': 'Bearer ' + linked.json['client']['token']}
        targets = client.get(self.mobile + '/targets', base_url=base, headers=bearer)
        self.assertIs(targets.json['desk_pairing'], True)
        self.assertIs(targets.json['device_pairing_code'], True)
        invite = client.post(self.mobile + '/devices/pairing-code', base_url=base, headers=bearer,
                             json={'capacity': 1})
        self.assertEqual(invite.status_code, 201, invite.json)
        device, _ = self.join(None, invite_code=invite.json['code'])
        listed = client.get(self.mobile + '/devices/' + device, base_url=base, headers=bearer)
        self.assertIsNone(listed.json['device']['group_id'])
        insecure = client.get(self.mobile + '/targets', base_url=base.replace('https:', 'http:'), headers=bearer)
        self.assertEqual(insecure.json['code'], 'tls_required')

    def test_managed_token_is_bound_to_the_signed_in_owner(self):
        auth = clock.auth_service()
        password = 'temporary test account password'
        auth.setup('owner', password, enable_managed=True)
        member = auth.create_account('member', password)['owner_id']
        change = patch.dict(clock.app.config, SECRET_KEY=auth.session_secret())
        change.start()
        self.addCleanup(change.stop)

        def sign_in(username):
            self.admin = clock.app.test_client()
            csrf = self.admin.get('/api/csrf', base_url=self.base).json['csrf_token']
            login = self.admin.post('/login', base_url=self.base, json=dict(username=username, password=password),
                                    headers={'X-CSRF-Token': csrf})
            self.assertEqual(login.status_code, 200, login.json)
            self.csrf = login.json['csrf_token']
            self.token = self.issue(username)

        sign_in('owner')
        group = self.group()
        alarm, _ = self.create_alarm(group['id'])
        own_device, _ = self.join(group['id'])
        path = self.mobile + '/devices/pairing-code'
        pairing = self.call(path, 'POST', {'capacity': 1}).json
        self.assertIn('revision', pairing)
        sign_in('member')
        self.assertEqual(self.call(self.mobile + '/me').json['client']['owner_id'], member)
        self.assertEqual(self.call(f"{self.mobile}/groups/{group['id']}").status_code, 404)
        self.assertEqual(self.call(f"{self.mobile}/alarms/{alarm['schedule']['id']}").status_code, 404)
        self.assertEqual(self.call(f'{self.mobile}/devices/{own_device}/reminders', 'POST',
                                   {'text': 'Another owner'}).status_code, 404)
        self.assertIsNone(self.call(path).json['invite'])
        self.assertEqual(self.call(path, 'DELETE', match=pairing['revision']).status_code, 409)
        self.assertEqual(self.call(self.mobile + '/targets').json['memo_audiences'], ['paired', 'selected'])
        memos = self.mobile + '/reminders'
        info = self.call(memos).json
        body = dict(text='Member', display_date=info['display_date'])
        self.assertEqual(self.call(memos, 'POST', dict(body, audience='public'), match=info['revision']).status_code, 403)
        for targets in (dict(device_ids=[own_device], group_ids=[]), dict(group_ids=[group['id']], device_ids=[])):
            data = dict(body, audience='selected', targets=targets)
            self.assertEqual(self.call(memos, 'POST', data, match=info['revision']).status_code, 404)
        self.assertEqual(self.call(memos, 'POST', dict(body, audience='paired'), match=info['revision']).status_code, 201)
        self.assertEqual(self.admin.get('/api/time?memos=1', base_url=self.base).json['public_memos'], [])
        self.assertFalse(Path(clock.NOTES_FILE).exists())

    def test_mobile_ungrouped_pairing_uses_the_web_pairing_code(self):
        web = '/api/v1/devices/pairing-code'
        mobile = self.mobile + '/devices/pairing-code'
        csrf = {'X-CSRF-Token': self.csrf}
        first = self.admin.post(web, base_url=self.base, json={'capacity': 1}, headers=csrf).json
        current = self.call(mobile)
        self.assertEqual(current.json['invite']['revision'], first['revision'])
        self.assertNotIn('code', current.json['invite'])
        self.assertEqual(self.call(mobile, 'POST', {}).json['code'], 'invite_is_active')
        self.assertEqual(self.admin.post(mobile, base_url=self.base, json={}, headers=csrf).status_code, 401)
        self.assertEqual(self.call(mobile, 'DELETE').status_code, 428)
        self.assertEqual(self.call(mobile, 'DELETE', match='stale').status_code, 409)
        self.assertEqual(self.call(mobile, 'DELETE', match=first['revision']).json['invite']['status'], 'closed')
        second = self.call(mobile, 'POST', {'capacity': 1})
        self.assertEqual(second.status_code, 201, second.json)
        activity = self.admin.get('/api/security', base_url=self.base).json['activity']
        self.assertEqual([(row['action'], row['actor']) for row in activity[:2]],
                         [('invite_create', 'mobile'), ('invite_close', 'mobile')])
        self.assertEqual(self.admin.get(web, base_url=self.base).json['invite']['revision'], second.json['revision'])
        self.assertEqual(self.call(mobile, 'DELETE', match=first['revision']).status_code, 409)
        self.assertEqual(self.call(self.mobile + '/groups').json['groups'], [])
        device_id, token = self.join(None, invite_code=second.json['code'])
        self.assertEqual(self.call(mobile).json['invite']['status'], 'full')
        self.assertEqual([row['id'] for row in self.call(self.mobile + '/targets').json['devices']], [device_id])

        device_path = self.mobile + '/devices/' + device_id
        display_path = '/api/v2/device/display'
        reminder_path = device_path + '/reminders'
        date = self.call(reminder_path).json['display_date']
        sent = self.call(reminder_path, 'POST', {'text': 'Device memo', 'display_date': date})
        self.assertEqual(sent.status_code, 201, sent.json)
        self.assertEqual(sent.json['reminder']['targets'], {'device_ids': [device_id], 'group_ids': []})
        direct = self.call(self.mobile + '/alarms', 'POST', dict(
            request_id='direct-request', schedule=dict(name='Direct', time='08:00',
                targets=dict(device_ids=[device_id], group_ids=[]))))
        self.assertEqual(direct.status_code, 201, direct.json)
        group = self.group()
        grouped, _ = self.create_alarm(group['id'])
        self.assertEqual([row['id'] for row in self.call(self.sync, token=token).json['schedules']],
                         [direct.json['schedule']['id']])

        for group_id in (group['id'], None):
            device = self.call(device_path).json['device']
            moved = self.call(device_path + '/authorization', 'PATCH', {'group_id': group_id}, match=device['revision'])
            self.assertEqual(moved.status_code, 200, moved.json)
            web_device = next(row for row in self.admin.get('/api/v1/devices', base_url=self.base).json['devices']
                              if row['id'] == device_id)
            self.assertEqual(web_device['group_id'], group_id)
            schedules = {row['id'] for row in self.call(self.sync, token=token).json['schedules']}
            expected = {direct.json['schedule']['id']}
            if group_id:
                expected.add(grouped['schedule']['id'])
            self.assertEqual(schedules, expected)
            self.assertEqual([item['text'] for item in self.call(display_path, token=token).json['events']],
                             ['Device memo'])

    def test_import_prevents_replaying_a_mobile_broadcast_even_when_content_matches(self):
        backup = self.admin.get('/api/backup', base_url=self.base).json
        path = self.mobile + '/reminders'
        info = self.call(path).json
        data = dict(text='Notice', display_date=info['display_date'], audience='public')
        self.assertEqual(self.call(path, 'POST', data, match=info['revision']).status_code, 201)
        restored = self.admin.post('/api/backup', base_url=self.base, json=backup,
                                   headers={'X-CSRF-Token': self.csrf})
        self.assertEqual(restored.status_code, 200)
        self.assertNotEqual(self.call(path).json['revision'], info['revision'])
        self.assertEqual(self.call(path, 'POST', data, match=info['revision']).status_code, 409)
        self.assertEqual(clock.load_notes(), [])

    def test_old_app_request_cannot_republish_a_restricted_or_deleted_memo(self):
        path = self.mobile + '/reminders'
        public = '/api/time?memos=1'
        info = self.call(path).json
        body = dict(text='Notice', display_date=info['display_date'], audience='public')

        def send():
            return self.call(path, 'POST', body, match=info['revision'])

        self.assertEqual(send().status_code, 201)
        page = self.admin.get('/admin', base_url=self.base).text
        version = page.split('name="note_revision" value="', 1)[1].split('"', 1)[0]
        form = dict(note_text='Private', audience='paired', note_revision=version, csrf_token=self.csrf)
        self.assertEqual(self.admin.post('/schedule/1', base_url=self.base, data=form).status_code, 302)
        self.assertEqual(send().status_code, 409)
        self.assertEqual(self.admin.get(public).json['public_memos'], [])
        self.assertEqual(len(clock.load_notes()), 1)
        self.admin.post('/delete/1', base_url=self.base, data=dict(csrf_token=self.csrf))
        self.assertEqual(clock.load_notes(), [])
        self.assertEqual(send().status_code, 409)
        self.assertEqual(self.admin.get(public).json['public_memos'], [])

    def test_shared_memo_audiences_require_explicit_scopes_and_expire_together(self):
        path = self.mobile + '/reminders'
        self.assertEqual(self.call(self.mobile + '/targets').json['memo_audiences'], ['paired', 'selected', 'public'])
        group = self.group()
        device_id, token = self.join(group['id'])
        _, other = self.join(self.group('Kitchen')['id'])
        display = f'{self.mobile}/devices/{device_id}/display-settings'
        revision = self.call(display).json['revision']
        self.assertEqual(self.call(display, 'PATCH', dict(display_overrides={'timezone_offset': -5},
                                                         revision=revision)).status_code, 200)
        instant = datetime.fromisoformat('2026-12-05T15:59:00+00:00')

        class ReminderClock(datetime):
            @classmethod
            def now(cls, tz=None):
                return instant.astimezone(tz)

        def events(credential):
            return [row['text'] for row in self.call('/api/v2/device/display', token=credential).json['events']]

        with patch.object(clock, 'datetime', ReminderClock):
            initial = self.call(path).json
            self.assertEqual(initial['display_date'], '2026-12-05')
            base = dict(text='  All screens  ', display_date='2026-12-05')
            public = dict(base, audience='public')
            self.assertEqual(self.admin.post(path, base_url=self.base, json=public).status_code, 401)
            self.assertEqual(self.call(path, 'POST', public, token=token).status_code, 401)
            self.assertEqual(self.call(path, 'POST', public).status_code, 428)
            targets = dict(group_ids=[group['id']], device_ids=[device_id])
            for bad in (base, dict(base, audience='legacy'), dict(public, targets=targets), dict(public, text=' '),
                        dict(public, text='x' * 1001), dict(public, display_date=None), dict(base, audience='selected'),
                        dict(base, audience='selected', targets=dict(group_ids=[], device_ids=[])),
                        dict(base, audience='selected', targets=dict(group_ids='all', device_ids=[]))):
                self.assertEqual(self.call(path, 'POST', bad, match=initial['revision']).status_code, 400, bad)
            self.assertEqual(clock.load_notes(), [])
            for body in (public, dict(base, text='My clocks', audience='paired'),
                         dict(base, text='Bedroom', audience='selected', targets=targets)):
                version = self.call(path).json['revision']
                created = self.call(path, 'POST', body, match=version)
                self.assertEqual(created.status_code, 201, created.json)
                self.assertEqual(self.call(path, 'POST', body, match=self.call(path).json['revision']).status_code, 200)
            self.assertEqual(created.json['reminder']['targets'], dict(device_ids=[], group_ids=[group['id']]))
            self.assertEqual(len(clock.load_notes()), 3)
            self.assertEqual(self.admin.get('/api/time?memos=1').json['public_memos'], [dict(text='All screens', time='')])
            self.assertEqual(events(token), ['All screens', 'My clocks', 'Bedroom'])
            self.assertEqual(events(other), ['All screens', 'My clocks'])
            instant += timedelta(minutes=1)
            self.assertEqual(self.admin.get('/api/time?memos=1').json['public_memos'], [])
            self.assertEqual(events(token), [])
            self.assertEqual(events(other), [])
            stale = self.call(path, 'POST', public)
            self.assertEqual((stale.status_code, stale.json['code']), (409, 'reminder_day_changed'))

    def test_mobile_reminder_is_private_to_the_device_and_expires_at_its_midnight(self):
        group = self.group()
        invitation = self.call(f"{self.mobile}/groups/{group['id']}/invite", 'POST', {'capacity': 2}).json['code']
        device_id, device_token = self.join(group['id'], invite_code=invitation)
        _, other_token = self.join(group['id'], invite_code=invitation)
        self.assertIs(self.call(self.mobile + '/targets').json['desk_reminders'], True)
        device_path = f'{self.mobile}/devices/{device_id}'
        display_path = device_path + '/display-settings'
        version = self.call(display_path).json['revision']
        saved = self.call(display_path, 'PATCH', dict(display_overrides={'timezone_offset': -5}, revision=version))
        self.assertEqual(saved.status_code, 200, saved.json)
        reminder_path = device_path + '/reminders'
        body = {'text': '  出門記得帶雨傘  ', 'display_date': '2026-12-04'}
        self.assertEqual(self.admin.post(reminder_path, base_url=self.base, json=body).status_code, 401)
        self.assertEqual(self.call(reminder_path, 'POST', body, token=device_token).status_code, 401)

        instant = datetime.fromisoformat('2026-12-05T04:50:00+00:00')

        class ReminderClock(datetime):
            @classmethod
            def now(cls, tz=None):
                return instant.astimezone(tz)

        with patch.object(clock, 'datetime', ReminderClock):
            self.assertEqual(self.call(reminder_path).json, {'display_date': '2026-12-04'})
            self.assertEqual(self.call(reminder_path, 'POST', dict(body, group_id=group['id'])).status_code, 400)
            self.assertEqual(self.call(reminder_path, 'POST', dict(body, text='  ')).status_code, 400)
            self.assertEqual(self.call(reminder_path, 'POST', dict(body, text='a' * 1001)).status_code, 400)
            self.assertFalse(Path(clock.NOTES_FILE).exists())
            old, _ = clock.save_note('Previously assigned reminder', '')
            with clock.app.test_request_context('/'):
                owner = clock.auth_service().owner_id()
                clock.group_service().update_group(owner, group['id'], {'content': {'manual_note_ids': [old['id']]}})
            deleted = self.admin.post(f"/delete/{old['id']}", base_url=self.base, headers={'X-CSRF-Token': self.csrf})
            self.assertEqual(deleted.status_code, 302)
            with ThreadPoolExecutor(2) as pool:
                results = list(pool.map(lambda _: self.call(reminder_path, 'POST', body), range(2)))
            self.assertEqual(sorted(result.status_code for result in results), [200, 201])
            note = results[0].json['reminder']
            self.assertEqual(results[1].json['reminder'], note)
            self.assertGreater(note['id'], old['id'])
            self.assertEqual(clock.load_notes(), [note])
            self.assertEqual(note['due_date'], '2026-12-04')
            self.assertEqual(note['targets'], dict(group_ids=[], device_ids=[device_id]))

            target_display = '/api/v2/device/display'
            events = self.call(target_display, token=device_token, headers={'X-WebClock-Event-Kinds': '1'}).json['events']
            self.assertEqual(events, [dict(text='出門記得帶雨傘', time='', kind='reminder')])
            self.assertEqual(self.call(target_display, token=other_token).json['events'], [])
            instant += timedelta(minutes=10)
            self.assertEqual(self.call(target_display, token=device_token).json['events'], [])
            repeated = self.call(reminder_path, 'POST', body)
            self.assertEqual((repeated.status_code, repeated.json['code']), (409, 'reminder_day_changed'))
            self.assertEqual(self.call(reminder_path).json, {'display_date': '2026-12-05'})
            self.assertEqual(clock.load_notes(), [note])

        version = self.call(device_path).json['device']['revision']
        disabled = self.call(device_path + '/authorization', 'PATCH', {'enabled': False}, match=version)
        self.assertEqual(disabled.status_code, 200, disabled.json)
        self.assertEqual(self.call(reminder_path, 'POST', body).status_code, 403)
        self.assertEqual(clock.load_notes(), [note])

    def test_concurrent_edits_create_replay_and_stale_skip(self):
        group = self.group()
        created, body = self.create_alarm(group['id'])
        path = self.mobile + '/alarms/' + created['schedule']['id']
        other = self.issue('another phone')
        self.assertEqual(self.call(path, 'PATCH', {'time': '06:00'}).status_code, 428)
        with ThreadPoolExecutor(2) as pool:
            first = pool.submit(self.call, path, 'PATCH', {'time': '08:00'}, self.token, created['revision'])
            second = pool.submit(self.call, path, 'PATCH', {'time': '09:00'}, other, created['revision'])
            self.assertEqual(sorted([first.result().status_code, second.result().status_code]), [200, 409])
        current = self.call(path).json
        self.assertIn(current['schedule']['time'], ('08:00', '09:00'))
        replay = self.call(self.mobile + '/alarms', 'POST', body)
        self.assertEqual(replay.status_code, 200)
        self.assertTrue(replay.json['replayed'])
        self.assertEqual(len(self.call(self.mobile + '/alarms').json['schedules']), 1)
        self.assertEqual(self.call(self.mobile + '/alarms', 'POST',
                                   dict(body, schedule=dict(body['schedule'], time='10:00'))).status_code, 409)
        now = datetime.fromisoformat('2026-12-02T02:00:00+08:00')
        with patch('webclock.api.management.taipei_now', return_value=now):
            stale = self.call(path + '/skip-next', 'POST', {'expected_occurrence': '2026-12-01T08:00:00+08:00'},
                              match=current['revision'])
            self.assertEqual(stale.json['code'], 'occurrence_changed')
        self.assertEqual(self.call(path, 'DELETE', match=current['revision']).status_code, 200)
        self.assertEqual(self.call(self.mobile + '/alarms', 'POST', body).status_code, 200)
        self.assertEqual(self.call(path).status_code, 404)

    def test_phone_pairing_checks_the_selected_group_before_using_a_seat(self):
        room, other = self.group(), self.group('Other')
        self.assertIs(self.call(self.mobile + '/targets').json['desk_pairing'], True)
        invite_path = f"{self.mobile}/groups/{room['id']}/invite"
        created = self.call(invite_path, 'POST', {'capacity': 1})
        self.assertEqual(created.status_code, 201)
        invitation = created.json
        before = self.call(invite_path)
        self.assertEqual(before.headers['ETag'], f'"{before.json["revision"]}"')
        self.assertEqual(invitation['revision'], before.json['revision'])
        self.assertNotIn('code', before.json['invite'])
        headers = {'X-WebClock-Client': 'native-v1'}
        prepared = clock.app.test_client().post('/api/v2/device/token/prepare', base_url=self.base,
                                                 json={}, headers=headers).json
        path = '/api/v2/device/token/join'
        data = dict(attempt_id=prepared['attempt_id'], code=invitation['code'], group_id=room['id'])
        token = prepared['token']
        identity_path = '/api/v2/device/identity'
        pending = self.call(identity_path, token=token)
        self.assertEqual((pending.status_code, pending.json['code']), (401, 'device_authentication_required'))
        self.assertEqual(self.call('/api/v2/device/display', token=token).status_code, 401)
        rejected = self.call(path, 'POST', dict(data, group_id=other['id']), token, headers=headers)
        self.assertEqual(rejected.json['code'], 'invalid_invitation')
        self.assertEqual(self.call(invite_path).json['invite']['remaining'], 1)
        self.assertEqual(self.call(self.mobile + '/devices').json['devices'], [])

        joined = self.call(path, 'POST', data, token, headers=headers)
        self.assertEqual(joined.status_code, 201, joined.json)
        device_id = joined.json['identity']['device_id']
        again = self.call(path, 'POST', data, token, headers=headers)
        self.assertEqual(again.status_code, 200)
        self.assertEqual(again.json['identity']['device_id'], device_id)
        self.assertEqual(self.call(invite_path).json['invite']['used'], 1)
        cancelled = self.call(invite_path, 'DELETE', match=invitation['revision'])
        self.assertEqual((cancelled.status_code, cancelled.json['code']), (409, 'revision_conflict'))
        self.assertEqual(self.call(invite_path).json['invite']['status'], 'full')

        device_path = f'{self.mobile}/devices/{device_id}'
        device = self.call(device_path).json['device']
        moved = self.call(device_path + '/authorization', 'PATCH', {'group_id': other['id']}, match=device['revision'])
        self.assertEqual(moved.status_code, 200, moved.json)
        replay = self.call(path, 'POST', data, token, headers=headers)
        self.assertEqual(replay.json['code'], 'pairing_group_changed')
        group_path = f"{self.mobile}/groups/{room['id']}"
        revision = self.call(group_path).json['revision']
        self.assertEqual(self.call(group_path, 'DELETE', match=revision).status_code, 200)
        recovered = self.call(identity_path, token=token).json['identity']
        self.assertEqual((recovered['device_id'], recovered['group_id']), (device_id, other['id']))
        self.assertEqual(self.call('/api/v2/device/token/leave', 'POST', {}, token, headers=headers).status_code, 200)
        gone = self.call(identity_path, token=token)
        self.assertEqual((gone.status_code, gone.json['code']), (401, 'device_authentication_required'))
        retried = self.call(path, 'POST', data, token, headers=headers)
        self.assertEqual((retried.status_code, retried.json['code']), (409, 'join_attempt_conflict'))

    def test_server_default_sound_applies_to_mobile_creation_and_replay(self):
        group_id = self.group()['id']
        headers = {'X-CSRF-Token': self.csrf}
        with patch.object(clock, 'display_settings', dict(clock.DEFAULT_SETTINGS)):
            response = self.admin.post('/api/control', base_url=self.base, headers=headers,
                                       json={'default_alarm_sound': 'silent'})
            self.assertEqual(response.status_code, 200)
            created, body = self.create_alarm(group_id)
            self.assertEqual(created['schedule']['browser_sound'], 'silent')

            response = self.admin.post('/api/control', base_url=self.base, headers=headers,
                                       json={'default_alarm_sound': 'sonar'})
            self.assertEqual(response.status_code, 200)
            replay = self.call(self.mobile + '/alarms', 'POST', body)
            self.assertEqual(replay.status_code, 200)
            self.assertEqual(replay.json['schedule']['browser_sound'], 'silent')

            body['request_id'] = 'explicit-sound-choice'
            body['schedule']['browser_sound'] = 'beep'
            explicit = self.call(self.mobile + '/alarms', 'POST', body)
            self.assertEqual(explicit.status_code, 201)
            self.assertEqual(explicit.json['schedule']['browser_sound'], 'beep')

    def test_group_and_device_ids_survive_names_and_cannot_collide_with_legacy_writes(self):
        group = self.group()
        self.assertNotEqual(group['id'], self.group(group['name'])['id'])
        legacy = 'b' * 32
        self.assertEqual(self.call('/api/v1/device/register', 'POST', {'id': legacy, 'name': 'Old'}).status_code, 201)
        paired, token = self.join(group['id'], collision=legacy)
        self.assertNotEqual(paired, legacy)
        self.assertEqual(self.call('/api/v1/device/register', 'POST', {'id': paired, 'name': 'Collision'}).json['code'],
                         'device_id_reserved')
        self.assertEqual(self.call('/api/v1/device/status', 'POST', {'id': paired}).json['code'], 'device_id_reserved')
        path = f'{self.mobile}/devices/{paired}'
        self.assertEqual(self.call(path + '/sync', 'POST', {'action': 'sync'}).json['code'], 'device_not_reported')
        self.assertEqual(self.call('/api/v2/device/status', 'POST', {'name': 'Desk'}, token).status_code, 200)
        current = self.call(path).json['device']
        renamed = self.call(path, 'PATCH', {'name': 'New desk'}, match=current['revision']).json['device']
        self.assertEqual((renamed['id'], renamed['name']), (paired, 'New desk'))
        path = f"{self.mobile}/groups/{group['id']}"
        updated = self.call(path, 'PATCH', {'name': 'New room'}, match=group['revision'])
        self.assertEqual(updated.json['id'], group['id'])
        self.assertEqual(self.call('/api/v2/device/identity', token=token).json['identity']['group_id'], group['id'])

    def test_hardware_capabilities_reach_mobile_alarm_targets_without_renaming_the_device(self):
        device_id, token = self.join(self.group()['id'])
        path = '/api/v2/device/status'
        caps = dict(display=True, audio=False, vibration=False, light=True)
        reported = self.call(path, 'POST', dict(name='床頭燈', capabilities=caps), token)
        self.assertEqual(reported.status_code, 200, reported.json)
        self.assertEqual(self.call(path, 'POST', {}, token).status_code, 200)
        for key in ('light', 'vibration'):
            self.assertEqual(self.call(path, 'POST', dict(capabilities={key: 1}), token).status_code, 400)
        for route in ('/targets', '/devices'):
            row = next(d for d in self.call(self.mobile + route).json['devices'] if d['id'] == device_id)
            self.assertEqual(row['name'], '床頭燈')
            self.assertEqual(row['capabilities'], caps)
        self.assertEqual(self.call(path, 'POST', dict(capabilities={'vibration': True}), token).status_code, 200)
        self.assertEqual(self.call(self.mobile + '/devices/' + device_id).json['device']['capabilities'],
                         {'vibration': True})

    def test_device_acknowledgement_uses_lease_order_and_clock_readiness(self):
        group = self.group()
        device, token = self.join(group['id'])
        alarm, _ = self.create_alarm(group['id'])
        path = self.mobile + '/alarms/' + alarm['schedule']['id']
        status = f'{self.mobile}/devices/{device}/alarm-sync'
        before = self.call(self.sync, token=token).json
        self.assertEqual(len(before['schedules']), 1)
        self.assertEqual(before['schedules'][0]['ring_duration_minutes'], 10)
        self.assertNotIn('targets', before['schedules'][0])
        report = dict(revision=before['revision'], sequence=1, clock_ready=False, lease_token=before['lease_token'])
        response = self.call(self.sync, 'POST', report, token)
        self.assertEqual(response.status_code, 200, response.json)
        self.assertIsNone(response.json['report']['applied_at'])
        self.assertEqual(self.call(status).json['state'], 'clock_not_ready')
        ready = dict(report, sequence=2, clock_ready=True)
        applied = self.call(self.sync, 'POST', ready, token)
        self.assertEqual(applied.status_code, 200, applied.json)
        self.assertEqual(self.call(self.sync, 'POST', ready, token).json, applied.json)
        self.assertEqual(self.call(self.sync, 'POST', report, token).json['code'], 'stale_alarm_ack')
        self.assertEqual(self.call(status).json['state'], 'applied')
        with patch.object(clock.time, 'time', return_value=(before['lease']['expires_at'] + 1) / 1000):
            self.assertEqual(self.call(self.sync, 'POST', dict(ready, sequence=3), token).json['code'],
                             'alarm_lease_invalid')
        edit = self.call(path, 'PATCH', {'enabled': False, 'ring_duration_minutes': 4}, match=alarm['revision'])
        self.assertEqual(edit.status_code, 200, edit.json)
        self.assertEqual(self.call(self.sync, token=token).json['schedules'][0]['ring_duration_minutes'], 4)
        self.assertEqual(self.call(self.sync, 'POST', dict(ready, sequence=3), token).json['code'],
                         'alarm_snapshot_changed')
        self.assertEqual(self.call(status).json['state'], 'pending')
        deleted = self.call(path, 'DELETE', match=edit.json['revision'])
        self.assertEqual(deleted.status_code, 200, deleted.json)
        deliveries = path + '/deliveries?device_id=' + device
        self.assertFalse(self.call(deliveries).json['deliveries'][0]['desired'])
        after = self.call(self.sync, token=token).json
        self.assertEqual(after['schedules'], [])
        self.assertEqual(self.call(self.sync, 'POST', dict(ready, sequence=3, revision=after['revision'],
                                    lease_token=after['lease_token']), token).status_code, 200)
        self.assertEqual(self.call(deliveries).json['deliveries'][0]['state'], 'applied')

    def test_no_matching_workdays_do_not_displace_a_daily_alarm(self):
        row = dict(rule={}, enabled=True, time='07:00', name='Wake', skipped_occurrences=[],
                   browser_sound='classic', browser_volume=100)
        rows = [dict(row, id=str(i), skip_holidays=True) for i in range(64)]
        rows.append(dict(row, id='z', skip_holidays=False))
        identity = dict(owner_id='owner', device_id='desk', group_id='g',
                        credential_generation=1, assignment_revision=1)
        with patch('webclock.app.managed_content', return_value=(None, None, rows, None)), \
             patch('webclock.app.desk_workday_dates', return_value=[]):
            snapshot = clock.managed_alarm_snapshot(identity)
        self.assertEqual(len(snapshot['schedules']), 64)
        self.assertEqual([s['id'] for s in snapshot['schedules'] if s['enabled']], ['z'])
        self.assertNotIn('z', snapshot['unsupported_schedule_ids'])

    def test_mobile_holiday_filter_reaches_desk_and_can_be_removed(self):
        group = self.group()
        _, token = self.join(group['id'])
        alarm, _ = self.create_alarm(group['id'], rule={'weekdays': [1, 2, 3, 4, 5]}, skip_holidays=True)
        self.assertTrue(alarm['schedule']['skip_holidays'])
        with patch('webclock.app.datetime', wraps=datetime) as wall:
            wall.now.return_value = datetime(2026, 12, 24, 23, 59, tzinfo=clock.TAIPEI)
            snapshot = self.call(self.sync, token=token).json
        self.assertNotIn('skip_holidays', snapshot['schedules'][0])
        self.assertEqual(snapshot['unsupported_schedule_ids'], [])
        dates = snapshot['schedules'][0]['rule']['dates']
        self.assertIn('2026-12-24', dates)
        self.assertIn('2026-12-28', dates)
        self.assertNotIn('2026-12-25', dates)
        self.assertNotIn('2027-01-01', dates)
        with patch('webclock.app.desk_workday_dates', return_value=[]):
            dormant = self.call(self.sync, token=token).json['schedules'][0]
            self.assertFalse(dormant['enabled'])
        self.assertEqual(clock.desk_workday_dates(alarm['schedule'], date(2028, 1, 4)), [])
        result = self.call(self.mobile + '/alarms/' + alarm['schedule']['id'], 'PATCH',
                           {'skip_holidays': False}, match=alarm['revision'])
        self.assertEqual(result.status_code, 200, result.json)
        self.assertEqual(self.call(self.sync, token=token).json['schedules'][0]['rule'], {'weekdays': [1, 2, 3, 4, 5]})

    def test_alarm_card_offers_follow_clock_readiness_renewal_and_scope(self):
        group = self.group()
        device, token = self.join(group['id'])
        alarm, _ = self.create_alarm(group['id'])
        alarm_id = alarm['schedule']['id']

        def offers():
            response = self.call(self.mobile + '/devices')
            self.assertEqual(response.status_code, 200)
            return response.json['alarm_offers']

        with patch('webclock.services.device_service.time.monotonic', return_value=10) as tick:
            self.call(self.sync, 'HEAD', token=token)
            self.assertNotIn(device, offers())
            snapshot = self.call(self.sync, token=token).json
            self.assertEqual(offers()[device], dict(state='pending', schedules={alarm_id: alarm['revision']},
                                                    unsupported_schedule_ids=[]))
            report = dict(revision=snapshot['revision'], lease_token=snapshot['lease_token'],
                          sequence=1, clock_ready=False)
            self.assertEqual(self.call(self.sync, 'POST', report, token).status_code, 200)
            self.assertEqual(offers()[device]['state'], 'clock_not_ready')
            self.assertEqual(self.call(self.sync, 'POST', dict(report, sequence=2, clock_ready=True), token).status_code, 200)
            self.assertEqual(offers()[device]['state'], 'applied')

            tick.return_value = 200
            renewal = self.call(self.sync, token=token).json
            self.assertEqual(renewal['revision'], snapshot['revision'])
            tick.return_value = 311
            self.assertEqual(offers()[device]['state'], 'applied')
            tick.return_value = 500
            self.assertEqual(offers()[device]['state'], 'expired')

            edit = self.call(f'{self.mobile}/alarms/{alarm_id}', 'PATCH', {'time': '08:30'}, match=alarm['revision'])
            self.assertEqual(offers()[device]['schedules'][alarm_id], alarm['revision'])
            self.call(self.sync, token=token)
            self.assertEqual(offers()[device]['schedules'][alarm_id], edit.json['revision'])
            self.assertEqual(offers()[device]['state'], 'pending')

            row = self.call(f'{self.mobile}/devices/{device}').json['device']
            moved = self.call(f'{self.mobile}/devices/{device}/authorization', 'PATCH',
                              {'group_id': self.group('Other')['id']}, match=row['revision'])
            self.assertEqual(moved.status_code, 200, moved.json)
            self.assertNotIn(device, offers())

    def test_device_snapshot_keeps_supported_alarms_when_over_capacity(self):
        group = self.group()
        _, token = self.join(group['id'])
        rows = [dict(id=f'alarm-{n:02d}', name=f'Alarm {n}', time='07:30', enabled=n != 0,
                     targets=dict(group_ids=[group['id']], device_ids=[])) for n in range(65)]
        clock.save_json(Path(clock.SETTINGS_FILE).parent / 'schedules.json', rows)
        response = self.call(self.sync, token=token)
        self.assertEqual(response.status_code, 200, response.json)
        self.assertEqual(len(response.json['schedules']), 64)
        self.assertEqual(response.json['unsupported_schedule_ids'], ['alarm-00'])
        self.assertTrue(all(row['enabled'] for row in response.json['schedules']))
