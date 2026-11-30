"""Diagnostics access, bounded retention and API counting."""
from datetime import date, datetime
import logging
import os
from pathlib import Path
import sqlite3
import tempfile
from threading import Event, Thread
from time import monotonic, sleep
import unittest
from unittest.mock import patch

import app as clock
from webclock.api.diagnostics import Diagnostics, DiagnosticsRequestHandler
from webclock.services.api_history import ApiHistory
from webclock.services.auth_service import AuthService


class DiagnosticsTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for change in (patch.object(clock, 'SETTINGS_FILE', str(self.root / 'settings.json')),
                       patch.object(clock, 'NOTES_FILE', str(self.root / 'manual_notes.json')),
                       patch.object(clock.diagnostics, '_watchers', {}),
                       patch.object(clock.diagnostics, '_stopping', False),
                       patch.dict(os.environ, WEBCLOCK_HA_APP='0', DEVICE_API_TOKEN='')):
            change.start()
            self.addCleanup(change.stop)

    def test_managed_routes_require_admin_and_same_origin(self):
        auth = AuthService(self.root / 'auth.json')
        auth.setup('admin', 'administrator test password', enable_managed=True)
        auth.create_account('member', 'member test password')
        anonymous, member, admin = (clock.app.test_client() for _ in range(3))
        with patch.dict(clock.app.config, SECRET_KEY=auth.session_secret()):
            for client, name, password in (
                (member, 'member', 'member test password'), (admin, 'admin', 'administrator test password')
            ):
                csrf = client.get('/api/csrf', base_url='https://localhost').json['csrf_token']
                response = client.post('/login', json={'username': name, 'password': password},
                                       headers={'X-CSRF-Token': csrf}, base_url='https://localhost')
                self.assertLess(response.status_code, 400)
            for view in ('logs', 'api'):
                page = '/admin/diagnostics/' + view
                data = '/api/diagnostics/' + view
                self.assertEqual(anonymous.get(page, base_url='https://localhost').status_code, 302)
                self.assertEqual(anonymous.get(data, base_url='https://localhost').status_code, 401)
                for url in (page, data):
                    self.assertEqual(member.get(url, base_url='https://localhost').status_code, 403)
                    response = admin.get(url, base_url='https://localhost')
                    self.assertEqual(response.status_code, 200)
                    self.assertEqual(response.headers['Cache-Control'], 'no-store')
                    self.assertEqual(admin.get(url, base_url='https://localhost',
                                              headers={'Origin': 'https://elsewhere.invalid'}).status_code, 403)

    def test_self_mode_counts_calls_without_recording_request_data_or_writing_files(self):
        client = clock.app.test_client()
        path = '/api/v1/device/config'
        scope = 'self:1:0'
        watch = {'X-WebClock-Diagnostics-Watch': 'a' * 32}
        files_before = list(self.root.iterdir())
        response = client.get(path + '?private=secret-query-string')
        self.assertEqual(response.status_code, 200)
        self.assertEqual(clock.diagnostics.stats(), [])
        self.assertEqual(client.get('/api/diagnostics/api?period=live', headers=watch).status_code, 200)
        self.assertEqual(client.get(path + '?private=secret-query-string').status_code, 200)
        self.assertEqual(client.get(path, headers={'If-None-Match': response.headers['ETag']}).status_code, 304)
        self.assertEqual(client.open('/api/secret-path-segment', method='TRACE').status_code, 404)
        stats = clock.diagnostics.stats(scope)
        key = ('legacy_device', 'GET', path)
        current = next(row[3:] for row in stats if row[:3] == key)
        self.assertEqual(current[0], 2)
        self.assertEqual(current[2], 1)
        self.assertTrue(any(row[:3] == ('shared_api', 'OTHER', '—') for row in stats))
        for url in ('/admin/diagnostics/api?period=live', '/api/diagnostics/api?period=live', '/api/diagnostics/logs?level=DEBUG'):
            response = client.get(url)
            self.assertEqual(response.status_code, 200)
            self.assertIn(path, response.text)
            self.assertNotIn('secret-query-string', response.text)
            self.assertNotIn('secret-path-segment', response.text)
        self.assertEqual(clock.diagnostics.stats(scope), stats)
        stop = dict(watch, **{'X-WebClock-Diagnostics-Stop': '1'})
        self.assertEqual(client.get('/api/diagnostics/api', headers=stop).status_code, 204)
        client.get('/api/diagnostics/api?period=live', headers=watch)  # A late refresh cannot reopen it.
        client.get(path)
        self.assertEqual(clock.diagnostics.stats(scope), [])
        self.assertEqual(list(self.root.iterdir()), files_before)

    def test_retention_filtering_and_safe_log_records(self):
        diagnostics = Diagnostics()
        for index in range(101):
            diagnostics.event('DEBUG', f'entry {index}')
        record = logging.LogRecord('app', logging.WARNING, '', 0, 'Original log: %s', ('secret-value',), None)
        diagnostics.handle(record)
        self.assertEqual(diagnostics.logs('WARNING'), [])
        record.diagnostic_message = 'Safe warning'
        diagnostics.handle(record)
        self.assertEqual([row[2] for row in diagnostics.logs('WARNING')], ['Safe warning'])
        self.assertEqual(len(diagnostics.logs('DEBUG')), 100)
        self.assertEqual(diagnostics.logs('DEBUG')[-1][2], 'entry 1')
        self.assertEqual(diagnostics.logs('INFO')[0][2], 'WebClock runtime initialized')

    def test_ha_ingress_urls_and_display_isolation(self):
        client = clock.app.test_client()
        prefix = '/api/hassio_ingress/diagnostics-test'
        with patch.dict(os.environ, WEBCLOCK_INGRESS='1', WEBCLOCK_HA_APP='1'):
            response = client.get('/admin/diagnostics/logs', headers={'X-Ingress-Path': prefix},
                                  environ_overrides={'REMOTE_ADDR': '172.30.32.2', 'SERVER_PORT': '8099'})
            self.assertEqual(response.status_code, 200)
            self.assertIn(f'data-url="{prefix}/api/diagnostics/logs"', response.text)
            for path in ('/admin/diagnostics/logs', '/api/diagnostics/api'):
                self.assertEqual(client.get(path, environ_overrides={'SERVER_PORT': '8100'}).status_code, 404)

    def test_completed_minute_rollover(self):
        with patch('webclock.api.diagnostics.monotonic', return_value=10) as now:
            diagnostics = Diagnostics()
            primary, secondary = 'a' * 32, 'b' * 32
            diagnostics.watch(primary, True)
            with clock.app.test_request_context('/api/time'):
                diagnostics.observe(clock.app.response_class(status=200))
            self.assertIsNone(diagnostics.stats()[0][4])
            now.return_value = 30
            diagnostics.watch(secondary, True)
            diagnostics.watch(primary, False)
            now.return_value = 45
            diagnostics.watch(secondary, True)
            now.return_value = 60
            diagnostics.watch(secondary, True)
            now.return_value = 70
            self.assertEqual(diagnostics.stats()[0][4], 1)
            now.return_value = 190
            self.assertEqual(diagnostics.stats(), [])
            diagnostics.watch(secondary, True)
            self.assertEqual(diagnostics.stats(), [])

    def test_only_successful_diagnostics_refreshes_are_quiet(self):
        handler = DiagnosticsRequestHandler.__new__(DiagnosticsRequestHandler)
        handler.command = 'GET'
        handler.path = '/api/diagnostics/logs?level=INFO'
        with patch('werkzeug.serving.WSGIRequestHandler.log_request') as log_request:
            handler.log_request('200')
            log_request.assert_not_called()
            handler.log_request('403')
            log_request.assert_called_once_with('403', '-')
            handler.path = '/api/time'
            handler.log_request('200')
            log_request.assert_called_with('200', '-')
            log_request.reset_mock()
            handler.environ = {'webclock.quiet_access': True}
            handler.log_request('200')
            log_request.assert_not_called()

    def test_history_survives_restart_expires_and_retries(self):
        path = self.root / 'api-usage.sqlite3'
        with (patch('webclock.services.api_history._today', return_value=date(2026, 11, 23)) as today,
              patch('webclock.services.api_history.datetime') as timestamp):
            history = ApiHistory(path)
            self.assertTrue(history.flush())
            self.assertFalse(path.exists())
            timestamp.now.return_value = datetime.fromisoformat('2026-11-23T08:00:00+08:00')
            history.record('management', 'POST', '/api/v1/schedules', 201, 'wake')
            self.assertFalse(path.exists())
            self.assertTrue(history.flush())
            today.return_value = date(2026, 11, 29)
            timestamp.now.return_value = datetime.fromisoformat('2026-11-29T08:00:00+08:00')
            history.record('management', 'DELETE', '/api/v1/schedules/<schedule_id>', 200, 'wake')
            with patch('webclock.services.api_history.sqlite3.connect', side_effect=sqlite3.OperationalError):
                self.assertFalse(history.flush())
                rows, more, failed = history.snapshot('2026-11-23', '2026-11-29')
                self.assertTrue(failed)
                self.assertEqual(len(rows), 1)
            rows, more, failed = history.snapshot('2026-11-23', '2026-11-29')
            self.assertTrue(failed)
            self.assertEqual([row[2] for row in rows], ['DELETE', 'POST'])
            self.assertTrue(history.flush())
            self.assertTrue(history.flush())
            restarted = ApiHistory(path)
            rows, more, failed = restarted.snapshot('2026-11-23', '2026-11-29')
            self.assertFalse(failed)
            self.assertEqual([row[2] for row in rows], ['DELETE', 'POST'])
            today.return_value = date(2026, 11, 30)
            self.assertTrue(restarted.flush())
            rows, more, failed = restarted.snapshot('2026-11-01', '2026-11-30')
            self.assertFalse(failed)
            self.assertEqual([row[2] for row in rows], ['DELETE'])

    def test_history_paginates_saved_and_pending_operations(self):
        history = ApiHistory(self.root / 'history.sqlite3')
        day = ApiHistory.days()[0]
        for number in range(100):
            history.record('management', 'POST', '/api/v1/schedules', 201, str(number))
        self.assertTrue(history.flush())
        history.record('management', 'POST', '/api/v1/schedules', 201, '100')
        first, more, failed = history.snapshot(day, day)
        self.assertTrue(more)
        self.assertFalse(failed)
        self.assertEqual([row[-1] for row in first], list(map(str, range(100, 0, -1))))
        second, more, failed = history.snapshot(day, day, 2)
        self.assertFalse(more)
        self.assertFalse(failed)
        self.assertEqual([row[-1] for row in second], ['0'])

    def test_history_saves_in_background_without_opening_diagnostics(self):
        path = self.root / 'api-usage.sqlite3'
        wrote = Event()
        flush = ApiHistory.flush

        def signal_after_write(history):
            result = flush(history)
            if path.exists():
                wrote.set()
            return result

        with patch('webclock.api.diagnostics.FLUSH_INTERVAL', 0.02), patch.object(ApiHistory, 'flush', signal_after_write):
            with clock.diagnostics.collect(path):
                client = clock.app.test_client()
                headers = {'X-CSRF-Token': client.get('/api/csrf').json['csrf_token']}
                schedule = {'name': 'private-title', 'time': '07:30'}
                client.get('/api/time?private=discarded')
                self.assertEqual(client.post('/api/v1/schedules/preview', json=schedule, headers=headers).status_code, 200)
                self.assertFalse(path.exists())
                alarm = client.post('/api/v1/schedules?private=discarded', json=schedule, headers=headers)
                self.assertEqual(alarm.status_code, 201)
                alarm_id = alarm.json['id']
                self.assertEqual(client.delete('/api/v1/schedules/' + alarm_id, headers=headers).status_code, 200)
                self.assertEqual(client.post('/api/v1/device/register', json={'id': 'desk', 'name': 'desk'}).status_code, 201)
                self.assertEqual(client.post('/api/v1/device/status', json={'id': 'desk'}).status_code, 200)
                self.assertTrue(wrote.wait(2))
                today = ApiHistory.days()[0]
                rendered = client.get('/api/diagnostics/api?period=' + today)
                self.assertEqual(rendered.status_code, 200)
                self.assertIn(alarm_id, rendered.text)
                self.assertNotIn('/api/v1/device/status', rendered.text)
        rows, more, failed = ApiHistory(path).snapshot(today, today, scope='self:1:0')
        self.assertFalse(failed)
        self.assertEqual([(row[2], row[3], row[-1]) for row in rows],
                         [('POST', '/api/v1/device/register', 'desk'),
                          ('DELETE', '/api/v1/schedules/<schedule_id>', alarm_id),
                          ('POST', '/api/v1/schedules', alarm_id)])
        self.assertNotIn(b'discarded', path.read_bytes())
        self.assertNotIn(b'private-title', path.read_bytes())

    def test_managed_history_and_live_counts_do_not_leak_after_switch_to_self(self):
        password = 'administrator test password'
        auth = AuthService(self.root / 'auth.json')
        auth.setup('admin', password, enable_managed=True)
        owner = auth.owner_id()
        admin, anonymous = clock.app.test_client(), clock.app.test_client()
        path = '/api/diagnostics/api'
        base = 'https://localhost'

        def csrf():
            return {'X-CSRF-Token': admin.get('/api/csrf', base_url=base).json['csrf_token']}

        with patch.dict(clock.app.config, SECRET_KEY=auth.session_secret()):
            self.assertLess(admin.post('/login', json={'username': 'admin', 'password': password},
                                       headers=csrf(), base_url=base).status_code, 400)
            with clock.diagnostics.collect(self.root / 'history.sqlite3'):
                response = admin.post('/api/v1/schedules', json={'name': 'Protected', 'time': '07:30'},
                                      headers=csrf(), base_url=base)
                self.assertEqual(response.status_code, 201)
                self.assertTrue(clock.diagnostics.history.flush())
                alarm_id = response.json['id']
                self.assertIn(alarm_id, admin.get(path, base_url=base).text)
                self.assertEqual(admin.get(path + '?period=live', base_url=base,
                                           headers={'X-WebClock-Diagnostics-Watch': 'c' * 32}).status_code, 200)
                self.assertEqual(admin.get('/api/v1/schedules', base_url=base).status_code, 200)
                self.assertIn('GET /api/v1/schedules', admin.get(path + '?period=live', base_url=base).text)
                auth.switch_mode('self', owner, admin_owner_id=owner, password=password,
                                 expected_generation=auth.state()['generation'], confirm_shared=True)
                for url, protected in ((path, alarm_id), (path + '?period=live', 'GET /api/v1/schedules'),
                                       ('/api/diagnostics/logs?level=INFO', 'POST /api/v1/schedules')):
                    response = anonymous.get(url)
                    self.assertEqual(response.status_code, 200)
                    self.assertNotIn(protected, response.text)

    def test_normal_shutdown_drains_write_before_flushing(self):
        diagnostics = Diagnostics()
        path = self.root / 'history.sqlite3'
        entered, release = Event(), Event()

        def write(environ, start_response):
            entered.set()
            if release.wait(3):
                diagnostics.history.record('management', 'POST', '/api/v1/schedules', 201, 'last')
            return []

        tracked = diagnostics.track_writes(write)

        def release_on_shutdown():
            deadline = monotonic() + 2
            while not diagnostics._stopping and monotonic() < deadline:
                sleep(0.001)
            release.set()

        with diagnostics.collect(path):
            request = Thread(target=tracked, args=({'REQUEST_METHOD': 'POST'}, lambda *args: None))
            request.start()
            self.assertTrue(entered.wait(2))
            release_thread = Thread(target=release_on_shutdown)
            release_thread.start()
        request.join()
        release_thread.join()
        today = ApiHistory.days()[0]
        rows, _, failed = ApiHistory(path).snapshot(today, today)
        self.assertFalse(failed)
        self.assertEqual([row[-1] for row in rows], ['last'])

    def test_stalled_request_does_not_delay_persisting_completed_operations(self):
        diagnostics = Diagnostics()
        path = self.root / 'history.sqlite3'
        entered, release = Event(), Event()

        def stall(environ, start_response):
            entered.set()
            release.wait(3)
            return []

        try:
            with patch('webclock.api.diagnostics.WRITE_DRAIN_SECONDS', 0.01), diagnostics.collect(path):
                diagnostics.history.record('management', 'POST', '/api/v1/schedules', 201, 'completed')
                request = Thread(target=diagnostics.track_writes(stall),
                                 args=({'REQUEST_METHOD': 'POST'}, lambda *args: None))
                request.start()
                self.assertTrue(entered.wait(2))
            self.assertTrue(request.is_alive())
            today = ApiHistory.days()[0]
            rows, _, failed = ApiHistory(path).snapshot(today, today)
            self.assertFalse(failed)
            self.assertEqual([row[-1] for row in rows], ['completed'])
        finally:
            release.set()
            request.join()

    def test_background_calendar_logs_use_the_callers_scope(self):
        with (patch.object(clock.diagnostics, '_logs', Diagnostics()._logs),
              patch.object(clock.requests, 'get', side_effect=clock.requests.ConnectionError)):
            request = Thread(target=clock.fetch_calendar_source,
                             args=('https://fixture.invalid/feed', 'test:diagnostics'),
                             kwargs={'diagnostic_scope': 'managed:9:0'})
            request.start()
            request.join()
            message = 'Calendar subscription sync failed'
            self.assertIn(message, [row[2] for row in clock.diagnostics.logs('WARNING', 'managed:9:0')])
            self.assertNotIn(message, [row[2] for row in clock.diagnostics.logs('WARNING', 'self:10:1')])

    def test_history_path_preserves_custom_notes_and_sqlite_sidecars(self):
        for filename in ('api-usage.sqlite3', 'api-usage.sqlite3-journal'):
            notes = self.root / filename
            notes.write_text('[]')
            with (patch.object(clock, 'STATE_DIR', self.root), patch.object(clock, 'NOTES_FILE', str(notes)),
                  patch.object(clock.diagnostics, 'collect') as collect):
                clock.collect_api_history()
                collect.assert_called_once_with(self.root / 'api-operations.sqlite3')
            self.assertEqual(notes.read_text(), '[]')
