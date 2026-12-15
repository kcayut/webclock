"""Transport, active device grants, state transitions and lease boundaries."""
from time import time
import unittest
from unittest.mock import patch

import app as clock
import test_mobile_api


class AlarmEventTest(unittest.TestCase):
    def setUp(self):
        self.fixture = test_mobile_api.MobileApiTest()
        self.fixture.setUp()
        self.addCleanup(self.fixture.doCleanups)
        self.call = self.fixture.call
        self.group = self.fixture.group()['id']
        self.device, self.token = self.fixture.join(self.group)
        self.scope = self.call(self.fixture.sync, token=self.token).json['event_scope']
        self.reader = self.grant([self.device])
        now = int(time() * 1000)
        self.payload = dict(scope=self.scope, session_id='a' * 32, sequence=1, event='alarm_started',
                            observed_at=now, changed_at=now, snooze_minutes=0)

    def grant(self, devices, scope='alarm_events:read'):
        response = self.fixture.admin.post('/api/v1/control-clients', base_url=self.fixture.base,
            headers={'X-CSRF-Token': self.fixture.csrf}, json=dict(name='Listener', scopes=[scope], device_ids=devices))
        self.assertEqual(response.status_code, 201, response.json)
        return response.json['client']['token']

    def post(self, **values):
        return self.call('/api/v2/device/alarm-events', 'POST', dict(self.payload, **values), self.token)

    def read(self, token=None):
        return self.call('/api/v1/control/alarm-events', token=token or self.reader)

    def test_order_retry_heartbeat_and_timeout(self):
        event = self.post()
        self.assertEqual(event.status_code, 200, event.json)
        self.assertEqual(self.post().json, event.json)
        self.assertEqual(self.post(observed_at=self.payload['observed_at'] + 1).json, event.json)
        self.assertEqual(self.read().headers['Cache-Control'], 'no-store')
        self.assertEqual(self.read().json['events'][0]['device_id'], self.device)
        self.assertEqual(self.read().json['events'][0]['changed_at'], self.payload['changed_at'])
        self.payload['observed_at'] += 2
        self.payload['changed_at'] = self.payload['observed_at']
        self.assertEqual(self.post(event='alarm_snoozed', sequence=2, snooze_minutes=5).status_code, 200)
        self.assertEqual(self.post().status_code, 409)
        self.assertEqual(self.read().json['events'][0]['event'], 'alarm_snoozed')
        self.assertNotEqual(self.post(sequence=3).json, event.json)
        self.assertEqual(self.post(sequence=4, event='alarm_timeout').status_code, 200)
        self.assertEqual(self.post(sequence=5).status_code, 409)
        with patch('webclock.services.alarm_events.time.time', return_value=time() + 16):
            self.assertEqual(self.read().json['events'], [])

    def test_only_explicit_active_device_no_cross_device_or_group_replay(self):
        device, token = self.fixture.join(self.fixture.group('Other')['id'])
        self.assertEqual(self.post().status_code, 200)
        self.assertEqual(self.read(self.grant([device])).json['events'], [])
        self.assertEqual(self.read(self.grant([self.device], 'schedules:read')).status_code, 403)
        self.assertEqual(self.read(self.token).status_code, 401)
        self.assertEqual(self.read(self.grant([])).status_code, 403)
        self.assertEqual(self.call('/api/v2/device/alarm-events', 'POST', self.payload, token).status_code, 409)
        self.assertEqual(self.call('/api/v2/device/alarm-events', 'POST', self.payload, self.reader).status_code, 401)
        with clock.app.test_request_context('/'):
            access, owner = clock.group_service(), clock.auth_service().owner_id()
            access.update_device(owner, self.device, {'group_id': None})
        self.assertEqual(self.read().json['events'], [])
        self.assertEqual(self.post().status_code, 409)
        self.payload['scope'] = self.call(self.fixture.sync, token=self.token).json['event_scope']
        self.assertEqual(self.post().status_code, 200)
        with clock.app.test_request_context('/'):
            access.update_device(owner, self.device, {'enabled': False})
        self.assertEqual(self.read().json['events'], [])
        self.assertEqual(self.post().status_code, 403)

    def test_group_reactivation_requires_fresh_observation(self):
        self.assertEqual(self.post().status_code, 200)
        with clock.app.test_request_context('/'):
            access, owner = clock.group_service(), clock.auth_service().owner_id()
            for enabled in (False, True):
                access.update_group(owner, self.group, {'enabled': enabled})
        self.assertEqual(self.read().json['events'], [])
        self.assertEqual(self.post().status_code, 409)

    def test_invalid_payloads_never_take_over(self):
        for change in [dict(sequence=True), dict(device_id=self.device), dict(snooze_minutes=5),
                       dict(event='alarm_snoozed', snooze_minutes=7), dict(session_id='other'), dict(event='stop')]:
            self.assertEqual(self.post(**change).status_code, 400)
        self.assertEqual(self.post(observed_at=self.payload['observed_at'] - 11000, changed_at=self.payload['changed_at'] - 11000).status_code, 409)
        self.assertEqual(self.read().json['events'], [])
        headers = {'Authorization': 'Bearer ' + self.token}
        self.assertEqual(clock.app.test_client().post('/api/v2/device/alarm-events', json=self.payload,
                                                      headers=headers).status_code, 403)
