from flask import Flask, Response, render_template, jsonify, request, redirect, url_for, abort, send_from_directory, g, session, has_request_context
from contextlib import contextmanager
from datetime import date, datetime, timezone, timedelta
import requests
from icalendar import Calendar
import recurring_ical_events
import json
import os
import tempfile
import time
import hashlib
import re
from uuid import uuid4
from functools import lru_cache, partial
from heapq import nsmallest
from itertools import chain
from math import ceil
from concurrent.futures import ThreadPoolExecutor
from threading import Event, RLock, Thread
from dotenv import load_dotenv
from pathlib import Path
from urllib.parse import urlsplit, urlunsplit
from zoneinfo import ZoneInfo
from webclock import __version__
from webclock.api.ringtones import assigned_audio, register_ringtones
from webclock.api.voice import register_voice
from webclock.services import portable_backup, ringtones, voice, voice_items, voice_providers
from webclock.services.storage import load_json, save_json, revision, storage_lock
from webclock.services.holiday_service import HolidayService
from webclock.services.schedule_service import (
    BROWSER_SOUNDS, DEFAULT_RING_DURATION_MINUTES, TAIPEI, available_alarm_sound,
    calendar_link_available, calendar_target_matches, matches_date, next_event, read_legacy_schedules, read_schedules,
)
from webclock.services.display_service import browser_alarm_payload, parse_display_window
from webclock.services.calendar_display_service import (
    validate_display_targets, display_rule, display_bounds, display_item_id, target_key,
)
from webclock.services.event_service import (
    EVENTS_FILENAME, VOICE_EVENTS_FILENAME, SOURCE_ID as NATIVE_CALENDAR_SOURCE,
    read_events, save_events, query_events, project_event, event_target, voice_event_target,
)
from webclock.services.device_service import DeviceService
from webclock.api.device import conditional
from webclock.api import register_api
from webclock.api.diagnostics import Diagnostics, DiagnosticsRequestHandler, register_diagnostics
from webclock.csrf import register_csrf
from webclock.services.auth_service import AuthService
from webclock.services.display_settings import (
    CLOCK_STYLES, CLOCK_THEMES, DEFAULT_NIGHT, effective_clock_theme,
    migrate_clock_style, validate_owner_settings, validate_settings, validate_time,
)
from webclock.auth import register_auth
from webclock.access_control import register_access_control
from webclock.services import retention
from webclock.services.device_access_service import AccessError, DeviceAccessService, calendar_content_allows
from webclock.api.groups import groups_api
from webclock.api.managed_device import managed_device_api
from webclock.ingress import IngressPathMiddleware
from webclock.translations.clock_enrollment import DEVICE_ENROLLMENT_TRANSLATIONS
from webclock.translations.schedules import SCHEDULE_TRANSLATIONS
from webclock.translations.common import DEFAULT_LANGUAGE, SUPPORTED_LANGUAGES, UI_TRANSLATIONS

ROOT = Path(__file__).resolve().parent.parent
load_dotenv(ROOT / '.env')

ICAL_URL = os.getenv('ICAL_URL', "")
STATE_DIR = Path(os.getenv('WEBCLOCK_STATE_DIR', str(ROOT / 'webclock_state')))
NOTES_FILE = os.getenv('NOTES_FILE', str(STATE_DIR / 'manual_notes.json'))
SETTINGS_FILE = str(STATE_DIR / 'settings.json')
CACHE_DURATION = 300

_notes_path = Path(NOTES_FILE).resolve()
for _reserved_name in ('ringtones.json', voice.SETTINGS_FILENAME, voice_providers.FILENAME, 'manual_note_sequence.json',
                       'retention-reports.json', 'voice-training'):
    _reserved_path = STATE_DIR.resolve() / _reserved_name
    if any(_notes_path == path or _notes_path in path.parents or path in _notes_path.parents
           for path in (_reserved_path, _reserved_path.resolve())):
        raise RuntimeError(f'NOTES_FILE overlaps the reserved {_reserved_name} path. Configure a separate notes file, such as manual_notes.json.')

# Finish an interrupted portable restore before reading authorization or data.
portable_backup.recover(STATE_DIR, Path(NOTES_FILE))

app = Flask(__name__, root_path=str(ROOT))
app.wsgi_app = IngressPathMiddleware(app.wsgi_app)
diagnostics = Diagnostics()
app.logger.addHandler(diagnostics)
_auth_services = {}


def auth_service():
    path = Path(SETTINGS_FILE).parent / 'auth.json'
    key = str(path.resolve())
    if key not in _auth_services:
        _auth_services[key] = AuthService(path)
    return _auth_services[key]


# Host initialization/reset takes effect after restart; every authenticated
# request also checks the server-side session record for immediate revocation.
app.secret_key = auth_service().session_secret()
upload_window = register_access_control(app, auth_service)
register_ringtones(app, lambda: content_directory(), lambda: Path(SETTINGS_FILE).parent, upload_window,
                   lambda: active_settings().get('default_alarm_sound'))
register_csrf(app)
register_auth(app, auth_service)
holiday_service = HolidayService()
calendar_feed_cache = {}
MAX_CALENDAR_SOURCES = 20
MAX_CALENDAR_QUERY_DAYS = 366
MAX_CALENDAR_EVENTS = 10000
MAX_CALENDAR_QUERY_CACHE = 4  # Today, week, month grid and rolling agenda.
MANAGEMENT_CALENDAR = object()
DISPLAY_ASSET_FILES = (
    'clock.css',
    'time-inputs.css',
    'clock.js',
    'clock-styles.css',
    'clock-styles.js',
    'device-session.js',
    'time-format.js',
    'time-inputs.js',
    'offline.js',
    'device-enrollment.js',
    'alarm-effects.css',
    'alarm-audio.js',
    'alarms.js',
)


@lru_cache(maxsize=1)
def display_asset_revision():
    paths = [ROOT / 'templates' / 'index.html'] + [ROOT / 'static' / name for name in DISPLAY_ASSET_FILES]
    paths.extend(sorted((ROOT / 'static' / 'sounds').glob('*.wav')))
    hasher = hashlib.sha256()
    for path in paths:
        hasher.update(path.name.encode('utf-8'))
        hasher.update(b'\0')
        try:
            hasher.update(path.read_bytes())
        except OSError:
            pass
        hasher.update(b'\0')
    return hasher.hexdigest()[:12]


def static_url(filename):
    return url_for('static', filename=filename, v=display_asset_revision())


app.jinja_env.globals['static_url'] = static_url


@app.after_request
def add_cors_headers(response):
    # Only the public display surface is cross-origin. Management HTML includes
    # CSRF tokens, including validation-error pages returned from form actions.
    if request.endpoint not in ('index', 'status', 'public_time', 'health', 'service_worker', 'static'):
        response.headers.setdefault('Cache-Control', 'no-store')
        response.headers['X-Content-Type-Options'] = 'nosniff'
        return response
    response.headers['Access-Control-Allow-Origin'] = '*'
    response.headers['Access-Control-Allow-Headers'] = 'Content-Type'
    response.headers['Access-Control-Allow-Methods'] = 'GET, HEAD, OPTIONS'
    if request.endpoint in ('status', 'public_time', 'health'):
        response.headers['Cache-Control'] = 'no-store'
    elif request.endpoint == 'index':
        response.headers['Cache-Control'] = 'no-cache'
    if request.endpoint in ('index', 'status') or (request.endpoint == 'public_time' and request.args.get('memos') == '1'):
        response.headers['X-WebClock-Display-Revision'] = display_asset_revision()
    return response


def deployment_language():
    language = os.getenv('WEBCLOCK_LANGUAGE', DEFAULT_LANGUAGE)
    if language not in SUPPORTED_LANGUAGES:
        raise ValueError('WEBCLOCK_LANGUAGE must be one of: ' + ', '.join(SUPPORTED_LANGUAGES))
    return language


DEFAULT_SETTINGS = {
    'mode': 'normal',
    'brightness': 100,
    'timezone_offset': 8,
    'language': deployment_language(),
    'time_format': '24h',
    'show_seconds': False,
    'show_date': True,
    'date_format': 'm/d',
    'show_weekday': True,
    'message_duration': 5,
    'message_transition': 'fade',
    'clock_style': 'classic',
    'clock_theme': 'auto',
    'alarm_flash': 'pulse',
    'alarm_vibration': False,
}
# ponytail: single-process file storage; use a database before adding writer processes.
settings_lock = RLock()


def content_owner():
    return (getattr(g, 'owner_id', None) if has_request_context() else None) or auth_service().owner_id()


def content_directory(owner=None):
    state = auth_service().state()
    owner = owner or content_owner()
    root = Path(SETTINGS_FILE).parent
    if owner == state.get('data_owner_id', state['owner_id']):
        return root
    if owner not in state.get('accounts', {}):
        raise AccessError('Unknown data owner', 403, 'invalid_owner')
    return root / 'owners' / owner


def settings_path():
    return content_directory() / 'settings.json'


def notes_path(owner=None):
    directory = content_directory(owner)
    return Path(NOTES_FILE) if directory == Path(SETTINGS_FILE).parent else directory / 'manual_notes.json'


def note_sequence_path():
    return content_directory() / 'manual_note_sequence.json'


def active_settings():
    if has_request_context() and getattr(g, 'deployment_mode', '') == 'recovery':
        return dict(DEFAULT_SETTINGS)
    directory = content_directory()
    if directory == Path(SETTINGS_FILE).parent:
        return display_settings
    if not has_request_context():
        return load_display_settings()
    cached = getattr(g, 'owner_display_settings', None)
    if cached is None or cached[0] != directory:
        g.owner_display_settings = (directory, load_display_settings())
    return g.owner_display_settings[1]


def load_display_settings(path=None):
    try:
        with open(path or settings_path(), encoding='utf-8') as f:
            saved = validate_owner_settings(migrate_clock_style(json.load(f)), stored=True)
    except FileNotFoundError:
        saved = {}
    except ValueError as exc:
        # Includes invalid JSON/UTF-8 and display schema validation only.
        app.logger.error('Invalid display settings at %s (%s); using defaults, original file retained',
                         SETTINGS_FILE, type(exc).__name__,
                         extra={'diagnostic_message': 'Invalid display settings; using defaults'})
        saved = {}
    return dict(DEFAULT_SETTINGS, **saved)


def save_display_settings(settings):
    settings = validate_owner_settings(settings, stored=True)
    try:
        original = settings_path().read_bytes()
    except FileNotFoundError:
        original = None
    if original is not None:
        try:
            validate_owner_settings(json.loads(original.decode('utf-8')), stored=True)
        except ValueError:
            # Callers hold settings_lock. Preserve the exact bytes before repair.
            with tempfile.NamedTemporaryFile(dir=content_directory(),
                                             prefix='settings.corrupt-', suffix='.json',
                                             delete=False) as backup:
                try:
                    backup.write(original)
                    backup.flush()
                    os.fsync(backup.fileno())
                except OSError:
                    os.unlink(backup.name)
                    raise
            app.logger.warning('Damaged display settings preserved at %s before repair', backup.name,
                               extra={'diagnostic_message': 'Damaged display settings backed up before repair'})
    save_json(settings_path(), settings)


def migrate_notes(legacy_path):
    # Docker's old single-file bind mount cannot be replaced atomically.
    # Copy it once into the already-persistent state directory; keep the original.
    if not os.path.exists(NOTES_FILE) and os.path.isfile(legacy_path):
        with open(legacy_path, encoding='utf-8') as f:
            content = f.read()
        data = json.loads(content) if content.strip() else []
        if not isinstance(data, list):
            raise ValueError('Invalid legacy reminders')
        save_json(NOTES_FILE, data)


migrate_notes(str(ROOT / 'manual_notes.json'))

display_settings = load_display_settings(Path(SETTINGS_FILE))


def get_local_now(settings=None):
    offset = (active_settings() if settings is None else settings).get('timezone_offset', 8)
    tz = timezone(timedelta(hours=offset))
    return datetime.now(tz)


def load_notes():
    with storage_lock:
        try:
            with open(notes_path(), encoding='utf-8') as f:
                content = f.read()
                data = json.loads(content) if content.strip() else []
        except FileNotFoundError:
            return []
        for note in data:
            note.setdefault('due_date', '')
        # Announcements were retired. Remove their records on first read so old
        # installations cannot keep unmanageable notices or back them up again.
        notes = [note for note in data if 'announcement_targets' not in note]
        changed = len(notes) != len(data)
        for note in notes:
            if note.pop('expires_at', None) is not None:
                changed = True
        if changed:
            save_json(notes_path(), notes)
        return sorted(notes, key=lambda note: note['due_date'] or '9999')


def save_note(text, due_date, display_start='', display_end='', display_mode='range', weekdays=None,
              targets=None, *, display_offset_minutes=None, deduplicate=False, audience=None):
    with storage_lock:
        notes = load_notes()
        note = dict(text=text, due_date=due_date, display_start=display_start, display_end=display_end,
                    display_mode=display_mode, weekdays=weekdays or [], enabled=True)
        if audience is not None:
            note['audience'] = audience
            if targets is None:
                targets = dict(group_ids=[], device_ids=[])
        if targets is not None:
            note['targets'] = targets
        if display_offset_minutes is not None:
            note['display_offset_minutes'] = display_offset_minutes
        if audience is not None:
            note = validate_note(note)
            validate_note_ownership(note)
        if deduplicate:
            for existing in notes:
                if all(existing.get(key) == value for key, value in note.items()):
                    return existing, False
        # Older state can still refer to a deleted memo.
        reserved_ids = group_service(read_only=True).reserved_manual_note_ids(content_owner())
        reserved_ids.add(load_json(note_sequence_path(), 0))
        note['id'] = max(reserved_ids | {row['id'] for row in notes}) + 1
        linked_uids = set()
        for schedule in read_schedules(content_directory()):
            target = (schedule.get('calendar_link') or {}).get('target')
            if target and target['source_id'] == 'local':
                linked_uids.add(target['uid'])
        while str(note['id']) in linked_uids:
            note['id'] += 1
        save_json(notes_path(), notes + [note])
        return note, True


def delete_note(note_id):
    with storage_lock:
        note_id = int(note_id)
        existing = load_notes()
        notes = [n for n in existing if n['id'] != note_id]
        sequence = note_sequence_path()
        if len(notes) != len(existing) and note_id > load_json(sequence, 0):
            save_json(sequence, note_id)
        with group_service().remove_content(content_owner(), manual_note_ids={note_id},
                                            removed_events={('local', str(note_id))}):
            save_json(notes_path(), notes)


def validate_targets(targets, label):
    if (not isinstance(targets, dict) or set(targets) != {'group_ids', 'device_ids'}
            or any(not isinstance(values, list) or len(values) > 100
                   or any(not isinstance(value, str) or not re.fullmatch(r'[A-Za-z0-9_-]{1,128}', value)
                          for value in values) for values in targets.values())):
        raise ValueError('Invalid ' + label + ' targets')
    return {key: sorted(set(values)) for key, values in targets.items()}


def validate_note(note):
    if not isinstance(note, dict) or set(note) - {
        'id', 'text', 'due_date', 'display_start', 'display_end', 'display_mode', 'weekdays', 'enabled',
        'targets', 'display_offset_minutes', 'audience'
    }:
        raise ValueError('Invalid reminder')
    if not isinstance(note.get('text'), str) or not 1 <= len(note['text'].strip()) <= 1000:
        raise ValueError('Invalid text')
    start, end = parse_display_window(note)
    if 'display_offset_minutes' in note:
        offset = note['display_offset_minutes']
        if type(offset) is not int or not -720 <= offset <= 840:
            raise ValueError('Invalid display timezone')
    due = note.get('due_date', '')
    if not isinstance(due, str):
        raise ValueError('Invalid date')
    if due:
        fmt = '%Y-%m-%d %H:%M' if len(due) > 10 else '%Y-%m-%d'
        if datetime.strptime(due, fmt).strftime(fmt) != due:
            raise ValueError('Invalid date')
    days = note.get('weekdays', [])
    if not isinstance(days, list) or len(days) > 7 or any(type(day) is not int or not 0 <= day <= 6 for day in days):
        raise ValueError('Invalid weekdays')
    if type(note.get('enabled', True)) is not bool:
        raise ValueError('Invalid enabled flag')
    if 'targets' in note:
        note = dict(note, targets=validate_targets(note['targets'], 'reminder'))
    # Empty explicit targets keep broadcasts out of legacy shared calendars and older servers.
    if 'audience' in note and (note['audience'] not in ('public', 'paired')
                               or note.get('targets') != {'group_ids': [], 'device_ids': []}):
        raise ValueError('Invalid reminder audience')
    return dict(note, text=note['text'].strip(), due_date=due, display_start=start, display_end=end,
                display_mode=note.get('display_mode', 'range'), weekdays=sorted(set(days)),
                enabled=note.get('enabled', True))


def public_publishers():
    return AuthService.public_publishers(auth_service().state())


def can_publish_memos():
    return content_owner() in public_publishers()


def validate_note_ownership(note, allow_missing=False):
    if note.get('audience') == 'public' and not can_publish_memos():
        raise ValueError('Only administrators can publish public memos')
    targets = note.get('targets', {})
    if not any(targets.values()):
        return
    with storage_lock:
        owner = content_owner()
        state = group_service(read_only=True)._load()
        for key, collection in (('group_ids', 'groups'), ('device_ids', 'devices')):
            for identifier in targets[key]:
                row = state[collection].get(identifier)
                if row is None and allow_missing:
                    continue
                if row is None or row['owner_id'] != owner:
                    raise ValueError('Select your existing targets')


def note_from_form(existing=None):
    note = dict(existing or {})
    note.update(display_mode=request.form.get('display_mode', 'range'),
                display_start=request.form.get('display_start', ''),
                display_end=request.form.get('display_end', ''))
    if 'display_offset_minutes' in request.form:
        if not (note['display_start'] or note['display_end']):
            note.pop('display_offset_minutes', None)
        elif (existing is None or 'display_offset_minutes' in existing
              or note['display_mode'] != existing.get('display_mode', 'range')
              or any(note[key] != existing.get(key, '') for key in ('display_start', 'display_end'))):
            note['display_offset_minutes'] = int(request.form['display_offset_minutes'])
    if 'note_text' in request.form:
        date = request.form.get('note_date', '')
        clock_time = request.form.get('note_time', '')
        if clock_time and not date:
            raise ValueError('Time requires a date')
        note.update(text=request.form['note_text'], due_date=date + (' ' + clock_time if clock_time else ''))
    # Old clients editing only a window preserve an existing weekday selection.
    if 'weekdays_present' in request.form:
        note['weekdays'] = [int(day) for day in request.form.getlist('weekdays')]
    if note['display_mode'] != 'daily':
        note['weekdays'] = []
    if 'audience' in request.form:
        audience = request.form['audience']
        if len(request.form.getlist('audience')) != 1:
            raise ValueError('Ambiguous audience')
        note.pop('audience', None)
        if audience in ('public', 'paired'):
            if any(request.form.getlist(key) for key in ('target_group_ids', 'target_device_ids',
                                                         'announcement_group_ids', 'announcement_device_ids')):
                raise ValueError('Conflicting recipients')
            note.update(audience=audience, targets=dict(group_ids=[], device_ids=[]))
        elif audience == 'selected':
            note['targets'] = dict(group_ids=request.form.getlist('target_group_ids'),
                                   device_ids=request.form.getlist('target_device_ids'))
        elif audience != 'legacy' or not existing or 'targets' in existing:
            raise ValueError('Invalid audience')
    elif existing and 'audience' in existing:
        raise ValueError('Reload to confirm the audience')
    elif 'targets_present' in request.form or 'announcement' in request.form:
        note.pop('announcement_targets', None)
        note.pop('expires_at', None)
        targets = {
            'group_ids': request.form.getlist('target_group_ids') or request.form.getlist('announcement_group_ids'),
            'device_ids': request.form.getlist('target_device_ids') or request.form.getlist('announcement_device_ids')}
        if targets['group_ids'] or targets['device_ids'] or request.form.get('targets_explicit') == '1':
            note['targets'] = targets
        else:
            note.pop('targets', None)
    note = validate_note(note)
    validate_note_ownership(note)
    if (request.form.get('targets_explicit') == '1' or request.form.get('audience') == 'selected') and note.get('targets'):
        targets = note['targets']
        if targets['group_ids'] and targets['device_ids']:
            devices = group_service(read_only=True)._load()['devices']
            targets['device_ids'] = [identifier for identifier in targets['device_ids']
                                     if devices[identifier]['group_id'] not in targets['group_ids']]
    return note


def note_display_zone(note, zone):
    offset = note.get('display_offset_minutes')
    return zone if offset is None else timezone(timedelta(minutes=offset))


def missing_target_confirmation(note):
    if 'audience' in note or request.form.get('audience') == 'legacy':
        return False
    targets = note.get('targets', {})
    if request.form.get('audience') == 'selected':
        return not any(targets.values()) and request.form.get('confirm_no_targets') != '1'
    return ('display_offset_minutes' in request.form and not any(targets.values())
            and request.form.get('confirm_no_targets') != '1')


def note_visible(note, now):
    if not note.get('enabled', True):
        return False
    start, end = parse_display_window(note)
    if start and 'display_offset_minutes' in note:
        now = now.astimezone(note_display_zone(note, now.tzinfo))
    if note.get('display_mode') == 'daily':
        clock_time = now.strftime('%H:%M')
        # An overnight window belongs to the day it starts, even after midnight.
        anchor = now - timedelta(days=1) if start and start > end and clock_time < end else now
        if note.get('weekdays') and anchor.weekday() not in note['weekdays']:
            return False
        return not start or (start <= clock_time < end if start < end else clock_time >= start or clock_time < end)
    if start:
        return start <= now.isoformat(timespec='minutes')[:16] < end
    return not note.get('due_date') or note['due_date'].startswith(now.date().isoformat())


def next_note_time(note, now):
    if not note.get('enabled', True):
        return None
    start, _ = parse_display_window(note)
    if start and 'display_offset_minutes' in note:
        now = now.astimezone(note_display_zone(note, now.tzinfo))
    if note.get('display_mode') == 'daily':
        if not start:
            return None
        for offset in range(8):
            day = now + timedelta(days=offset)
            if note.get('weekdays') and day.weekday() not in note['weekdays']:
                continue
            candidate = datetime.strptime(day.strftime('%Y-%m-%d') + ' ' + start, '%Y-%m-%d %H:%M').replace(tzinfo=now.tzinfo)
            if candidate > now:
                return candidate
    else:
        due = note.get('due_date', '')
        value = due if len(due) > 10 else start.replace('T', ' ')
        if value:
            candidate = datetime.strptime(value, '%Y-%m-%d %H:%M').replace(tzinfo=now.tzinfo)
            if candidate > now and note_visible(note, candidate):
                return candidate
    return None


def normalize_calendar_url(value):
    if not isinstance(value, str) or len(value) > 4096:
        raise ValueError('Invalid calendar URL')
    value = value.strip()
    if not value:
        return ''
    if any(char.isspace() or ord(char) < 32 or ord(char) == 127 for char in value):
        raise ValueError('Invalid calendar URL')
    parts = urlsplit(value)
    if (parts.scheme not in ('http', 'https', 'webcal') or not parts.hostname
            or parts.username is not None or parts.password is not None
            or parts.fragment or '\\' in value or parts.port == 0):
        raise ValueError('Invalid calendar URL')
    return urlunsplit(parts._replace(scheme='https' if parts.scheme == 'webcal' else parts.scheme))


def calendar_provider(url):
    host = urlsplit(url).hostname or ''
    if host == 'icloud.com' or host.endswith('.icloud.com'):
        return 'apple'
    if host == 'google.com' or host.endswith('.google.com'):
        return 'google'
    return 'ics'


def validate_calendar_sources(sources, create_ids=False):
    if not isinstance(sources, list) or len(sources) > MAX_CALENDAR_SOURCES:
        raise ValueError('Invalid calendar sources')
    result = []
    seen = set()
    for source in sources:
        if not isinstance(source, dict) or set(source) - {'id', 'name', 'provider', 'url', 'display_enabled'}:
            raise ValueError('Invalid calendar source')
        source_id = source.get('id', '')
        if create_ids and source_id == '':
            source_id = uuid4().hex
        if (not isinstance(source_id, str) or not re.fullmatch(r'[A-Za-z0-9_-]{1,64}', source_id)
                or source_id == 'local' or source_id in seen):
            raise ValueError('Invalid calendar source ID')
        seen.add(source_id)
        name = source.get('name')
        if not isinstance(name, str) or not 1 <= len(name.strip()) <= 100:
            raise ValueError('Invalid calendar source name')
        provider = source.get('provider', 'ics')
        if provider not in ('apple', 'google', 'ics'):
            raise ValueError('Invalid calendar provider')
        enabled = source.get('display_enabled', True)
        if type(enabled) is not bool:
            raise ValueError('Invalid calendar display flag')
        url = normalize_calendar_url(source.get('url'))
        if not url:
            raise ValueError('Missing calendar URL')
        result.append(dict(id=source_id, name=name.strip(), provider=provider, url=url,
                           display_enabled=enabled))
    return result


def load_calendar_settings():
    # Missing state keeps the old .env subscription; a saved empty list disables it.
    data = load_json(content_directory() / 'calendar.json', {'url': ICAL_URL if content_directory() == Path(SETTINGS_FILE).parent else ''})
    if not isinstance(data, dict):
        raise ValueError('Invalid calendar settings')
    if 'sources' not in data:
        url = normalize_calendar_url(data['url'])
        provider = calendar_provider(url)
        names = {'google': 'Google Calendar', 'apple': 'Apple Calendar', 'ics': 'Calendar'}
        sources = [dict(id='legacy', name=names[provider], provider=provider, url=url,
                        display_enabled=True)] if url else []
        return dict(sources=sources, local_display_enabled=True)
    enabled = data.get('local_display_enabled', True)
    if type(enabled) is not bool:
        raise ValueError('Invalid local display flag')
    sources = validate_calendar_sources(data['sources'])
    result = dict(sources=sources, local_display_enabled=enabled)
    targets = validate_display_targets(data.get('calendar_targets', []),
                                       {source['id'] for source in sources} | {NATIVE_CALENDAR_SOURCE})
    if targets:
        result['calendar_targets'] = targets
    return result


def get_calendar_sources():
    # Private server-side catalogue. Only /api/calendar may expose its URLs.
    native = native_event_rows()
    with storage_lock, settings_lock:
        sources = load_calendar_settings()['sources']
        if native and not any(source['id'] == NATIVE_CALENDAR_SOURCE for source in sources):
            sources.append(dict(id=NATIVE_CALENDAR_SOURCE, name='WebClock', provider='native',
                                url='', display_enabled=False))
        return sources


def native_event_rows(owner_id=None, *, display_device_id=MANAGEMENT_CALENDAR):
    # Keep an older subscription with this ID authoritative until explicitly migrated.
    if any(source['id'] == NATIVE_CALENDAR_SOURCE for source in load_calendar_settings()['sources']):
        return []
    owner = owner_id or content_owner()
    return [row for row in read_events(content_directory()) if row['owner_id'] == owner
            and (display_device_id is MANAGEMENT_CALENDAR
                 or voice_event_target(row) in (None, display_device_id))]


def get_calendar_url():
    sources = get_calendar_sources()
    return sources[0]['url'] if sources else ''


def calendar_settings_response(settings):
    # Keep the old single-URL management client compatible during upgrades.
    errors = []
    for source in settings['sources']:
        cached = calendar_feed_cache.get((str(content_directory()), source['url']), {})
        if cached.get('error'):
            errors.append(dict(id=source['id'], error=cached['error']))
    return dict(settings, url=settings['sources'][0]['url'] if settings['sources'] else '', errors=errors)


def calendar_event(source_id, uid, text, start, end, all_day, query_start, recurring=False, recurrence_id=''):
    zone = query_start.tzinfo
    if all_day and not isinstance(start, datetime):
        start = datetime.combine(start, datetime.min.time(), tzinfo=zone)
        end = datetime.combine(end, datetime.min.time(), tzinfo=zone)
    start = start.replace(tzinfo=zone) if start.tzinfo is None else start.astimezone(zone)
    end = end.replace(tzinfo=zone) if end.tzinfo is None else end.astimezone(zone)
    return dict(source_id=source_id, uid=uid, text=text, recurring=recurring, recurrence_id=recurrence_id,
                time='' if all_day or start.date() < query_start.date() else start.strftime('%H:%M'),
                starts_at=int(start.timestamp() * 1000), ends_at=int(end.timestamp() * 1000),
                all_day=all_day, start_date=start.date().isoformat(), end_date=end.date().isoformat())


def calendar_event_overlaps(event, start, end):
    first, last = int(start.timestamp() * 1000), int(end.timestamp() * 1000)
    return event['starts_at'] < last and (event['ends_at'] > first or
            (event['ends_at'] == event['starts_at'] and event['starts_at'] >= first))


def local_calendar_events(start, end, zone=None):
    events = []
    zone = zone or get_local_now().tzinfo
    for note in load_notes():
        if 'targets' in note or not note.get('enabled', True):
            continue
        try:
            due = note.get('due_date', '')
            window_start, window_end = parse_display_window(note)
            note_zone = note_display_zone(note, zone) if window_start else zone
            windows = []
            if note.get('display_mode') == 'daily':
                if not window_start:
                    continue
                day = (start.astimezone(note_zone) - timedelta(days=1)).date()
                while day <= end.astimezone(note_zone).date():
                    begins = datetime.strptime(day.isoformat() + ' ' + window_start, '%Y-%m-%d %H:%M').replace(tzinfo=note_zone)
                    finishes = datetime.strptime(day.isoformat() + ' ' + window_end, '%Y-%m-%d %H:%M').replace(tzinfo=note_zone)
                    if finishes <= begins:
                        finishes += timedelta(days=1)
                    if note_visible(note, begins):
                        windows.append((begins, finishes, False))
                    day += timedelta(days=1)
            elif len(due) > 10:
                begins = datetime.strptime(due, '%Y-%m-%d %H:%M').replace(tzinfo=note_zone)
                if note_visible(note, begins):
                    windows.append((begins, begins, False))
            elif window_start:
                begins = datetime.fromisoformat(window_start).replace(tzinfo=note_zone)
                finishes = datetime.fromisoformat(window_end).replace(tzinfo=note_zone)
                windows.append((begins, finishes, False))
            elif due:
                begins = datetime.strptime(due, '%Y-%m-%d').replace(tzinfo=zone)
                windows.append((begins, begins + timedelta(days=1), True))
            # A reminder without a date or daily window is not a scheduled event.
            for begins, finishes, all_day in windows:
                recurring = note.get('display_mode') == 'daily'
                event = calendar_event('local', str(note['id']), note['text'], begins, finishes, all_day, start,
                                       recurring, begins.date().isoformat() if recurring else '')
                if calendar_event_overlaps(event, start, end):
                    events.append(event)
        except (ValueError, TypeError, KeyError):
            continue
    return events


def check_calendar_expansion(cal, start, end):
    # Conservative upper bound before the library allocates its occurrence list.
    # BY* filters can reduce this estimate; exceeding it is an explicit limit.
    budget = 0
    periods = {'YEARLY': 365 * 86400, 'MONTHLY': 28 * 86400, 'WEEKLY': 7 * 86400,
               'DAILY': 86400, 'HOURLY': 3600, 'MINUTELY': 60, 'SECONDLY': 1}
    for component in cal.walk('VEVENT'):
        rules = component.get('rrule', [])
        rules = rules if isinstance(rules, list) else [rules]
        budget += 1
        for rule in rules:
            frequency = str(rule['FREQ'][0]).upper()
            interval = max(1, int(rule.get('INTERVAL', [1])[0]))
            duration = component.get('duration')
            duration = duration.dt.total_seconds() if duration else 0
            if component.get('dtend') is not None:
                duration = (component['dtend'].dt - component['dtstart'].dt).total_seconds()
            span = (end - start).total_seconds() + max(0, duration)
            count = ceil(span / (periods[frequency] * interval)) + 2
            day_selectors = {'BYDAY', 'BYMONTHDAY', 'BYYEARDAY', 'BYWEEKNO'} & set(rule)
            if frequency == 'YEARLY':
                days = 366 if day_selectors else len(rule.get('BYMONTH', [1]))
                if 'BYYEARDAY' in rule:
                    days = min(days, len(rule['BYYEARDAY']))
                if 'BYMONTHDAY' in rule:
                    days = min(days, len(rule['BYMONTHDAY']) * len(rule.get('BYMONTH', range(12))))
                count *= days
            elif frequency == 'MONTHLY' and day_selectors:
                days = min(31, len(rule.get('BYMONTHDAY', range(31))))
                if 'BYDAY' in rule:
                    days = min(days, sum(1 if str(day)[:-2] else 5 for day in rule['BYDAY']))
                count *= days
            elif frequency == 'WEEKLY' and 'BYDAY' in rule:
                count *= min(7, len(rule['BYDAY']))
            if periods[frequency] >= 86400:
                count *= len(rule.get('BYHOUR', [1]))
            if periods[frequency] >= 3600:
                count *= len(rule.get('BYMINUTE', [1]))
            if periods[frequency] >= 60:
                count *= len(rule.get('BYSECOND', [1]))
            budget += min(count, int(rule.get('COUNT', [count])[0]))
        for dates in ('rdate', 'exdate'):
            values = component.get(dates, [])
            values = values if isinstance(values, list) else [values]
            budget += sum(len(value.dts) for value in values)
        if budget > MAX_CALENDAR_EVENTS:
            raise OverflowError('Calendar occurrence limit exceeded')


def fetch_calendar_source(url, namespace=None, *, diagnostic_scope=None):
    key = (namespace or str(content_directory()), url)
    cached = calendar_feed_cache.get(key)
    current_time = time.time()
    if cached is not None and current_time - cached['fetched_at'] < CACHE_DURATION:
        return cached
    # Failed refreshes replace the expired feed, so it cannot trigger stale alarms.
    cached = dict(fetched_at=current_time, calendar=None, queries={}, error=None)
    calendar_feed_cache[key] = cached
    try:
        response = requests.get(url, timeout=(2, 3))
        response.raise_for_status()
        if len(response.content) > 2 * 1024 * 1024:
            raise OverflowError('Calendar feed size limit exceeded')
        cal = Calendar.from_ical(response.content)
        if len(cal.subcomponents) > MAX_CALENDAR_EVENTS:
            raise OverflowError('Calendar component limit exceeded')
        for component in cal.walk('VEVENT'):
            if (component.get('dtstart') is None and component.get('recurrence-id') is not None
                    and str(component.get('status', '')).upper() == 'CANCELLED'):
                component['DTSTART'] = component['RECURRENCE-ID']
        cal.subcomponents = [component for component in cal.subcomponents
                             if component.name != 'VEVENT' or component.get('dtstart') is not None]
        cached['recurring_uids'] = {str(component['uid']) for component in cal.walk('VEVENT')
                                   if component.get('uid') is not None
                                   and any(key in component for key in ('rrule', 'rdate', 'recurrence-id'))}
        cached['calendar'] = cal
        diagnostics.event('INFO', 'Calendar subscription refreshed', scope=diagnostic_scope)
    except Exception as error:
        # Request errors can contain the private subscription URL; never log it.
        cached['error'] = ('event_limit' if isinstance(error, OverflowError) else
                           'fetch_failed' if isinstance(error, requests.RequestException) else 'invalid_feed')
        app.logger.warning('Calendar sync failed (%s)', type(error).__name__,
                           extra={'diagnostic_message': 'Calendar subscription sync failed',
                                  'diagnostic_scope': diagnostic_scope})
    return cached


def get_calendar_events(start=None, end=None, source_ids=None, strict=False, *, display_device_id=MANAGEMENT_CALENDAR):
    # Snapshot native storage before the separate settings lock or network I/O.
    try:
        native = native_event_rows(display_device_id=display_device_id)
    except (OSError, ValueError, TypeError, KeyError) as error:
        if strict:
            raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready') from error
        app.logger.warning('Could not read native calendar events',
                           extra={'diagnostic_message': 'Could not read native calendar events'})
        native = []
    # Serialize source edits and fetches so an in-flight removed feed cannot reappear.
    with storage_lock, settings_lock:
        return fetch_calendar_events(start, end, source_ids, strict=strict, native_rows=native)


def display_calendar_lookup(start, end, source_ids, *, device_id=None):
    if NATIVE_CALENDAR_SOURCE in source_ids:
        return get_calendar_events(start=start, end=end, source_ids=source_ids, display_device_id=device_id)
    return get_calendar_events(start=start, end=end, source_ids=source_ids)


def fetch_calendar_events(start=None, end=None, source_ids=None, strict=False, native_rows=()):
    if start is None:
        start = get_local_now().replace(hour=0, minute=0, second=0, microsecond=0)
    if not isinstance(start, datetime) or start.utcoffset() is None:
        raise ValueError('Calendar query requires a timezone')
    if end is None:
        end = start + timedelta(days=1)
    if not isinstance(end, datetime) or end.utcoffset() is None:
        raise ValueError('Calendar query requires a timezone')
    end = end.astimezone(start.tzinfo)
    if end <= start or end - start > timedelta(days=MAX_CALENDAR_QUERY_DAYS):
        raise ValueError('Invalid calendar query range')
    if source_ids is not None and (not isinstance(source_ids, (list, tuple, set))
                                  or any(not isinstance(value, str) for value in source_ids)):
        raise ValueError('Invalid calendar source selection')
    try:
        sources = load_calendar_settings()['sources']
    except (OSError, ValueError, KeyError) as error:
        if strict:
            raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready') from error
        app.logger.warning('Could not read calendar settings',
                           extra={'diagnostic_message': 'Could not read calendar settings'})
        sources = []
    namespace = str(content_directory())
    active_keys = {(namespace, source['url']) for source in sources}
    for key in list(calendar_feed_cache):
        if key[0] == namespace and key not in active_keys:
            del calendar_feed_cache[key]
    selected = set(source_ids) if source_ids is not None else {
        source['id'] for source in sources if source['display_enabled']}
    if strict and selected - {source['id'] for source in sources} - {'local', NATIVE_CALENDAR_SOURCE}:
        raise AccessError('Calendar source is unavailable; retry later', 503, 'calendar_not_ready')
    events = local_calendar_events(start, end) if 'local' in selected else []
    if NATIVE_CALENDAR_SOURCE in selected and not any(source['id'] == NATIVE_CALENDAR_SOURCE for source in sources):
        events += query_events(native_rows, start, end)
    selected_urls = {source['url'] for source in sources if source['id'] in selected}
    pending = [url for url in selected_urls if time.time() - calendar_feed_cache.get(
        (str(content_directory()), url), {}).get('fetched_at', 0) >= CACHE_DURATION]
    if len(pending) > 1:
        # One slow provider should not serialize every other calendar download.
        with ThreadPoolExecutor(max_workers=min(MAX_CALENDAR_SOURCES, len(pending))) as pool:
            namespace = str(content_directory())
            diagnostic_scope = getattr(g, 'diagnostic_scope', None) if has_request_context() else None
            list(pool.map(lambda url: fetch_calendar_source(url, namespace, diagnostic_scope=diagnostic_scope), pending))
    for source in sources:
        if source['id'] not in selected:
            continue
        cached = fetch_calendar_source(source['url'])
        if cached['calendar'] is None:
            if strict:
                raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready')
            continue
        query_start = start.replace(hour=0, minute=0, second=0, microsecond=0)
        query_end = end.replace(hour=0, minute=0, second=0, microsecond=0)
        if query_end < end:
            query_end += timedelta(days=1)
        query_key = (query_start.isoformat(), query_end.isoformat(), str(start.tzinfo), strict)
        if query_key in cached['queries'] and cached['queries'][query_key] is None:
            # Preserve the original failure kind without repeating expansion or logging.
            if strict:
                raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready')
            continue
        try:
            if query_key not in cached['queries']:
                if len(cached['queries']) >= MAX_CALENDAR_QUERY_CACHE:
                    cached['queries'].pop(next(iter(cached['queries'])))
                # Cache failures too; a frequent poll must not repeat expensive bad queries.
                cached['queries'][query_key] = None
                check_calendar_expansion(cached['calendar'], query_start, query_end)
                components = recurring_ical_events.of(cached['calendar'], skip_bad_series=not strict).between(query_start, query_end)
                if len(components) > MAX_CALENDAR_EVENTS:
                    raise OverflowError('Calendar occurrence limit exceeded')
                cached['queries'][query_key] = components
            for component in cached['queries'][query_key]:
                if component.get('dtstart') is None or str(component.get('status', '')).upper() == 'CANCELLED':
                    continue
                begins = component['dtstart'].dt
                all_day = not isinstance(begins, datetime)
                finishes = component.get('dtend')
                finishes = finishes.dt if finishes is not None else begins + (timedelta(days=1) if all_day else timedelta())
                uid = str(component.get('uid', '')) or hashlib.sha256(component.to_ical()).hexdigest()
                recurring = uid in cached['recurring_uids']
                recurrence_id = ''
                if recurring and component.get('recurrence-id') is not None:
                    # DTSTART can move; the original recurrence ID remains the occurrence's identity.
                    original = component['recurrence-id'].dt
                    if isinstance(original, datetime) and original.utcoffset() is not None:
                        original = original.astimezone(timezone.utc)
                    recurrence_id = original.isoformat()
                event = calendar_event(source['id'], uid, str(component.get('summary', '')),
                                       begins, finishes, all_day, start, recurring, recurrence_id)
                if calendar_event_overlaps(event, start, end):
                    events.append(event)
        except Exception as error:
            cached['queries'][query_key] = None
            cached['error'] = 'event_limit' if isinstance(error, OverflowError) else 'invalid_feed'
            if strict:
                raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready') from error
            app.logger.warning('Calendar events failed (%s)', type(error).__name__,
                               extra={'diagnostic_message': 'Could not read events from calendar subscription'})
    return sorted(events, key=lambda event: (event['starts_at'], event['source_id'], event['uid']))


def template_context():
    settings = active_settings()
    language = settings.get('language', DEFAULT_SETTINGS['language'])
    if has_request_context():
        language = session.get('management_language', language)
    if language not in SUPPORTED_LANGUAGES:
        language = DEFAULT_SETTINGS['language']
    return {
        'app_base': request.script_root.rstrip('/') if has_request_context() else '',
        'display_only': has_request_context() and request.environ.get('webclock.surface') == 'display',
        'language': language,
        'time_format': settings.get('time_format', '24h'),
        'default_alarm_sound': settings.get('default_alarm_sound', 'webclock'),
        'languages': SUPPORTED_LANGUAGES,
        'translations': {code: UI_TRANSLATIONS[code] for code in SUPPORTED_LANGUAGES},
    }


@app.route('/')
def index():
    context = template_context()
    # A management preference must never change the clock's initial language.
    context['language'] = active_settings().get('language', DEFAULT_SETTINGS['language'])
    context['deployment_mode'] = 'managed' if context['display_only'] else getattr(g, 'deployment_mode', 'recovery')
    context['display_revision'] = display_asset_revision()
    context['device_enrollment_translations'] = DEVICE_ENROLLMENT_TRANSLATIONS
    if getattr(g, 'deployment_mode', 'self') != 'self':
        # Cacheable clock HTML never embeds private account display settings.
        context.update(language=DEFAULT_SETTINGS['language'], time_format='24h')
    keys = ('app_title', 'loading', 'notice_close', 'weekdays', 'page_error',
            'status_parse_failed', 'server_unavailable', 'server_timeout',
            'offline_ready', 'offline_unavailable', 'offline_failed', 'save', 'add', 'delete')
    context['translations'] = {
        language: {key: value for key, value in pack.items() if key in keys or key.startswith(('alarm_', 'connection_', 'local_reminder'))}
        for language, pack in context['translations'].items()
    }
    return render_template('index.html', **context)


@app.route('/admin/preview')
def admin_preview():
    """A fixed-time, network-free preview using the real clock stylesheet and renderer."""
    settings = dict(active_settings())
    language = request.args.get('lang', settings.get('language', DEFAULT_SETTINGS['language']))
    if language not in SUPPORTED_LANGUAGES:
        language = settings.get('language', DEFAULT_SETTINGS['language'])
    style = request.args.get('style', settings.get('clock_style', 'classic'))
    if style not in CLOCK_STYLES:
        style = 'classic'
    date_format = request.args.get('date_format', settings.get('date_format', 'm/d'))
    if date_format not in ('m/d', 'd/m', 'yyyy/m/d', 'yyyy-mm-dd'):
        date_format = settings.get('date_format', 'm/d')
    time_format = request.args.get('time_format', settings.get('time_format', '24h'))
    if time_format not in ('24h', '12h'):
        time_format = settings.get('time_format', '24h')
    common = {
        'show_seconds': settings.get('show_seconds', False),
        'show_date': settings.get('show_date', True),
        'show_weekday': settings.get('show_weekday', True),
    }
    for key in common:
        value = request.args.get(key)
        if value in ('0', '1'):
            common[key] = value == '1'
    orientation = 'portrait' if request.args.get('orientation') == 'portrait' else 'landscape'
    theme = request.args.get('theme', settings.get('clock_theme', 'auto'))
    if theme not in CLOCK_THEMES:
        theme = settings.get('clock_theme', 'auto')
    preview_night = request.args.get('night') == '1'
    effective_theme = 'dark' if preview_night else effective_clock_theme(
        dict(settings, clock_style=style, clock_theme=theme))
    context = template_context()
    context.update(
        language=language,
        preview_style=style,
        preview_theme=effective_theme,
        preview_settings=dict(common, date_format=date_format, time_format=time_format,
                              clock_style=style, clock_theme=theme),
        preview_orientation=orientation,
        preview_sample=request.args.get('sample') != '0',
        preview_night=preview_night,
        preview_holiday=bool(holiday_service.is_holiday(date(2026, 11, 14))),
        preview_sample_message=UI_TRANSLATIONS[language]['clock_style_sample_message'],
        preview_weekdays=UI_TRANSLATIONS[language]['weekdays'],
        preview_loading=UI_TRANSLATIONS[language]['clock_style_loading'],
    )
    return render_template('clock_preview.html', **context)


@app.route('/admin')
def admin(error=None, editing_id=None):
    with storage_lock, settings_lock:
        settings = {'night': DEFAULT_NIGHT, **active_settings()}
        settings_revision = revision(active_settings())
    notes = load_notes()
    access = group_service(read_only=True)
    owner = getattr(g, 'owner_id', None) or auth_service().owner_id()
    groups = access.list_groups(owner)
    devices = [device for device in access.list_devices(owner) if not device['rejoin_required']]
    now = get_local_now(settings)
    tomorrow = now.date() + timedelta(days=1)
    reminder_defaults = dict(
        note_date=now.date().isoformat(),
        note_time=now.strftime('%H:%M'),
        display_offset_minutes=int(now.utcoffset().total_seconds() / 60),
        display_start=now.strftime('%Y-%m-%dT%H:%M'),
        display_end=f'{tomorrow.isoformat()}T00:00',
    )
    reminder_defaults['audience'] = 'paired'
    context = template_context()
    preview_keys = ['sound_' + sound for sound in BROWSER_SOUNDS] + ['audio_unavailable']
    context['translations'] = {
        code: {**labels, **{key: SCHEDULE_TRANSLATIONS[code][key] for key in preview_keys}}
        for code, labels in context['translations'].items()
    }
    clips = ringtones.catalog(content_directory())
    context['default_alarm_sound'] = available_alarm_sound(settings.get('default_alarm_sound'), clips)
    return render_template(
        'admin.html', browser_sounds=BROWSER_SOUNDS, ringtones=clips,
        notes=notes, note_revisions={row['id']: revision([owner, row]) for row in notes},
        target_groups=[{key: row[key] for key in ('id', 'name', 'enabled')} for row in groups],
        target_devices=[{key: row[key] for key in ('id', 'name', 'group_id', 'group_name')}
                        for row in devices],
        reminder_defaults=reminder_defaults, can_publish_memos=can_publish_memos(),
        settings=settings,
        settings_revision=settings_revision,
        error=error,
        editing_id=editing_id,
        **context
    )


@app.route('/api/control', methods=['GET', 'POST'])
def control():
    if request.method == 'GET':
        with storage_lock, settings_lock:
            return jsonify(settings={'night': DEFAULT_NIGHT, **active_settings()}, revision=revision(active_settings()))
    try:
        changes = validate_owner_settings(request.get_json())
    except (ValueError, TypeError):
        return jsonify({'error': 'Invalid settings'}), 400
    with storage_lock, settings_lock:
        # Legacy maintenance clients may still write without a precondition.
        # Management pages always send their last loaded version.
        if 'If-Match' in request.headers and not request.if_match.contains(revision(active_settings())):
            return jsonify(error='Settings changed; reload before saving', code='settings_changed'), 409
        sound = changes.get('default_alarm_sound')
        if sound is not None and sound not in BROWSER_SOUNDS and sound not in ringtones.library(content_directory()):
            return jsonify(error='Unknown ringtone'), 400
        updated = dict(active_settings(), **changes)
        try:
            save_display_settings(updated)
        except OSError:
            app.logger.exception('Could not save display settings',
                                 extra={'diagnostic_message': 'Could not save display settings'})
            return jsonify({'error': 'Could not save settings'}), 500
        active_settings().update(updated)
        return jsonify(status='ok', settings=active_settings(), revision=revision(active_settings()))


@app.route('/api/calendar', methods=['GET', 'POST', 'PATCH'])
def calendar_settings():
    if request.headers.get('Origin', request.host_url.rstrip('/')) != request.host_url.rstrip('/'):
        abort(403)
    with storage_lock, settings_lock:
        try:
            current = load_calendar_settings()
        except (OSError, ValueError, KeyError):
            return jsonify(error='load_failed'), 500
        if request.method == 'GET':
            return jsonify(calendar_settings_response(current))
        previous_sources = {row['id'] for row in current['sources']}
        data = request.get_json(silent=True)
        try:
            if not isinstance(data, dict):
                raise ValueError('Invalid calendar settings')
            if request.method == 'PATCH':
                if not data or set(data) - {'local_display_enabled', 'sources', 'calendar_targets',
                                            'subscription_targets', 'calendar_target'}:
                    raise ValueError('Invalid visibility settings')
                if ('calendar_target' in data and set(data) != {'calendar_target'}
                        or 'subscription_targets' in data and 'calendar_targets' in data):
                    raise ValueError('Conflicting calendar target changes')
                updated = current
                changes = data.get('sources', [])
                if not isinstance(changes, list) or len(changes) > MAX_CALENDAR_SOURCES:
                    raise ValueError('Invalid visibility sources')
                by_id = {source['id']: source for source in updated['sources']}
                seen = set()
                for change in changes:
                    if (not isinstance(change, dict) or set(change) != {'id', 'display_enabled'}
                            or not isinstance(change['id'], str) or change['id'] not in by_id
                            or change['id'] in seen or type(change['display_enabled']) is not bool):
                        raise ValueError('Invalid visibility source')
                    seen.add(change['id'])
                    by_id[change['id']]['display_enabled'] = change['display_enabled']
            elif set(data) == {'url'}:
                # A legacy client edits the first subscription without deleting later sources.
                updated = current
                url = normalize_calendar_url(data['url'])
                if url and updated['sources']:
                    updated['sources'][0]['url'] = url
                elif url:
                    updated['sources'] = [dict(id='legacy', name='Calendar', provider=calendar_provider(url),
                                               url=url, display_enabled=True)]
                elif updated['sources']:
                    updated['sources'].pop(0)
            else:
                if 'sources' not in data or set(data) - {'sources', 'local_display_enabled', 'url', 'errors', 'calendar_targets'}:
                    raise ValueError('Invalid calendar settings')
                updated = dict(sources=validate_calendar_sources(data['sources'], create_ids=True),
                               local_display_enabled=current['local_display_enabled'])
            subscriptions = {source['id'] for source in updated['sources']}
            source_ids = subscriptions | {NATIVE_CALENDAR_SOURCE}
            targets = [target for target in current.get('calendar_targets', []) if target['source_id'] in source_ids]
            if 'calendar_target' in data:
                target, = validate_display_targets([data['calendar_target']], source_ids)
                retained = [row for row in targets if target_key(row) != target_key(target)]
                if target['source_id'] == NATIVE_CALENDAR_SOURCE and NATIVE_CALENDAR_SOURCE not in subscriptions:
                    directory = content_directory()
                    owner = content_owner()
                    events = read_events(directory)
                    event = next((row for row in events if row['owner_id'] == owner
                                  and target_key(event_target(row)) == target_key(target)), None)
                    if event is None:
                        raise ValueError('Invalid native calendar event')
                    if display_rule(event_target(event), targets) is None:
                        # A display window on a private event must not make it visible on the shared clock.
                        window = dict(target['display_window'])
                        if window['mode'] == 'absolute':
                            management_zone = get_local_now().tzinfo
                            event_zone = ZoneInfo(event['timezone'])
                            for boundary in ('start', 'end'):
                                requested = datetime.fromisoformat(window[boundary]).replace(tzinfo=management_zone)
                                window[boundary] = requested.astimezone(event_zone).isoformat(timespec='minutes')[:16]
                                stored = datetime.fromisoformat(window[boundary]).replace(tzinfo=event_zone)
                                if stored.timestamp() != requested.timestamp():
                                    raise ValueError('The event timezone cannot represent this display time')
                        event['display_window'] = window
                        save_events(directory, events)
                        return jsonify(status='ok', **calendar_settings_response(current))
                targets = retained + [target]
            elif 'subscription_targets' in data:
                windows = {target_key(target): target['display_window'] for target in targets}
                selected = validate_display_targets(data['subscription_targets'], subscriptions)
                targets = [target for target in targets if target['source_id'] not in subscriptions]
                targets += [dict(target, display_window=windows.get(target_key(target), target['display_window']))
                            for target in selected]
            elif 'calendar_targets' in data:
                targets = data['calendar_targets']
            targets = validate_display_targets(targets, source_ids)
            if targets:
                updated['calendar_targets'] = targets
            else:
                updated.pop('calendar_targets', None)
            if 'local_display_enabled' in data:
                if type(data['local_display_enabled']) is not bool:
                    raise ValueError('Invalid local display flag')
                updated['local_display_enabled'] = data['local_display_enabled']
        except (ValueError, TypeError, OverflowError):
            return jsonify(error='invalid_url' if isinstance(data, dict) and set(data) == {'url'} else 'invalid_settings'), 400
        except OSError:
            return jsonify(error='save_failed'), 500
        if (any(source['id'] == NATIVE_CALENDAR_SOURCE for source in updated['sources'])
                and read_events(content_directory())):
            return jsonify(error='Calendar source ID conflicts with native events', code='calendar_source_conflict'), 409
        try:
            removed_sources = previous_sources - subscriptions
            if removed_sources:
                with group_service().remove_content(content_owner(), calendar_source_ids=removed_sources):
                    save_json(content_directory() / 'calendar.json', updated)
            else:
                save_json(content_directory() / 'calendar.json', updated)
        except OSError:
            return jsonify(error='save_failed'), 500
        return jsonify(status='ok', **calendar_settings_response(updated))


@app.route('/add', methods=['POST'])
def add():
    with storage_lock, settings_lock:
        try:
            note = note_from_form()
        except (ValueError, TypeError):
            return admin(error='window_error'), 400
        if missing_target_confirmation(note):
            return admin(error='note_confirm_no_recipients' if 'targets' in note else 'note_confirm_no_targets'), 400
        save_note(note['text'], note['due_date'], note['display_start'], note['display_end'],
                  note['display_mode'], note['weekdays'], note.get('targets'),
                  display_offset_minutes=note.get('display_offset_minutes'), audience=note.get('audience'))
    return redirect(url_for('admin', _anchor='calendar-list'))


@app.route('/schedule/<int:id>', methods=['POST'])
def schedule(id):
    with storage_lock, settings_lock:
        notes = load_notes()
        note = next((note for note in notes if note['id'] == id), None)
        if note is None:
            abort(404)
        if (any(key in request.form for key in ('audience', 'targets_present', 'announcement', 'note_revision'))
                and request.form.getlist('note_revision') != [revision([content_owner(), note])]):
            return admin(error='note_changed', editing_id=id), 409
        try:
            updated = note_from_form(note)
        except (ValueError, TypeError):
            return admin(error='window_error', editing_id=id), 400
        if missing_target_confirmation(updated):
            return admin(error='note_confirm_no_recipients' if 'targets' in updated else 'note_confirm_no_targets',
                         editing_id=id), 400
        note.clear()
        note.update(updated)
        save_json(notes_path(), notes)
    return redirect(url_for('admin', _anchor='calendar-list'))


@app.route('/toggle/<int:id>', methods=['POST'])
def toggle(id):
    with storage_lock:
        notes = load_notes()
        note = next((note for note in notes if note['id'] == id), None)
        if note is None:
            abort(404)
        if 'note_revision' in request.form and request.form.getlist('note_revision') != [revision([content_owner(), note])]:
            return admin(error='note_changed', editing_id=id), 409
        if note.get('audience') == 'public' and not can_publish_memos():
            abort(403)
        note['enabled'] = not note.get('enabled', True)
        save_json(notes_path(), notes)
    return redirect(url_for('admin', _anchor='calendar-list'))


@app.route('/api/backup', methods=['GET', 'POST'])
def backup():
    if request.headers.get('Origin', request.host_url.rstrip('/')) != request.host_url.rstrip('/'):
        abort(403)
    with storage_lock, settings_lock:
        if request.method == 'GET':
            data = dict(version=1, settings=active_settings(), notes=load_notes())
            if auth_service().state().get('accounts'):
                data['owner_id'] = content_owner()
            response = jsonify(data)
            response.headers['Content-Disposition'] = 'attachment; filename="webclock-backup.json"'
            response.headers['Cache-Control'] = 'no-store'
            return response
        if request.content_length is None or request.content_length > 1024 * 1024:
            return jsonify(error='Backup too large'), 413
        try:
            data = request.get_json()
            fields = {'version', 'settings', 'notes'}
            if (not isinstance(data, dict) or not fields <= set(data) or set(data) - (fields | {'owner_id'})
                    or type(data['version']) is not int or data['version'] != 1
                    or ('owner_id' in data and data['owner_id'] != content_owner())):
                raise ValueError('Unknown backup format')
            settings = dict(DEFAULT_SETTINGS, **validate_owner_settings(migrate_clock_style(data['settings'])))
            sound = settings.get('default_alarm_sound')
            if sound is not None and sound not in BROWSER_SOUNDS and sound not in ringtones.library(content_directory()):
                raise ValueError('Unknown ringtone')
            if not {'mode', 'brightness', 'timezone_offset', 'language'} <= set(data['settings']):
                raise ValueError('Incomplete settings')
            if not isinstance(data['notes'], list) or len(data['notes']) > 1000:
                raise ValueError('Invalid notes')
            notes = [validate_note(note) for note in data['notes']]
            ids = [note.get('id') for note in notes]
            if any(type(i) is not int or i < 1 for i in ids) or len(set(ids)) != len(ids):
                raise ValueError('Invalid reminder IDs')
            previous_notes = load_notes()
            # A former admin may round-trip an unchanged, inactive public memo in their own backup.
            retained = {row['id']: row for row in previous_notes if row.get('audience') == 'public'}
            for note in notes:
                if note != retained.get(note['id']):
                    validate_note_ownership(note, allow_missing=True)
        except (ValueError, TypeError, KeyError):
            return jsonify(error='Invalid backup'), 400
        try:
            # Retain the previous data even if interrupted between the two file replacements.
            save_json(os.path.join(str(content_directory()), 'before-import.json'),
                      dict(version=1, settings=active_settings(), notes=previous_notes))
            # An import can remove a memo just like a deletion. Invalidate old mobile drafts first.
            if previous_notes != notes:
                sequence = note_sequence_path()
                save_json(sequence, max([load_json(sequence, 0) + 1] + [row['id'] for row in previous_notes]))
            save_json(notes_path(), notes)
            try:
                save_display_settings(settings)
            except OSError:
                save_json(notes_path(), previous_notes)
                raise
        except OSError:
            app.logger.exception('Backup restore failed; previous data retained in before-import.json',
                                 extra={'diagnostic_message': 'Backup restore failed'})
            return jsonify(error='Could not restore backup'), 500
        active_settings().clear()
        active_settings().update(settings)
        return jsonify(status='ok')


@app.route('/sw.js')
def service_worker():
    response = send_from_directory(app.root_path, 'sw.js', mimetype='application/javascript')
    response.headers['Cache-Control'] = 'no-cache'
    return response


@app.route('/delete/<int:id>', methods=['POST'])
def delete(id):
    delete_note(id)
    return redirect(url_for('admin', _anchor='calendar-list'))


def calendar_selected_occurrence(target, settings, zone, strict=False, *, display_device_id=MANAGEMENT_CALENDAR):
    """Locate an exact saved occurrence beyond the catalog horizon, then use the normal expander."""
    if (target['source_id'] == NATIVE_CALENDAR_SOURCE
            and not any(row['id'] == NATIVE_CALENDAR_SOURCE for row in settings['sources'])):
        return [project_event(row, get_local_now().astimezone(zone))
                for row in native_event_rows(display_device_id=display_device_id)
                if row['enabled'] and row['id'] == target['uid'] and not target.get('recurrence_id')]
    source = next((row for row in settings['sources'] if row['id'] == target['source_id']), None)
    if source is None:
        return []
    with storage_lock, settings_lock:
        cached = fetch_calendar_source(source['url'])
        if cached['calendar'] is None:
            if strict:
                raise AccessError('Calendar catalog is unavailable; retry later', 503, 'calendar_not_ready')
            return []
        recurrence_id = target.get('recurrence_id', '')
        anchor = None
        if recurrence_id:
            try:
                anchor = datetime.fromisoformat(recurrence_id)
            except ValueError:
                return []
        for component in cached['calendar'].walk('VEVENT'):
            if str(component.get('uid', '')) != target['uid']:
                continue
            original = component.get('recurrence-id')
            if original is not None:
                original = original.dt
                if isinstance(original, datetime) and original.utcoffset() is not None:
                    original = original.astimezone(timezone.utc)
                if original.isoformat() != recurrence_id:
                    continue
            elif recurrence_id or target['uid'] in cached['recurring_uids']:
                continue
            if str(component.get('status', '')).upper() == 'CANCELLED':
                return []
            begins = component.get('dtstart')
            if begins is not None:
                anchor = begins.dt
            break
        if anchor is None:
            return []
        if not isinstance(anchor, datetime):
            anchor = datetime.combine(anchor, datetime.min.time())
        anchor = anchor.replace(tzinfo=zone) if anchor.tzinfo is None else anchor.astimezone(zone)
        start = anchor.replace(hour=0, minute=0, second=0, microsecond=0)
    return [event for event in get_calendar_events(start=start, end=start + timedelta(days=1),
            source_ids=[target['source_id']], strict=strict) if calendar_target_matches(event, target)]


def calendar_display_events(now, settings, whole_sources=None, targets=None, exclusions=None,
                            *, range_days=1, preview=False, device_id=None):
    """Apply selection and display windows after fetching raw alarm-compatible events."""
    rules = settings.get('calendar_targets', [])
    native_source = not any(row['id'] == NATIVE_CALENDAR_SOURCE for row in settings['sources'])
    lookup = partial(display_calendar_lookup, device_id=device_id)
    if whole_sources is None and not rules and range_days == 1 and device_id is None:
        return get_calendar_events(display_device_id=None)  # Legacy whole-source and multi-day display.
    whole = set(whole_sources if whole_sources is not None else
                [source['id'] for source in settings['sources'] if source['display_enabled']])
    selected = targets if targets is not None else rules
    sources = sorted(whole | {target['source_id'] for target in selected})
    native = {}
    if device_id is not None or NATIVE_CALENDAR_SOURCE in sources:
        native = {row['id']: row for row in native_event_rows(display_device_id=device_id) if row['enabled']}
    direct = [event_target(row) for row in native.values()
              if device_id is not None and voice_event_target(row) == device_id]
    if not sources and not direct:
        return []
    start = now.replace(hour=0, minute=0, second=0, microsecond=0)
    end = start + timedelta(days=range_days)
    # Paired devices can preview their assigned calendars for the requested range.
    preview = preview or (range_days > 1 and whole_sources is not None)
    visible_from = int((start if preview else now).timestamp() * 1000)
    visible_until = int(end.timestamp() * 1000) if preview else visible_from + 1
    events = lookup(start=start, end=end, source_ids=sources) if sources else []
    # Native windows can begin long before (or after) the event itself.
    events += [project_event(row, now) for row in native.values()
               if NATIVE_CALENDAR_SOURCE in sources or voice_event_target(row) == device_id]
    base_keys = {(event.get('source_id'), event.get('uid'), event.get('recurrence_id', '')) for event in events}
    relevant = [rule for rule in rules if rule['source_id'] in sources]
    management_now = get_local_now()
    management_start = management_now.replace(hour=0, minute=0, second=0, microsecond=0)
    days = max([1] + [ceil(rule['display_window'].get('before_minutes', 0) / 1440) + 1
                     if rule['display_window']['mode'] != 'absolute' else 1 for rule in relevant])
    if relevant and (days > 1 or management_start != start):
        events += lookup(start=management_start, end=management_start + timedelta(days=days),
                         source_ids=sorted({rule['source_id'] for rule in relevant}))
    # Absolute windows need the actual selected occurrence even when it is years away.
    for rule in relevant:
        window = rule['display_window']
        if window['mode'] == 'absolute' and window['start'] <= management_now.isoformat(timespec='minutes')[:16] < window['end']:
            events += calendar_selected_occurrence(rule, settings, management_now.tzinfo, display_device_id=device_id)
    if (management_now - management_start < timedelta(minutes=1)
            and any(rule['display_window'].get('end') == 'event_end' for rule in relevant)):
        events += lookup(start=management_start - timedelta(minutes=1), end=management_start,
                         source_ids=sorted({rule['source_id'] for rule in relevant}))
    unique, visible = {}, []
    grants = dict(calendar_source_ids=whole, calendar_targets=[*selected, *direct], calendar_exclusions=exclusions or [])
    for event in events:
        if not calendar_content_allows(grants, event):
            continue
        key = (event.get('source_id'), event.get('uid'), event.get('recurrence_id', ''))
        unique[key] = event
    for event in unique.values():
        rule = display_rule(event, relevant)
        rule_zone = management_now.tzinfo
        if rule is None and event['source_id'] == NATIVE_CALENDAR_SOURCE and native_source:
            row = native.get(event['uid'])
            if row is None:
                continue
            rule, rule_zone = event_target(row), ZoneInfo(row['timezone'])
        if rule:
            first, last = display_bounds(event, rule, rule_zone)
            if first >= visible_until or last <= visible_from:
                continue
        elif (event.get('source_id'), event.get('uid'), event.get('recurrence_id', '')) not in base_keys:
            continue
        event = dict(event)
        if rule:
            event['visible_until'] = last
        begins = datetime.fromtimestamp(event['starts_at'] / 1000, now.tzinfo)
        event['time'] = '' if event.get('all_day') or begins.date() < now.date() else begins.strftime('%H:%M')
        visible.append(event)
    return sorted(visible, key=lambda event: (event['starts_at'], event['source_id'], event['uid']))


def desk_calendar_week(now, settings, content=None, *, device_id=None):
    now = now.astimezone(TAIPEI)
    start = now.replace(hour=0, minute=0, second=0, microsecond=0)
    assignments = () if content is None else (content['calendar_source_ids'],
        content.get('calendar_targets', []), content.get('calendar_exclusions', []))
    events = calendar_display_events(now, settings, *assignments, range_days=7, device_id=device_id)
    days = []
    for offset in range(7):
        day = start + timedelta(days=offset)
        matches = [event for event in events if calendar_event_overlaps(event, day, day + timedelta(days=1))]
        entry = ''
        if matches:
            first = matches[0]
            begins = datetime.fromtimestamp(first['starts_at'] / 1000, TAIPEI)
            prefix = begins.strftime('%H:%M ') if not first['all_day'] and begins >= day else ''
            entry = prefix + ' '.join(first['text'].split())[:64]
        days.append({'date': day.date().isoformat(), 'text': entry, 'count': len(matches)})
    return days


def desk_calendar_month(now, settings, content=None, *, device_id=None):
    start = now.astimezone(TAIPEI).replace(day=1, hour=0, minute=0, second=0, microsecond=0)
    end = (start + timedelta(days=31)).replace(day=1)
    assignments = () if content is None else (content['calendar_source_ids'],
        content.get('calendar_targets', []), content.get('calendar_exclusions', []))
    events = calendar_display_events(start, settings, *assignments, range_days=(end - start).days,
                                     preview=True, device_id=device_id)
    mask = 0
    for offset in range((end - start).days):
        day = start + timedelta(days=offset)
        if any(calendar_event_overlaps(event, day, day + timedelta(days=1)) for event in events):
            mask |= 1 << offset
    return {'date': start.date().isoformat(), 'mask': mask}


def agenda_note(note, now):
    """One row per assigned reminder. A display window takes precedence over the due date."""
    note = validate_note(note)
    if not note['enabled']:
        return None
    start, end = note['display_start'], note['display_end']
    due = note['due_date']
    if note['display_mode'] == 'daily':
        if note_visible(note, now):
            if not start:
                return (now.date().isoformat() if note['weekdays'] else '', '')
            local = now.astimezone(note_display_zone(note, now.tzinfo))
            begins = datetime.combine(local.date(), datetime.strptime(start, '%H:%M').time(), local.tzinfo)
            if begins > local:  # Overnight window that started yesterday.
                begins -= timedelta(days=1)
            return begins.astimezone(now.tzinfo).strftime('%Y-%m-%d %H:%M').split()
        upcoming = next_note_time(note, now)
        if upcoming:
            return upcoming.astimezone(now.tzinfo).strftime('%Y-%m-%d %H:%M').split()
        # A weekday-only reminder has no start time.
        for offset in range(1, 8):
            day = now + timedelta(days=offset)
            if day.weekday() in note['weekdays']:
                return day.date().isoformat(), ''
        return None
    if start:
        zone = note_display_zone(note, now.tzinfo)
        if now >= datetime.fromisoformat(end).replace(tzinfo=zone):
            return None
        begins = datetime.fromisoformat(due if len(due) > 10 else start).replace(tzinfo=zone).astimezone(now.tzinfo)
        return begins.date().isoformat(), begins.strftime('%H:%M')
    elif due and due[:10] < now.date().isoformat():
        return None
    return due[:10], due[11:]


DESK_AGENDA_DAYS = 30
DESK_AGENDA_LIMIT = 56  # Eight seven-row pages, delivered together.
DESK_TEXT_LIMIT = 96


def desk_agenda(now, notes, public, events, view):
    """Only the paired calendar list may preview future reminders. Never feed these rows to the ticker."""
    start = now.replace(hour=0, minute=0, second=0, microsecond=0)
    end = start + timedelta(days=DESK_AGENDA_DAYS)
    today, until = start.date().isoformat(), end.date().isoformat()
    limit = DESK_AGENDA_LIMIT + 1

    def by_time(row):
        return row[:2]

    def reminders():
        rows = [('', item['time'], item['text'], None) for item in public]
        cutoff = None
        for note in notes:
            try:
                # A plain due date is already the sort key. Never shortcut a display window.
                if not note.get('display_start') and note.get('display_mode') != 'daily':
                    due = note.get('due_date', '')
                    if due and not today <= due < until:
                        continue
                    if cutoff and (due[:10], due[11:]) >= cutoff:
                        continue
                when = agenda_note(note, now)
            except (ValueError, TypeError, OverflowError):
                continue
            if when is not None and when[0] < until:
                rows.append((*when, note['text'], str(note['id'])))
                if len(rows) >= 2 * limit:
                    rows.sort(key=by_time)
                    del rows[limit:]
                    cutoff = by_time(rows[-1])
        return nsmallest(limit, rows, key=by_time)

    # Bound the duplicate check too. An occurrence outside this prefix cannot outrank it.
    assigned = reminders() if view & 1 else []
    occurrences = {(uid, day, clock) for day, clock, _, uid in assigned if uid is not None}

    def calendar_rows():
        for event in events:
            if not calendar_event_overlaps(event, start, end):
                continue
            begins = datetime.fromtimestamp(event['starts_at'] / 1000, now.tzinfo)
            when = begins.date().isoformat(), '' if event['all_day'] else begins.strftime('%H:%M')
            if event['source_id'] != 'local' or (event['uid'], *when) not in occurrences:
                yield (*when, event['text'], None)

    rows = nsmallest(limit, chain(assigned, calendar_rows()), key=by_time) if view & 2 else assigned
    return dict(view=view, offset=0, total=min(len(rows), DESK_AGENDA_LIMIT), more=len(rows) > DESK_AGENDA_LIMIT, rows=[
        dict(date=day, time=clock, text=' '.join(re.sub(r'[\x00-\x1f\x7f]', ' ', text).split())[:DESK_TEXT_LIMIT] or '…')
        for day, clock, text, _ in rows[:DESK_AGENDA_LIMIT]])


@app.route('/api/calendar/display-items')
def calendar_display_items():
    """Management projection includes future selections, never subscription URLs."""
    try:
        settings = load_calendar_settings()
        native_source = not any(row['id'] == NATIVE_CALENDAR_SOURCE for row in settings['sources'])
        now = get_local_now()
        start = now.replace(hour=0, minute=0, second=0, microsecond=0)
        end = start + timedelta(days=366)
        rules = settings.get('calendar_targets', [])
        whole = {source['id'] for source in settings['sources'] if source['display_enabled']}
        sources = sorted(whole | {target['source_id'] for target in rules})
        events = get_calendar_events(start=start, end=end, source_ids=sources, strict=True) if sources else []
        native = {row['id']: row for row in native_event_rows() if row['enabled']}
        native_ids = {event['uid'] for event in events if event['source_id'] == NATIVE_CALENDAR_SOURCE}
        events += [project_event(row, now) for row in native.values()
                   if row['id'] not in native_ids]
        # Saved single occurrences remain editable outside the rolling year catalog.
        for rule in rules:
            if rule['scope'] == 'occurrence' and not any(calendar_target_matches(event, rule) for event in events):
                events += calendar_selected_occurrence(rule, settings, now.tzinfo, strict=True)
        names = {source['id']: source['name'] for source in settings['sources']}
        if native_source:
            names[NATIVE_CALENDAR_SOURCE] = 'WebClock'
        items, found = [], set()
        for event in events:
            rule = display_rule(event, rules)
            rule_zone = now.tzinfo
            if rule is None and event['source_id'] == NATIVE_CALENDAR_SOURCE and native_source:
                row = native.get(event['uid'])
                if row is None:
                    continue
                rule, rule_zone = event_target(row), ZoneInfo(row['timezone'])
            if event['source_id'] not in whole and rule is None:
                continue
            for index, candidate in enumerate(rules):
                if calendar_target_matches(event, candidate):
                    found.add(index)
            window = dict(rule['display_window']) if rule else {'mode': 'day'}
            target = dict(source_id=event['source_id'], uid=event['uid'], scope='occurrence',
                          recurrence_id=event.get('recurrence_id', ''), title=event['text'][:500], display_window=window)
            series = next((value for value in rules if value['scope'] == 'series' and calendar_target_matches(event, value)), None)
            series_target = (dict(source_id=event['source_id'], uid=event['uid'], scope='series', recurrence_id='',
                                  title=event['text'][:500], display_window=dict(series['display_window']) if series else {'mode': 'day'})
                             if event.get('recurring') else None)
            first, last = display_bounds(event, target, rule_zone)
            if window['mode'] == 'absolute':
                target['display_window'] = dict(mode='absolute',
                    start=datetime.fromtimestamp(first / 1000, now.tzinfo).isoformat(timespec='minutes')[:16],
                    end=datetime.fromtimestamp(last / 1000, now.tzinfo).isoformat(timespec='minutes')[:16])
            if rule is None:
                # Whole-source legacy events remain visible on every overlapping day.
                first_day = datetime.fromtimestamp(event['starts_at'] / 1000, now.tzinfo).replace(hour=0, minute=0, second=0, microsecond=0)
                last_day = datetime.fromtimestamp(max(event['starts_at'], event['ends_at'] - 1) / 1000, now.tzinfo).replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=1)
                first, last = int(first_day.timestamp() * 1000), int(last_day.timestamp() * 1000)
            items.append(dict(id=display_item_id(target), target=target, series_target=series_target,
                              source_name=names[event['source_id']], text=event['text'],
                              starts_at=event['starts_at'], ends_at=event['ends_at'], all_day=event['all_day'],
                              recurring=event.get('recurring', False), selection_scope=rule['scope'] if rule else 'source',
                              window_start=first, window_end=last, visible=first <= int(now.timestamp() * 1000) < last,
                              status='ready'))
        def missing_item(rule):
            return dict(id=display_item_id(rule), target=rule, series_target=rule if rule['scope'] == 'series' else None,
                        source_name=names[rule['source_id']], text=rule.get('title') or rule['uid'],
                        starts_at=None, ends_at=None, all_day=False, recurring=rule['scope'] == 'series',
                        selection_scope=rule['scope'], window_start=None, window_end=None, visible=False, status='missing')
        for index, rule in enumerate(rules):
            if index not in found:
                items.append(missing_item(rule))
        expanded = items
        items = [item for item in expanded if item['status'] == 'missing'
                 or item['selection_scope'] != 'series' or item['target']['source_id'] in whole]
        stamp = int(now.timestamp() * 1000)
        for rule in rules:
            if rule['scope'] != 'series' or rule['source_id'] in whole:
                continue
            candidates = [item for item in expanded if item['status'] == 'ready' and item['selection_scope'] == 'series'
                          and calendar_target_matches(item['target'], rule)]
            if not candidates:
                if not any(item['id'] == display_item_id(rule) for item in items):
                    items.append(missing_item(rule))
                continue
            def order(item):
                current = item['starts_at'] <= stamp < max(item['ends_at'], item['starts_at'] + 60000)
                return (0 if current else 1 if item['starts_at'] >= stamp else 2, item['starts_at'])
            item = dict(min(candidates, key=order), id=display_item_id(rule), target=rule, series_target=rule,
                        selection_scope='series')
            first, last = display_bounds(item, rule, now.tzinfo)
            item.update(window_start=first, window_end=last, visible=first <= stamp < last)
            items.append(item)
        items.sort(key=lambda item: (item['starts_at'] is None, item['starts_at'] or 0, item['id']))
        selectors = []
        for item in items:
            for key in ('target', 'series_target'):
                if item[key] is not None:
                    selectors.append(dict(kind='calendar', target={field: value for field, value in item[key].items()
                                                                  if field != 'display_window'}))
        memberships = iter(group_service().item_assignments(group_owner(), selectors))
        for item in items:
            item['assignment'] = next(memberships)
            item['series_assignment'] = next(memberships) if item['series_target'] is not None else None
        response = jsonify(items=items, server_time=now.isoformat(), range_start=start.isoformat(), range_end=end.isoformat())
        response.headers['Cache-Control'] = 'no-store'
        return response
    except AccessError as error:
        return jsonify(error=str(error), code=error.code), error.status
    except (OSError, ValueError, TypeError, KeyError, OverflowError):
        return jsonify(error='Calendar catalog is unavailable; retry later', code='calendar_not_ready'), 503


def memo_visible_until(note, now):
    # Retain only the current display window, never an unseen future occurrence.
    start, end = parse_display_window(note)
    if start:
        now = now.astimezone(note_display_zone(note, now.tzinfo))
        if note.get('display_mode') != 'daily':
            stop = datetime.fromisoformat(end).replace(tzinfo=now.tzinfo)
        else:
            hour, minute = map(int, end.split(':'))
            stop = now.replace(hour=hour, minute=minute, second=0, microsecond=0)
            if stop <= now:
                stop += timedelta(days=1)
    elif note.get('due_date') or note.get('weekdays'):
        stop = now.replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=1)
    else:
        return None
    return int(stop.timestamp() * 1000)


def display_snapshot(now, notes, schedules, calendar, calendar_lookup, *, event_kinds=False, retain=False, desk=False):
    events, upcoming = [], None

    def consider(text, stamp):
        nonlocal upcoming
        if upcoming is None or stamp < upcoming['starts_at']:
            upcoming = dict(text=text[:DESK_TEXT_LIMIT] if desk else text, starts_at=stamp)

    for note in notes:
        try:
            if note_visible(note, now):
                due = note.get('due_date', '')
                events.append({'text': note['text'], 'time': due[11:] if len(due) > 10 else '', 'kind': 'reminder',
                               '_sort': (due + ' 99:99' if len(due) == 10 else due) or '9999'})
                if retain:
                    events[-1].update(audience='paired', visible_until=memo_visible_until(note, now))
                if desk and len(events) == 2 * DESK_AGENDA_LIMIT:
                    events.sort(key=lambda event: event['_sort'])
                    del events[DESK_AGENDA_LIMIT:]
            candidate = next_note_time(note, now)
            if candidate:
                consider(note['text'], int(candidate.timestamp() * 1000))
        except (ValueError, TypeError):
            continue
    smart = next_event(schedules, holiday_service, now.astimezone(TAIPEI), calendar_lookup)
    if smart:
        consider(smart['name'], int(datetime.fromisoformat(smart['datetime']).timestamp() * 1000))
    for event in calendar:
        if not event.get('all_day') and (event.get('starts_at') or 0) > int(now.timestamp() * 1000):
            consider(event['text'], event['starts_at'])
    events = [{'text': event['text'], 'time': event['time'], 'kind': 'calendar',
               '_sort': datetime.fromtimestamp(event['starts_at'] / 1000, now.tzinfo).strftime(
                   '%Y-%m-%d 99:99' if event.get('all_day') else '%Y-%m-%d %H:%M')}
              for event in calendar] + events
    if retain:
        midnight = now.replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=1)
        for display, event in zip(events, calendar):
            display['visible_until'] = event.get('visible_until', int(midnight.timestamp() * 1000))
    events.sort(key=lambda event: event['_sort'])
    if desk:
        del events[DESK_AGENDA_LIMIT:]
    for event in events:
        del event['_sort']
        if not event_kinds:
            del event['kind']
    return dict(events=events, next_event=upcoming, is_holiday=holiday_service.is_holiday(now.date()))


def visible_public_memos():
    """Project only currently visible public text. Never include private IDs, calendars or future items."""
    if getattr(g, 'deployment_mode', None) not in ('self', 'managed'):
        return
    typed = request.headers.get('X-WebClock-Event-Kinds') == '1'
    for owner in public_publishers():
        try:
            rows = load_json(notes_path(owner), [])
        except (ValueError, OSError):
            continue
        if not isinstance(rows, list):
            continue
        now = None
        for row in rows:
            if not isinstance(row, dict) or row.get('audience') != 'public':
                continue
            try:
                note = validate_note(row)
                if now is None:
                    settings = active_settings() if owner == content_owner() else load_display_settings(content_directory(owner) / 'settings.json')
                    now = get_local_now(settings)
                if note_visible(note, now):
                    event = dict(text=note['text'], time=note['due_date'][11:])
                    if typed:
                        event['kind'] = 'reminder'
                    yield event
            except (ValueError, TypeError, OSError):
                continue


def public_memo_events(limit=None):
    events = visible_public_memos()
    return list(events) if limit is None else nsmallest(limit, events, key=lambda event: event['time'])


def display_messages(payload, public, desk):
    # The regular ticker shares the response with the agenda, even when the latter is capped.
    events = payload['events']
    events[:0] = public
    if desk:
        del events[DESK_AGENDA_LIMIT:]
        if sum(len(event['text']) for event in events) > DESK_AGENDA_LIMIT * DESK_TEXT_LIMIT:
            for event in events:
                event['text'] = event['text'][:DESK_TEXT_LIMIT]


@app.route('/api/status')
def status():
    desk = request.args.get('month') == '1'
    if getattr(g, 'deployment_mode', 'self') != 'self':
        payload = dict(events=[], next_event=None)
        display_messages(payload, public_memo_events(DESK_AGENDA_LIMIT if desk else None), desk)
        response = jsonify(server_timestamp=int(time.time() * 1000), **payload)
        response.vary.add('X-WebClock-Event-Kinds')
        return response
    now = get_local_now()
    try:
        calendar_settings = load_calendar_settings()
        show_local = calendar_settings['local_display_enabled']
    except (OSError, ValueError, KeyError):
        show_local = True
        calendar_settings = {'sources': [], 'local_display_enabled': True}
    notes = [note for note in load_notes() if 'targets' not in note] if show_local else []
    payload = display_snapshot(now, notes, read_legacy_schedules(content_directory()),
                               calendar_display_events(now, calendar_settings),
                               display_calendar_lookup,
                               event_kinds=request.headers.get('X-WebClock-Event-Kinds') == '1', desk=desk)
    if request.args.get('week') == '1':
        payload['calendar_week'] = desk_calendar_week(now, calendar_settings)
    if desk:
        payload['calendar_month'] = desk_calendar_month(now, calendar_settings)
    display_messages(payload, public_memo_events(DESK_AGENDA_LIMIT if desk else None), desk)
    settings = dict(active_settings())
    # The 1.6.0 updater compares the whole settings object during health checks.
    for key in ('alarm_flash', 'alarm_vibration'):
        if settings.get(key) == DEFAULT_SETTINGS[key]:
            del settings[key]
    # Calendar I/O may take time; send a fresh timestamp after projection.
    response = jsonify(dict(payload, settings=settings, server_timestamp=int(get_local_now().timestamp() * 1000)))
    response.vary.add('X-WebClock-Event-Kinds')
    return response


@app.route('/api/time')
def public_time():
    if request.args.get('memos') == '1':
        response = jsonify(server_timestamp=int(time.time() * 1000), public_memos=public_memo_events())
        response.vary.add('X-WebClock-Event-Kinds')
        return response
    return jsonify(server_timestamp=int(time.time() * 1000))


@app.route('/api/health')
def health():
    mode = getattr(g, 'deployment_mode', 'recovery')
    if mode == 'recovery':
        return jsonify(status='recovery_required'), 503
    return jsonify(status='ok', version=__version__, auth_schema=1, deployment_mode=mode,
                   device_schema=2, managed_device_schema=3,
                   managed_devices_ready=True, mobile_api_version=1)


@app.route('/api/management/language', methods=['POST'])
def management_language():
    data = request.get_json()
    if (not isinstance(data, dict) or set(data) != {'language'}
            or not isinstance(data['language'], str) or data['language'] not in SUPPORTED_LANGUAGES):
        return jsonify(error='invalid_language'), 400
    session['management_language'] = data['language']
    return jsonify(language=data['language'])


def owner_display_defaults():
    settings = dict(active_settings())
    settings.pop('default_alarm_sound', None)
    return dict(settings, night=dict(DEFAULT_NIGHT, **settings.get('night', {})))


def group_service(read_only=False):
    identity = auth_service()
    if not read_only and request.method not in ('GET', 'HEAD', 'OPTIONS'):
        identity.ensure_initialized()
    return DeviceAccessService(
        Path(SETTINGS_FILE).parent / 'device-access.json',
        identity.invite_secret(), validate_settings,
        owner_display_defaults,
        group_content_catalog, scope_started=lambda: identity.state().get('scope_changed_at', 0) / 1000,
        auth_state=identity.state, on_remove=app.extensions.get('webclock_forget_training'))


def group_content_catalog():
    calendar = load_calendar_settings()
    notes = [note for note in load_notes() if 'targets' not in note]
    schedules = read_schedules(content_directory())
    return {
        'calendar_source_ids': [source['id'] for source in get_calendar_sources()],
        'manual_note_ids': [note['id'] for note in notes],
        'schedules': schedules,
        'default_content': {
            'calendar_source_ids': [source['id'] for source in calendar['sources'] if source['display_enabled']],
            'manual_note_ids': [note['id'] for note in notes] if calendar['local_display_enabled'] else [],
            'schedule_ids': [row['id'] for row in read_legacy_schedules(content_directory())],
            **({'calendar_targets': [{key: value for key, value in target.items() if key != 'display_window'}
                                     for target in calendar['calendar_targets']]} if calendar.get('calendar_targets') else {}),
        },
    }


def group_owner():
    if request.method not in ('GET', 'HEAD', 'OPTIONS'):
        auth_service().ensure_initialized()
    return getattr(g, 'owner_id', None) or auth_service().owner_id()


def group_ui_catalog():
    sources = get_calendar_sources()
    source_ids = {row['id'] for row in sources}
    return dict(calendar_sources=[{'id': row['id'], 'name': row['name']} for row in sources],
                manual_notes=[{'id': row['id'], 'text': row['text']} for row in load_notes()
                              if 'targets' not in row],
                schedules=[{'id': row['id'], 'name': row['name']} for row in read_schedules(content_directory())
                           if calendar_link_available(row.get('calendar_link'), source_ids)],
                defaults=owner_display_defaults())


def device_service():
    return DeviceService(Path(SETTINGS_FILE).parent / 'devices.json')


def managed_content(identity):
    """Resolve references on the server; a deleted dependency grants no fallback."""
    with storage_lock:
        group = group_service().get_group(identity['owner_id'], identity['group_id'], identity['device_id'])
        content = group['content']
        all_notes = load_notes()
        manual_ids = set(content['manual_note_ids'])
        notes = []
        for row in all_notes:
            if row.get('targets'):
                targets = validate_note(row)['targets']
                if (row.get('audience') == 'paired' or identity['group_id'] in targets['group_ids']
                        or identity['device_id'] in targets['device_ids']):
                    notes.append(row)
            elif row['id'] in manual_ids:
                notes.append(row)
        calendar_settings = load_calendar_settings()
        source_rows = get_calendar_sources()
        sources = {row['id'] for row in source_rows}
        schedules = []
        for row in read_schedules(content_directory()):
            targets = row.get('targets')
            if targets:
                if identity['group_id'] not in targets['group_ids'] and identity['device_id'] not in targets['device_ids']:
                    continue
            elif row['id'] not in content['schedule_ids']:
                continue
            if not calendar_link_available(row.get('calendar_link'), sources):
                continue
            schedules.append(row)
        needed = set(content['calendar_source_ids']) | {
            target['source_id'] for target in content.get('calendar_targets', [])} | {
            source for row in schedules for source in (row.get('calendar_link') or {}).get('source_ids', [])}
        # This server-only digest detects deletion/replacement during calendar I/O.
        dependencies = [[row for row in source_rows if row['id'] in needed],
                        [note for note in all_notes if 'targets' not in note] if 'local' in needed else []]
        device_id = identity['device_id']
        native = [row for row in native_event_rows(identity['owner_id'], display_device_id=device_id)
                  if NATIVE_CALENDAR_SOURCE in needed
                  or (device_id is not None and voice_event_target(row) == device_id)]
        if native or NATIVE_CALENDAR_SOURCE in needed:
            dependencies.append(native)
        rules = [target for target in calendar_settings.get('calendar_targets', []) if target['source_id'] in needed]
        # Management display rules/timezone can change while calendar I/O is running.
        if rules:
            dependencies += [rules, active_settings().get('timezone_offset', 8)]
        source_revision = revision(dependencies)
        return group, notes, schedules, source_revision


def managed_calendar_events(start, end, source_ids, *, device_id=None):
    # Linked local reminders keep the scheduler's Asia/Taipei semantics even if
    # a group's display timezone differs. Display selection is independent.
    external = [value for value in source_ids if value != 'local']
    events = display_calendar_lookup(start, end, external, device_id=device_id) if external else []
    if 'local' in source_ids:
        events += local_calendar_events(start, end, zone=TAIPEI)
    return events


def managed_response(identity, group, notes, schedules, source_revision, payload):
    current_group, current_notes, current_schedules, current_sources = managed_content(identity)
    if (group['effective_settings'] != current_group['effective_settings']
            or group['content'] != current_group['content'] or notes != current_notes
            or schedules != current_schedules or source_revision != current_sources):
        raise AccessError('Display scope changed during request', 409, 'display_scope_changed')
    scope = identity['identity_revision']
    payload.update(schema_version=3, identity=identity,
                   config_revision=revision([scope, group['effective_settings']]),
                   schedule_revision=revision([scope, group['content'], notes, schedules, source_revision]),
                   holiday_revision=revision(holiday_service.export()))
    if request.headers.get('X-WebClock-Retention') == '1' and getattr(g, 'retention_row', None):
        payload['retention_revision'] = retention.snapshot(auth_service().state(), g.retention_row)['revision']
    # Exclude only time and lease from ETag; visible events still change it.
    digest = revision(payload)
    stamp = int(time.time() * 1000)
    payload.update(server_timestamp=stamp, lease={'issued_at': stamp, 'expires_at': stamp + 300000})
    response = conditional(payload, digest)
    response.headers['X-WebClock-Server-Timestamp'] = str(stamp)
    response.headers['X-WebClock-Lease-Expires-At'] = str(stamp + 300000)
    response.headers['X-WebClock-Identity-Revision'] = scope
    response.headers['Vary'] = 'Cookie, Authorization, X-WebClock-Retention'
    return response


def managed_display(identity):
    group, notes, schedules, source_revision = managed_content(identity)
    settings = group['effective_settings']
    now = get_local_now(settings)
    calendar_settings = load_calendar_settings()
    device_id = identity['device_id']
    calendar = calendar_display_events(now, calendar_settings,
                                       group['content']['calendar_source_ids'],
                                       group['content'].get('calendar_targets', []),
                                       group['content'].get('calendar_exclusions', []), device_id=device_id)
    retain = request.headers.get('X-WebClock-Retention') == '1'
    desk = request.args.get('month') == '1'
    payload = display_snapshot(now, notes, schedules, calendar, partial(managed_calendar_events, device_id=device_id),
                               event_kinds=retain or request.headers.get('X-WebClock-Event-Kinds') == '1', retain=retain, desk=desk)
    if request.args.get('week') == '1':
        payload['calendar_week'] = desk_calendar_week(now, calendar_settings, group['content'], device_id=device_id)
    public = public_memo_events(DESK_AGENDA_LIMIT + 1 if desk else None)
    if desk:
        content = group['content']
        payload['calendar_month'] = desk_calendar_month(now, calendar_settings, content, device_id=device_id)
        view = request.args.get('agenda', type=int)
        offset = request.args.get('offset', 0, type=int)
        if (g.device_bearer_authenticated and request.is_secure and view in (1, 2, 3)
                and offset >= 0 and offset % DESK_AGENDA_LIMIT == 0):
            desk_now = now.astimezone(TAIPEI)  # Same day boundary as the RLCD month grid.
            agenda_events = calendar_display_events(
                desk_now, calendar_settings, content['calendar_source_ids'], content.get('calendar_targets', []),
                content.get('calendar_exclusions', []), range_days=DESK_AGENDA_DAYS,
                preview=True, device_id=device_id) if view & 2 else []
            payload['agenda'] = desk_agenda(desk_now, notes, public, agenda_events, view)
    display_messages(payload, public, desk)
    payload['settings'] = settings
    response = managed_response(identity, group, notes, schedules, source_revision, payload)
    response.vary.add('X-WebClock-Event-Kinds')
    return response


def save_device_reminder(device_id, text, display_date):
    note = validate_note(dict(text=text, due_date=display_date,
                              targets=dict(group_ids=[], device_ids=[device_id])))
    return save_note(note['text'], note['due_date'], targets=note['targets'], deduplicate=True)


def memo_list_revision():
    # Include the deletion watermark so replaying a removed broadcast cannot recreate it.
    return revision([content_owner(), load_json(note_sequence_path(), 0), load_notes()])


def save_mobile_memo(body, now):
    audience = body.get('audience')
    fields = {'text', 'display_date', 'audience'}
    if audience == 'selected':
        fields.add('targets')
    if audience not in ('selected', 'paired', 'public') or set(body) != fields:
        raise ValueError('Expected an explicit memo audience')
    if audience == 'public' and not can_publish_memos():
        raise AccessError('Only administrators can publish public memos', 403, 'permission_denied')
    targets = None
    if audience == 'selected':
        targets = validate_targets(body['targets'], 'reminder')
        if not any(targets.values()):
            raise ValueError('Select at least one device or group')
        access = group_service(read_only=True)
        owner = content_owner()
        for group_id in targets['group_ids']:
            if not access.get_group(owner, group_id)['enabled']:
                raise ValueError('Group is disabled')
        targets['device_ids'] = [device_id for device_id in targets['device_ids']
                                 if access.management_identity(owner, device_id)['group_id'] not in targets['group_ids']]
    # One shared deadline even when recipients use different display timezones.
    today = now.date()
    note = validate_note(dict(text=body['text'], due_date=today.isoformat()))
    return save_note(note['text'], note['due_date'], display_start=today.isoformat() + 'T00:00',
                     display_end=(today + timedelta(days=1)).isoformat() + 'T00:00',
                     display_offset_minutes=int(now.utcoffset().total_seconds() / 60),
                     audience=None if audience == 'selected' else audience, targets=targets, deduplicate=True)


def other_clock_names(device):
    ids = group_service(read_only=True).device_ids(device['owner_id']) - {device['device_id']}
    return [row['name'] for row in device_service().list() if row['id'] in ids and row.get('name')] if ids else []


def execute_voice_item(action, arguments, transcript, device, turn_id, now, language):
    with storage_lock:
        owner = device['owner_id']
        if owner != content_owner() or not auth_service().owner_active(owner):
            raise voice_items.VoiceItemError('target_unavailable')
        access = group_service(read_only=True)
        try:
            source = access.management_identity(owner, device['device_id'])
        except AccessError as error:
            raise voice_items.VoiceItemError('target_unavailable') from error
        if source['identity_revision'] != device['identity_revision']:
            raise voice_items.VoiceItemError('target_unavailable')
        calendar_available = (action != 'calendar.create' or not any(row['id'] == NATIVE_CALENDAR_SOURCE
                              for row in load_calendar_settings()['sources']))
        return voice_items.execute_item(action, arguments, transcript, device, turn_id, now, language,
            directory=content_directory(owner), access=access, holidays=holiday_service,
            save_reminder=save_device_reminder, calendar_available=calendar_available)


def managed_alarms(identity):
    group, notes, schedules, source_revision = managed_content(identity)
    calendar_lookup = partial(managed_calendar_events, device_id=identity['device_id'])
    state = auth_service().state()
    item = state.get('mode_policy', {}).get('device:' + identity['device_id'], {})
    payload = browser_alarm_payload(schedules, holiday_service, datetime.now(TAIPEI), calendar_lookup,
                                    not_before=max(state.get('scope_changed_at', 0), item.get('changed_at', 0)))
    return managed_response(identity, group, notes, schedules, source_revision, payload)


def desk_workday_dates(schedule, today):
    """Keep the managed wire format compatible with date-only desk firmware."""
    # Weekly boundaries keep the revision stable between polls. Include yesterday
    # for catch-up and extend far beyond the five-minute lease across midnight.
    monday = today - timedelta(days=today.weekday())
    dates = []
    for offset in range(-1, 35):
        day = monday + timedelta(days=offset)
        if matches_date(schedule, holiday_service, day):
            dates.append(day.isoformat())
    return dates


def managed_alarm_snapshot(identity, *, schedule_revisions=None):
    _, _, rows, _ = managed_content(identity)
    schedules, unsupported = [], []
    today = datetime.now(TAIPEI).date()
    bytes_left = 128 * 1024  # Device HTTP buffer also carries revisions, receipts and unsupported IDs.
    fields = ('id', 'name', 'time', 'rule', 'enabled', 'skipped_occurrences', 'browser_sound', 'browser_volume')
    candidates = []
    for row in rows:
        if schedule_revisions is not None:
            schedule_revisions[row['id']] = revision(row)
        if (row.get('calendar_link') or row.get('custom_sound')
                or set(row['rule']) - {'weekdays', 'dates'}):
            unsupported.append(row['id'])
            continue
        item = {key: row[key] for key in fields}
        if row['skip_holidays']:
            dates = desk_workday_dates(row, today)
            if dates:
                item['rule'] = {'dates': dates}
            else:
                # Empty rule means daily, and empty date arrays are invalid.
                item['enabled'] = False
        item['ring_duration_minutes'] = row.get('ring_duration_minutes', DEFAULT_RING_DURATION_MINUTES)
        candidates.append(item)
    # An empty workday window must not displace an alarm that can ring.
    for item in sorted(candidates, key=lambda item: (not item['enabled'], item['id'])):
        size = len(json.dumps(item, ensure_ascii=True)) + 1
        if len(schedules) >= 64 or size > bytes_left:
            unsupported.append(item['id'])
            continue
        schedules.append(item)
        bytes_left -= size
    schedules.sort(key=lambda row: row['id'])
    unsupported.sort()
    state = auth_service().state()
    scope = [identity[key] for key in ('owner_id', 'device_id', 'group_id',
                                      'credential_generation', 'assignment_revision')]
    item = state.get('mode_policy', {}).get('device:' + identity['device_id'], {})
    version = revision([scope, state['generation'], state.get('scope_changed_at', 0),
                        item.get('revision'), schedules, unsupported])
    stamp = int(time.time() * 1000)
    return dict(revision=version, schedules=schedules, timezone='Asia/Taipei',
                unsupported_schedule_ids=unsupported, server_timestamp=stamp,
                lease={'issued_at': stamp, 'expires_at': stamp + 300000})


def managed_ringtone(identity, key):
    _, _, schedules, _ = managed_content(identity)
    return assigned_audio(content_directory(), schedules, key)


register_api(app, lambda: content_directory(), holiday_service, template_context,
             calendar_events=lambda **query: get_calendar_events(**query),
             calendar_sources=lambda: get_calendar_sources(), device_access=group_service, owner_id=group_owner,
             scope_started=lambda: auth_service().state().get('scope_changed_at', 0))
app.register_blueprint(groups_api(group_service, group_owner, group_ui_catalog, lambda: device_service().list()))
app.register_blueprint(managed_device_api(group_service, device_service, auth_service, managed_display, managed_alarms,
                                          ringtone_provider=managed_ringtone,
                                          display_revision_provider=display_asset_revision,
                                          alarm_snapshot_provider=managed_alarm_snapshot))

from webclock.api.mode import register_mode
app.extensions['webclock_mode_access'] = lambda: group_service(read_only=True)
register_mode(app, auth_service, lambda: ROOT, lambda: NOTES_FILE, content_directory, template_context,
              lambda: calendar_feed_cache.clear(), legacy_calendar=lambda: ICAL_URL)

from webclock.api.updates import register_updates
register_updates(app, auth_service, template_context)

from webclock.api.security import register_security
register_security(app, auth_service, template_context, device_service, group_service, lambda: NOTES_FILE)

from webclock.api.control import register_control
register_control(app, content_directory, auth_service, group_service, group_owner,
                 template_context, get_calendar_sources, lambda **query: get_calendar_events(**query), holiday_service,
                 credential_directory=lambda: Path(SETTINGS_FILE).parent)

from webclock.api.mobile import register_mobile
register_mobile(app, group_service, device_service, managed_alarm_snapshot, save_device_reminder, get_local_now,
                can_publish_memos, memo_list_revision, save_mobile_memo)


def validate_backup_content(files):
    if 'calendar.json' not in files:
        raise ValueError('Missing portable calendar settings')
    access = files.get('device-access.json', {})
    for name, data in files.items():
        if name.rsplit('/', 1)[-1] == 'manual_notes.json':
            if not isinstance(data, list) or len(data) > 1000:
                raise ValueError('Invalid reminders')
            # Retired announcement records are ignored on read. Accept them in
            # historical backups without validating or restoring their targets.
            rows = [row for row in data
                    if not (isinstance(row, dict) and ('announcement_targets' in row or 'expires_at' in row))]
            notes = [validate_note(row) for row in rows]
            ids = [row.get('id') for row in notes]
            if any(type(value) is not int or value < 1 for value in ids) or len(set(ids)) != len(ids):
                raise ValueError('Invalid reminder IDs')
            owner = name.split('/')[1] if name.startswith('owners/') else files['auth.json']['data_owner_id']
            for note in notes:
                for key, collection in (('group_ids', 'groups'), ('device_ids', 'devices')):
                    for target in note.get('targets', {}).get(key, []):
                        row = access.get(collection, {}).get(target)
                        if row and row['owner_id'] != owner:
                            raise ValueError('Reminder target belongs to another account')
        elif name.rsplit('/', 1)[-1] == 'calendar.json':
            if not isinstance(data, dict):
                raise ValueError('Invalid calendar settings')
            if 'sources' not in data:
                if set(data) != {'url'}:
                    raise ValueError('Invalid legacy calendar settings')
                normalize_calendar_url(data['url'])
                continue
            if (set(data) - {'sources', 'local_display_enabled', 'calendar_targets'}
                    or type(data.get('local_display_enabled', True)) is not bool):
                raise ValueError('Invalid calendar settings')
            sources = validate_calendar_sources(data['sources'])
            validate_display_targets(data.get('calendar_targets', []),
                                     {row['id'] for row in sources} | {NATIVE_CALENDAR_SOURCE})
            prefix = name[:-len('calendar.json')]
            if (any(row['id'] == NATIVE_CALENDAR_SOURCE for row in sources)
                    and any(files.get(prefix + filename) for filename in (EVENTS_FILENAME, VOICE_EVENTS_FILENAME))):
                raise ValueError('Calendar source conflicts with native events')


def refresh_restored_state():
    _auth_services.clear()
    calendar_feed_cache.clear()
    display_settings.clear()
    display_settings.update(load_display_settings(Path(SETTINGS_FILE)))
    g.owner_id = None
    g.deployment_mode = auth_service().mode()
    g.auth_generation = auth_service().state()['generation']
    app.secret_key = auth_service().session_secret()


from webclock.api.backup import register_backup
register_backup(app, auth_service, lambda: NOTES_FILE, lambda: {'url': ICAL_URL},
                validate_backup_content, refresh_restored_state, lambda: DEFAULT_SETTINGS)
register_diagnostics(app, diagnostics, auth_service, template_context)
register_voice(app, auth_service, template_context, upload_window, content_directory,
               lambda: Path(SETTINGS_FILE).parent / voice_providers.FILENAME,
               groups=lambda: group_service(read_only=True), item_execute=execute_voice_item, other_names=other_clock_names)


def collect_api_history():
    notes = Path(NOTES_FILE).resolve()
    for name in ('api-usage.sqlite3', 'api-operations.sqlite3'):
        database = STATE_DIR / name
        files = ((STATE_DIR / (name + suffix)).resolve() for suffix in ('', '-journal', '-wal', '-shm'))
        if not any(notes == path or notes in path.parents or path in notes.parents for path in files):
            return diagnostics.collect(database)
    raise RuntimeError('Could not choose an API history path separate from NOTES_FILE.')


def pairing_application(environ, start_response):
    path = environ['PATH_INFO']
    method = environ['REQUEST_METHOD']
    if (path.startswith(('/api/v2/device/', '/api/v1/mobile/'))
            or (method == 'GET' and path in ('/api/csrf', '/api/health', '/api/v1/groups'))
            or (method == 'POST' and path in ('/login', '/api/v1/groups'))
            or (method in ('GET', 'POST', 'DELETE') and path == '/api/v1/devices/pairing-code')
            or (method in ('POST', 'DELETE') and re.fullmatch(r'/api/v1/groups/[a-f0-9]{32}/invite', path))):
        return app(environ, start_response)
    return Response(status=404)(environ, start_response)


class HTTPSRequestHandler(DiagnosticsRequestHandler):
    handshake_timeout = 8

    def handle(self):
        timeout = self.connection.gettimeout()
        try:
            self.connection.settimeout(self.handshake_timeout)
            self.connection.do_handshake()
        except TimeoutError:
            self.log_error('TLS handshake timed out')
            return
        except OSError:
            return
        self.connection.settimeout(timeout)
        super().handle()


class PairingRequestHandler(DiagnosticsRequestHandler):
    timeout = 8


def threaded_listener(host, port, application, cert, key, handler):
    from werkzeug.serving import make_server

    server = make_server(host, port, application, threaded=True, ssl_context=(cert, key) if cert else None,
                         request_handler=handler)
    # TLS waits in each request thread, never in the listener's accept().
    if cert:
        server.socket.do_handshake_on_connect = False
    return server


@contextmanager
def pairing_listener(host, port, cert, key, application=pairing_application):
    if port is None:
        yield
        return
    stop = Event()

    def serve():
        deadline = time.monotonic() + 30
        while not stop.is_set():
            try:
                server = threaded_listener(host, port, application, cert, key, PairingRequestHandler)
            except SystemExit as error:
                # Werkzeug exits on bind failures, including a LAN address that is still coming up at boot.
                if time.monotonic() < deadline and not stop.wait(3):
                    continue
                if not stop.is_set():
                    app.logger.error('Cannot bind pairing HTTPS on %s:%s: %s', host, port, error)
                return
            except (OSError, ValueError) as error:
                app.logger.error('Cannot start pairing HTTPS on %s:%s: %s', host, port, error)
                return
            with server:
                server.timeout = .5
                while not stop.is_set():
                    server.handle_request()
            return

    worker = Thread(target=serve, daemon=True, name='webclock-secondary-listener')
    worker.start()
    try:
        yield
    finally:
        stop.set()
        worker.join()


def main():
    port = int(os.getenv('PORT', 5000))
    host = os.getenv('HOST', '0.0.0.0')
    cert = os.getenv('WEBCLOCK_TLS_CERT')
    key = os.getenv('WEBCLOCK_TLS_KEY')
    if bool(cert) != bool(key):
        raise ValueError('Set both WEBCLOCK_TLS_CERT and WEBCLOCK_TLS_KEY for HTTPS.')
    pairing_port = os.getenv('WEBCLOCK_PAIRING_PORT')
    pairing_cert = os.getenv('WEBCLOCK_PAIRING_CERT')
    pairing_key = os.getenv('WEBCLOCK_PAIRING_KEY')
    pairing_host = os.getenv('WEBCLOCK_PAIRING_HOST')
    if any((pairing_port, pairing_cert, pairing_key, pairing_host)):
        try:
            if not all((pairing_port, pairing_cert, pairing_key, pairing_host)):
                raise ValueError()
            pairing_port = int(pairing_port)
            if not 1 <= pairing_port <= 65535 or pairing_port == port:
                raise ValueError()
        except ValueError:
            app.logger.error('Set WEBCLOCK_PAIRING_HOST, a separate WEBCLOCK_PAIRING_PORT and both pairing TLS files.')
            pairing_port = None
    else:
        pairing_port = None
    management_port = os.getenv('WEBCLOCK_MANAGEMENT_HTTP_PORT')
    if management_port:
        management_port = int(management_port)
        if not cert or not 1 <= management_port <= 65535 or management_port in (port, pairing_port):
            raise ValueError('HTTP management requires a separate port and a primary HTTPS listener.')
    with (collect_api_history(), pairing_listener(pairing_host, pairing_port, pairing_cert, pairing_key),
          pairing_listener(host, management_port, None, None, application=app)):
        if cert:
            with threaded_listener(host, port, app, cert, key, HTTPSRequestHandler) as server:
                server.log_startup()
                server.serve_forever()
        else:
            app.run(host=host, port=port, ssl_context=None, use_reloader=False,
                    request_handler=DiagnosticsRequestHandler)
