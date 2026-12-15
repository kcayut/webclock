"""Run with HA installed: python -m unittest discover -s homeassistant/tests."""
import asyncio
from copy import deepcopy
from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import tempfile
from threading import Thread
from time import monotonic, time
from types import MappingProxyType, SimpleNamespace
import unittest
from unittest.mock import AsyncMock, PropertyMock, patch

from aiohttp import ClientSession, DummyCookieJar, TCPConnector
from flask import jsonify
from werkzeug.serving import make_server, WSGIRequestHandler

from homeassistant.config_entries import ConfigEntries, ConfigEntry, ConfigEntryState
from homeassistant.core import HomeAssistant
from homeassistant.exceptions import ConfigEntryAuthFailed, ServiceValidationError
from homeassistant.helpers.update_coordinator import UpdateFailed

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tests'))
import test_device_enrollment as enrollment
from custom_components.webclock.api import ApiError, WebClockClient, normalize_url
from custom_components.webclock.config_flow import WebClockConfigFlow, WebClockOptionsFlow
from custom_components.webclock.services import register_services
from custom_components.webclock.coordinator import WebClockCoordinator
from custom_components.webclock.sensor import WebClockSensor
from custom_components.webclock import async_setup_entry, async_unload_entry, websocket_time


class QuietHandler(WSGIRequestHandler):
    def log_request(self, *args, **kwargs):
        pass


def entry(data=None, options=None):
    return ConfigEntry(domain='webclock', title='WebClock', version=1, minor_version=1,
        source='user', unique_id='webclock-test', data=data or {'server_url': 'https://localhost',
        'device_token': 'a' * 43}, options=options or {}, discovery_keys=MappingProxyType({}),
        subentries_data=[])


def snapshot(stamp=None):
    stamp = stamp or time() * 1000
    shared = {'schema_version': 3,
        'identity': {'device_id': 'device', 'group_id': 'group', 'identity_revision': 'revision'},
        'config_revision': 'config', 'schedule_revision': 'schedule', 'holiday_revision': 'holiday',
        'server_timestamp': stamp, 'lease': {'issued_at': stamp, 'expires_at': stamp + 300_000}}
    alarm = {'id': 'alarm', 'occurrence_id': 'one-occurrence', 'name': 'Wake up', 'starts_at': stamp + 60_000}
    return {'display': {**deepcopy(shared), 'settings': {'timezone_offset': 8, 'language': 'zh-TW', 'time_format': '24h'},
                        'events': [{'text': '<script>private event</script>', 'time': '08:00'}]},
            'alarms': {**deepcopy(shared), 'enabled_count': 1, 'alarms': [alarm]},
            'status': {'identity': shared['identity'], 'commands': []}, 'sampled_at': monotonic()}


class WebClockHATest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.hass = HomeAssistant(self.folder.name)
        self.hass.config_entries = ConfigEntries(self.hass, {})
        self.client = AsyncMock()
        self.client.snapshot.return_value = snapshot()
        self.client.request.return_value = {"status": "acknowledged"}
        self.entry = entry()
        self.coordinator = WebClockCoordinator(self.hass, self.entry, self.client)
        self.coordinator._store = AsyncMock()
        self.coordinator._store.async_load.return_value = None

    async def asyncTearDown(self):
        self.coordinator.close()
        await self.hass.async_stop(force=True)
        self.folder.cleanup()

    async def update(self):
        self.coordinator.data = await self.coordinator._async_update_data()
        self.coordinator.last_update_success = True

    async def test_running_versions_keep_legacy_servers_unknown_and_report_mixed_versions(self):
        await self.update()
        sensor = WebClockSensor(self.coordinator, 'time')
        attrs = sensor.extra_state_attributes
        self.assertIsNone(attrs['server_version'])
        self.assertEqual(attrs['version_alignment'], 'unknown')
        self.coordinator.data['status']['server_version'] = attrs['integration_version']
        self.assertEqual(sensor.extra_state_attributes['version_alignment'], 'matched')
        self.coordinator.data['status']['server_version'] = '99.0.0'
        self.assertEqual(sensor.extra_state_attributes['version_alignment'], 'mixed')
        self.assertTrue(sensor.available)

    async def test_real_ha_sensors_clock_lease_and_authorization_lifecycle(self):
        await self.update()
        sensors = {key: WebClockSensor(self.coordinator, key) for key in ('time', 'calendar', 'alarms')}
        self.assertEqual(sensors['calendar'].native_value, 1)
        self.assertEqual(sensors['alarms'].extra_state_attributes['alarms'][0]['name'], 'Wake up')
        self.assertEqual(sensors['time'].native_value.tzinfo, timezone.utc)
        self.assertNotIn('device_token', json.dumps(sensors['time'].extra_state_attributes))
        with patch('custom_components.webclock.coordinator.monotonic', return_value=self.coordinator.sampled_at + 42):
            self.assertAlmostEqual(self.coordinator.server_now(), self.coordinator.clock_anchor + 42000)
        with patch('custom_components.webclock.coordinator.time', return_value=self.coordinator.wall_deadline + 1):
            self.assertFalse(sensors['calendar'].available)  # Host sleep cannot extend private leases.
        self.client.snapshot.side_effect = ApiError('cannot_connect')
        with self.assertRaises(UpdateFailed):
            await self.coordinator._async_update_data()
        self.assertTrue(sensors['calendar'].available)  # Still inside the server's lease.
        self.coordinator._clear_private()
        self.assertFalse(sensors['calendar'].available)
        self.assertEqual(sensors['calendar'].extra_state_attributes['events'], [])
        self.assertEqual(sensors['alarms'].extra_state_attributes['alarms'], [])
        self.assertTrue(sensors['time'].available)
        self.client.snapshot.side_effect = ApiError('device_authorization_revoked', 403)
        with self.assertRaises(UpdateFailed):
            await self.coordinator._async_update_data()  # Paused devices keep polling.
        self.client.snapshot.side_effect = None
        await self.update()
        self.assertTrue(sensors['calendar'].available)
        self.client.snapshot.side_effect = ApiError('device_authentication_required', 401)
        with self.assertRaises(ConfigEntryAuthFailed):
            await self.coordinator._async_update_data()
        self.assertFalse(sensors['alarms'].available)

    async def test_paused_copies_have_no_alarm_delivery_and_expire_without_new_private_requests(self):
        original = self.client.snapshot.return_value
        for key in ('display', 'alarms'):
            original[key]['identity']['owner_id'] = 'alice'
            original[key]['retention_revision'] = 'a' * 64
        now = original['display']['server_timestamp']
        original['display']['events'] = [
            dict(text='Public', time='', kind='reminder'),
            dict(text='Note', time='', kind='reminder', audience='paired', visible_until=now + 10400),
            dict(text='Work', time='', kind='calendar', visible_until=now + 30000)]
        self.client.request.return_value = {'status': 'acknowledged'}
        self.entry = entry(options={'emit_alarm_events': True})
        self.coordinator = WebClockCoordinator(self.hass, self.entry, self.client)
        await self.update()
        self.assertEqual(len(self.coordinator._alarm_timers), 1)
        self.assertEqual(self.client.request.call_args.args[1]['counts']['memos'], 1)
        self.client.snapshot.side_effect = ApiError('sync_paused', 403)
        view = dict(state='paused', device_id='device', owner_id='alice', revision='b' * 64,
                    keep=['memos', 'alarms'], public_memos=True, server_timestamp=now)
        self.client.retention.return_value = view
        self.client.public_memos.return_value = [dict(text='Live', time='')]
        await self.update()
        self.assertEqual(len(self.coordinator._alarm_timers), 0)
        sensor = WebClockSensor(self.coordinator, 'alarms')
        self.assertFalse(sensor.extra_state_attributes['event_delivery_enabled'])
        self.assertEqual([e['text'] for e in self.coordinator.data['display']['events']], ['Live', 'Note'])
        saved = await self.coordinator._copies.async_load()
        self.assertNotIn('Live', str(saved))
        self.assertNotIn('Work', str(saved))
        self.assertIsNone(saved['settings'])
        self.assertEqual(self.client.request.call_args.args[1]['counts'], dict(memos=1, calendar=0, display=0, alarms=1))
        self.client.retention.side_effect = ApiError('cannot_connect')
        with patch.object(self.coordinator, 'server_now', return_value=now + 16000):
            await self.update()
        self.assertEqual(self.coordinator.data['display']['events'], [])
        self.assertEqual(self.client.snapshot.await_count, 2)
        self.client.retention.side_effect = None
        self.client.retention.return_value = dict(view, revision='c' * 64, owner_id='bob', public_memos=False)
        await self.update()
        self.assertEqual(self.coordinator.data['alarms']['alarms'], [])
        self.client.retention.return_value = dict(view, state='active', revision='d' * 64)
        self.client.snapshot.side_effect = None
        await self.update()
        self.assertFalse(sensor.extra_state_attributes['sync_paused'])
        self.assertIsNone(await self.coordinator._copies.async_load())

    async def test_pause_interrupts_inflight_event_before_retention_can_be_read(self):
        original = self.client.snapshot.return_value
        original['display']['identity']['owner_id'] = 'alice'
        original['display']['retention_revision'] = 'a' * 64
        original['display']['events'] = [dict(text='Held', kind='reminder', time='', audience='paired', visible_until=None)]
        self.client.request.return_value = {'status': 'acknowledged'}
        self.coordinator.entry = entry(options={'emit_alarm_events': True})
        await self.update()
        row = self.coordinator.data['alarms']['alarms'][0]
        self.client.snapshot.side_effect = ApiError('sync_paused', 403)
        self.client.retention.side_effect = ApiError('cannot_connect', 503)
        received = []
        self.hass.bus.async_listen('webclock_alarm', lambda event: received.append(event.data))

        async def pause_while_saving(history):
            with self.assertRaises(UpdateFailed):
                await self.update()

        self.coordinator._store.async_save.side_effect = pause_while_saving
        with patch.object(self.coordinator, 'server_now', return_value=row['starts_at'] + 1):
            await self.coordinator._fire_alarm(row, 'inflight', 'revision')
        await self.hass.async_block_till_done()
        self.assertFalse(received)
        self.assertFalse(self.coordinator.lease_valid())
        self.assertIsNone(self.coordinator.data)
        self.assertIsNone(await self.coordinator._copies.async_load())
        self.client.retention.side_effect = None
        self.client.retention.return_value = dict(state='paused', device_id='device', owner_id='alice',
            revision='b' * 64, keep=['memos'], public_memos=False, server_timestamp=time() * 1000)
        await self.update()
        self.assertEqual(self.client.snapshot.await_count, 2)
        self.assertEqual([e['text'] for e in self.coordinator.data['display']['events']], ['Held'])
        self.assertFalse(self.coordinator.data['alarms']['alarms'])

    async def test_clear_checks_real_storage_after_failed_readback(self):
        self.client.snapshot.side_effect = ApiError('sync_paused', 403)
        view = dict(state='paused', device_id='device', owner_id='alice',
            revision='b' * 64, keep=['memos'], public_memos=False, server_timestamp=time() * 1000)
        self.client.retention.return_value = view
        storage = self.coordinator._copies
        with patch.object(storage, 'async_load', side_effect=OSError('read failed')):
            with self.assertRaises(UpdateFailed):
                await self.update()
        self.assertIsNotNone(await storage.async_load())
        self.client.snapshot.side_effect = ApiError('sync_revoked', 403)
        self.client.retention.return_value = dict(view, state='revoked', revision='c' * 64, keep=[])
        with patch.object(storage, 'async_remove', return_value=None):
            with self.assertRaises(UpdateFailed):
                await self.update()
        self.assertIsNotNone(await storage.async_load())
        self.client.request.assert_not_awaited()
        with self.assertRaisesRegex(UpdateFailed, 'sync_revoked'):
            await self.update()
        self.assertIsNone(await storage.async_load())
        self.assertEqual(self.client.request.call_args.args[1]['state'], 'revoked')

    async def test_retention_storage_failure_never_confirms_an_unsaved_copy(self):
        self.client.snapshot.side_effect = ApiError('sync_paused', 403)
        self.client.retention.return_value = dict(state='paused', device_id='device', owner_id='alice',
            revision='b' * 64, keep=[], public_memos=False, server_timestamp=time() * 1000)
        self.coordinator._copies = AsyncMock()
        self.coordinator._copies.async_load.return_value = None
        with self.assertRaises(UpdateFailed):
            await self.update()
        self.client.request.assert_not_awaited()
        self.assertFalse(self.coordinator.lease_valid())

    async def test_real_https_device_report_to_program_reader_and_ha_bus(self):
        import app as clock
        from test_alarm_events import AlarmEventTest
        fixture = AlarmEventTest()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        server = make_server('127.0.0.1', 0, clock.app, ssl_context='adhoc', request_handler=QuietHandler)
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            async with ClientSession(cookie_jar=DummyCookieJar(), connector=TCPConnector(ssl=False)) as session:
                origin = f'https://127.0.0.1:{server.server_port}'
                device = WebClockClient(session, origin, fixture.token)
                _, display_token = fixture.fixture.join(fixture.fixture.group('HA')['id'])
                client = WebClockClient(session, origin, display_token)
                configured = entry(data={'server_url': origin, 'device_token': display_token},
                                   options={'emit_device_alarm_events': True, 'write_token': fixture.reader})
                self.coordinator = c = WebClockCoordinator(self.hass, configured, client)
                await self.update()
                c._event_timer.cancel()
                received = []
                self.hass.bus.async_listen('webclock_device_alarm', lambda ev: received.append(ev.data))
                sync = await device.request('alarm-sync')
                for sequence, event in enumerate(['alarm_started', 'alarm_snoozed', 'alarm_started', 'alarm_dismissed'], 1):
                    now = int(time() * 1000)
                    report = dict(fixture.payload, scope=sync['event_scope'], sequence=sequence, event=event,
                                  snooze_minutes=10 if sequence == 2 else 0, observed_at=now, changed_at=now)
                    ack = await device.request('alarm-events', report)
                    for _ in range(2):
                        await c._poll_devices(c._event_binding)
                        c._event_timer.cancel()
                    await self.hass.async_block_till_done()
                    self.assertEqual(len(received), sequence)
                    self.assertEqual(received[-1]['event_id'], ack['event_id'])
                    self.assertEqual(received[-1]['device_id'], fixture.device)
                    self.assertEqual(received[-1]['event'], event)
                self.assertFalse(c.ringing_devices)
        finally:
            await asyncio.to_thread(server.shutdown)
            server.server_close()

    async def test_real_mode_switch_preserves_ha_memos_across_reload_and_clears_before_receipt(self):
        import app as clock
        from test_mode_spaces import ModeSpacesTest
        fixture = ModeSpacesTest()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        fixture.note(fixture.member, 'Only my screen')
        fixture.memo_form(fixture.admin, audience='public', note_text='All screens')
        group = fixture.call(fixture.member, '/api/v1/groups/initialize', 'POST', {}).json
        invite = fixture.call(fixture.member, '/api/v1/groups/' + group['id'] + '/invite', 'POST', {}).json
        server = make_server('127.0.0.1', 0, clock.app, ssl_context='adhoc', request_handler=QuietHandler)
        Thread(target=server.serve_forever, daemon=True).start()
        try:
            async with ClientSession(cookie_jar=DummyCookieJar(), connector=TCPConnector(ssl=False)) as session:
                client = WebClockClient(session, f'https://127.0.0.1:{server.server_port}')
                identity = await client.join(invite['code'])
                key = 'device:' + identity['device_id']
                self.entry = entry({'server_url': client.url, 'device_token': client.token, 'device_id': identity['device_id']})
                self.coordinator = WebClockCoordinator(self.hass, self.entry, client)
                await self.update()
                self.assertEqual(len(self.coordinator.data['display']['events']), 2)
                preview = fixture.preview(fixture.admin, fixture.a)
                self.assertEqual(preview['inventory'][0]['counts']['memos'], 1)
                switch = fixture.switch(fixture.admin, fixture.a, preview=preview, confirm_clear=True,
                    decisions={key: dict(state='paused', keep=['memos'], public_memos=False)})
                self.assertEqual(switch.status_code, 200)
                await self.update()
                self.assertEqual([e['text'] for e in self.coordinator.data['display']['events']], ['Only my screen'])
                self.coordinator.close()
                self.coordinator = WebClockCoordinator(self.hass, self.entry, client)
                await self.coordinator._async_setup()
                await self.update()
                self.assertEqual([e['text'] for e in self.coordinator.data['display']['events']], ['Only my screen'])
                preview = fixture.review(fixture.anonymous)
                self.assertFalse(preview['inventory'][0]['pending'])
                response = fixture.review(fixture.anonymous, preview, confirm_clear=True,
                                          decisions={key: dict(state='revoked')})
                self.assertEqual(response.status_code, 200)
                with self.assertRaises(UpdateFailed):
                    await self.update()
                self.assertIsNone(await self.coordinator._copies.async_load())
                self.assertIsNone(self.coordinator.data)
                self.assertTrue(fixture.review(fixture.anonymous)['inventory'][0]['cleared_at'])
        finally:
            await asyncio.to_thread(server.shutdown)
            server.server_close()

    async def test_snapshot_validation_scope_boundaries_and_ack_order(self):
        data = snapshot()
        WebClockClient.validate_snapshot(data['display'], data['alarms'])
        for mutate in (
            lambda a: a['identity'].update(group_id='another-group'),
            lambda a: a.update(schedule_revision='changed'),
            lambda a: a['lease'].update(expires_at=float('nan')),
            lambda a: a['alarms'][0].update(starts_at=True),
            lambda a: a['alarms'][0].update(starts_at=1e100),
            lambda a: a.update(server_timestamp=1e100),
        ):
            invalid = deepcopy(data)
            mutate(invalid['alarms'])
            with self.assertRaises(ApiError):
                WebClockClient.validate_snapshot(invalid['display'], invalid['alarms'])
        self.client.snapshot.return_value['status']['commands'] = [{'id': 'sync-1', 'action': 'sync'}]
        await self.update()
        self.client.snapshot.assert_awaited_with([])
        await self.update()
        self.client.snapshot.assert_awaited_with(['sync-1'])
        for value in ('https://user:password@host', 'https://host/path', 'https://host?token=secret', 'file:///tmp', 'https://host:abc'):
            with self.assertRaises(ValueError):
                normalize_url(value)
        self.assertEqual(normalize_url('HTTPS://LOCALHOST/'), 'https://localhost')

    async def test_schedule_deadline_crossing_and_independent_pre_alarm(self):
        self.coordinator.entry = entry(options={'emit_alarm_events': True, 'alarm_lead_minutes': 1})
        row = self.client.snapshot.return_value['alarms']['alarms'][0]
        row['starts_at'] += 20000
        await self.update()
        c = self.coordinator
        self.assertEqual(len(c._alarm_timers), 2)
        received = []
        for name in ('webclock_alarm_upcoming', 'webclock_alarm'):
            self.hass.bus.async_listen(name, lambda event: received.append((event.event_type, event.data)))
        for offset in (1, 0):
            at = row['starts_at'] - offset * 60000
            with patch.object(c, 'server_now', return_value=at + 1):
                c._schedule_alarms(c.data)
                await asyncio.sleep(0.02)
                await self.hass.async_block_till_done()
                c._schedule_alarms(c.data)
        self.assertEqual([name for name, _ in received], ['webclock_alarm_upcoming', 'webclock_alarm'])
        self.assertEqual(received[0][1]['lead_minutes'], 1)
        self.assertEqual(received[0][1]['occurrence_id'], received[1][1]['occurrence_id'])
        self.assertNotIn('lead_minutes', received[1][1])
        self.assertEqual(len(c._fired), 2)

    async def test_device_events_live_dedup_error_and_revocation(self):
        c = self.coordinator
        c.entry = entry(options={'emit_device_alarm_events': True, 'write_token': 'program'})
        received = []
        self.hass.bus.async_listen('webclock_device_alarm', lambda event: received.append(event.data))
        await self.update()
        c._event_timer.cancel()
        binding = c._event_binding
        now = int(c.server_now()) + 1
        row = dict(device_id='clock', session_id='a'*32, sequence=1, event_id='1'*64, event='alarm_started',
                   snooze_minutes=0, observed_at=now, changed_at=now)
        async def poll():
            self.client.alarm_events.return_value = dict(server_timestamp=now, events=[row.copy()])
            await c._poll_devices(binding)
            c._event_timer.cancel()
            await self.hass.async_block_till_done()
        await poll()
        await poll()
        self.assertEqual(len(received), 1)
        # A heartbeat after reload is current state but must never trigger another start.
        c._seen_events.clear()
        row.update(changed_at=now - 30000)
        await poll()
        self.assertEqual(len(received), 1)
        row.update(changed_at=now)
        self.assertIn('clock', WebClockSensor(c, 'alarms').extra_state_attributes['ringing_devices'])
        for i, event in enumerate(['alarm_snoozed', 'alarm_started', 'alarm_dismissed'], 2):
            row.update(sequence=i, event_id=str(i)*64, event=event, snooze_minutes=5 if i == 2 else 0)
            await poll()
            self.assertEqual(bool(c.ringing_devices), i == 3)
        self.assertEqual(len(received), 4)
        self.assertNotIn('program', json.dumps(received))
        self.client.alarm_events.side_effect = ApiError('permission_denied', 403)
        await poll()
        self.assertEqual(c.device_event_status, 'denied')
        self.assertTrue(c.lease_valid())
        self.client.alarm_events.side_effect = ApiError('sync_revoked', 403)
        await c._poll_devices(binding)
        self.assertIsNone(c._event_timer)
        self.assertEqual(c.device_event_status, 'denied')
        async def revoke(token):
            c._clear_private()
            return dict(server_timestamp=now, events=[dict(row, event_id='5'*64)])
        self.client.alarm_events.side_effect = revoke
        await c._poll_devices(binding)
        self.assertIsNone(c._event_timer)
        self.assertEqual(c.ringing_devices, {})
        self.assertEqual(len(received), 4)

    async def test_device_event_api_schema(self):
        now = int(time()*1000)
        row = dict(device_id='clock', session_id='a'*32, sequence=1, event_id='1'*64, event='alarm_started',
                   snooze_minutes=0, observed_at=now, changed_at=now)
        client = WebClockClient(None, 'https://server.test', 'device')
        for change in [{}, {'event': 'unknown'}, {'device_id': []}, {'secret': 'private'},
                       {'sequence': True}, {'observed_at': now-20000}, {'snooze_minutes': 15}]:
            client._request = AsyncMock(return_value=dict(server_timestamp=now, events=[dict(row, **change)]))
            if not change:
                self.assertEqual((await client.alarm_events('program'))['events'], [row])
                client._request.assert_awaited_once_with('GET', '/api/v1/control/alarm-events', None, 'program')
            else:
                with self.assertRaises(ApiError):
                    await client.alarm_events('program')

    async def test_blueprints_in_ha(self):
        from homeassistant.components.automation.config import AUTOMATION_BLUEPRINT_SCHEMA, PLATFORM_SCHEMA
        from homeassistant.components.blueprint.models import Blueprint, BlueprintInputs
        from homeassistant.util.yaml import load_yaml
        from homeassistant.helpers.script import Script
        from homeassistant.core import Context, callback
        calls = []
        @callback
        def record(call):
            calls.append((call.service, dict(call.data)))
        self.hass.services.async_register('light', 'turn_on', record)
        self.hass.services.async_register('cover', 'set_cover_position', record)
        for name in ('wake_up', 'desk_alarm'):
            path = ROOT / 'homeassistant' / 'blueprints' / (name + '.yaml')
            blueprint = Blueprint(await self.hass.async_add_executor_job(load_yaml, path),
                                  expected_domain='automation', schema=AUTOMATION_BLUEPRINT_SCHEMA)
            fields = {'alarm_sensor': 'sensor.webclock_alarms'}
            if name == 'desk_alarm':
                fields.update(clock_id='clock', play=[{'event': 'play'}], stop=[{'event': 'stop'}],
                              dismissed=[{'event': 'morning'}], snoozed=[{'event': 'snooze'}])
            else:
                fields.update(lights=['light.bedroom'], covers=['cover.bedroom'])
            inputs = BlueprintInputs(blueprint, {'use_blueprint': {'input': fields}})
            inputs.validate()
            config = PLATFORM_SCHEMA(inputs.async_substitute())
            script = Script(self.hass, config['actions'], name, 'automation', script_mode=config['mode'],
                            variables=config['variables'])
            async def execute(stage, **data):
                await script.async_run({'trigger': {'id': stage, 'event': {'data': data}}}, Context())
            if name == 'wake_up':
                await execute('upcoming', lead_minutes=5)
                await execute('due')
                self.assertEqual([x[0] for x in calls], ['turn_on', 'set_cover_position', 'set_cover_position'])
                self.assertEqual(calls[0][1]['transition'], 300)
                self.assertEqual([x[1]['position'] for x in calls[1:]], [20, 100])
                continue
            events = []
            @callback
            def collect(event):
                events.append(event.event_type)
            for kind in ('play', 'stop', 'morning', 'snooze'):
                self.hass.bus.async_listen(kind, collect)
            def observe(stamp):
                active = {'clock': dict(event_id='live', observed_at=stamp)} if stamp else {}
                self.hass.states.async_set(fields['alarm_sensor'], '1', {'ringing_devices': active})
            observe(1000)
            task = asyncio.create_task(execute('device', event='alarm_started', observed_at=1000, event_id='live'))
            await asyncio.sleep(0.02)
            self.assertEqual(events, ['stop'])
            observe(32000)
            await asyncio.sleep(0.02)
            self.assertEqual(events, ['stop', 'play'])
            observe(None)
            await asyncio.wait_for(task, 1)
            self.assertEqual(events, ['stop', 'play', 'stop'])
            await execute('device', event='alarm_snoozed')
            await execute('device', event='alarm_dismissed')
            self.assertEqual(events[-4:], ['stop', 'snooze', 'stop', 'morning'])
            await execute('device', event='alarm_started', observed_at=1000, event_id='old')
            self.assertEqual(events.count('play'), 1)

    async def test_opt_in_alarm_event_persisted_once_revocation_and_no_late_replay(self):
        self.entry = entry(options={'emit_alarm_events': True})
        self.coordinator.entry = self.entry
        await self.update()
        coordinator = self.coordinator
        row = coordinator.data['alarms']['alarms'][0]
        received = []
        self.hass.bus.async_listen('webclock_alarm', lambda event: received.append(event.data))
        key = 'device:' + row['occurrence_id']
        with patch.object(coordinator, 'server_now', return_value=row['starts_at'] + 1):
            await coordinator._fire_alarm(row, key, 'revision')
            await coordinator._fire_alarm(row, key, 'revision')
        await self.hass.async_block_till_done()
        self.assertEqual(len(received), 1)
        self.assertEqual(received[0]['occurrence_id'], row['occurrence_id'])
        self.assertIn(key, coordinator._store.async_save.call_args.args[0])
        restored = WebClockCoordinator(self.hass, self.entry, self.client)
        restored._store = AsyncMock()
        restored._store.async_load.return_value = dict(coordinator._fired)
        await restored._async_setup()
        self.assertIn(key, restored._fired)
        restored.close()
        coordinator._clear_private()
        with patch.object(coordinator, 'server_now', return_value=row['starts_at'] + 1):
            await coordinator._fire_alarm(row, 'different', 'revision')
        self.assertEqual(len(received), 1)
        await self.update()
        with patch.object(coordinator, 'server_now', return_value=row['starts_at'] + 10_000):
            await coordinator._fire_alarm(row, 'too-late', 'revision')
        self.assertEqual(len(received), 1)
        with patch.object(coordinator, 'server_now', side_effect=[row['starts_at'], row['starts_at'] + 3000]):
            await coordinator._fire_alarm(row, 'slow-storage', 'revision')
        self.assertEqual(len(received), 1)  # A slow disk must not publish a late alarm.
        self.assertEqual(len(coordinator._alarm_timers), 0)  # Fired occurrence is not rescheduled.
        coordinator.close()
        self.assertEqual(coordinator._alarm_timers, [])

    async def test_config_flow_saves_credential_but_never_join_code_and_retries_same_attempt(self):
        flow = WebClockConfigFlow()
        flow.hass = self.hass
        flow.context = {'source': 'user'}
        flow._client = AsyncMock()
        flow._client.url = 'https://localhost'
        flow._client.token = 'secret-device-token'
        flow._client.join.side_effect = [ApiError('invalid_invitation', 400), {'device_id': 'new-device'}]
        result = await flow.async_step_user({'server_url': 'https://localhost', 'join_code': 'BAD123'})
        self.assertEqual(result['errors'], {'base': 'invalid_invitation'})
        hints = {str(key): key.description['suggested_value'] for key in result['data_schema'].schema}
        self.assertEqual(hints, {'server_url': 'https://localhost', 'join_code': 'BAD123'})
        result = await flow.async_step_user({'server_url': 'https://localhost', 'join_code': 'A7K9M2'})
        self.assertEqual(result['type'], 'create_entry')
        self.assertEqual(result['data']['device_token'], 'secret-device-token')
        self.assertNotIn('join_code', result['data'])
        self.assertNotIn('A7K9M2', json.dumps(result['data']))
        self.assertEqual(flow._client.join.await_count, 2)
        invalid = WebClockClient(object(), 'https://localhost')
        invalid.request = AsyncMock(return_value={'token': '\n' + 'a' * 42, 'attempt_id': 'attempt'})
        with self.assertRaises(ApiError):
            await invalid.join('A7K9M2')
        self.assertIsNone(invalid.token)

    async def test_setup_unload_real_ha_forwarding_and_public_time_command(self):
        with patch('custom_components.webclock.async_create_clientsession', return_value=object()), \
             patch('custom_components.webclock.WebClockClient', return_value=self.client), \
             patch.object(self.hass.config_entries, 'async_forward_entry_setups', new=AsyncMock()) as forward, \
             patch.object(self.hass.config_entries, 'async_unload_platforms', new=AsyncMock(return_value=True)):
            self.entry.runtime_data = self.coordinator
            with patch('custom_components.webclock.WebClockCoordinator', return_value=self.coordinator), \
                 patch.object(self.coordinator, 'async_config_entry_first_refresh', new=AsyncMock()):
                self.assertTrue(await async_setup_entry(self.hass, self.entry))
            forward.assert_awaited_once()
            await self.update()
            connection = unittest.mock.Mock()
            with patch.object(self.hass.config_entries, 'async_get_entry', return_value=self.entry):
                websocket_time(self.hass, connection, {'id': 1, 'entry_id': self.entry.entry_id})
            self.assertEqual(set(connection.send_result.call_args.args[1]), {'server_timestamp'})
            self.assertTrue(await async_unload_entry(self.hass, self.entry))
            await self.entry._async_process_on_unload(self.hass)
            self.assertTrue(self.coordinator._closed)

    async def test_reconfigure_preserves_ha_identity_and_never_sends_old_secrets_to_new_origin(self):
        old_data = {'server_url': 'https://old-clock.example', 'device_token': 'o' * 43,
                    'device_id': 'old-device'}
        configured = entry(data=old_data, options={'emit_alarm_events': True, 'write_token': 'write-secret'})
        # Release the serialized fragment after HA's final write, before Python tears down native modules.
        self.addCleanup(configured.clear_storage_cache)
        with patch.object(self.hass.config_entries, 'async_setup', new=AsyncMock(return_value=True)):
            await self.hass.config_entries.async_add(configured)
        coordinator = WebClockCoordinator(self.hass, configured, self.client)
        before = WebClockSensor(coordinator, 'time')
        ha_identity = (configured.entry_id, before.unique_id, before.device_info['identifiers'])
        calls = []
        targets = {'https://new-clock.example': ('n' * 43, 'new-device'),
                   'https://third-clock.example': ('t' * 43, 'third-device')}

        async def request(client, method, path, body, token):
            calls.append((client.url, method, path, body, token))
            if path.endswith('token/leave'):
                if client.url == old_data['server_url']:
                    raise ApiError('cannot_connect')
                return {}
            new_token, device_id = targets[client.url]
            if path.endswith('token/prepare'):
                return {'token': new_token, 'attempt_id': 'attempt'}
            if path.endswith('token/join'):
                if body['code'] == 'BAD123':
                    raise ApiError('invalid_invitation', 400)
                return {'schema_version': 3, 'identity': {'device_id': device_id}}
            self.fail('Unexpected request')

        with patch('custom_components.webclock.config_flow.async_create_clientsession', return_value=object()), \
             patch.object(WebClockClient, '_request', new=request), \
             patch.object(self.hass.config_entries, 'async_schedule_reload') as reload:
            flow = WebClockConfigFlow()
            flow.hass = self.hass
            flow.context = {'source': 'reconfigure', 'entry_id': configured.entry_id}
            form = await flow.async_step_reconfigure()
            hints = {str(key): (key.description or {}).get('suggested_value') for key in form['data_schema'].schema}
            self.assertEqual(hints, {'server_url': old_data['server_url'], 'join_code': None})
            self.assertNotIn(old_data['device_token'], str(form))
            invalid = await flow.async_step_reconfigure({'server_url': 'https://new-clock.example', 'join_code': 'BAD123'})
            self.assertEqual(invalid['errors'], {'base': 'invalid_invitation'})
            self.assertEqual(configured.data, old_data)
            self.assertEqual(configured.options['write_token'], 'write-secret')
            self.assertFalse(any(call[0] == old_data['server_url'] for call in calls))
            reload.assert_not_called()
            for index, (url, (new_token, device_id)) in enumerate(targets.items()):
                result = await flow.async_step_reconfigure({'server_url': url, 'join_code': 'A7K9M2'})
                self.assertEqual(result['type'], 'abort')
                self.assertEqual(result['reason'], 'reconfigure_successful_cleanup_required' if index == 0
                                 else 'reconfigure_successful')
                self.assertEqual(configured.data, {'server_url': url, 'device_token': new_token, 'device_id': device_id})
                self.assertEqual(configured.options, {'emit_alarm_events': True})
                after = WebClockSensor(coordinator, 'time')
                self.assertEqual((configured.entry_id, after.unique_id, after.device_info['identifiers']), ha_identity)
                self.assertEqual(self.hass.config_entries.async_entries('webclock'), [configured])
                reload.assert_called_with(configured.entry_id)
                outgoing = [call for call in calls if call[0] == url]
                self.assertTrue(outgoing)
                self.assertTrue(all(call[4] in (None, new_token) for call in outgoing))
                self.assertNotIn('write-secret', str(outgoing))
            leaves = [call for call in calls if call[2].endswith('token/leave')]
            self.assertEqual([(call[0], call[4]) for call in leaves],
                             [(old_data['server_url'], old_data['device_token']),
                              ('https://new-clock.example', 'n' * 43)])
        coordinator.close()

    async def test_control_actions_keep_credential_and_revision_boundaries(self):
        register_services(self.hass)
        control_entry = SimpleNamespace(state=ConfigEntryState.LOADED, runtime_data=self.coordinator,
                                        options={'write_token': 'program-secret'})
        saved = {'schedule': {'id': 'alarm', 'name': 'Wake'}, 'revision': 'a' * 64}
        self.client.control.return_value = saved
        with patch.object(self.hass.config_entries, 'async_entries', return_value=[control_entry]):
            response = await self.hass.services.async_call('webclock', 'create_alarm', {
                'request_id': 'repeat-safely', 'schedule': {'name': 'Wake', 'time': '07:00'}
            }, blocking=True, return_response=True)
            self.assertEqual(response, saved)
            self.client.control.assert_awaited_once_with('POST', 'schedules', {
                'request_id': 'repeat-safely', 'schedule': {'name': 'Wake', 'time': '07:00'}
            }, None, None, None, token='program-secret')
            with self.assertRaises(__import__('voluptuous').Invalid):
                await self.hass.services.async_call('webclock', 'update_alarm', {
                    'id': 'alarm', 'schedule': {'time': '08:00'}
                }, blocking=True)
            self.client.control.side_effect = ApiError('revision_conflict', 409)
            with self.assertRaisesRegex(ServiceValidationError, 'revision_conflict'):
                await self.hass.services.async_call('webclock', 'update_alarm', {
                    'id': 'alarm', 'revision': 'b' * 64, 'schedule': {'time': '08:00'}
                }, blocking=True)
            control_entry.options = {}
            with self.assertRaisesRegex(ServiceValidationError, 'write token'):
                await self.hass.services.async_call('webclock', 'list_events', {}, blocking=True)
            self.assertEqual(self.client.control.await_count, 2)

    async def test_options_preserve_and_clear_secret_without_rendering_it(self):
        flow = WebClockOptionsFlow()
        flow.hass = self.hass
        configured = entry(options={'write_token': 'stored-secret', 'emit_alarm_events': True})
        with patch.object(WebClockOptionsFlow, 'config_entry', new_callable=PropertyMock, return_value=configured):
            form = await flow.async_step_init()
            self.assertNotIn('stored-secret', str(form))
            result = await flow.async_step_init({'emit_alarm_events': False, 'write_token': ''})
            self.assertEqual(result['data'], {'write_token': 'stored-secret', 'emit_alarm_events': False})
            result = await flow.async_step_init({'clear_write_token': True})
            self.assertNotIn('write_token', result['data'])
            result = await flow.async_step_init({'write_token': 'new-secret'})
            self.assertEqual(result['data']['write_token'], 'new-secret')
            result = await flow.async_step_init({'emit_device_alarm_events': True, 'alarm_lead_minutes': 15})
            self.assertTrue(result['data']['emit_device_alarm_events'])
            self.assertEqual(result['data']['alarm_lead_minutes'], 15)
            result = await flow.async_step_init({'alarm_lead_minutes': 61})
            self.assertEqual(result['errors'], {'base': 'invalid_lead'})
            result = await flow.async_step_init({'write_token': 'invalid\nsecret'})
            self.assertEqual(result['errors'], {'base': 'invalid_write_token'})


class NativeEndToEndTest(unittest.IsolatedAsyncioTestCase):
    async def test_control_client_and_cli_against_real_webclock(self):
        import os
        import subprocess
        from test_control_api import ControlApiTest, clock
        fixture = ControlApiTest()
        fixture.setUp()
        fixture.issue()
        with clock.app.test_request_context('/'):
            owner = clock.auth_service().owner_id()
            group = clock.group_service().create_group(owner, {'name': 'Client tests'})
        token = fixture.issue(group_ids=[group['id']])['token']
        server = make_server('127.0.0.1', 0, clock.app, request_handler=QuietHandler)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            url = f'http://127.0.0.1:{server.server_port}'
            async with ClientSession(cookie_jar=DummyCookieJar()) as session:
                client = WebClockClient(session, url, 'not-a-write-token')
                body = {'request_id': 'real-client-event', 'event': {'title': 'Meeting',
                    'start': '2030-10-09T14:00:00+08:00', 'end': '2030-10-09T15:00:00+08:00',
                    'display_window': {'mode': 'relative', 'before_minutes': 60, 'end': 'event_end'}}}
                event = await client.control('POST', 'events', body, token=token)
                repeat = await client.control('POST', 'events', body, token=token)
                self.assertEqual(event['event']['id'], repeat['event']['id'])
                self.assertTrue(repeat['replayed'])
                item_id = event['event']['id']
                current = await client.control('GET', 'events', item_id=item_id,
                    target_kind='group', target_id=group['id'], token=token)
                assigned = await client.control('PUT', 'events', {'assigned': True, 'revision': current['revision']},
                    item_id, 'group', group['id'], token=token)
                self.assertTrue(assigned['assigned'])
                updated = await client.control('PATCH', 'events', {'revision': event['revision'], 'event': {'title': 'Updated'}},
                    item_id, token=token)
                self.assertEqual(updated['event']['title'], 'Updated')
                with self.assertRaises(ApiError) as conflict:
                    await client.control('PATCH', 'events', {'revision': event['revision'], 'event': {'title': 'Stale'}},
                        item_id, token=token)
                self.assertEqual(conflict.exception.code, 'revision_conflict')
            process = await asyncio.to_thread(subprocess.run,
                [sys.executable, str(ROOT / 'scripts/control_clock.py'), 'events', 'list'],
                env=dict(os.environ, WEBCLOCK_SERVER_URL=url, WEBCLOCK_WRITE_TOKEN=token),
                text=True, capture_output=True, timeout=20)
            self.assertEqual(process.returncode, 0, process.stderr)
            self.assertEqual(json.loads(process.stdout)['events'][0]['event']['title'], 'Updated')
            self.assertNotIn(token, process.stdout + process.stderr)
        finally:
            await asyncio.to_thread(server.shutdown)
            server.server_close()
            fixture.doCleanups()

    async def test_control_transport_separates_token_and_rejects_redirects(self):
        from flask import Flask, redirect, request
        app = Flask(__name__)
        seen = []
        @app.route('/api/v1/control/schedules', methods=['GET', 'POST'])
        def schedules():
            seen.append(dict(request.headers))
            return jsonify(schedule={'id': 'saved'}, revision='a' * 64), 201
        @app.route('/api/v1/control/events')
        def events():
            return redirect('/api/v1/control/schedules', 307)
        server = make_server('127.0.0.1', 0, app, request_handler=QuietHandler)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            async with ClientSession(cookie_jar=DummyCookieJar()) as session:
                client = WebClockClient(session, f'http://127.0.0.1:{server.server_port}', 'display-secret')
                result = await client.control('POST', 'schedules', {'request_id': 'one', 'schedule': {}}, token='program-secret')
                self.assertEqual(result['schedule']['id'], 'saved')
                self.assertEqual(seen[0]['Authorization'], 'Bearer program-secret')
                self.assertNotIn('Cookie', seen[0])
                for resource, item in [('https://elsewhere', None), ('schedules', '../events')]:
                    with self.assertRaises(ApiError):
                        await client.control('GET', resource, item_id=item, token='program-secret')
                with self.assertRaises(ApiError):
                    await client.control('GET', 'events', token='program-secret')
                self.assertEqual(len(seen), 1)
        finally:
            await asyncio.to_thread(server.shutdown)
            server.server_close()

    async def test_real_https_client_join_retry_read_status_revoke(self):
        fixture = enrollment.EnrollmentTransportTest()
        fixture.setUp()
        server = make_server('127.0.0.1', 0, fixture.app, ssl_context='adhoc', request_handler=QuietHandler)
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        sample = snapshot()
        def display(identity):
            kind = 'alarms' if __import__('flask').request.path.endswith('browser-alarms') else 'display'
            return jsonify({**sample[kind], 'identity': identity})
        fixture.display_callback = display
        try:
            async with ClientSession(cookie_jar=DummyCookieJar(), connector=TCPConnector(ssl=False)) as session:
                client = WebClockClient(session, f'https://127.0.0.1:{server.server_port}')
                identity = await client.join(fixture.invitation['code'])
                self.assertEqual(identity, await client.join(fixture.invitation['code']))
                data = await client.snapshot()
                self.assertEqual(data['display']['events'][0]['text'], '<script>private event</script>')
                self.assertEqual(fixture.devices.list()[0]['device_type'], 'homeassistant')
                self.assertEqual(fixture.service.get_invite(fixture.auth.owner_id(), fixture.group['id'])['used'], 1)
                await client.request('token/leave', {})
                with self.assertRaises(ApiError) as error:
                    await client.snapshot()
                self.assertEqual(error.exception.status, 401)
        finally:
            await asyncio.to_thread(server.shutdown)
            server.server_close()
            fixture.doCleanups()


if __name__ == '__main__':
    unittest.main()
