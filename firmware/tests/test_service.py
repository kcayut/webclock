"""Run the desk firmware's C++ sync logic against a temporary real WebClock service."""
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tests")]
import app as clock
import test_control_api as control
import test_managed_display as managed
import test_mobile_api as mobile
from webclock.services.storage import load_json, save_json


class DeskServiceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.binary = Path(tmp.name) / "desk-sync"
        includes = list((ROOT / "firmware/ee04-clock/.esphome/build").rglob("src/ArduinoJson.hpp"))
        if not includes:
            raise RuntimeError("Compile the ESPHome firmware first to obtain ArduinoJson")
        subprocess.run([shutil.which("clang++") or "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-I", str(includes[0].parent),
                        "-I", str(ROOT / "firmware/components/webclock"), str(HERE / "service_driver.cpp"),
                        "-o", str(cls.binary)], check=True)

    def firmware(self, data, transport=None):
        with subprocess.Popen([self.binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              encoding="utf-8") as proc:
            def send(value):
                proc.stdin.write(json.dumps(value) + "\n")
                proc.stdin.flush()
            try:
                send(data)
                for line in proc.stdout:
                    msg = json.loads(line)
                    if "method" not in msg:
                        self.assertEqual(proc.wait(timeout=10), 0)
                        return msg
                    send(transport(msg))
                self.fail("firmware exited before sending a result")
            finally:
                proc.stdin.close()

    def fixture(self, cls):
        api = cls()
        self.addCleanup(api.doCleanups)
        api.setUp()
        return api

    def test_mobile_alarm_snapshot_matches_firmware_and_reports_deletion(self):
        api = self.fixture(mobile.MobileApiTest)
        group = api.group()
        device, token = api.join(group['id'])
        different_device, different_token = api.join(api.group('Other room')['id'])
        alarm, _ = api.create_alarm(group['id'], rule={'weekdays': [1, 3]}, browser_sound='wake_zh')
        monday = int(datetime.fromisoformat('2026-10-05T07:30:00+08:00').timestamp())
        tuesday = monday + 86400

        def download():
            reply = api.call(api.sync, token=token)
            self.assertEqual(reply.status_code, 200, reply.json)
            return reply.json

        def simulated(snapshot, now=monday, **kwargs):
            return self.firmware(dict(alarm_snapshot=snapshot, now=now, **kwargs))

        snapshot = download()
        self.assertIsNone(snapshot['report'])
        self.assertEqual(api.call(api.sync, token=different_token).json['schedules'], [])
        self.assertNotEqual(device, different_device)
        result = simulated(snapshot)
        self.assertTrue(result['ok'] and result['ring'] and result['ready_before_expiry'])
        self.assertGreater(result['volume'], 0)
        self.assertFalse(result['lease_at_expiry'] or result['wrong_clock_ready'])
        self.assertFalse(simulated(snapshot, last_fired=monday)['ring'])
        self.assertEqual(simulated(snapshot, tuesday)['next'], tuesday + 86400)
        self.assertEqual(simulated(snapshot, monday + 2 * 86400 + 60)['next'], monday + 7 * 86400)
        monday_only = dict(snapshot, schedules=[dict(snapshot['schedules'][0], rule={'weekdays': [1]})])
        self.assertEqual(simulated(monday_only, monday + 60)['next'], monday + 7 * 86400)
        self.assertFalse(simulated(snapshot, monday + 6)['ring'])
        self.assertFalse(simulated(dict(snapshot, lease_token='wrong'))['ok'])
        self.assertFalse(simulated(dict(snapshot, lease=dict(snapshot['lease'], expires_at=2**63 - 1)))['ok'])

        route = api.mobile + '/alarms/' + alarm['schedule']['id']
        changes = [('browser_sound', 'silent'), ('browser_sound', 'wake_en'),
                   ('rule', {'dates': ['2026-10-06']}), ('skipped_occurrences', ['2026-10-06T07:30:00+08:00'])]
        for key, value in changes:
            edited = api.call(route, 'PATCH', {key: value}, match=alarm['revision'])
            self.assertEqual(edited.status_code, 200, edited.json)
            alarm = edited.json
            result = simulated(download(), tuesday if key == 'skipped_occurrences' else monday)
            self.assertTrue(result['ok'])
            if value == 'silent':
                self.assertEqual(result['volume'], 0)
            if key in ('rule', 'skipped_occurrences'):
                self.assertFalse(result['ring'])

        active = download()
        receipt = dict(revision=active['revision'], lease_token=active['lease_token'], sequence=1, clock_ready=True)
        self.assertEqual(api.call(api.sync, 'POST', receipt, token).status_code, 200)
        self.assertEqual(api.call(route, 'DELETE', match=alarm['revision']).status_code, 200)
        self.assertEqual(api.call(api.sync, 'POST', receipt, token).status_code, 409)
        removed = download()
        self.assertEqual(removed['schedules'], [])
        self.assertFalse(simulated(removed)['ring'])
        receipt.update(revision=removed['revision'], lease_token=removed['lease_token'], sequence=2)
        self.assertEqual(api.call(api.sync, 'POST', receipt, token).status_code, 200)
        delivery = api.call(route + f'/deliveries?device_id={device}').json['deliveries'][0]
        self.assertEqual((delivery['state'], delivery['desired']), ('applied', False))

    def test_native_alarm_is_scoped_replayable_and_never_in_group_snapshot(self):
        api = self.fixture(mobile.MobileApiTest)
        group = api.group()
        code = api.call(f"{api.mobile}/groups/{group['id']}/invite", 'POST', {'capacity': 2}).json['code']
        device, token = api.join(group['id'], invite_code=code)
        _, other = api.join(group['id'], invite_code=code)
        endpoint = '/api/v2/device/daily-alarm'

        def http(req):
            reply = api.call('/api/v2/device' + req['path'], req['method'], req['body'], token)
            self.assertIn(reply.status_code, (200, 201), reply.json)
            return dict(status=reply.status_code, body=reply.json)

        self.assertEqual(api.call(api.sync, token=token).json['daily_alarm'], 1)
        edits = dict(native=True, value=1860, base=-1, operations=[{'value': 1885}, {'value': 1890}])
        result = self.firmware(edits, http)
        self.assertEqual((result['ok'], result['base'], result['pending']), (True, 1890, []))
        self.assertEqual(self.firmware(edits, http), result)
        self.assertEqual(api.call(api.sync, token=token).json['schedules'], [])
        self.assertEqual(api.call(api.sync, token=other).json['schedules'], [])
        query = endpoint + '?generation=0'
        self.assertEqual(api.call(query, token=other).status_code, 404)
        self.assertEqual(api.call(query, token=api.token).status_code, 401)
        self.assertEqual(api.call(endpoint, 'POST', dict(generation=0), token,
                                  headers={'Origin': 'https://other.test'}).status_code, 403)
        self.assertEqual(api.admin.get(query, base_url=api.base).status_code, 401)
        self.assertEqual(api.admin.get(query, base_url='http://localhost',
                                      headers={'Authorization': 'Bearer ' + token}).status_code, 403)
        for invalid in (dict(device_id=device, generation=0), dict(generation=True), dict(generation=0, operations=None)):
            self.assertEqual(api.call(endpoint, 'POST', invalid, other).status_code, 400)
        self.assertEqual(api.call(endpoint, 'POST', dict(generation=1), token).status_code, 409)
        self.assertEqual(api.call(endpoint, 'POST', dict(generation=2), other).status_code, 404)
        self.assertEqual(api.call(query, token=token).json['schedule']['time'], '07:30')
        self.assertNotEqual(self.firmware(edits, lambda req: dict(status=0, body={}))['pending'], [])
        resource = '/api/v1/schedules/' + result['id']
        headers = {'X-CSRF-Token': api.csrf}
        skipped = api.admin.post(resource + '/skip-next', base_url=api.base, json={}, headers=headers)
        self.assertEqual(skipped.status_code, 200, skipped.json)
        target = int(datetime.fromisoformat(skipped.json['skipped']['datetime']).timestamp()) // 60
        updated = api.admin.put(resource, base_url=api.base, json={'time': '08:00'}, headers=headers)
        self.assertEqual(updated.status_code, 200, updated.json)
        polled = self.firmware(dict(result, native=True, readonly=True, now=target - 1), http)
        self.assertEqual((polled['value'], polled['base'], polled['skip']), (1920, 1920, 0))
        changed = api.admin.put(resource, base_url=api.base, json={'rule': {'weekdays': [1]}}, headers=headers)
        self.assertEqual(changed.status_code, 200, changed.json)
        self.assertEqual(api.call(query, token=token).json['code'], 'desk_slot_detached')
        replacement = api.call(endpoint, 'POST', dict(generation=1), token)
        self.assertEqual(replacement.status_code, 201, replacement.json)
        self.assertNotEqual(result['id'], replacement.json['schedule']['id'])
        self.assertEqual(api.call(endpoint, 'POST', dict(generation=0), token).status_code, 404)

    def test_native_slot_power_loss_and_separate_device_limits(self):
        api = self.fixture(mobile.MobileApiTest)
        _, token = api.join(api.group()['id'])
        _, other = api.join(api.group('Other')['id'])
        endpoint = '/api/v2/device/daily-alarm'

        def post(who, seq=None):
            body = dict(generation=0)
            if seq:
                body['operations'] = [dict(sequence=seq, value=1860, skip=0, kind='set')]
            return api.call(endpoint, 'POST', body, who)

        def interrupt_reservation(path, data):
            if path.name == 'control-requests.json':
                raise OSError('power loss before receipt')
            save_json(path, data)

        with patch('webclock.services.desk_operations.save_json', side_effect=interrupt_reservation):
            self.assertEqual(post(token).status_code, 500)
        self.assertEqual(api.admin.get('/api/v1/schedules', base_url=api.base).json['schedules'], [])
        # Simulate a pending creation saved by firmware/server versions with the original slot name.
        def legacy(device_id, record=None):
            return dict(name='桌鐘每日鬧鐘 ' + device_id, time='07:00', enabled=False)

        with patch('webclock.services.desk_operations._initial_alarm', side_effect=legacy), \
             patch('webclock.services.desk_operations.store_schedule_rows', side_effect=OSError('power loss')):
            self.assertEqual(post(token).status_code, 500)
        retried = post(token)
        self.assertEqual(retried.status_code, 200, retried.json)
        self.assertTrue(retried.json['schedule']['name'].startswith('桌鐘每日鬧鐘 '))
        self.assertEqual(post(token).json['schedule']['id'], retried.json['schedule']['id'])
        rows = api.admin.get('/api/v1/schedules', base_url=api.base).json['schedules']
        self.assertEqual(len(rows), 1)
        fresh = post(other)
        self.assertEqual(fresh.status_code, 201)
        self.assertTrue(fresh.json['schedule']['name'].startswith('裝置每日鬧鐘 '))
        with patch('webclock.services.desk_operations.MAX_DEVICE_OPERATIONS', 1):
            self.assertEqual(post(token, 1).status_code, 200)
            self.assertEqual(post(token, 1).status_code, 200)
            self.assertEqual(post(token, 2).status_code, 507)
            self.assertEqual(post(other, 1).status_code, 200)
        resource = '/api/v1/schedules/' + retried.json['schedule']['id']
        self.assertEqual(api.admin.delete(resource, base_url=api.base,
                                         headers={'X-CSRF-Token': api.csrf}).status_code, 200)
        self.assertEqual(post(token).status_code, 200)
        self.assertEqual(api.call(endpoint + '?generation=0', token=token).json['code'], 'desk_slot_detached')

    def test_offline_journal_replays_and_keeps_newer_edit_after_ack(self):
        api = self.fixture(control.ControlApiTest)
        token = api.issue()['token']

        def http(req):
            reply = api.call(token, req['method'], req['path'][1:], req['body'])
            return dict(status=reply.status_code, body=reply.json)

        initial = self.firmware({'value': 1860, 'base': -1}, http)
        resource = '/api/v1/schedules/' + initial['id']
        self.assertEqual(api.admin.put(resource, json={'time': '08:00'}).status_code, 200)
        edits = dict(initial, operations=[{'value': 1885}, {'value': 1890}])
        offline = self.firmware(edits, lambda _: dict(status=0, body={}))
        self.assertEqual((offline['value'], offline['pending']), (1890, [1, 2]))

        def lose_receipt(req):
            response = http(req)
            if req['path'] == '/desk-operations':
                self.assertEqual(response['status'], 200, response['body'])
                return dict(status=0, body={})
            return response

        lost = self.firmware(edits, lose_receipt)
        self.assertEqual(lost['pending'], [1, 2])
        after = self.firmware(dict(edits, id='', while_waiting=1891), http)
        self.assertEqual((after['value'], after['base'], after['pending']), (1891, 1890, [3]))
        history = api.admin.get(resource + '/desk-operations').json['operations']
        self.assertEqual([row['result'] for row in history], ['applied', 'superseded'])
        self.assertEqual(history[0]['server_before']['time'], '08:00')
        retry = self.firmware(dict(after, sequence=2, operations=[{'value': 1891}]), http)
        self.assertEqual(retry['pending'], [])
        self.assertEqual(api.admin.get('/api/v1/schedules').json['schedules'][0]['time'], '07:31')

    def test_server_recovers_desk_receipt_before_other_writes(self):
        api = self.fixture(control.ControlApiTest)
        token = api.issue()['token']
        device_id = 'wc-001122334455'
        created = api.call(token, 'POST', 'schedules', {'request_id': device_id + '-daily-0',
            'schedule': dict(enabled=False, time='07:00', name='桌鐘每日鬧鐘 ' + device_id)})
        self.assertEqual(created.status_code, 201, created.json)
        item = created.json['schedule']['id']
        self.assertEqual(api.admin.get('/api/v1/schedules').json['origins'][item],
                         dict(created='clock', modified='clock'))
        body = dict(device_id=device_id, generation=0, operations=[dict(sequence=1, value=1890, skip=0, kind='set')])
        def fail_history(path, value):
            if Path(path).name == 'desk-operations.json':
                raise OSError('synthetic journal write failure')
            save_json(path, value)

        with patch('webclock.services.desk_operations.save_json', side_effect=fail_history):
            self.assertEqual(api.call(token, 'POST', 'desk-operations', body).status_code, 500)
        self.assertEqual(load_json(api.root / 'schedules.json', [])[0]['time'], '07:30')
        self.assertTrue((api.root / 'desk-operations-pending.json').is_file())
        self.assertEqual(api.admin.put('/api/v1/schedules/' + item, json={'time': '08:00'}).status_code, 200)
        self.assertFalse((api.root / 'desk-operations-pending.json').exists())
        repeat = api.call(token, 'POST', 'desk-operations', body)
        self.assertEqual(repeat.json['receipts'], [{'sequence': 1, 'result': 'applied'}])
        self.assertEqual(api.admin.get('/api/v1/schedules').json['schedules'][0]['time'], '08:00')

        another = api.issue(schedule_ids=[item])['token']
        self.assertEqual(api.call(another, 'POST', 'desk-operations', body).status_code, 404)
        changed = dict(body, operations=[dict(sequence=1, value=1990, skip=0, kind='set')])
        self.assertEqual(api.call(token, 'POST', 'desk-operations', changed).status_code, 409)
        time = datetime.fromisoformat('2020-01-01T07:30:00+08:00')
        expired = dict(body, operations=[dict(sequence=2, value=1890, skip=int(time.timestamp()) // 60, kind='skip')])
        self.assertEqual(api.call(token, 'POST', 'desk-operations', expired).json['receipts'],
                         [{'sequence': 2, 'result': 'skip_expired'}])
        self.assertEqual(api.admin.get('/api/v1/schedules').json['schedules'][0]['time'], '08:00')
        self.assertEqual(api.admin.put('/api/v1/schedules/' + item, json={'rule': {'weekdays': [1]}}).status_code, 200)
        detached = api.call(token, 'POST', 'desk-operations',
                            dict(body, operations=[dict(sequence=3, value=2000, skip=0, kind='set')]))
        self.assertEqual(detached.json['receipts'], [{'sequence': 3, 'result': 'detached'}])
        self.assertEqual(api.admin.get('/api/v1/schedules').json['schedules'][0]['rule'], {'weekdays': [1]})

    def test_batch_keeps_both_enable_and_skip_and_stops_mirroring_group_assignment(self):
        api = self.fixture(control.ControlApiTest)
        token = api.issue()['token']
        device = 'wc-001122334455'
        created = api.call(token, 'POST', 'schedules', {'request_id': device + '-daily-0',
            'schedule': dict(enabled=False, time='07:00', name='桌鐘每日鬧鐘 ' + device)}).json['schedule']
        when = datetime.fromisoformat('2090-06-13T07:30:00+08:00')
        operations = [dict(sequence=1, value=1890, skip=0, kind='set'),
                      dict(sequence=2, value=1890, skip=int(when.timestamp()) // 60, kind='skip')]
        response = api.call(token, 'POST', 'desk-operations', dict(device_id=device, generation=0, operations=operations))
        self.assertEqual([row['result'] for row in response.json['receipts']], ['applied', 'applied'])
        view = 'desk-operations?device_id=' + device + '&generation=0'
        self.assertTrue(api.call(token, 'GET', view).json['schedule']['enabled'])
        self.assertEqual(api.call(token, 'GET', view).json['schedule']['skipped_occurrences'], [when.isoformat()])
        group = api.admin.post('/api/v1/groups', json=dict(name='Shared', content=dict(schedule_ids=[created['id']])))
        self.assertEqual(group.status_code, 201, group.json)
        self.assertEqual(api.call(token, 'GET', view).json['code'], 'desk_slot_detached')
        state = dict(id=created['id'], value=1890, base=1890, readonly=True)
        unavailable = self.firmware(state, lambda _: dict(status=404, body={'code': 'not_found'}))
        self.assertEqual((unavailable['ok'], unavailable['value']), (False, 1890))

        def http(req):
            reply = api.call(token, req['method'], req['path'][1:], req['body'])
            return dict(status=reply.status_code, body=reply.json)

        detached = self.firmware(state, http)
        self.assertEqual((detached['ok'], detached['value'], detached['base']), (True, 450, -2))
        newer = [dict(sequence=3, value=1950, skip=0, kind='set')]
        response = api.call(token, 'POST', 'desk-operations', dict(device_id=device, generation=0, operations=newer))
        self.assertEqual(response.json['receipts'][0]['result'], 'detached')
        self.assertEqual(api.admin.get('/api/v1/schedules').json['schedules'][0]['time'], '07:30')

    def test_alarm_round_trip_offline_conflict_and_delete(self):
        api = self.fixture(control.ControlApiTest)
        token = api.issue()["token"]
        admin_url = "/api/v1/schedules"
        def http(req):
            resp = api.call(token, req["method"], req["path"][1:], req["body"])
            return {"status": resp.status_code, "body": resp.json}
        def sync(state, transport=http, **changes):
            return self.firmware(dict(state, **changes), transport)
        def rows():
            return api.admin.get(admin_url).json["schedules"]

        state = sync({"value": 1440 + 450, "base": -1})
        self.assertTrue(state["ok"])
        resource = admin_url + "/" + state["id"]
        self.assertEqual([(r["time"], r["enabled"]) for r in rows()], [("07:30", True)])
        self.assertEqual(api.admin.put(resource, json={"time": "08:15", "enabled": False}).status_code, 200)
        state = sync(state, id="")  # reboot, replay original create without duplicating
        self.assertEqual((state["base"], state["value"], len(rows())), (495, 495, 1))
        state = sync(state, lambda req: {"body": {}, "status": 0}, value=1440 + 540)
        self.assertFalse(state["ok"])
        self.assertEqual((state["base"], state["value"]), (495, 1980))
        state = sync(state, while_waiting=1981)
        self.assertEqual((rows()[0]["time"], state["value"], state["base"]), ("09:00", 1981, 1980))
        state = sync(state)
        self.assertEqual(rows()[0]["time"], "09:01")
        def race(req):
            if req["method"] == "PATCH":
                api.admin.put(resource, json={"time": "10:16"})
            return http(req)
        state = sync(state, race, value=1500)
        self.assertFalse(state["ok"])  # CAS conflict preserves offline settings until next read
        state = sync(state)
        self.assertEqual(state["value"], 2056)
        unknown = sync(state, lambda req: {"status": 404, "body": {}})
        self.assertFalse(unknown["ok"])  # A proxy error cannot disable a local alarm.
        self.assertEqual(unknown["value"], state["value"])
        self.assertEqual(api.admin.delete(resource).status_code, 200)
        state = sync(state, id="")
        self.assertEqual((state["base"], state["value"], rows()), (-2, 616, []))
        state = sync(state, save_after=1440)
        self.assertEqual((state["base"], state["generation"]), (-1, 1))
        state = sync(state, id="")
        self.assertEqual((rows()[0]["time"], rows()[0]["enabled"]), ("00:00", True))
        api.admin.put(admin_url + "/" + state["id"], json={"rule": {"weekdays": [1]}})
        self.assertEqual(sync(state)["base"], -2)
        self.assertEqual(rows()[0]["rule"], {"weekdays": [1]})

    def test_daily_skip_resume_cancel_and_offline_expiry(self):
        api = self.fixture(control.ControlApiTest)
        token = api.issue()["token"]

        def http(req):
            resp = api.call(token, req["method"], req["path"][1:], req["body"])
            return {"status": resp.status_code, "body": resp.json}

        def sync(state, **changes):
            result = self.firmware(dict(state, **changes), http)
            self.assertTrue(result["ok"], result)
            return result

        value = 1440 + 450
        state = sync({"value": value, "base": -1})
        resource = "/api/v1/schedules/" + state["id"]
        def schedule():
            return api.call(token, "GET", "schedules/" + state["id"]).json["schedule"]

        web = api.admin.post(resource + "/skip-next", json={})
        self.assertEqual(web.status_code, 200, web.json)
        when = web.json["skipped"]["datetime"]
        target = int(datetime.fromisoformat(when).timestamp()) // 60
        now = target - 1
        state = sync(state, now=now)
        self.assertEqual((state["value"], state["skip"], state["base_skip"]), (value, target, target))

        # Restore on the desk while a previous poll is still in flight.
        yesterday = (datetime.fromisoformat(when) - timedelta(days=1)).isoformat()
        self.assertEqual(api.admin.put(resource, json={"skipped_occurrences": [yesterday, when]}).status_code, 200)
        state = sync(state, now=now, skip_while_waiting=0)
        self.assertEqual((state["skip"], state["base_skip"]), (0, target))
        state = sync(state, now=now)
        self.assertEqual(schedule()["skipped_occurrences"], [yesterday])

        # Skip on the desk, replay after reboot, then resume on the web.
        state = sync(state, now=now, skip=target)
        state = sync(state, now=now, id="")
        row = schedule()
        self.assertEqual((row["enabled"], row["skipped_occurrences"]), (True, [when]))
        self.assertEqual(api.admin.put(resource, json={"skipped_occurrences": []}).status_code, 200)
        state = sync(state, now=now)
        self.assertEqual((state["skip"], state["base_skip"]), (0, 0))

        # The web UI can retain today's skipped minute and already skip tomorrow.
        tomorrow = (datetime.fromisoformat(when) + timedelta(days=1)).isoformat()
        self.assertEqual(api.admin.put(resource, json={"skipped_occurrences": [when, tomorrow]}).status_code, 200)
        state = sync(state, now=target)
        self.assertEqual((state["last_minute"], state["skip"]), (target, target + 1440))
        self.assertEqual(api.admin.put(resource, json={"skipped_occurrences": []}).status_code, 200)
        state = sync(state, now=target + 1)

        # Reconnect after an offline skip: the following day remains enabled.
        state = sync(state, now=target + 1, skip=target)
        self.assertEqual((state["value"], state["skip"]), (value, 0))
        state = sync(state, now=target + 1, skip=target + 1440)
        state = sync(state, now=target + 1, value=450, skip=0)
        row = schedule()
        self.assertEqual((row["enabled"], row["time"], row["skipped_occurrences"]), (False, "07:30", []))

    def test_ticker_on_public_display(self):
        api = self.fixture(control.ControlApiTest)
        now = datetime.fromisoformat("2026-10-05T08:00:00+08:00")
        events = [{"text": "晨間會議", "time": "08:30", "all_day": False,
                   "starts_at": int((now + timedelta(minutes=30)).timestamp() * 1000)},
                  {"text": "紀念日", "time": "", "all_day": True, "starts_at": int(now.timestamp() * 1000)}]
        clock.save_json(api.root / "notes.json", [dict(id=1, text="繳費", due_date="2026-10-05 09:00")])
        with patch.object(clock, "calendar_display_events", return_value=events), patch.object(clock, "get_local_now", return_value=now):
            payload = api.program.get("/api/status", headers={"X-WebClock-Event-Kinds": "1"}).json
            legacy = api.program.get("/api/status").json
        data = self.firmware({"display": payload})
        combined = "08:30 晨間會議 / 09:00 繳費 / 紀念日"
        self.assertEqual(data, dict(ttl=60000, line=combined, reminders="09:00 繳費",
                                    calendar="08:30 晨間會議 / 紀念日", disabled=""))
        self.assertEqual(self.firmware({"display": legacy}),
                         dict(ttl=60000, line=combined, reminders="", calendar="", disabled=""))
        self.assertEqual(self.firmware({"display": payload, "scoped": True})["line"], "")

    def test_memo_audiences_use_existing_ticker_without_repairing(self):
        server = self.fixture(managed.ManagedDisplayTest)
        browser, _ = server.device(server.group("Desk"))
        clock.save_note("公開", "", audience="public")
        clock.save_note("已配對", "", audience="paired")
        headers = {"X-WebClock-Event-Kinds": "1"}
        public = clock.app.test_client().get("/api/status", headers=headers).json
        private = server.get(browser, headers=headers).json
        self.assertEqual(self.firmware(dict(display=public))["reminders"], "公開")
        self.assertEqual(self.firmware(dict(display=private, scoped=True))["reminders"], "公開 / 已配對")
        for period in (30, 45, 60, 120, 180):
            for payload, scoped in ((public, False), (private, True)):
                refreshed = self.firmware(dict(display=payload, scoped=scoped, rlcd=True, period=period))
                self.assertEqual(refreshed["ttl"], (period + 30) * 1000)
                self.assertEqual(refreshed["reminders"], "公開 / 已配對" if scoped else "公開")
        short = dict(private, lease=dict(issued_at=private["server_timestamp"],
                                        expires_at=private["server_timestamp"] + 40000))
        self.assertEqual(self.firmware(dict(display=short, scoped=True, rlcd=True, period=180))["ttl"], 40000)
        legacy = server.get(browser).json
        self.assertEqual(self.firmware(dict(display=legacy, scoped=True))["line"], "公開 / 已配對")
        self.assertEqual(self.firmware(dict(display=public, scoped=True))["ttl"], 0)

    def test_ticker_byte_limit_and_replacement(self):
        texts = ["a" * 2048, "b" * 2048, "c" * 2048, "d" * 2039]
        events = [dict(kind=kind, text=value) for kind, value in zip(("reminder", "calendar") * 2, texts)]
        payload = {"events": events + [dict(kind="calendar", text="trailing")]}
        data = self.firmware({"display": payload})
        self.assertEqual(len(data["line"].encode()), 8192)
        self.assertEqual(data["line"], " / ".join(texts))
        self.assertEqual(data["calendar"], " / ".join(texts[1::2] + ["trailing"]))
        self.assertEqual(data["reminders"], " / ".join(texts[::2]))

        prefix = "a" * 2047
        changed = {"events": [dict(kind="calendar", text=prefix + "界")]}
        self.assertEqual(self.firmware({"display": changed, "previous_display": payload}),
                         dict(ttl=60000, line=prefix, reminders="", calendar=prefix, disabled=""))

    def test_ticker_reminders_survive_calendar_filling_combined_view(self):
        calendar = ["a" * 2048, "b" * 2048, "c" * 2048, "d" * 2039]
        events = [dict(kind="calendar", text=value) for value in calendar]
        events += [dict(kind="reminder", text="繳費"), dict(kind="calendar", text="溢出的行事曆項目"),
                   dict(kind="reminder", text="充電")]
        data = self.firmware({"display": {"events": events}})
        self.assertEqual(data["line"], " / ".join(calendar))
        self.assertEqual(data["calendar"], data["line"])
        self.assertEqual(data["reminders"], "繳費 / 充電")

    def test_ticker_on_paired_display(self):
        server = self.fixture(managed.ManagedDisplayTest)
        group = server.group("Desk", content={"calendar_source_ids": ["a"]})
        _, identity = server.device(group)
        paired = clock.app.test_client()
        invite = server.service().create_invite(server.owner, group["id"])
        native = {"X-WebClock-Client": "native-v1"}
        attempt = paired.post("/api/v2/device/token/prepare", base_url="https://localhost",
                              json={}, headers=native).json
        native["Authorization"] = "Bearer " + attempt["token"]
        joined = paired.post("/api/v2/device/token/join", base_url="https://localhost", headers=native,
                             json={"attempt_id": attempt["attempt_id"], "code": invite["code"]})
        self.assertEqual(joined.status_code, 201, joined.json)
        clock.save_json(server.root / "manual_notes.json", [
            dict(id=1, text="只給桌鐘群組", due_date="", targets={"group_ids": [group["id"]], "device_ids": []}),
            dict(id=2, text="別台的內容", due_date="", targets={"group_ids": [], "device_ids": [identity["device_id"]]}),
        ])
        headers = {"Authorization": "Bearer " + attempt["token"], "X-WebClock-Event-Kinds": "1"}
        event = dict(source_id="a", uid="desk-calendar", text="群組行事曆", all_day=True,
                     starts_at=int(server.instant.timestamp() * 1000))
        events = [event, dict(event, source_id="b", text="別組行事曆")]
        with patch.object(clock, "get_calendar_events", return_value=events):
            response = paired.get("/api/v2/device/display", base_url="https://localhost", headers=headers)
        self.assertEqual(response.status_code, 200, response.json)
        payload = response.json
        self.assertEqual(self.firmware({"display": payload, "scoped": True}),
                         dict(ttl=60000, line="群組行事曆 / 只給桌鐘群組", reminders="只給桌鐘群組",
                              calendar="群組行事曆", disabled=""))
        stamp = payload["server_timestamp"]
        short = dict(payload, lease=dict(issued_at=stamp, expires_at=stamp + 500))
        self.assertEqual(self.firmware({"display": short, "scoped": True})["ttl"], 500)
        empty = dict(ttl=0, line="", reminders="", calendar="", disabled="")
        expired = dict(payload, lease=dict(issued_at=stamp, expires_at=stamp))
        self.assertEqual(self.firmware({"display": expired, "previous_display": payload, "scoped": True}), empty)
        server.service().revoke(server.owner, joined.json["identity"]["device_id"])
        response = paired.get("/api/v2/device/display", base_url="https://localhost", headers=headers)
        self.assertIn(response.status_code, (401, 403))
        self.assertEqual(self.firmware({"display": response.json, "previous_display": payload, "scoped": True}), empty)

    def test_agenda_only_merges_identical_local_occurrences(self):
        now = datetime(2026, 10, 5, 0, 15, tzinfo=clock.TAIPEI)
        notes = [dict(id=1, text="past", due_date="2026-10-01"),
                 dict(id=2, text="daily", display_mode="daily", display_start="23:00", display_end="01:00"),
                 dict(id=3, text="other zone", display_mode="daily", display_start="01:00", display_end="02:00",
                      display_offset_minutes=540)]
        events = [clock.calendar_event('local', str(uid), notes[uid-1]['text'], start, start, False, now)
                  for uid, start in [(1, now.replace(day=1)), (2, now.replace(day=4, hour=23, minute=0)),
                                     (2, now.replace(hour=23, minute=0)), (3, now.replace(minute=0))]]
        rows = clock.desk_agenda(now, notes, [], events, 3)["rows"]
        self.assertEqual([(r['text'], r['date'], r['time']) for r in rows], [
            ("daily", "2026-10-04", "23:00"), ("other zone", "2026-10-05", "00:00"),
            ("daily", "2026-10-05", "23:00")])

    def test_agenda_year_boundary_selects_nearest_before_limiting(self):
        now = datetime(2026, 12, 15, 9, tzinfo=clock.TAIPEI)
        earlier = [dict(id=1, text="earlier today", due_date="2026-12-15 08:00"),
                   dict(id=2, text="window closed", display_start="2026-12-15T07:00", display_end="2026-12-15T08:00")]
        self.assertEqual([r["text"] for r in clock.desk_agenda(now, earlier, [], [], 1)["rows"]], ["earlier today"])
        notes = [dict(id=i, text=str(i), due_date="2027-01-13 23:59") for i in range(250)]
        notes += [dict(id=251, text="today", due_date="2026-12-15"),
                  dict(id=252, text="too late", due_date="2027-01-14")]
        agenda = clock.desk_agenda(now, iter(notes), [], [], 1)
        self.assertTrue(agenda["more"])
        self.assertEqual(agenda["total"], 56)
        self.assertEqual([r["text"] for r in agenda["rows"]], ["today"] + [str(i) for i in range(55)])
        exact = clock.desk_agenda(now, notes[:56] + [notes[-1]], [], [], 1)
        self.assertFalse(exact["more"])
        self.assertEqual(len(exact["rows"]), 56)

    def test_all_memos_uses_paired_scope_without_changing_today_or_retention(self):
        server = self.fixture(managed.ManagedDisplayTest)
        group = server.group("Agenda", content={"calendar_source_ids": ["a"], "manual_note_ids": [1]})
        browser, other = server.device(group)
        client = clock.app.test_client()
        invite = server.service().create_invite(server.owner, group["id"])
        native = {"X-WebClock-Client": "native-v1"}
        attempt = client.post("/api/v2/device/token/prepare", base_url="https://localhost",
                              json={}, headers=native).json
        native["Authorization"] = "Bearer " + attempt["token"]
        joined = client.post("/api/v2/device/token/join", base_url="https://localhost", headers=native,
                             json={"attempt_id": attempt["attempt_id"], "code": invite["code"]})
        self.assertEqual(joined.status_code, 201, joined.json)
        device = joined.json["identity"]["device_id"]
        target = dict(group_ids=[], device_ids=[device])
        rows = [
            dict(id=1, text="legacy", due_date="2026-10-08"),
            dict(id=2, text="other", targets=dict(target, device_ids=[other["device_id"]])),
            dict(id=3, text="today", targets=target, due_date="2026-10-05"),
            dict(id=4, text="past", targets=target, due_date="2026-10-04"),
            dict(id=5, text="old", targets=target, display_start="2026-10-01T06:00", display_end="2026-10-05T06:00"),
            dict(id=6, text="off", targets=target, enabled=False),
            dict(id=7, text="daily", targets=target, display_mode="daily", weekdays=[2]),
            dict(id=8, text="broadcast", targets=dict(group_ids=[], device_ids=[]), audience="public"),
            dict(id=9, text="future public", targets=dict(group_ids=[], device_ids=[]), audience="public",
                 due_date="2026-11-06"),
            dict(id=10, text="window", targets=dict(group_ids=[group["id"]], device_ids=[]),
                 display_start="2026-11-02T13:00", display_end="2026-11-02T15:00", display_offset_minutes=540),
            dict(id=11, text="paired", targets=dict(group_ids=[], device_ids=[]), audience="paired",
                 due_date="2026-10-13 09:15"),
            dict(id=12, text="beyond 30 days", targets=target, due_date="2026-11-04"),
        ]
        clock.save_json(server.root / "manual_notes.json", rows)
        events = []
        for label, source, day, hour in [("first", "a", 1, 8), ("last", "a", 31, 8), ("same day", "a", 31, 9),
                                         ("private", "b", 7, 6)]:
            begins = server.instant.replace(day=day, hour=hour)
            events.append(clock.calendar_event(source, label, label, begins, begins + timedelta(days=1),
                                               False, server.instant))
        for label, day in [("next month", 3), ("outside", 4)]:
            begins = server.instant.replace(month=11, day=day)
            events.append(clock.calendar_event("a", label, label, begins, begins, False, server.instant))

        def calendar(start, end, source_ids, **kwargs):
            return [e for e in events if e["source_id"] in source_ids and clock.calendar_event_overlaps(e, start, end)]

        def display(view=3, offset=0):
            response = server.get(client, f"display?week=1&month=1&agenda={view}&offset={offset}",
                                  headers={**native, "X-WebClock-Retention": "1"})
            self.assertEqual(response.status_code, 200, response.json)
            return response.json

        with patch.object(clock, "get_calendar_events", side_effect=calendar):
            payload = display()
            self.assertNotIn("agenda", server.get(browser, "display?month=1&agenda=3").json)
            self.assertNotIn("agenda", server.get(client, "display?month=1", headers=native).json)
            self.assertNotIn("agenda", display(4))
            self.assertNotIn("agenda", display(offset=1))
            self.assertEqual([e["text"] for e in payload["events"]], ["broadcast", "today"])
            agenda = payload["agenda"]
            self.assertEqual(payload["calendar_month"]["mask"], 1 | 2 | (1 << 30))
            self.assertEqual([e["text"] for e in agenda["rows"]],
                             ["broadcast", "today", "daily", "legacy", "paired", "last", "same day", "window", "next month"])
            self.assertEqual(agenda["rows"][2]["date"], "2026-10-07")
            self.assertEqual(agenda["rows"][7], dict(date="2026-11-02", time="12:00", text="window"))
            self.assertEqual(display(1)["agenda"]["total"], 6)
            self.assertEqual(display(2)["agenda"]["total"], 3)
            # The paired group can still be on yesterday while the RLCD is on Oct 5.
            with patch.object(clock, "get_local_now", return_value=server.instant.astimezone(timezone.utc)):
                self.assertEqual(display(2)["agenda"]["rows"], [
                    r for r in agenda["rows"] if r["text"] in ("last", "same day", "next month")])
            data = self.firmware(dict(display=payload, scoped=True, rlcd=True))
            self.assertEqual(data["pages"], 2)
            self.assertEqual(data["agenda"], agenda["rows"])
            self.assertNotIn("agenda", self.firmware(dict(display=payload, scoped=False, rlcd=True)))
            self.assertNotIn("agenda", self.firmware(dict(display=payload, scoped=True)))
            for invalid in (dict(agenda, offset=1), dict(agenda, total=8),
                            dict(agenda, rows=[dict(agenda["rows"][0], date="2026-02-29")] + agenda["rows"][1:])):
                self.assertNotIn("agenda", self.firmware(dict(display=dict(payload, agenda=invalid), scoped=True, rlcd=True)))
            expired = dict(payload, lease=dict(payload["lease"], expires_at=payload["server_timestamp"]))
            self.assertNotIn("agenda", self.firmware(dict(display=expired, scoped=True, rlcd=True)))
            rows.extend(dict(id=100+i, text=f"memo {i}", targets=target, due_date="2026-11-03 09:00") for i in range(60))
            rows[12]["text"] = "memo\x00\x1b\x7f0"
            clock.save_json(server.root / "manual_notes.json", rows)
            capped = display()
            first = self.firmware(dict(display=capped, scoped=True, rlcd=True))
            self.assertTrue(first["more"])
            self.assertEqual(first["pages"], 8)
            self.assertEqual([e["text"] for e in first["agenda"][9:]], [f"memo {i}" for i in range(47)])
            self.assertEqual(display(offset=56)["agenda"], capped["agenda"])
            capped["agenda"]["total"] = 1_000_000
            del capped["agenda"]["more"]
            legacy = self.firmware(dict(display=capped, scoped=True, rlcd=True))
            self.assertEqual(legacy, first)
            capped["agenda"]["rows"].append(capped["agenda"]["rows"][-1])
            self.assertNotIn("agenda", self.firmware(dict(display=capped, scoped=True, rlcd=True)))
            large = [dict(id=200+i, text="🌏" * 1000, targets=target) for i in range(240)]
            clock.save_json(server.root / "manual_notes.json", large[:1])
            self.assertEqual(display()["events"][-1]["text"], large[0]["text"])
            clock.save_json(server.root / "manual_notes.json", large)
            bounded = display()
            self.assertEqual(len(bounded["events"]), 56)
            self.assertLess(len(json.dumps(bounded)), 192 * 1024)
            public = [dict(rows[7], id=i+500, text=str(i), due_date="2026-10-05 09:00") for i in range(57)]
            clock.save_json(server.root / "manual_notes.json", public + [rows[7]])
            ordered = display(1)["agenda"]
            self.assertTrue(ordered["more"])
            self.assertEqual(ordered["rows"][0]["text"], "broadcast")

    def test_week_rows_require_consecutive_dates_and_clear_with_lease(self):
        now = 1796148000000
        week = [dict(date=f'2026-12-{day:02d}', text='', count=0) for day in range(2, 9)]
        week[2].update(text='09:30 早會', count=2)
        payload = dict(events=[], calendar_week=week, schema_version=3, server_timestamp=now,
                       lease=dict(issued_at=now, expires_at=now + 300000))
        self.assertEqual(self.firmware(dict(display=payload, scoped=True))['week'][2],
                         dict(text='09:30 早會', count=2))
        invalid_week = dict(payload, calendar_week=week[:-1] + [dict(week[-1], date='2026-12-09')])
        self.assertNotIn('week', self.firmware(dict(display=invalid_week, scoped=True)))
        expired = dict(payload, lease=dict(issued_at=now, expires_at=now))
        self.assertNotIn('week', self.firmware(dict(display=expired, scoped=True)))


if __name__ == "__main__":
    unittest.main()
