"""Application logs, live API counters and the retained API history."""
from collections import Counter, deque
from contextlib import contextmanager
from datetime import datetime
import logging
import re
import signal
from threading import Condition, Event, Lock, Thread
from time import monotonic, time

from flask import Blueprint, abort, g, has_request_context, render_template, request
from werkzeug.exceptions import ServiceUnavailable
from werkzeug.serving import WSGIRequestHandler

from webclock.csrf import same_origin
from webclock.services.api_history import ApiHistory, FLUSH_INTERVAL


LEVELS = ('DEBUG', 'INFO', 'WARNING', 'ERROR')
METHODS = frozenset(('GET', 'HEAD', 'POST', 'PUT', 'PATCH', 'DELETE', 'OPTIONS'))
DATA_PATHS = {'logs': '/api/diagnostics/logs', 'api': '/api/diagnostics/api'}
WRITE_METHODS = frozenset(('POST', 'PUT', 'PATCH', 'DELETE'))
NOTE_FORMS = frozenset(('/add', '/schedule/<int:id>', '/toggle/<int:id>', '/delete/<int:id>'))
ROUTINE_WRITES = frozenset((
    '/api/v1/device/status', '/api/v2/device/status', '/api/v1/schedules/preview',
    '/api/v2/device/join/prepare', '/api/v2/device/token/prepare',
    '/api/backup/complete/preview', '/api/backup/complete/export', '/api/mode/preview',
    '/api/updates/check', '/api/management/language', '/api/voice/simulate',
))
IDEMPOTENT_CREATES = frozenset(('/api/v1/control/schedules', '/api/v1/control/events',
                               '/api/v2/device/join', '/api/v2/device/token/join'))
WATCH_SECONDS = 25
WATCH_LIMIT = 128
WRITE_DRAIN_SECONDS = 5
WATCH_ID = re.compile(r'[a-f0-9]{32}')
ITEM_ID = re.compile(r'[A-Za-z0-9_-]{1,64}')


class DiagnosticsRequestHandler(WSGIRequestHandler):
    def log_request(self, code='-', size='-'):
        if getattr(self, 'environ', {}).get('webclock.quiet_access') or (
            str(code) in ('200', '204') and self.command == 'GET' and self.path.partition('?')[0] in DATA_PATHS.values()
        ):
            return
        super().log_request(code, size)


def api_source(rule):
    if rule.startswith('/api/v1/device/'):
        return 'legacy_device'
    if rule.startswith('/api/v1/control/'):
        return 'control'
    if rule in ('/api/status', '/api/v2/device/display') and request.headers.get('X-WebClock-Event-Kinds') == '1':
        return 'desk'
    if rule.startswith('/api/v2/device/'):
        if request.headers.get('X-WebClock-Client') == 'native-v1':
            return 'native_integration'
        return 'native_device' if request.headers.get('Authorization', '').startswith('Bearer ') else 'browser_device'
    if rule in ('/api/status', '/api/v1/browser-alarms') or rule.startswith('/api/v1/ringtones/'):
        return 'shared_display'
    if rule in ('/api/time', '/api/health', '/api/csrf', '—'):
        return 'shared_api'
    return 'management'


def operation_route(rule):
    if request.blueprint == 'control':
        kind = (request.view_args or {}).get('kind')
        if kind in ('schedules', 'events'):
            return rule.replace('<any(schedules,events):kind>', kind)
    return rule


def operation_item(route, response):
    for name in ('item_id', 'schedule_id', 'device_id', 'id'):
        value = (request.view_args or {}).get(name)
        if value is not None and ITEM_ID.fullmatch(str(value)):
            return str(value)
    if request.method != 'POST' or not response.is_json:
        return None
    # Only inspect known result envelopes. Never retain request data or response bodies.
    if route in ('/api/v1/schedules', '/api/v1/device/register', '/api/v2/device/join',
                 '/api/v2/device/token/join', '/api/v1/control/schedules', '/api/v1/control/events'):
        body = response.get_json(silent=True)
        if isinstance(body, dict):
            for row in (body, body.get('device'), body.get('identity'), body.get('schedule'), body.get('event')):
                if isinstance(row, dict):
                    value = row.get('id') or row.get('device_id')
                    if isinstance(value, str) and ITEM_ID.fullmatch(value):
                        return value
    return None


class Diagnostics(logging.Handler):
    def __init__(self):
        super().__init__(logging.DEBUG)
        self._guard = Lock()
        self._started = monotonic()
        self._minute = 0
        self._current = Counter()
        self._previous = Counter()
        self._totals = {}
        self._watchers = {}
        self._watch_scope = None
        self._logs = {level: deque(maxlen=100) for level in LEVELS}
        self._requests = Condition()
        self._inflight_writes = 0
        self._stopping = False
        self.history = None
        self.event('INFO', 'WebClock runtime initialized')

    @contextmanager
    def collect(self, path):
        """Start one writer for the server process, including both HA listeners."""
        history = ApiHistory(path)
        stop = Event()

        def save():
            if not history.flush():
                self.event('WARNING', 'Could not save API usage history; retrying')

        def write_batches():
            while not stop.is_set():
                save()
                stop.wait(FLUSH_INTERVAL)

        def shutdown(_signal, _frame):
            raise SystemExit(0)

        previous = signal.signal(signal.SIGTERM, shutdown)
        worker = Thread(target=write_batches, name='api-history', daemon=True)
        with self._requests:
            self.history = history
            self._stopping = False
        worker.start()
        try:
            yield
        finally:
            with self._requests:
                self._stopping = True
            stop.set()
            worker.join()
            # Preserve completed operations before waiting on a possibly stalled request.
            save()
            with self._requests:
                self._requests.wait_for(lambda: self._inflight_writes == 0, timeout=WRITE_DRAIN_SECONDS)
            save()
            self.history = None
            signal.signal(signal.SIGTERM, previous)

    def track_writes(self, application):
        def tracked(environ, start_response):
            if environ['REQUEST_METHOD'] not in WRITE_METHODS:
                return application(environ, start_response)
            with self._requests:
                if self._stopping:
                    return ServiceUnavailable()(environ, start_response)
                self._inflight_writes += 1
            try:
                return application(environ, start_response)
            finally:
                with self._requests:
                    self._inflight_writes -= 1
                    self._requests.notify_all()
        return tracked

    def event(self, level, message, *, scope=None):
        if scope is None and has_request_context():
            scope = getattr(g, 'diagnostic_scope', None)
        with self._guard:
            self._logs[level].append((time(), level, message, scope))

    def emit(self, record):
        # Only explicitly approved messages go to the web UI. Never format exceptions or arguments.
        message = getattr(record, 'diagnostic_message', None)
        if message and record.levelname in self._logs:
            self.event(record.levelname, message, scope=getattr(record, 'diagnostic_scope', None))

    def _advance_minute(self):
        minute = int((monotonic() - self._started) // 60)
        if minute > self._minute:
            self._previous = self._current if minute == self._minute + 1 else Counter()
            self._current = Counter()
            self._minute = minute

    def _watching(self, now):
        expired = [token for token, (_, expires) in self._watchers.items() if expires <= now]
        for token in expired:
            del self._watchers[token]
        return any(active for active, _ in self._watchers.values())

    def watch(self, token, active, scope=None):
        if not token or not WATCH_ID.fullmatch(token):
            return
        now = monotonic()
        with self._guard:
            if scope != self._watch_scope:
                if not active:
                    return
                self._watch_scope = scope
                self._watchers.clear()
            watching = self._watching(now)
            prior = self._watchers.get(token)
            if (active and prior and not prior[0]) or (prior is None and len(self._watchers) >= WATCH_LIMIT):
                return
            if active and not watching:
                self._started = now
                self._minute = 0
                self._totals.clear()
                self._current.clear()
                self._previous.clear()
            # A short tombstone prevents a delayed refresh from reopening a closed view.
            self._watchers[token] = (active, now + WATCH_SECONDS)

    def observe(self, response):
        if request.blueprint == 'diagnostics':
            return response
        status = response.status_code
        scope = getattr(g, 'diagnostic_scope', None)
        is_api = request.path.startswith('/api/')
        # Matched route templates and a fixed method set bound memory and exclude request data.
        rule = request.url_rule.rule if request.url_rule else '—'
        method = request.method if request.method in METHODS else 'OTHER'
        important = (method in WRITE_METHODS and rule != '—' and rule not in ROUTINE_WRITES
                     and (is_api or rule in NOTE_FORMS or rule == '/setup'))
        route = operation_route(rule) if important else rule
        if important and method == 'POST' and status == 200 and route in IDEMPOTENT_CREATES:
            important = False
        if important:
            location = response.location or ''
            completed = (200 <= status < 300
                         or (status == 302 and rule in NOTE_FORMS and location.endswith('#calendar-title'))
                         or (status == 302 and rule == '/setup' and location == request.script_root + '/login'))
            if completed:
                history = self.history
                if history is not None and scope is not None:
                    history.record(api_source(rule), method, route, status, operation_item(route, response), scope=scope)
                self.event('INFO', f'HTTP {method} {route} · {status}')
        elif is_api:
            if rule != '—' and status < 500:
                request.environ['webclock.quiet_access'] = True
            with self._guard:
                watching = (scope in (None, self._watch_scope) and bool(self._watchers)
                            and self._watching(monotonic()))
                if watching:
                    self._advance_minute()
                    key = (api_source(rule), method, route)
                    self._current[key] += 1
                    counts = self._totals.setdefault(key, Counter())
                    counts['total'] += 1
                    if status == 304:
                        counts['not_modified'] += 1
                    elif 400 <= status < 500:
                        counts['client_errors'] += 1
                    elif status >= 500:
                        counts['server_errors'] += 1
            if watching and status < 500:
                self.event('DEBUG', f'HTTP {method} {rule} · {status}')
        if status >= 500:
            self.event('ERROR', f'HTTP {method} {rule} · {status}')
        return response

    def logs(self, level, scope=None):
        with self._guard:
            buffers = (self._logs[level],) if level in self._logs else self._logs.values()
            rows = sorted((entry[:3] for buffer in buffers for entry in buffer
                           if entry[3] in (None, scope)), reverse=True)
        return [(datetime.fromtimestamp(stamp).astimezone().isoformat(sep=' ', timespec='seconds'),
                 level, message) for stamp, level, message in rows]

    def stats(self, scope=None):
        with self._guard:
            if scope != self._watch_scope or not self._watching(monotonic()):
                return []
            self._advance_minute()
            rows = [(source, method, rule, counts['total'],
                     self._previous[source, method, rule] if self._minute else None,
                     counts['not_modified'], counts['client_errors'], counts['server_errors'])
                    for (source, method, rule), counts in self._totals.items()]
        return sorted(rows, key=lambda row: (-row[3], row[:3]))


def register_diagnostics(app, diagnostics, auth, context):
    api = Blueprint('diagnostics', __name__)
    app.after_request(diagnostics.observe)
    app.wsgi_app = diagnostics.track_writes(app.wsgi_app)

    @api.before_request
    def authorize():
        if not same_origin() or (
            g.deployment_mode != 'self' and not auth().is_admin(getattr(g, 'owner_id', None))
        ):
            abort(403)

    def snapshot(view):
        scope = g.diagnostic_scope
        if view == 'logs':
            return {'rows': diagnostics.logs(request.args.get('level', ''), scope)}
        history = diagnostics.history
        days = ApiHistory.days()
        period = request.args.get('period', 'week')
        if period == 'live':
            rows = diagnostics.stats(scope)
            return {'rows': rows, 'total': sum(row[3] for row in rows), 'period': period, 'days': days,
                    'per_minute': sum(row[4] for row in rows) if rows and rows[0][4] is not None else None}
        if period not in days:
            period = 'week'
        first, last = (days[-1], days[0]) if period == 'week' else (period, period)
        page = max(1, min(request.args.get('page', 1, type=int), 1000000))
        rows, more, failed = history.snapshot(first, last, page, scope=scope) if history else ([], False, False)
        return {'rows': rows, 'period': period, 'days': days, 'page': page, 'more': more, 'history_failed': failed}

    @api.get('/admin/diagnostics/logs', defaults={'view': 'logs'})
    @api.get('/admin/diagnostics/api', defaults={'view': 'api'})
    def page(view):
        return render_template('diagnostics.html', view=view, levels=LEVELS, **snapshot(view), **context())

    @api.get(DATA_PATHS['logs'], defaults={'view': 'logs'})
    @api.get(DATA_PATHS['api'], defaults={'view': 'api'})
    def data(view):
        if view == 'api':
            token = request.headers.get('X-WebClock-Diagnostics-Watch')
            if request.headers.get('X-WebClock-Diagnostics-Stop') == '1':
                diagnostics.watch(token, False, g.diagnostic_scope)
                return '', 204
            if request.args.get('period') == 'live':
                diagnostics.watch(token, True, g.diagnostic_scope)
        return render_template('diagnostics_data.html', view=view, **snapshot(view), **context())

    app.register_blueprint(api)
