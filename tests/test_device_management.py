"""Management lists and revocation follow authority, never observation IDs."""
from copy import deepcopy
from datetime import datetime, timedelta
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import app as clock
from webclock.services import retention
from webclock.services.auth_service import AuthService
from webclock.services.device_access_service import DeviceAccessService, _RATE_WINDOWS
from webclock.services.device_service import DeviceService
from webclock.services.schedule_service import TAIPEI, save_schedules
from webclock.services.storage import load_json, save_json


class DeviceManagementTest(unittest.TestCase):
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
        self.devices = DeviceService(self.root / 'devices.json')
        self.client = clock.app.test_client()
        csrf = self.call('/api/csrf').json['csrf_token']
        self.call('/login', 'POST', data={'username': 'owner', 'password': 'a-long-test-password', 'csrf_token': csrf})
        self.csrf = self.call('/api/csrf').json['csrf_token']
        self.headers = {'X-CSRF-Token': self.csrf}

    def call(self, path, method='GET', **kwargs):
        return self.client.open(path, method=method, base_url='https://localhost', **kwargs)

    def service(self):
        with clock.app.test_request_context('/'):
            return clock.group_service()

    def device(self, name='Device', owner=None, observed=True):
        owner = owner or self.owner
        service = self.service()
        group = service.create_group(owner, {'name': name})
        invite = service.create_invite(owner, group['id'])
        attempt = service.prepare(owner, name)
        identity = service.join(owner, attempt['token'], attempt['attempt_id'], invite['code'], name)['identity']
        if observed:
            self.devices.register({'id': identity['device_id'], 'name': name})
        client = clock.app.test_client()
        client.set_cookie('webclock_device', attempt['token'], path='/api/v2/device')
        return dict(identity=identity, attempt=attempt, client=client, invite=invite)

    def device_call(self, device, path='display', method='GET', **kwargs):
        return device['client'].open('/api/v2/device/' + path, method=method, base_url='https://localhost', **kwargs)

    def rows(self):
        response = self.call('/api/v1/devices')
        self.assertEqual(response.status_code, 200, response.text)
        return {row['id']: row for row in response.json['devices']}

    def remove(self, device):
        return self.call('/api/v1/devices/' + device['identity']['device_id'], 'DELETE', headers=self.headers)

    def update_authorization(self, device, data):
        return self.call('/api/v1/devices/' + device['identity']['device_id'] + '/authorization',
                         'PATCH', json=data, headers=self.headers)

    def display_settings(self, device, overrides=None, revision=None):
        path = '/api/v1/devices/' + device['identity']['device_id'] + '/display-settings'
        if overrides is None:
            return self.call(path)
        revision = revision or self.call(path).json['revision']
        return self.call(path, 'PATCH', headers=self.headers,
                         json=dict(display_overrides=overrides, revision=revision))

    def test_pairing_code_registers_an_ungrouped_device_and_allows_assigning_it_later(self):
        code_path = '/api/v1/devices/pairing-code'
        self.assertEqual(self.call('/api/v1/groups').json['groups'], [])
        issued = self.call(code_path, 'POST', json={'capacity': 2}, headers=self.headers)
        self.assertEqual(issued.status_code, 201, issued.text)
        self.assertIsNone(issued.json['group_id'])
        self.assertEqual(issued.headers['Cache-Control'], 'no-store')
        code = issued.json['code']
        self.assertNotIn('code', self.call(code_path).json['invite'])
        security = self.call('/api/security')
        self.assertEqual(security.status_code, 200, security.text)
        self.assertEqual(security.json['invites'][0]['cancel_url'], code_path)

        client = clock.app.test_client(use_cookies=False)
        native = {'X-WebClock-Client': 'native-v1'}
        base = dict(base_url='https://localhost')
        prepared = client.post('/api/v2/device/token/prepare', headers=native, json={}, **base)
        self.assertEqual(prepared.status_code, 201, prepared.text)
        native['Authorization'] = 'Bearer ' + prepared.json['token']
        join_body = dict(attempt_id=prepared.json['attempt_id'], code=code, group_id=None)

        def join():
            return client.post('/api/v2/device/token/join', headers=native, json=join_body, **base)

        paired = join()
        self.assertEqual(paired.status_code, 201, paired.text)
        identity = paired.json['identity']
        self.assertIsNone(identity['group_id'])
        device_id = identity['device_id']
        self.assertTrue(self.rows()[device_id]['group_enabled'])
        display = client.get('/api/v2/device/display', headers=native, **base)
        self.assertEqual(display.status_code, 200, display.text)
        self.assertEqual(display.json['events'], [])

        service = self.service()
        group = service.create_group(self.owner, {'name': 'Study'})
        service.create_invite(self.owner, group['id'])
        authorization = '/api/v1/devices/' + device_id + '/authorization'
        assigned = self.call(authorization, 'PATCH', headers=self.headers, json={'group_id': group['id']})
        self.assertEqual(assigned.status_code, 200, assigned.text)
        self.assertEqual(assigned.json['device']['group_id'], group['id'])
        replay = join()
        self.assertEqual(replay.status_code, 200, replay.text)
        self.assertEqual(replay.json['identity']['device_id'], device_id)
        self.assertEqual(self.call(code_path).json['invite']['used'], 1)
        detached = self.call(authorization, 'PATCH', headers=self.headers, json={'group_id': None})
        self.assertEqual(detached.status_code, 200, detached.text)
        self.assertIsNone(detached.json['device']['group_id'])
        self.assertGreater(detached.json['device']['assignment_revision'], assigned.json['device']['assignment_revision'])
        save_json(self.root / 'manual_notes.json', [
            dict(id=1, text='For this clock', due_date='', targets={'group_ids': [], 'device_ids': [device_id]}),
            dict(id=2, text='For the study group', due_date='', targets={'group_ids': [group['id']], 'device_ids': []}),
        ])
        display = client.get('/api/v2/device/display', headers=native, **base)
        self.assertEqual([row['text'] for row in display.json['events']], ['For this clock'])

        self.assertEqual(self.call(code_path, 'DELETE', headers={**self.headers, 'If-Match': '"stale"'}).status_code, 412)
        current = self.call(code_path)
        closed = self.call(code_path, 'DELETE', headers={**self.headers, 'If-Match': current.headers['ETag']})
        self.assertEqual(closed.status_code, 200, closed.text)
        self.assertEqual(closed.json['invite']['status'], 'closed')
        self.assertEqual(service.get_invite(self.owner, group['id'])['status'], 'active')

    def test_device_content_api_keeps_peers_isolated_and_checks_stale_writes(self):
        save_json(self.root / 'manual_notes.json', [dict(id=1, text='Shared', due_date=''),
                                                   dict(id=2, text='Device only', due_date='')])
        device = self.device('Bedroom')
        service, device_id = self.service(), device['identity']['device_id']
        service.update_group(self.owner, device['identity']['group_id'], {'content': {'manual_note_ids': [1]}})
        attempt = service.prepare(self.owner, 'peer')
        peer = service.join(self.owner, attempt['token'], attempt['attempt_id'], device['invite']['code'], 'peer')['identity']
        path = '/api/v1/devices/' + device_id + '/content-settings'
        initial = self.call(path)
        self.assertEqual(initial.status_code, 200, initial.text)
        before = self.device_call(device)
        body = dict(content_overrides={'manual_note_ids': [2]}, revision=initial.json['revision'])
        result = self.call(path, 'PATCH', json=body, headers=self.headers)
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(result.json['effective_content']['manual_note_ids'], [2])
        self.assertEqual(result.json['sources']['manual_note_ids'], 'device')
        after = self.device_call(device, headers={'If-None-Match': before.headers['ETag']})
        self.assertEqual(after.status_code, 200)
        self.assertEqual([row['text'] for row in after.json['events']], ['Device only'])
        self.assertNotEqual(after.json['schedule_revision'], before.json['schedule_revision'])
        self.assertEqual(service.get_group(self.owner, peer['group_id'], peer['device_id'])['content']['manual_note_ids'], [1])
        self.assertEqual(self.call(path, 'PATCH', json=body, headers=self.headers).status_code, 409)
        fresh = self.call(path).json
        reset = self.call(path, 'PATCH', json=dict(content_overrides={}, revision=fresh['revision']), headers=self.headers)
        self.assertEqual(reset.status_code, 200)
        self.assertEqual(reset.json['effective_content']['manual_note_ids'], [1])
        self.assertEqual(self.rows()[device_id]['content_settings'], reset.json)

    def test_deleted_reminder_assignments_do_not_apply_to_new_reminder(self):
        for overriding in (False, True):
            with self.subTest(device_override=overriding):
                save_json(self.root / 'manual_notes.json', [dict(id=1, text='Assigned', due_date='')])
                device = self.device('Override' if overriding else 'Group')
                identity = device['identity']
                if overriding:
                    path = '/api/v1/devices/' + identity['device_id'] + '/content-settings'
                    current = self.call(path).json
                    result = self.call(path, 'PATCH', headers=self.headers, json=dict(
                        content_overrides={'manual_note_ids': [1]}, revision=current['revision']))
                    self.assertEqual(result.status_code, 200, result.text)
                else:
                    self.service().update_group(self.owner, identity['group_id'], {'content': {'manual_note_ids': [1]}})
                self.assertEqual([row['text'] for row in self.device_call(device).json['events']], ['Assigned'])
                self.assertEqual(self.call('/delete/1', 'POST', headers=self.headers).status_code, 302)
                service = self.service()
                if overriding:
                    assignments = service.get_device_content(self.owner, identity['device_id'])['content_overrides']
                else:
                    assignments = service.get_group(self.owner, identity['group_id'])['content']
                self.assertEqual(assignments['manual_note_ids'], [])
                result = self.call('/add', 'POST', data={'note_text': 'Unassigned'}, headers=self.headers)
                self.assertEqual(result.status_code, 302, result.text)
                self.assertEqual(load_json(self.root / 'manual_notes.json', [])[0]['id'], 2)
                self.assertEqual(self.device_call(device).json['events'], [])

    def test_failed_reminder_delete_restores_group_assignment(self):
        notes_path = self.root / 'manual_notes.json'
        save_json(notes_path, [dict(id=1, text='Assigned', due_date='')])
        device = self.device()
        group_id = device['identity']['group_id']
        service = self.service()
        original = service.update_group(self.owner, group_id, {'content': {'manual_note_ids': [1]}})

        def save_except_notes(path, rows):
            if path == notes_path:
                raise OSError('Disk full')
            save_json(path, rows)

        with patch.object(clock, 'save_json', side_effect=save_except_notes):
            self.assertEqual(self.call('/delete/1', 'POST', headers=self.headers).status_code, 500)
        self.assertEqual(service.get_group(self.owner, group_id)['revision'], original['revision'])
        self.assertEqual([row['text'] for row in self.device_call(device).json['events']], ['Assigned'])

    def test_paired_calendar_alarm_keeps_remaining_sources_without_retargeting(self):
        sources = [dict(id=key, name=key, provider='google', url=f'https://calendar.example/{key}.ics',
                        display_enabled=False) for key in ('removed', 'remaining')]

        def set_sources(rows):
            response = self.call('/api/calendar', 'POST', json={'sources': rows}, headers=self.headers)
            self.assertEqual(response.status_code, 200, response.text)

        set_sources(sources)
        device = self.device()
        group_id = device['identity']['group_id']
        link = dict(mode='event', source_ids=['removed', 'remaining'], offset_minutes=0)
        target = dict(source_id='removed', uid='meeting', scope='series')
        save_schedules(self.root, [
            dict(id='multi', name='All linked events', time='08:00', calendar_link=link),
            dict(id='specific', name='Selected meeting', time='08:00', calendar_link=dict(link, target=target)),
        ])
        self.service().update_group(self.owner, group_id, {'content': {'schedule_ids': ['multi', 'specific']}})
        set_sources(sources[1:])
        starts_at = int((datetime.now(TAIPEI) + timedelta(minutes=5)).timestamp() * 1000)
        event = dict(source_id='remaining', uid='meeting', starts_at=starts_at)
        with patch.object(clock, 'get_calendar_events', return_value=[event]):
            response = self.device_call(device, 'browser-alarms')
        self.assertEqual(response.status_code, 200, response.text)
        self.assertEqual(response.json['enabled_ids'], ['multi'])
        self.assertEqual([row['id'] for row in response.json['alarms']], ['multi'])
        self.service().update_group(self.owner, group_id, {'content': {'schedule_ids': ['multi']}})
        set_sources([])
        self.assertEqual(self.device_call(device, 'browser-alarms').json['alarms'], [])

    def test_device_content_api_requires_owner_csrf_and_rechecks_inflight_changes(self):
        device, foreign = self.device('Own'), self.device('Foreign', owner='other')
        path = '/api/v1/devices/' + device['identity']['device_id'] + '/content-settings'
        initial = self.call(path).json
        body = dict(content_overrides={'manual_note_ids': []}, revision=initial['revision'])
        anonymous = clock.app.test_client()
        for method in ('GET', 'PATCH'):
            self.assertEqual(anonymous.open(path, method=method, base_url='https://localhost', json=body).status_code, 401)
        for headers in ({}, dict(self.headers, Origin='https://foreign.invalid')):
            self.assertEqual(self.call(path, 'PATCH', json=body, headers=headers).status_code, 403)
        foreign_path = '/api/v1/devices/' + foreign['identity']['device_id'] + '/content-settings'
        self.assertEqual(self.call(foreign_path).status_code, 404)
        self.assertEqual(self.call(foreign_path, 'PATCH', json=body, headers=self.headers).status_code, 404)
        original = self.service().path.read_bytes()
        with patch('webclock.services.device_access_service.save_json', side_effect=OSError('disk full')):
            self.assertEqual(self.call(path, 'PATCH', json=body, headers=self.headers).status_code, 500)
        self.assertEqual(self.service().path.read_bytes(), original)
        save_json(self.root / 'manual_notes.json', [dict(id=1, text='Private', due_date='')])
        self.service().update_group(self.owner, device['identity']['group_id'], {'content': {'manual_note_ids': [1]}})
        respond = clock.managed_response
        def change_during_display(*args, **kwargs):
            service = self.service()
            settings = service.get_device_content(self.owner, device['identity']['device_id'])
            service.update_device_content(self.owner, device['identity']['device_id'],
                                          dict(content_overrides={'manual_note_ids': []}, revision=settings['revision']))
            return respond(*args, **kwargs)
        with patch.object(clock, 'managed_response', side_effect=change_during_display):
            denied = self.device_call(device)
        self.assertIn(denied.status_code, (403, 409))
        self.assertNotIn('ETag', denied.headers)
        self.assertNotIn('Private', denied.text)

    def test_device_display_inheritance_reset_move_and_peer_isolation(self):
        device = self.device('Bedroom')
        service, group_id = self.service(), device['identity']['group_id']
        attempt = service.prepare(self.owner, 'peer')
        peer = service.join(self.owner, attempt['token'], attempt['attempt_id'], device['invite']['code'], 'peer')['identity']
        service.update_group(self.owner, group_id, {'display_overrides': {'brightness': 30}})
        before = self.device_call(device)
        original = service._load()['devices'][device['identity']['device_id']]
        night = dict(clock.DEFAULT_NIGHT, enabled=False, brightness=0, black=False)
        overrides = dict(brightness=0, mode='black', time_format='12h', language='ja', night=night)
        result = self.display_settings(device, overrides)
        self.assertEqual(result.status_code, 200, result.text)
        self.assertEqual(result.json['effective_settings']['night'], night)
        self.assertEqual(result.json['sources']['brightness'], 'device')
        self.assertEqual(result.json['sources']['timezone_offset'], 'default')
        self.assertEqual(result.json['sources']['night.enabled'], 'device')
        self.assertEqual(service._load()['devices'][device['identity']['device_id']], dict(original, display_overrides=overrides))
        after = self.device_call(device, headers={'If-None-Match': before.headers['ETag']})
        self.assertEqual(after.status_code, 200)
        self.assertEqual(after.json['settings']['brightness'], 0)
        self.assertEqual(after.json['settings']['language'], 'ja')
        self.assertNotEqual(after.json['config_revision'], before.json['config_revision'])
        self.assertEqual(after.json['schedule_revision'], before.json['schedule_revision'])
        self.assertEqual(after.json['config_revision'], self.device_call(device, 'browser-alarms').json['config_revision'])
        service.update_group(self.owner, group_id, {'display_overrides': {'brightness': 40, 'timezone_offset': 9}})
        settings = self.display_settings(device).json
        self.assertEqual(settings['effective_settings']['brightness'], 0)
        self.assertEqual(settings['effective_settings']['timezone_offset'], 9)
        self.assertEqual(settings['sources']['timezone_offset'], 'group')
        self.assertEqual(service.get_device_display(self.owner, peer['device_id'])['effective_settings']['brightness'], 40)
        clock.display_settings['time_format'] = '12h'
        clock.display_settings['language'] = 'en'
        reset = self.display_settings(device, {}).json
        self.assertEqual(reset['display_overrides'], {})
        self.assertEqual(reset['effective_settings']['brightness'], 40)
        self.assertEqual(reset['effective_settings']['language'], 'en')
        self.assertEqual(reset['sources']['brightness'], 'group')
        self.assertEqual(reset['sources']['time_format'], 'default')
        self.assertNotIn('display_overrides', service._load()['devices'][device['identity']['device_id']])
        self.assertEqual(self.display_settings(device, {'brightness': 10}).status_code, 200)
        target = service.create_group(self.owner, {'name': 'Office', 'display_overrides': {'timezone_offset': -5}})
        moved = self.update_authorization(device, {'group_id': target['id']})
        self.assertEqual(moved.json['display_settings']['effective_settings']['brightness'], 10)
        self.assertEqual(moved.json['display_settings']['effective_settings']['timezone_offset'], -5)
        self.assertEqual(self.device_call(device).json['settings']['timezone_offset'], -5)
        self.assertEqual(self.rows()[device['identity']['device_id']]['display_settings'], moved.json['display_settings'])

    def test_clock_style_inheritance_reset_and_owner_isolation(self):
        device = self.device('Style device')
        service, group_id = self.service(), device['identity']['group_id']
        initial = self.display_settings(device).json
        self.assertEqual(initial['effective_settings']['clock_style'], 'classic')
        self.assertEqual(initial['sources']['clock_style'], 'default')
        service.update_group(self.owner, group_id, {'display_overrides': {'clock_style': 'flip'}})
        group_value = self.display_settings(device).json
        self.assertEqual(group_value['effective_settings']['clock_style'], 'flip')
        self.assertEqual(group_value['sources']['clock_style'], 'group')
        device_value = self.display_settings(device, {'clock_style': 'segment'}).json
        self.assertEqual(device_value['effective_settings']['clock_style'], 'segment')
        self.assertEqual(device_value['sources']['clock_style'], 'device')
        service.update_group(self.owner, group_id, {'display_overrides': {'clock_style': 'classic'}})
        self.assertEqual(self.display_settings(device).json['effective_settings']['clock_style'], 'segment')
        reset = self.display_settings(device, {}).json
        self.assertEqual(reset['effective_settings']['clock_style'], 'classic')
        self.assertEqual(reset['sources']['clock_style'], 'group')
        service.update_group(self.owner, group_id, {'display_overrides': {}})
        inherited = self.display_settings(device).json
        self.assertEqual(inherited['effective_settings']['clock_style'], 'classic')
        self.assertEqual(inherited['sources']['clock_style'], 'default')
        before = service.path.read_bytes()
        for invalid in ('neon', 'glass', 'orbit', 'paper'):
            self.assertEqual(self.display_settings(device, {'clock_style': invalid}).status_code, 400, invalid)
        self.assertEqual(service.path.read_bytes(), before)
        foreign = self.device('Foreign style device', owner='other-owner')
        self.assertEqual(self.display_settings(foreign).status_code, 404)
        clock.display_settings['clock_style'] = 'segment'
        self.assertEqual(self.display_settings(device).json['effective_settings']['clock_style'], 'segment')
        self.assertEqual(self.display_settings(device).json['sources']['clock_style'], 'default')

    def test_clock_theme_inheritance_and_validation(self):
        device = self.device('Theme device')
        service, group_id = self.service(), device['identity']['group_id']
        initial = self.display_settings(device).json
        self.assertEqual(initial['effective_settings']['clock_theme'], 'auto')
        self.assertEqual(initial['sources']['clock_theme'], 'default')
        service.update_group(self.owner, group_id, {'display_overrides': {'clock_theme': 'dark'}})
        group_value = self.display_settings(device).json
        self.assertEqual(group_value['effective_settings']['clock_theme'], 'dark')
        self.assertEqual(group_value['sources']['clock_theme'], 'group')
        device_value = self.display_settings(device, {'clock_theme': 'light'}).json
        self.assertEqual(device_value['effective_settings']['clock_theme'], 'light')
        self.assertEqual(device_value['sources']['clock_theme'], 'device')
        reset = self.display_settings(device, {}).json
        self.assertEqual(reset['effective_settings']['clock_theme'], 'dark')
        self.assertEqual(reset['sources']['clock_theme'], 'group')
        service.update_group(self.owner, group_id, {'display_overrides': {}})
        inherited = self.display_settings(device).json
        self.assertEqual(inherited['effective_settings']['clock_theme'], 'auto')
        self.assertEqual(inherited['sources']['clock_theme'], 'default')
        before = service.path.read_bytes()
        for invalid in ('neon', 'system', None, 1, ['dark'], {'id': 'dark'}, True):
            self.assertEqual(self.display_settings(device, {'clock_theme': invalid}).status_code, 400, invalid)
        self.assertEqual(service.path.read_bytes(), before)

    def test_retired_clock_style_overrides_migrate_without_rewriting(self):
        device = self.device('Retired style device')
        service, group_id = self.service(), device['identity']['group_id']
        device_id = device['identity']['device_id']
        state = load_json(service.path, {})
        state['groups'][group_id]['display_overrides'] = {'clock_style': 'glass', 'brightness': 21}
        state['devices'][device_id]['display_overrides'] = {'clock_style': 'paper', 'brightness': 9}
        save_json(service.path, state)
        before = service.path.read_bytes()
        fresh = self.service()
        group = fresh.get_group(self.owner, group_id)
        self.assertEqual(group['display_overrides']['clock_style'], 'classic')
        self.assertEqual(group['effective_settings']['clock_style'], 'classic')
        self.assertEqual(group['effective_settings']['brightness'], 21)
        settings = fresh.get_device_display(self.owner, device_id)
        self.assertEqual(settings['display_overrides']['clock_style'], 'classic')
        self.assertEqual(settings['effective_settings']['clock_style'], 'classic')
        self.assertEqual(settings['effective_settings']['brightness'], 9)
        self.assertEqual(settings['sources']['clock_style'], 'device')
        self.assertEqual(service.path.read_bytes(), before,
                         'reading legacy overrides migrates in memory without rewriting')
        with self.assertRaises(ValueError):
            fresh.update_group(self.owner, group_id, {'display_overrides': {'clock_style': 'glass'}})
        self.assertEqual(service.path.read_bytes(), before,
                         'new API writes still reject retired values')

    def test_device_display_conflicts_validation_and_owner_boundary(self):
        device = self.device()
        service = self.service()
        initial = self.display_settings(device).json
        self.assertEqual(self.display_settings(device, {'brightness': 10}, initial['revision']).status_code, 200)
        stale = self.display_settings(device, {'brightness': 20}, initial['revision'])
        self.assertEqual((stale.status_code, stale.json['code']), (409, 'display_settings_changed'))
        current = self.display_settings(device).json
        service.update_group(self.owner, device['identity']['group_id'], {'display_overrides': {'brightness': 30}})
        self.assertEqual(self.display_settings(device, {}, current['revision']).status_code, 409)
        current = self.display_settings(device).json
        clock.display_settings['language'] = 'en'
        self.assertEqual(self.display_settings(device, {}, current['revision']).status_code, 409)
        for invalid in ({'brightness': 101}, {'brightness': False}, {'language': 'zh-CN'},
                        {'night': {'enabled': False}}, {'night': dict(clock.DEFAULT_NIGHT, start='07:00', end='07:00')},
                        {'content': {}}, {'timezone_offset': 8.5}):
            original = service.path.read_bytes()
            self.assertEqual(self.display_settings(device, invalid).status_code, 400, invalid)
            self.assertEqual(service.path.read_bytes(), original)
        foreign = self.device('Foreign', owner='other-owner')
        self.assertEqual(self.display_settings(foreign).status_code, 404)
        self.assertEqual(self.display_settings(foreign, {}, 'unknown').status_code, 404)
        original = service.path.read_bytes()
        with patch('webclock.services.device_access_service.save_json', side_effect=OSError('disk full')):
            self.assertEqual(self.display_settings(device, {'brightness': 20}).status_code, 500)
        self.assertEqual(service.path.read_bytes(), original)
        self.assertEqual(self.display_settings(device).json['effective_settings']['brightness'], 10)

    def test_device_display_inflight_change_does_not_return_stale_config_or_304(self):
        device = self.device()
        respond = clock.managed_response
        for index, path in enumerate(('display', 'browser-alarms')):
            before = self.device_call(device, path)
            def update_during_response(*args, **kwargs):
                self.assertEqual(self.display_settings(device, {'brightness': 10 + index}).status_code, 200)
                return respond(*args, **kwargs)
            with patch.object(clock, 'managed_response', side_effect=update_during_response):
                response = self.device_call(device, path, headers={'If-None-Match': before.headers['ETag']})
            self.assertEqual((response.status_code, response.json['code']), (409, 'display_scope_changed'))
            self.assertNotIn('ETag', response.headers)
            self.assertNotIn('settings', response.json)

    def test_move_and_pause_preserve_credential_reports_ack_and_invitation_seats(self):
        device = self.device('Original group')
        device_id = device['identity']['device_id']
        service = self.service()
        attempt = service.prepare(self.owner, 'same-group-peer')
        peer_id = service.join(self.owner, attempt['token'], attempt['attempt_id'],
                               device['invite']['code'], 'same-group-peer')['identity']['device_id']
        target = service.create_group(self.owner, {'name': 'Destination'})
        self.devices.rename(device_id, {'name': 'Preserved admin name'})
        command = self.devices.command(device_id, 'sync')
        self.devices.report({'id': device_id, 'firmware': 'existing-build', 'config_revision': 'old-config',
                             'capabilities': {'audio': False, 'display': True},
                             'acknowledged_commands': [command['id']]})
        self.devices.command(device_id, 'sync')
        before, observed = service._load(), self.devices.path.read_bytes()
        response = self.update_authorization(device, {'group_id': target['id'], 'enabled': False})
        self.assertEqual(response.status_code, 200, response.text)
        self.assertEqual(response.headers['Cache-Control'], 'no-store')
        self.assertEqual(response.json['device'], dict(id=device_id, group_id=target['id'], group_name='Destination',
            group_enabled=True, enabled=False, authorization_status='disabled', assignment_revision=2, rejoin_required=False))
        after = service._load()
        self.assertEqual(after['devices'][device_id], dict(before['devices'][device_id], group_id=target['id'],
                                                         enabled=False, status='disabled', assignment_revision=2))
        self.assertEqual(after['devices'][peer_id], before['devices'][peer_id])
        for field in ('groups', 'invites', 'attempts'):
            self.assertEqual(after[field], before[field])
        self.assertEqual(self.devices.path.read_bytes(), observed)
        self.assertEqual(service.authenticate(attempt['token'], self.owner)['group_id'], device['identity']['group_id'])
        row = self.rows()[device_id]
        self.assertEqual(row['name'], 'Preserved admin name')
        self.assertEqual(row['group_name'], 'Destination')
        self.assertEqual(row['capabilities'], {'audio': False, 'display': True})
        self.assertEqual(row['authorization_status'], 'disabled')
        self.assertNotIn('credential_digest', response.text)
        with patch('webclock.services.device_access_service.save_json') as write:
            self.assertEqual(self.update_authorization(device, {'group_id': target['id'], 'enabled': False}).status_code, 200)
            write.assert_not_called()
        resumed = self.update_authorization(device, {'enabled': True})
        self.assertEqual(resumed.json['device']['assignment_revision'], 3)
        identity = self.device_call(device, 'identity')
        self.assertEqual(identity.status_code, 200)
        self.assertEqual(identity.json['group'], {'id': target['id'], 'name': 'Destination'})
        self.assertEqual(identity.json['identity']['credential_generation'], before['devices'][device_id]['credential_generation'])
        self.assertEqual(self.devices.path.read_bytes(), observed)

    def test_authorization_changes_require_owner_session_csrf_and_valid_active_destination(self):
        own, foreign = self.device('Own'), self.device('Foreign', owner='other')
        self.devices.register({'id': 'legacy', 'name': 'Legacy'})
        disabled = self.service().create_group(self.owner, {'name': 'Disabled group', 'enabled': False})
        url = '/api/v1/devices/' + own['identity']['device_id'] + '/authorization'
        before = self.service().path.read_bytes(), self.devices.path.read_bytes()
        anonymous = clock.app.test_client()
        self.assertEqual(anonymous.patch(url, base_url='https://localhost', json={'enabled': False}).status_code, 401)
        for headers in ({}, {'X-CSRF-Token': self.csrf, 'Origin': 'https://foreign.invalid'}):
            self.assertEqual(self.call(url, 'PATCH', json={'enabled': False}, headers=headers).status_code, 403)
        for body in ({}, [], {'enabled': 1}, {'enabled': None}, {'group_id': []}, {'group_id': ''}, {'group_id': 'x' * 129},
                     {'group_id': 1}, {'name': 'Wrong endpoint'}, {'enabled': True, 'unknown': True}):
            self.assertEqual(self.update_authorization(own, body).status_code, 400, body)
        for group_id in (foreign['identity']['group_id'], 'missing'):
            response = self.update_authorization(own, {'enabled': False, 'group_id': group_id})
            self.assertEqual(response.status_code, 404)
        response = self.update_authorization(own, {'group_id': disabled['id'], 'enabled': False})
        self.assertEqual(response.status_code, 409)
        self.assertEqual(response.json['code'], 'group_disabled')
        for device_id in (foreign['identity']['device_id'], 'legacy', 'missing'):
            response = self.call('/api/v1/devices/' + device_id + '/authorization', 'PATCH',
                                 json={'enabled': False}, headers=self.headers)
            self.assertEqual(response.status_code, 404)
        with patch.object(AuthService, 'mode', return_value='self'):
            response = self.call('/api/v1/devices/legacy/authorization', 'PATCH',
                                 json={'enabled': False}, headers=self.headers)
            self.assertEqual(response.status_code, 404)
        self.assertEqual((self.service().path.read_bytes(), self.devices.path.read_bytes()), before)

    def test_disabled_group_does_not_prevent_pausing_or_moving_its_own_device(self):
        device = self.device()
        service = self.service()
        current_id = device['identity']['group_id']
        target = service.create_group(self.owner, {'name': 'Enabled destination'})
        service.update_group(self.owner, current_id, {'enabled': False})
        response = self.update_authorization(device, {'group_id': current_id, 'enabled': False})
        self.assertEqual(response.status_code, 200, response.text)
        self.assertFalse(response.json['device']['group_enabled'])
        self.assertEqual(response.json['device']['authorization_status'], 'disabled')
        self.assertEqual(self.update_authorization(device, {'enabled': True}).status_code, 200)
        self.assertEqual(self.device_call(device, 'identity').status_code, 403)
        self.assertEqual(self.update_authorization(device, {'group_id': target['id']}).status_code, 200)
        self.assertEqual(self.device_call(device, 'identity').status_code, 200)

    def test_authorization_write_failure_is_atomic_and_safe_to_retry(self):
        device = self.device()
        group = self.service().create_group(self.owner, {'name': 'Target'})
        before = self.service().path.read_bytes(), self.devices.path.read_bytes()
        with patch('webclock.services.device_access_service.save_json', side_effect=OSError('PRIVATE path')):
            with self.assertLogs(clock.app.logger, level='ERROR'):
                response = self.update_authorization(device, {'group_id': group['id'], 'enabled': False})
        self.assertEqual(response.status_code, 500)
        self.assertNotIn('PRIVATE', response.text)
        self.assertEqual((self.service().path.read_bytes(), self.devices.path.read_bytes()), before)
        self.assertEqual(self.device_call(device).status_code, 200)
        self.assertEqual(self.update_authorization(device, {'group_id': group['id']}).status_code, 200)
        self.assertEqual(self.device_call(device, 'identity').json['identity']['assignment_revision'], 2)

    def test_restored_or_revoked_identity_cannot_be_resumed_or_moved(self):
        device = self.device()
        device_id = device['identity']['device_id']
        service = self.service()
        target = service.create_group(self.owner, {'name': 'Target'})
        original = service._load()
        for changes in ({'status': 'revoked'}, {'status': 'disabled', 'rejoin_required': True},
                        {'status': 'disabled', 'credential_digest': None},
                        {'status': 'revoked', 'rejoin_required': True, 'credential_digest': None,
                         'credential_generation': 2}):
            with self.subTest(changes=changes):
                state = deepcopy(original)
                state['devices'][device_id].update(enabled=False, **changes)
                state['attempts'] = {}
                save_json(service.path, state)
                before = service.path.read_bytes(), self.devices.path.read_bytes()
                for body in ({'enabled': True}, {'enabled': False}, {'group_id': target['id']}):
                    response = self.update_authorization(device, body)
                    self.assertEqual(response.status_code, 409)
                    self.assertEqual(response.json['code'], 'device_rejoin_required')
                self.assertEqual((service.path.read_bytes(), self.devices.path.read_bytes()), before)
                self.assertIn(self.device_call(device, 'identity').status_code, (401, 403))
                row = self.rows()[device_id]
                self.assertEqual(row['authorization_status'], changes['status'])
                self.assertTrue(row['rejoin_required'])

    def test_move_and_resume_same_cookie_change_scope_and_invalidate_previous_etags(self):
        device = self.device('A')
        service = self.service()
        save_json(self.root / 'manual_notes.json', [{'id': 1, 'text': 'Only A', 'due_date': ''},
                                                    {'id': 2, 'text': 'Only B', 'due_date': ''}])
        service.update_group(self.owner, device['identity']['group_id'], {'content': {'manual_note_ids': [1]}})
        target = service.create_group(self.owner, {'name': 'B', 'content': {'manual_note_ids': [2]}})
        before = self.device_call(device)
        self.assertEqual([row['text'] for row in before.json['events']], ['Only A'])
        old_etag = before.headers['ETag']
        self.assertEqual(self.update_authorization(device, {'group_id': target['id']}).status_code, 200)
        moved = self.device_call(device, headers={'If-None-Match': old_etag})
        self.assertEqual(moved.status_code, 200)
        self.assertNotEqual(moved.headers['ETag'], old_etag)
        self.assertEqual([row['text'] for row in moved.json['events']], ['Only B'])
        old_etag = moved.headers['ETag']
        self.assertEqual(self.update_authorization(device, {'enabled': False}).status_code, 200)
        for path in ('display', 'browser-alarms', 'identity'):
            response = self.device_call(device, path, headers={'If-None-Match': old_etag})
            self.assertEqual(response.status_code, 403)
            self.assertNotIn('ETag', response.headers)
            self.assertNotIn('events', response.json)
        self.assertEqual(self.update_authorization(device, {'enabled': True}).status_code, 200)
        resumed = self.device_call(device, headers={'If-None-Match': old_etag})
        self.assertEqual(resumed.status_code, 200)
        self.assertNotEqual(resumed.headers['ETag'], old_etag)
        self.assertEqual([row['text'] for row in resumed.json['events']], ['Only B'])
        self.assertEqual(self.device_call(device, 'identity').json['status'], 'active')

    def test_inflight_responses_after_move_or_pause_cannot_return_old_scope_or_304(self):
        device = self.device('Original')
        target = self.service().create_group(self.owner, {'name': 'Destination'})
        respond = clock.managed_response
        for path, changes in (('display', {'group_id': target['id']}), ('browser-alarms', {'enabled': False})):
            old_etag = self.device_call(device, path).headers['ETag']
            def change_during_response(*args, **kwargs):
                self.service().update_device(self.owner, device['identity']['device_id'], changes)
                return respond(*args, **kwargs)
            with patch.object(clock, 'managed_response', side_effect=change_during_response):
                response = self.device_call(device, path, headers={'If-None-Match': old_etag})
            self.assertEqual(response.status_code, 403)
            self.assertNotIn('ETag', response.headers)
            self.assertNotIn('events', response.json)
            self.assertNotIn('schedules', response.json)
        self.service().update_device(self.owner, device['identity']['device_id'], {'enabled': True})
        observed = self.devices.path.read_bytes()
        original = DeviceAccessService.authenticate
        calls = []
        def pause_after_guard(service, token, owner):
            identity = original(service, token, owner)
            calls.append(identity)
            if len(calls) == 1:
                service.update_device(owner, identity['device_id'], {'enabled': False})
            return identity
        with patch.object(DeviceAccessService, 'authenticate', new=pause_after_guard):
            response = self.device_call(device, 'status', 'POST', json={'firmware': 'late-report'},
                                        headers={'Authorization': 'Bearer ' + device['attempt']['token']})
        self.assertEqual(response.status_code, 403)
        self.assertEqual(self.devices.path.read_bytes(), observed)

    def test_lists_only_owner_authority_and_marks_unreported_without_fabricated_heartbeat(self):
        reported = self.device('Reported')
        missing = self.device('Unreported', observed=False)
        foreign = self.device('Foreign private', owner='another-owner')
        self.devices.register({'id': 'old-observation', 'name': 'Old private observation'})
        before = self.devices.path.read_bytes()
        rows = self.rows()
        self.assertEqual(set(rows), {reported['identity']['device_id'], missing['identity']['device_id']})
        self.assertTrue(rows[reported['identity']['device_id']]['reported'])
        unknown = rows[missing['identity']['device_id']]
        self.assertTrue(unknown['can_revoke'])
        self.assertFalse(unknown['reported'])
        self.assertIsNone(unknown['online'])
        self.assertNotIn('last_seen', unknown)
        self.assertNotIn('registered_at', unknown)
        self.assertEqual(self.devices.path.read_bytes(), before)
        self.assertNotIn('credential_digest', str(rows))
        with patch.object(AuthService, 'mode', return_value='self'):
            rows = self.rows()
            self.assertIn('old-observation', rows)
            self.assertFalse(rows['old-observation']['can_revoke'])
            self.assertTrue(rows['old-observation']['reported'])
            self.assertNotIn(foreign['identity']['device_id'], rows)

    def test_admin_revoke_removes_observations_attempt_and_authority_but_not_other_devices(self):
        first, second = self.device('First'), self.device('Second')
        first_id = first['identity']['device_id']
        before = self.service()._load()
        old_etag = self.device_call(first).headers['ETag']
        response = self.remove(first)
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json, {'status': 'revoked'})
        self.assertEqual(response.headers['Cache-Control'], 'no-store')
        after = self.service()._load()
        self.assertEqual(after['devices'], {key: row for key, row in before['devices'].items() if key != first_id})
        self.assertEqual(after['attempts'], {key: row for key, row in before['attempts'].items()
                                           if key != first['attempt']['attempt_id']})
        self.assertEqual(after['invites'], before['invites'])
        self.assertEqual(set(self.rows()), {second['identity']['device_id']})
        self.assertEqual({row['id'] for row in self.devices.list()}, {second['identity']['device_id']})
        for path in ('display', 'browser-alarms', 'identity'):
            denied = self.device_call(first, path, headers={'If-None-Match': old_etag})
            self.assertEqual(denied.status_code, 401)
            self.assertNotIn('ETag', denied.headers)
        self.assertEqual(self.device_call(first, 'status', 'POST', json={},
            headers={'Authorization': 'Bearer ' + first['attempt']['token']}).status_code, 401)
        self.assertEqual(self.device_call(second).status_code, 200)
        self.assertEqual(self.remove(first).status_code, 404)

    def test_revoke_owner_session_csrf_origin_and_legacy_boundaries(self):
        own = self.device()
        foreign = self.device('Foreign', owner='other')
        self.devices.register({'id': 'legacy', 'name': 'Legacy'})
        url = '/api/v1/devices/' + own['identity']['device_id']
        anonymous = clock.app.test_client()
        self.assertEqual(anonymous.delete(url, base_url='https://localhost').status_code, 401)
        for headers in ({}, {'X-CSRF-Token': self.csrf, 'Origin': 'https://elsewhere.invalid'}):
            self.assertEqual(self.call(url, 'DELETE', headers=headers).status_code, 403)
        before = self.service().path.read_bytes(), self.devices.path.read_bytes()
        for device_id in (foreign['identity']['device_id'], 'legacy', 'missing'):
            self.assertEqual(self.call('/api/v1/devices/' + device_id, 'DELETE', headers=self.headers).status_code, 404)
            for suffix, method, body in (('', 'PATCH', {'name': 'Spoof'}), ('/commands', 'POST', {'action': 'sync'})):
                response = self.call('/api/v1/devices/' + device_id + suffix, method, json=body, headers=self.headers)
                self.assertEqual(response.status_code, 404)
        with patch.object(AuthService, 'mode', return_value='self'):
            self.assertEqual(self.call('/api/v1/devices/legacy', 'PATCH', json={'name': 'Legacy renamed'},
                headers=self.headers).status_code, 200)
            self.assertEqual(self.call('/api/v1/devices/legacy', 'DELETE', headers=self.headers).status_code, 404)
            self.assertEqual(self.remove(foreign).status_code, 404)
        self.assertEqual(self.service().path.read_bytes(), before[0])
        self.assertEqual(self.devices.list()[0]['name'], 'Device')

    def test_self_leave_uses_shared_observation_cleanup_and_unreported_device_can_be_revoked(self):
        first = self.device('First')
        csrf = first['client'].get('/api/csrf', base_url='https://localhost').json['csrf_token']
        self.assertEqual(self.device_call(first, 'leave', 'POST', json={}, headers={'X-CSRF-Token': csrf}).status_code, 200)
        self.assertEqual(self.rows(), {})
        self.assertEqual(self.devices.list(), [])
        missing = self.device('No report', observed=False)
        self.assertEqual(self.remove(missing).status_code, 200)
        self.assertEqual(self.rows(), {})

    def test_observation_failure_does_not_revoke_and_access_failure_retains_recoverable_authority(self):
        device = self.device()
        before_access, before_observed = self.service().path.read_bytes(), self.devices.path.read_bytes()
        with patch('webclock.services.device_service.save_json', side_effect=OSError('PRIVATE path')):
            with self.assertLogs(clock.app.logger, level='ERROR'):
                response = self.remove(device)
        self.assertEqual(response.status_code, 500)
        self.assertEqual(self.service().path.read_bytes(), before_access)
        self.assertEqual(self.devices.path.read_bytes(), before_observed)
        with patch('webclock.services.device_access_service.save_json', side_effect=OSError('PRIVATE path')):
            with self.assertLogs(clock.app.logger, level='ERROR'):
                response = self.remove(device)
        self.assertEqual(response.status_code, 500)
        self.assertNotIn('PRIVATE', response.text)
        self.assertNotIn('retained', response.text)
        self.assertEqual(self.service().path.read_bytes(), before_access)
        self.assertEqual(self.devices.list(), [])
        self.assertFalse(self.rows()[device['identity']['device_id']]['reported'])
        self.assertEqual(self.device_call(device, 'status', 'POST', json={},
            headers={'Authorization': 'Bearer ' + device['attempt']['token']}).status_code, 200)
        self.assertEqual(self.remove(device).status_code, 200)

    def test_full_managed_observations_prune_only_orphans_and_preserve_all_current_owners(self):
        own = self.device(observed=False)
        foreign = self.device('Foreign', owner='other')
        prototype = load_json(self.devices.path, {})[foreign['identity']['device_id']]
        rows = load_json(self.devices.path, {})
        rows.update({f'legacy-{index}': dict(prototype, id=f'legacy-{index}') for index in range(99)})
        save_json(self.devices.path, rows)
        original = self.devices.path.read_bytes()
        with patch.object(AuthService, 'mode', return_value='self'):
            response = self.device_call(own, 'status', 'POST', json={},
                headers={'Authorization': 'Bearer ' + own['attempt']['token']})
        self.assertEqual(response.status_code, 400)
        self.assertEqual(self.devices.path.read_bytes(), original)
        response = self.device_call(own, 'status', 'POST', json={},
            headers={'Authorization': 'Bearer ' + own['attempt']['token']})
        self.assertEqual(response.status_code, 200)
        self.assertEqual(set(load_json(self.devices.path, {})), {own['identity']['device_id'], foreign['identity']['device_id']})
        self.assertEqual(load_json(self.devices.path, {})[foreign['identity']['device_id']], prototype)

    def test_inflight_status_and_display_cannot_restore_revoked_observation_or_return_304(self):
        first = self.device('Reporting')
        original = DeviceAccessService.authenticate
        calls = []
        def revoke_after_guard(service, token, owner):
            identity = original(service, token, owner)
            calls.append(identity)
            if len(calls) == 1:
                service.revoke(owner, identity['device_id'])
            return identity
        with patch.object(DeviceAccessService, 'authenticate', new=revoke_after_guard):
            response = self.device_call(first, 'status', 'POST', json={},
                headers={'Authorization': 'Bearer ' + first['attempt']['token']})
        self.assertEqual(response.status_code, 401)
        self.assertEqual(self.devices.list(), [])
        second = self.device('Displaying')
        old_etag = self.device_call(second).headers['ETag']
        respond = clock.managed_response
        def revoke_during_display(*args, **kwargs):
            self.service().revoke(self.owner, second['identity']['device_id'])
            return respond(*args, **kwargs)
        with patch.object(clock, 'managed_response', side_effect=revoke_during_display):
            response = self.device_call(second, headers={'If-None-Match': old_etag})
        self.assertEqual(response.status_code, 401)
        self.assertNotIn('ETag', response.headers)
        self.assertNotIn('settings', response.json)

    def test_local_alarm_mirror_does_not_feed_managed_alarms_and_keeps_tombstones(self):
        device = self.device(observed=False)
        device_id = device['identity']['device_id']
        route = '/api/v1/devices/' + device_id + '/local-alarms'
        bearer = {'Authorization': 'Bearer ' + device['attempt']['token']}
        alarm = {'name': '吃藥 🌿', 'time': '07:05', 'days': 5, 'enabled': True, 'tone': 1}

        def native(*changes):
            return self.device_call(device, 'local-alarms', 'POST', json={'changes': list(changes)}, headers=bearer)

        self.assertEqual(self.call(route).status_code, 404)
        empty = native()
        self.assertEqual(empty.status_code, 200, empty.text)
        self.assertEqual(empty.json, {'slots': [{'rev': 0, 'value': None}] * 8})
        self.assertEqual(empty.headers['Cache-Control'], 'no-store')
        self.assertTrue(self.rows()[device_id]['local_alarms_available'])
        self.assertNotIn('local_alarms', self.rows()[device_id])
        scope = self.call(route).json['scope']
        change = {'slot': 2, 'rev': 0, 'base': None, 'value': alarm}

        def patch_slot(change):
            return self.call(route, 'PATCH', json=dict(change, scope=scope), headers=self.headers)
        bearer['X-WebClock-Alarm-Origins'] = 'invalid'
        self.assertEqual(native(change).status_code, 400)
        bearer['X-WebClock-Alarm-Origins'] = 'uu' * 2 + 'bb' + 'uu' * 5
        self.assertEqual(native(change).json['slots'][2], {'rev': 1, 'value': alarm})
        self.assertEqual(self.call(route).json['origins'][2], dict(created='ble', modified='ble'))
        with patch('webclock.services.device_service.save_json', side_effect=AssertionError('No write expected')):
            self.assertEqual(native(change).json['slots'][2]['rev'], 1)
            self.assertEqual(native(dict(change, rev=1, base=alarm)).json['slots'][2]['rev'], 1)
            self.assertEqual(native().json['slots'], self.call(route).json['slots'])
        self.assertEqual(self.call(route, 'PATCH', json=dict(change, value=None)).status_code, 403)
        missing_scope = self.call(route, 'PATCH', json=dict(change, value=None), headers=self.headers)
        self.assertEqual(missing_scope.status_code, 400)
        conflict = patch_slot(dict(change, value=None))
        self.assertEqual((conflict.status_code, conflict.json['code']), (409, 'revision_conflict'))
        changed_alarm = dict(alarm, time='09:30')
        wrong_base = dict(change, rev=1, base=dict(alarm, tone=0), value=changed_alarm)
        self.assertEqual(patch_slot(wrong_base).status_code, 409)
        mixed = native(wrong_base, dict(change, slot=7))
        self.assertEqual(mixed.json['slots'][2], {'rev': 1, 'value': alarm})
        self.assertEqual(mixed.json['slots'][7], {'rev': 1, 'value': alarm})
        changed = patch_slot(dict(change, rev=1, base=alarm, value=changed_alarm))
        self.assertEqual(changed.json['slots'][2], {'rev': 2, 'value': changed_alarm})
        self.assertEqual(changed.json['origins'][2], dict(created='ble', modified='server'))
        self.assertNotIn('origins', native().json)
        self.assertEqual(self.call(route).json['origins'], changed.json['origins'])
        with (self.assertLogs(clock.app.logger, level="ERROR"),
              patch('webclock.services.device_service.save_json', side_effect=OSError('disk full'))):
            failed = patch_slot(dict(change, rev=2, base=changed_alarm, value=None))
        self.assertEqual(failed.status_code, 500)
        self.assertEqual(self.call(route).json, changed.json)
        self.assertEqual(native(dict(change, rev=1, base=alarm, value=None)).json['slots'][2],
                         changed.json['slots'][2])
        deleted = patch_slot(dict(change, rev=2, base=changed_alarm, value=None))
        self.assertEqual(deleted.json['slots'][2], {'rev': 3, 'value': None})
        self.assertIsNone(deleted.json['origins'][2])
        self.assertEqual(native(dict(change, rev=2, base=changed_alarm)).json['slots'], deleted.json['slots'])
        # A deletion and a new BLE creation can coalesce into a single POST.
        created = patch_slot(dict(change, rev=3, base=None, value=alarm))
        self.assertEqual(created.json['origins'][2], dict(created='server', modified='server'))
        self.assertNotIn('deleted_revs', created.json)
        self.assertEqual(native().json['deleted_revs'], [0, 0, 3, 0, 0, 0, 0, 0])
        bearer['X-WebClock-Alarm-Origins'] = 'uu' * 2 + 'Bb' + 'uu' * 5
        replaced = native(dict(change, rev=4, base=alarm, value=changed_alarm))
        self.assertEqual(replaced.json['origin_codes'][4:6], 'bb')
        self.assertEqual(self.call(route).json['origins'][2], dict(created='ble', modified='ble'))
        managed = self.device_call(device, 'alarm-sync', headers=bearer)
        self.assertEqual(managed.status_code, 200)
        self.assertEqual(managed.json['schedules'], [])
        self.assertNotIn('slots', managed.json)
        self.assertNotIn(alarm['name'], self.call('/api/v1/schedules').text)

    def test_local_alarm_mirror_checks_transport_owner_device_and_revocation(self):
        device = self.device()
        peer = self.device('Peer')
        foreign_owner = self.auth.create_account('foreign', 'foreign account password')['owner_id']
        foreign = self.device('Foreign', owner=foreign_owner)
        bearer = {'Authorization': 'Bearer ' + device['attempt']['token']}
        alarm = {'name': 'Private', 'time': '13:15', 'days': 127, 'enabled': True, 'tone': 0}
        payload = {'changes': [{'slot': 0, 'rev': 0, 'base': None, 'value': alarm}]}
        device_id = device['identity']['device_id']
        route = '/api/v1/devices/' + device_id + '/local-alarms'
        self.assertEqual(self.device_call(device, 'local-alarms', 'POST', json=payload).status_code, 403)
        self.assertEqual(self.client.post('/api/v2/device/local-alarms', json=payload, base_url='https://localhost',
                                          headers=self.headers).status_code, 401)
        self.assertEqual(device['client'].post('/api/v2/device/local-alarms', json=payload, base_url='http://localhost',
                                               headers=bearer).status_code, 403)
        self.assertEqual(self.device_call(device, 'local-alarms', 'POST', json=payload,
                                          headers=dict(bearer, Origin='https://elsewhere.invalid')).status_code, 403)
        self.assertEqual(self.device_call(device, 'local-alarms', 'POST', json=payload, headers=bearer).status_code, 200)
        peer_auth = {'Authorization': 'Bearer ' + peer['attempt']['token']}
        self.assertIsNone(self.device_call(peer, 'local-alarms', 'POST', json={'changes': []},
                                           headers=peer_auth).json['slots'][0]['value'])
        self.assertEqual(self.device_call(peer, 'local-alarms', 'POST', json=dict(payload, id=device_id),
                                          headers=peer_auth).status_code, 400)
        foreign_auth = {'Authorization': 'Bearer ' + foreign['attempt']['token']}
        self.assertEqual(self.device_call(foreign, 'local-alarms', 'POST', json=payload, headers=foreign_auth).status_code, 200)
        foreign_route = '/api/v1/devices/' + foreign['identity']['device_id'] + '/local-alarms'
        self.assertEqual(self.call(foreign_route).status_code, 404)
        foreign_write = dict(payload['changes'][0], scope=self.call(route).json['scope'])
        self.assertEqual(self.call(foreign_route, 'PATCH', json=foreign_write, headers=self.headers).status_code, 404)

        session = self.auth.state()
        AuthService._preserve_control(session)
        subject = self.service()._load()['devices'][device_id]
        session.setdefault('mode_policy', {})[retention.key(subject)] = retention.decision(subject, 'device', 'paused')
        save_json(self.auth.path, session)
        paused = self.device_call(device, 'local-alarms', 'POST', json={'changes': []}, headers=bearer)
        self.assertEqual((paused.status_code, paused.json['code']), (403, 'sync_paused'))
        self.assertEqual(self.call(route).status_code, 403)
        session['mode_policy'][retention.key(subject)] = retention.decision(subject, 'device', 'revoked')
        save_json(self.auth.path, session)
        revoked = self.device_call(device, 'local-alarms', 'POST', json={'changes': []}, headers=bearer)
        self.assertEqual((revoked.status_code, revoked.json['code']), (403, 'sync_revoked'))
        self.assertEqual(self.call(route).status_code, 403)
        self.assertEqual(self.call(route.replace('/local-alarms', '/unpair'), 'POST', headers=self.headers).status_code, 200)
        self.assertEqual(self.device_call(device, 'local-alarms', 'POST', json=payload, headers=bearer).json['code'],
                         'device_unpaired')
        self.assertNotIn(device_id, load_json(self.devices.path, {}))

    def test_local_alarm_management_scope_cannot_follow_rebinding(self):
        device = self.device()
        device_id = device['identity']['device_id']
        bearer = {'Authorization': 'Bearer ' + device['attempt']['token']}
        route = '/api/v1/devices/' + device_id + '/local-alarms'
        alarm = {'name': 'Wake', 'time': '07:00', 'days': 127, 'enabled': True, 'tone': 0}

        def initialize():
            response = self.device_call(device, 'local-alarms', 'POST', json={'changes': []}, headers=bearer)
            self.assertEqual(response.status_code, 200, response.text)
            self.assertEqual(response.json['slots'][0], {'rev': 0, 'value': None})

        initialize()
        original = self.call(route).json['scope']
        service = self.service()
        state = service._load()
        state['devices'][device_id]['credential_generation'] += 1
        save_json(service.path, state)
        initialize()
        current = self.call(route).json['scope']
        self.assertNotEqual(original, current)
        change = {'slot': 0, 'rev': 0, 'base': None, 'value': alarm, 'scope': original}
        stale = self.call(route, 'PATCH', json=change, headers=self.headers)
        self.assertEqual((stale.status_code, stale.json['code']), (409, 'revision_conflict'))
        self.assertEqual(self.call(route).json['slots'][0], {'rev': 0, 'value': None})

        foreign = self.auth.create_account('foreign', 'foreign account password')['owner_id']
        # Simulate the same device ID now registered to a different owner after a restore.
        state['devices'][device_id].update(owner_id=foreign, group_id=None)
        state['attempts'].pop(device['attempt']['attempt_id'])
        save_json(service.path, state)
        initialize()
        self.assertEqual(self.call(route).status_code, 404)

        client = clock.app.test_client()
        base_url = 'https://localhost'
        csrf = client.get('/api/csrf', base_url=base_url).json['csrf_token']
        client.post('/login', base_url=base_url, data={
            'username': 'foreign', 'password': 'foreign account password', 'csrf_token': csrf})
        csrf = client.get('/api/csrf', base_url=base_url).json['csrf_token']
        headers = {'X-CSRF-Token': csrf}
        newest = client.get(route, base_url=base_url).json['scope']
        self.assertNotEqual(current, newest)
        stale = client.patch(route, base_url=base_url, json=dict(change, scope=current), headers=headers)
        self.assertEqual((stale.status_code, stale.json['code']), (409, 'revision_conflict'))
        self.assertEqual(client.get(route, base_url=base_url).json['slots'][0], {'rev': 0, 'value': None})
        accepted = client.patch(route, base_url=base_url, json=dict(change, scope=newest), headers=headers)
        self.assertEqual(accepted.json['slots'][0], {'rev': 1, 'value': alarm})

    def test_local_alarm_mirror_validate_whole_batch_before_writing(self):
        device = self.device()
        bearer = {'Authorization': 'Bearer ' + device['attempt']['token']}
        alarm = {'name': 'あ' * 16, 'time': '00:00', 'days': 64, 'enabled': False, 'tone': 0}
        change = {'slot': 0, 'rev': 0, 'base': None, 'value': alarm}
        invalid_values = [dict(alarm, **fields) for fields in (
            {'name': 'あ' * 17}, {'name': 'bad\u0085'}, {'name': '\ud800'}, {'time': '24:00'},
            {'days': 0}, {'days': True}, {'enabled': 1}, {'tone': 2}, {'tone': False}, {'target': 'peer'})]
        invalid = [dict(change, slot=5, **{field: value}) for value in invalid_values
                   for field in ('base', 'value')] + [
            {key: value for key, value in dict(change, slot=1).items() if key != 'base'},
            dict(change, slot=False), dict(change, slot=8), dict(change, slot=1, rev=True),
            dict(change, slot=1, rev=2147483648), dict(change, slot=1, rev=-1), change]
        original = self.devices.path.read_bytes()
        for invalid_change in invalid:
            response = self.device_call(device, 'local-alarms', 'POST',
                json={'changes': [change, invalid_change]}, headers=bearer)
            self.assertEqual(response.status_code, 400, invalid_change)
            self.assertEqual(self.devices.path.read_bytes(), original)
        oversize = self.device_call(device, 'local-alarms', 'POST',
            json={'changes': [dict(change, value=dict(alarm, name='a' * 8192))]}, headers=bearer)
        self.assertEqual(oversize.status_code, 413)
        response = self.device_call(device, 'local-alarms', 'POST', json={'changes': [change]}, headers=bearer)
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.json['slots'][0], {'rev': 1, 'value': alarm})


if __name__ == '__main__':
    unittest.main()
