"""Update an existing Linux/systemd installation without replacing its data."""
import fcntl
import argparse
import ast
from contextlib import contextmanager
from functools import partial
from http.client import HTTPConnection
from http.cookiejar import CookieJar
import json
import math
import os
from pathlib import Path
import pwd
import re
import shutil
import signal
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.request
from urllib.error import HTTPError
from urllib.parse import urlsplit, urlunsplit

try:
    from scripts import release_versions
except ImportError:
    try:
        import release_versions
    except ImportError:
        import os as _os
        import pwd as _pwd
        import subprocess as _subprocess
        import types as _types
        _project = Path(__file__).resolve().parent.parent
        _loaded = False
        if (_project / '.git').exists():
            _owner = _pwd.getpwuid((_project / '.git').stat().st_uid).pw_name
            _git = (['runuser', '-u', _owner, '--'] if _os.geteuid() == 0 and _owner != 'root' else []) + ['git']
            for _ref in ('@{upstream}^{commit}', 'HEAD'):
                try:
                    _source = _subprocess.run(_git + ['show', _ref + ':scripts/release_versions.py'],
                                              cwd=_project, check=True, text=True,
                                              stdout=_subprocess.PIPE, stderr=_subprocess.PIPE).stdout
                    _mod = _types.ModuleType('release_versions')
                    exec(compile(_source, str(_project / 'scripts/release_versions.py'), 'exec'), _mod.__dict__)
                    sys.modules['release_versions'] = _mod
                    if 'scripts' in sys.modules:
                        _scripts_mod = sys.modules['scripts']
                    else:
                        try:
                            import scripts as _scripts_mod
                        except ImportError:
                            _scripts_mod = _types.ModuleType('scripts')
                            _scripts_mod.__path__ = [str(_project / 'scripts')]
                            sys.modules['scripts'] = _scripts_mod
                    sys.modules['scripts.release_versions'] = _mod
                    setattr(_scripts_mod, 'release_versions', _mod)
                    release_versions = _mod
                    _loaded = True
                    break
                except (OSError, _subprocess.CalledProcessError):
                    continue
        if not _loaded:
            raise


def run(args, cwd=None, env=None):
    if args in (['systemctl', 'start', 'webclock'], ['systemctl', 'stop', 'webclock']) and os.geteuid() != 0:
        args = ['sudo', '-n', '/usr/bin/systemctl', *args[1:]]
    return subprocess.run(args, cwd=cwd, env=env, check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout.strip()


def check_git_version_upgrade(git, project, old_head, target, old_files, target_files, *, allow_equal=True):
    """Refuse updates that lower VERSION or return to a pre-VERSION commit."""
    has_old = 'VERSION' in old_files
    has_new = 'VERSION' in target_files
    if has_old and not has_new:
        raise RuntimeError('Target commit is missing VERSION; refusing downgrade.')
    if not (has_old and has_new):
        return
    old_version = run(git + ['show', old_head + ':VERSION'], cwd=project).strip()
    new_version = run(git + ['show', target + ':VERSION'], cwd=project).strip()
    old_prec = release_versions.parse_version(old_version)
    new_prec = release_versions.parse_version(new_version)
    if new_prec < old_prec or (not allow_equal and new_prec <= old_prec):
        raise RuntimeError(f'Downgrades are unsupported ({old_version} -> {new_version}).')


def update_target(project, git, channel=None, expected_version=None, *, upstream=False):
    """Use official GitHub releases by default, or the configured Git upstream when explicitly requested."""
    if upstream:
        if channel is not None or expected_version is not None:
            raise RuntimeError('--upstream cannot be combined with --channel or expected_version.')
        try:
            run(git + ['rev-parse', '--abbrev-ref', '--symbolic-full-name', '@{upstream}'], cwd=project)
        except subprocess.CalledProcessError as error:
            raise RuntimeError(
                'No Git upstream tracking branch is configured; configure one or update from official releases.'
            ) from error
        run(git + ['fetch'], cwd=project)
        return run(git + ['rev-parse', '--verify', '@{upstream}^{commit}'], cwd=project)
    if channel is None:
        try:
            channel = run(git + ['config', '--get', 'webclock.releaseChannel'], cwd=project)
        except subprocess.CalledProcessError as error:
            if error.returncode != 1:
                raise
            channel = ''
        if not channel:
            channel = 'stable'
    if channel not in ('stable', 'beta'):
        raise RuntimeError('Unknown WebClock release channel; nothing updated.')
    try:
        current = (project / 'VERSION').read_text().strip()
    except FileNotFoundError:
        # Checkouts from before the first numbered release can migrate to stable.
        current = '0.0.0'
    if expected_version is not None:
        if release_versions.release_version(expected_version) <= release_versions.parse_version(current):
            raise RuntimeError(f'Downgrades are unsupported ({current} -> {expected_version}).')
    release = release_versions.discover_release(channel, current)
    if not release['update_available']:
        return None
    if expected_version is not None and release['latest_version'] != expected_version:
        raise RuntimeError('Available release changed; check for updates again.')
    tag = release['tag_name']
    run(git + ['fetch', 'https://github.com/kcayut/webclock.git', 'tag', tag], cwd=project)
    target = run(git + ['rev-parse', 'refs/tags/' + tag + '^{commit}'], cwd=project)
    if run(git + ['show', target + ':VERSION'], cwd=project) != tag[1:]:
        raise RuntimeError('Release tag and product version differ; nothing updated.')
    print('Selected official release: ' + tag, flush=True)
    return target


def service_property(name):
    return run(['systemctl', 'show', 'webclock', '--property=' + name, '--value'])


def service_url(project):
    if Path(service_property('WorkingDirectory')).resolve() != project:
        raise RuntimeError('Service WorkingDirectory does not match this folder; nothing updated.')
    pid = int(service_property('MainPID'))
    if pid <= 0:
        raise RuntimeError('Start the existing service before updating so its settings can be preserved.')
    proc = Path('/proc') / str(pid)
    if (proc / 'cwd').resolve() != project:
        raise RuntimeError('Running service uses a different folder.')
    args = (proc / 'cmdline').read_bytes().decode().rstrip('\0').split('\0')
    if (Path(args[0]).parent != project / 'venv' / 'bin'
            or not any((project / arg).resolve() == project / 'app.py' for arg in args[1:])):
        raise RuntimeError('Expected the existing project-local venv and app.py service.')
    defaults = service_configuration(project)
    tls = bool(defaults.get('WEBCLOCK_TLS_CERT'))
    if tls != bool(defaults.get('WEBCLOCK_TLS_KEY')):
        raise RuntimeError('Both WEBCLOCK_TLS_CERT and WEBCLOCK_TLS_KEY are required; nothing updated.')
    port = int(defaults.get('PORT', 5000))
    if not 1 <= port <= 65535:
        raise RuntimeError('Invalid existing service port.')
    host = defaults.get('HOST', '0.0.0.0')
    host = {'0.0.0.0': '127.0.0.1', '::': '::1'}.get(host, host)
    if ':' in host:
        host = '[' + host + ']'
    owner = proc.stat()
    return '{}://{}:{}'.format('https' if tls else 'http', host, port), owner.st_uid, owner.st_gid


def service_configuration(project):
    """Read only relevant settings, with the running service environment taking precedence."""
    keys = ('HOST', 'PORT', 'WEBCLOCK_STATE_DIR', 'NOTES_FILE', 'DEVICE_API_TOKEN',
            'WEBCLOCK_TLS_CERT', 'WEBCLOCK_TLS_KEY', 'WEBCLOCK_UPDATE_HOST', 'WEBCLOCK_UPDATE_CA',
            'WEBCLOCK_MANAGEMENT_HTTP_PORT', 'WEBCLOCK_PAIRING_PORT', 'WEBCLOCK_PAIRING_HOST',
            'WEBCLOCK_PAIRING_CERT', 'WEBCLOCK_PAIRING_KEY', 'WEBCLOCK_PAIRING_CA', 'WEBCLOCK_LAN_HTTP',
            'WEBCLOCK_ALLOW_HTTP')
    pid = int(service_property('MainPID'))
    environment = dict(entry.split('=', 1) for entry in
                       (Path('/proc') / str(pid) / 'environ').read_bytes().decode().split('\0') if '=' in entry)
    return json.loads(run([str(project / 'venv/bin/python3'), '-c',
        'import json, os; from dotenv import load_dotenv; load_dotenv(".env"); '
        'print(json.dumps({k:os.environ[k] for k in ' + repr(keys) + ' if k in os.environ}))'],
        cwd=project, env=environment))


class LocalHTTPSConnection(HTTPConnection):
    """Connect to the service interface while verifying its certificate name."""
    default_port = 443

    def __init__(self, *args, context, server_name, **kwargs):
        super().__init__(*args, **kwargs)
        self.context, self.server_name = context, server_name

    def connect(self):
        super().connect()
        self.sock = self.context.wrap_socket(self.sock, server_hostname=self.server_name or self.host)


class LocalHTTPSHandler(urllib.request.HTTPSHandler, urllib.request.HTTPRedirectHandler):
    def __init__(self, context, server_name):
        super().__init__(context=context)
        self.connection = partial(LocalHTTPSConnection, context=context, server_name=server_name)

    def https_open(self, request):
        return self.do_open(self.connection, request)

    def redirect_request(self, request, response, code, message, headers, new_url):
        raise RuntimeError('Local service health checks must not redirect.')


def update_tls_handler(project, configuration):
    if not configuration.get('WEBCLOCK_TLS_CERT'):
        return None
    ca = configuration.get('WEBCLOCK_UPDATE_CA')
    context = ssl.create_default_context(cafile=str(project / ca) if ca else None)
    context.set_alpn_protocols(['http/1.1'])
    return LocalHTTPSHandler(context, configuration.get('WEBCLOCK_UPDATE_HOST'))


def http_json(url, data=None, headers=None, tls_handler=None):
    body = None if data is None else json.dumps(data).encode()
    headers = {'Content-Type': 'application/json', **(headers or {})}
    handlers = [urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(CookieJar())]
    if tls_handler is not None:
        handlers.append(tls_handler)
    opener = urllib.request.build_opener(*handlers)
    if data is not None:
        parsed = urlsplit(url)
        csrf_url = urlunsplit((parsed.scheme, parsed.netloc, '/api/csrf', '', ''))
        try:
            with opener.open(csrf_url, timeout=15) as response:
                headers['X-CSRF-Token'] = json.load(response)['csrf_token']
        except HTTPError as error:
            # Old servers have no CSRF endpoint; other failures must not downgrade.
            if error.code != 404:
                raise
            error.close()
    request = urllib.request.Request(url, data=body, headers=headers)
    with opener.open(request, timeout=15) as response:
        return json.load(response)


SETTINGS_DEFAULTS = {
    'mode': 'normal', 'brightness': 100, 'timezone_offset': 8, 'time_format': '24h',
    'show_seconds': False, 'show_date': True, 'date_format': 'm/d', 'show_weekday': True,
    'message_duration': 5, 'message_transition': 'fade', 'clock_style': 'classic',
    'clock_theme': 'auto', 'alarm_flash': 'pulse', 'alarm_vibration': False,
}
CLOCK_STYLES = ('classic', 'flip', 'segment')
RETIRED_CLOCK_STYLES = ('glass', 'orbit', 'paper')
CLOCK_THEMES = ('auto', 'dark', 'light')


def migrated_settings(settings):
    """Return the current settings schema, preserving every stored legal value."""
    if not isinstance(settings, dict):
        raise RuntimeError('Invalid display settings')
    if 'clock_style' in settings and settings['clock_style'] not in CLOCK_STYLES + RETIRED_CLOCK_STYLES:
        raise RuntimeError('Invalid clock style')
    if 'clock_theme' in settings and settings['clock_theme'] not in CLOCK_THEMES:
        raise RuntimeError('Invalid clock theme')
    if (settings.get('alarm_flash', 'pulse') not in ('pulse', 'steady', 'off')
            or type(settings.get('alarm_vibration', False)) is not bool):
        raise RuntimeError('Invalid alarm effects')
    migrated = dict(SETTINGS_DEFAULTS, **settings)
    if migrated.get('clock_style') in RETIRED_CLOCK_STYLES:
        migrated['clock_style'] = 'classic'
    return migrated


def settings_match(saved, expected):
    # Both sides are migrated to the current schema first. After migration the
    # comparison is exact; changed or missing legacy values still fail.
    if not isinstance(saved, dict) or not isinstance(expected, dict):
        return False
    return migrated_settings(saved) == migrated_settings(expected)


def check_public_health(url, deployment_mode='managed', tls_handler=None):
    health = http_json(url + '/api/health', tls_handler=tls_handler)
    if (health.get('status') != 'ok' or type(health.get('auth_schema')) is not int or health['auth_schema'] != 1
            or health.get('deployment_mode') != deployment_mode):
        raise RuntimeError('Protected service health check failed.')
    return health


def wait_healthy(url, expected, deployment_mode='self', tls_handler=None):
    deadline = time.monotonic() + 60
    last_pid, stable = None, 0
    while time.monotonic() < deadline:
        try:
            pid = service_property('MainPID')
            if service_property('ActiveState') != 'active' or int(pid) <= 0:
                raise RuntimeError('Service not active')
            if deployment_mode == 'managed':
                check_public_health(url, tls_handler=tls_handler)
            else:
                status = http_json(url + '/api/status', tls_handler=tls_handler)
                if not settings_match(status.get('settings'), expected) or not isinstance(status.get('events'), list):
                    raise RuntimeError('Unexpected status/settings')
            stable = stable + 1 if pid == last_pid else 1
            last_pid = pid
            if stable >= 3:
                return
        except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError):
            stable = 0
        time.sleep(2)
    raise RuntimeError('Service failed its HTTP(S)/settings health check.')


def data_layout(project, configuration, modular):
    def path(value):
        if not value:
            raise RuntimeError('Empty data paths are not supported.')
        candidate = project / value
        if candidate.is_symlink():
            raise RuntimeError('Data directory/file must not be a symlink: ' + str(candidate))
        return candidate.resolve()

    state = path(configuration.get('WEBCLOCK_STATE_DIR', 'webclock_state') if modular else 'webclock_state')
    notes = path(configuration.get('NOTES_FILE', str(state / 'manual_notes.json') if modular else 'manual_notes.json'))
    return state, notes


def protected_paths(project, *layouts):
    candidates = {project / '.env': 'file', project / 'manual_notes.json': 'file',
                  project / 'webclock_state': 'directory'}
    for state, notes in layouts:
        reserved = [state / name for name in (
            'settings.json', 'auth.json', 'auth-required', 'device-access.json', 'devices.json', 'unpaired-devices.json',
            'control-clients.json', 'control-requests.json', 'retention-reports.json', 'calendar.json', 'schedules.json', 'manual_note_sequence.json',
            'events.json', 'voice-events.json', 'ringtones.json', 'desk-operations.json', 'desk-operations-pending.json',
            'voice-reminder-requests.json', 'voice-providers.json', 'owners', '.portable-restore-pending',
            '.portable-restore-previous')]
        if (notes == state or notes in state.parents
                or any(notes == path or path in notes.parents for path in reserved)):
            raise RuntimeError('Settings directory and notes file overlap.')
        candidates[state] = 'directory'
        candidates[notes] = 'file'
    for path, kind in candidates.items():
        if any(parent in candidates and candidates[parent] == 'file' for parent in path.parents):
            raise RuntimeError('Data file and directory paths overlap.')
        if path == project or path in project.parents or any(
                reserved == path or reserved in path.parents
                for reserved in (project / 'venv', project / '.git')):
            raise RuntimeError('Data paths overlap the installation: ' + str(path))
        if path.is_symlink() or (path.exists() and not (path.is_dir() if kind == 'directory' else path.is_file())):
            raise RuntimeError('Unexpected data path type: ' + str(path))
        if project in path.parents and any(part.startswith('.webclock-update') for part in path.relative_to(project).parts):
            raise RuntimeError('Data paths overlap updater backups.')
    # Back up an enclosing directory only once, including notes stored inside it.
    return [path for path in sorted(candidates, key=lambda p: len(p.parts))
            if not any(parent in candidates and candidates[parent] == 'directory' for parent in path.parents)]


def read_json(path, default):
    try:
        text = path.read_text(encoding='utf-8')
    except FileNotFoundError:
        return default
    return json.loads(text) if text.strip() else default


def authorization_state(state, required=False):
    """Read the protection floor without importing or initializing the application."""
    marker, path = state / 'auth-required', state / 'auth.json'
    if marker.is_symlink() or path.is_symlink():
        raise RuntimeError('Authorization files must not be symlinks. Keep the service stopped.')
    try:
        if marker.exists():
            if read_json(marker, None) != {'version': 1, 'mode': 'managed'}:
                raise ValueError()
            required = True
        auth = read_json(path, None)
        if auth is None:
            if required or path.exists():
                raise ValueError()
            return None
        fields = {'version', 'mode', 'owner_id', 'username', 'password_hash', 'session_secret',
                  'invite_secret', 'generation', 'sessions'}
        optional = {'accounts', 'administrator_id', 'data_owner_id', 'explicit_self_generation',
                    'scope_changed_at', 'setup_code', 'control_secret', 'control_not_before', 'mode_policy', 'mode_history'}
        if (not isinstance(auth, dict) or not fields <= set(auth) or set(auth) - fields - optional
                or type(auth.get('version')) is not int or auth['version'] != 1
                or auth.get('mode') not in ('self', 'managed')
                or not isinstance(auth.get('owner_id'), str) or not 1 <= len(auth['owner_id']) <= 128
                or type(auth.get('generation')) is not int or auth['generation'] < 1
                or not isinstance(auth.get('sessions'), dict) or len(auth['sessions']) > 100
                or any(not isinstance(auth.get(key), str) or not re.fullmatch(r'[A-Za-z0-9_-]{43}', auth[key])
                       for key in ('session_secret', 'invite_secret'))
                or auth['session_secret'] == auth['invite_secret']):
            raise ValueError()
        if ('mode_policy' in auth and (not isinstance(auth['mode_policy'], dict) or 'control_secret' not in auth)
                or 'control_secret' in auth and (not isinstance(auth['control_secret'], str)
                    or not re.fullmatch(r'[A-Za-z0-9_-]{43}', auth['control_secret'])
                    or type(auth.get('control_not_before')) is not int or auth['control_not_before'] < 0)):
            raise ValueError()
        accounts = auth.get('accounts', {})
        if not isinstance(accounts, dict) or len(accounts) > 100:
            raise ValueError()
        for identity, account in accounts.items():
            if (not isinstance(identity, str) or not re.fullmatch(r'[A-Za-z0-9_-]{1,128}', identity)
                    or not isinstance(account, dict) or account.get('owner_id') != identity
                    or account.get('role') not in ('admin', 'member') or type(account.get('enabled')) is not bool
                    or not isinstance(account.get('username'), str) or not 1 <= len(account['username'].strip()) <= 128
                    or account['username'] != account['username'].strip() or any(ord(c) < 32 for c in account['username'])
                    or not isinstance(account.get('password_hash'), str)
                    or not re.fullmatch(r'scrypt:32768:8:1\$[A-Za-z0-9]{16}\$[0-9a-f]{128}', account['password_hash'])
                    or type(account.get('created_at')) not in (int, float) or not math.isfinite(account['created_at'])
                    or account['created_at'] < 0
                    or ('deleted_at' in account and (type(account['deleted_at']) not in (int, float)
                        or not math.isfinite(account['deleted_at']) or account['deleted_at'] < 0 or account['enabled']))):
                raise ValueError()
        if accounts:
            admin = accounts.get(auth.get('administrator_id'), {})
            primary = accounts.get(auth['owner_id'], {})
            if (admin.get('role') != 'admin' or not admin.get('enabled') or not primary.get('enabled')
                    or auth.get('data_owner_id') not in accounts
                    or admin.get('username') != auth['username'] or admin.get('password_hash') != auth['password_hash']
                    or len({account['username'] for account in accounts.values()}) != len(accounts)
                    or (auth['mode'] == 'self' and (auth.get('explicit_self_generation') != auth['generation'] or auth['sessions']))):
                raise ValueError()
        if 'accounts' in auth and not accounts and (auth['mode'] == 'managed' or auth.get('administrator_id') is not None):
            raise ValueError()
        if 'scope_changed_at' in auth and (type(auth['scope_changed_at']) is not int or auth['scope_changed_at'] < 0):
            raise ValueError()
        setup = auth.get('setup_code')
        if setup is not None and (accounts or not isinstance(setup, dict)
                or not isinstance(setup.get('digest'), str) or not re.fullmatch(r'[0-9a-f]{64}', setup['digest'])
                or type(setup.get('expires_at')) not in (int, float) or not math.isfinite(setup['expires_at'])):
            raise ValueError()
        if required and not is_protected(auth):
            raise ValueError()
        if auth['mode'] == 'managed' or accounts:
            if (not isinstance(auth.get('username'), str) or not 1 <= len(auth['username']) <= 128
                    or not isinstance(auth.get('password_hash'), str)
                    or not re.fullmatch(r'scrypt:32768:8:1\$[A-Za-z0-9]{16}\$[0-9a-f]{128}', auth['password_hash'])):
                raise ValueError()
        elif auth['username'] is not None or auth['password_hash'] is not None or auth['sessions']:
            raise ValueError()
        for digest, session in auth['sessions'].items():
            if (not isinstance(digest, str) or not re.fullmatch(r'[0-9a-f]{64}', digest)
                    or not isinstance(session, dict)
                    or session.get('owner_id') not in (accounts or {auth['owner_id']: True})
                    or type(session.get('generation')) is not int or session['generation'] != auth['generation']
                    or type(session.get('expires_at')) not in (int, float)
                    or not math.isfinite(session['expires_at'])):
                raise ValueError()
        return auth
    except (ValueError, OSError, TypeError):
        raise RuntimeError('Invalid or missing authorization state. Keep the service stopped and recover on the host.') from None


def is_protected(auth):
    return bool(auth and (auth['mode'] == 'managed' or auth.get('accounts')))


def supports_authorization(project, auth=None):
    """Old code must never be restarted against protected installation data."""
    path = project / 'webclock/services/auth_service.py'
    try:
        tree = ast.parse(path.read_text(encoding='utf-8'))
        name = 'AUTH_MULTI_OWNER_VERSION' if auth and auth.get('accounts') else 'AUTH_SCHEMA_VERSION'
        if auth and 'control_secret' in auth:
            name = 'AUTH_RETENTION_VERSION'
        return any(isinstance(node, ast.Assign)
                   and any(isinstance(target, ast.Name) and target.id == name
                           for target in node.targets)
                   and isinstance(node.value, ast.Constant) and type(node.value.value) is int
                   and node.value.value == 1 for node in tree.body)
    except (OSError, ValueError, SyntaxError):
        return False


def has_control_data(state):
    return any((scope / name).exists() or (scope / name).is_symlink()
               for scope in [state, *(state / 'owners').glob('*')]
               for name in ('control-clients.json', 'control-requests.json', 'events.json', 'voice-events.json',
                            'voice-reminder-requests.json', 'unpaired-devices.json'))


def owner_state_directories(state, auth):
    """Account directories are private namespaces, never aliases or orphan data."""
    root = state / 'owners'
    if root.is_symlink() or (root.exists() and not root.is_dir()):
        raise ValueError('Invalid account data directory.')
    directories = [state]
    for path in root.iterdir() if root.exists() else ():
        if (path.is_symlink() or not path.is_dir() or path.name not in (auth or {}).get('accounts', {})
                or path.name == auth.get('data_owner_id')):
            raise ValueError('Invalid or orphaned account data directory.')
        directories.append(path)
    return directories


def active_data_layout(layout):
    state, notes = layout
    auth = authorization_state(state)
    if auth and auth.get('accounts') and auth['owner_id'] != auth.get('data_owner_id'):
        state = state / 'owners' / auth['owner_id']
        notes = state / 'manual_notes.json'
    return state, notes


def verify_control_data(project, state):
    """New program state is optional, but an older validator must not ignore it."""
    if not has_control_data(state):
        return
    source = '''
from importlib.util import find_spec
from pathlib import Path
import sys
from webclock.services.auth_service import AuthService
from webclock.services.control_access_service import ControlAccessService
from webclock.services.control_service import read_control_requests
from webclock.services.event_service import read_events
if find_spec('webclock.services.voice_items'):
    from webclock.services.voice_items import read_reminder_requests
else:
    read_reminder_requests = None
state = Path(sys.argv[1])
if not (state / 'auth.json').is_file() or any((state / name).is_symlink()
        for name in ('auth.json', 'control-clients.json')):
    raise RuntimeError('Program state requires regular owner authorization data')
auth = AuthService(state / 'auth.json')
data = auth.state()
ControlAccessService(state / 'control-clients.json', auth)._load()
for scope in [state, *(state / 'owners').glob('*')]:
    if scope != state and (scope.is_symlink() or not scope.is_dir()
            or scope.name not in data.get('accounts', {}) or scope.name == data.get('data_owner_id')):
        raise RuntimeError('Invalid account data directory')
    if any((scope / name).is_symlink() for name in ('control-requests.json', 'events.json', 'voice-events.json',
                                                   'voice-reminder-requests.json')):
        raise RuntimeError('Program files must not be symlinks')
    read_control_requests(scope)
    read_events(scope)
    if read_reminder_requests is not None:
        read_reminder_requests(scope)
'''
    try:
        run([str(project / 'venv/bin/python3'), '-c', source, str(state)], cwd=project)
    except subprocess.CalledProcessError:
        raise RuntimeError('Installed code cannot read program state. Keep the service stopped and recover on the host.') from None


def verify_protected_data(project, state):
    """Use the installed validators while stopped; never import the migrating app."""
    source = '''
from pathlib import Path
import sys
from webclock.services.auth_service import AuthService
from webclock.services.device_access_service import DeviceAccessService
from webclock.services.display_settings import DEFAULT_NIGHT, validate_settings
state = Path(sys.argv[1])
auth = AuthService(state / 'auth.json')
data = auth.state()
if data['mode'] != 'managed' and not data.get('accounts'):
    raise RuntimeError('Protected state is required')
owners = state / 'owners'
if owners.is_symlink() or (owners.exists() and not owners.is_dir()):
    raise RuntimeError('Invalid account data directory')
for scope in owners.iterdir() if owners.exists() else ():
    if scope.is_symlink() or not scope.is_dir() or scope.name not in data.get('accounts', {}) or scope.name == data.get('data_owner_id'):
        raise RuntimeError('Invalid account data directory')
access = DeviceAccessService(state / 'device-access.json', auth.invite_secret, validate_settings,
    lambda: {'night': dict(DEFAULT_NIGHT)}, lambda: {})
active = access._load()
if (state / 'unpaired-devices.json').exists() and hasattr(access, '_load_unpaired'):
    access._load_unpaired(active)
'''
    try:
        run([str(project / 'venv/bin/python3'), '-c', source, str(state)], cwd=project)
    except subprocess.CalledProcessError:
        raise RuntimeError('Installed code cannot read protected state. Keep the service stopped and recover on the host.') from None
    verify_control_data(project, state)


def check_saved_data(current, target, snapshot):
    current, target = active_data_layout(current), active_data_layout(target)
    required = {'mode', 'brightness', 'timezone_offset', 'language'}
    optional = {'night', 'time_format', 'show_seconds', 'show_date', 'date_format',
                'show_weekday', 'message_duration', 'message_transition', 'clock_style', 'clock_theme',
                'alarm_flash', 'alarm_vibration', 'default_alarm_sound'}
    if (not isinstance(snapshot, dict) or not required <= set(snapshot)
            or set(snapshot) - (required | optional)
            or snapshot.get('time_format', '24h') not in ('24h', '12h')
            or snapshot.get('clock_style', 'classic') not in CLOCK_STYLES + RETIRED_CLOCK_STYLES
            or snapshot.get('clock_theme', 'auto') not in CLOCK_THEMES):
        raise RuntimeError('Could not capture current display settings.')
    for state in {current[0], target[0]}:
        settings = state / 'settings.json'
        if settings.is_symlink():
            raise RuntimeError('Settings file must not be a symlink.')
        if settings.exists() and not settings_match(read_json(settings, None), snapshot):
            raise RuntimeError('Saved settings differ from the running service; resolve this before updating.')
    notes = read_json(current[1], [])
    if not isinstance(notes, list):
        raise RuntimeError('Invalid stored reminders.')
    if current[1] != target[1] and target[1].exists() and read_json(target[1], []) != notes:
        raise RuntimeError('Old and new reminder files differ; resolve this before updating.')
    return notes


def snapshot_data(paths, backup, old_head):
    entries = []
    directory = backup / 'data'
    directory.mkdir()
    for index, path in enumerate(paths):
        saved = 'data/' + str(index)
        entry = dict(path=str(path), backup=saved, existed=path.exists())
        if entry['existed']:
            run(['cp', '-a', str(path), str(backup / saved)])
        entries.append(entry)
    manifest = dict(old_head=old_head, data=entries)
    (backup / 'manifest.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    return entries


def restore_data(entries, backup):
    failed = backup / 'failed-data'
    failed.mkdir()
    for index, entry in enumerate(entries):
        path = Path(entry['path'])
        if path.exists() or path.is_symlink():
            shutil.move(str(path), str(failed / str(index)))
        if entry['existed']:
            path.parent.mkdir(parents=True, exist_ok=True)
            run(['cp', '-a', str(backup / entry['backup']), str(path)])


def write_settings(path, value, uid, gid):
    fd, temporary = tempfile.mkstemp(dir=path.parent, prefix='.settings-', suffix='.tmp')
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as stream:
            json.dump(value, stream, ensure_ascii=False)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(temporary, 0o600)
        os.chown(temporary, uid, gid)
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def prepare_data(layout, snapshot, notes, uid, gid):
    state, notes_file = active_data_layout(layout)
    for directory in {state, notes_file.parent}:
        if not directory.exists():
            directory.mkdir(parents=True, mode=0o700)
            os.chown(directory, uid, gid)
    settings_path = state / 'settings.json'
    if read_json(settings_path, None) != snapshot:
        write_settings(settings_path, snapshot, uid, gid)
    if not notes_file.exists():
        with notes_file.open('x', encoding='utf-8') as stream:
            json.dump(notes, stream, ensure_ascii=False)
            stream.flush()
            os.fsync(stream.fileno())
        notes_file.chmod(0o600)
        os.chown(notes_file, uid, gid)


def verify_server(project, url, layout, expected_notes, configuration, tls_handler=None):
    if read_json(active_data_layout(layout)[1], []) != expected_notes:
        raise RuntimeError('Reminder migration did not preserve the original data.')
    auth = authorization_state(layout[0])
    if is_protected(auth):
        check_public_health(url, deployment_mode=auth['mode'], tls_handler=tls_handler)
        return
    if (project / 'webclock/api/device.py').is_file():
        device_schema = 2  # Releases predating public health only support schema 2.
        if supports_authorization(project):
            health = check_public_health(url, deployment_mode='self', tls_handler=tls_handler)
            device_schema = health.get('device_schema')
            if type(device_schema) is not int or device_schema < 2:
                raise RuntimeError('Invalid advertised device schema.')
        schedules = http_json(url + '/api/v1/schedules', tls_handler=tls_handler)
        devices = http_json(url + '/api/v1/devices', tls_handler=tls_handler)
        token = configuration.get('DEVICE_API_TOKEN')
        headers = {'Authorization': 'Bearer ' + token} if token else {}
        config = http_json(url + '/api/v1/device/config', headers=headers, tls_handler=tls_handler)
        if (not isinstance(schedules.get('schedules'), list) or not isinstance(devices.get('devices'), list)
                or config.get('schema_version') != device_schema or config.get('timezone') != 'Asia/Taipei'):
            raise RuntimeError('Management/device API health check failed.')


@contextmanager
def update_lock(project):
    fd = os.open(project / '.webclock-update.lock', os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, 'w') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


SECURITY_ROLLBACK = '.webclock-security-rollback.env'
SECURITY_SCOPE_HEADER = b'# WebClock security operation scope '


def security_journal_snapshot(journal):
    raw = journal.read_bytes()
    header, _, original = raw.partition(b'\n')
    if header.startswith(SECURITY_SCOPE_HEADER):
        return header[len(SECURITY_SCOPE_HEADER):].decode('ascii', errors='replace'), original
    return None, raw


def update(project, channel=None, expected_version=None, progress=None, *, upstream=False):
    project = project.resolve()
    with update_lock(project):
        pending = project / SECURITY_ROLLBACK
        if pending.exists() or pending.is_symlink():
            raise RuntimeError('Finish or restore the pending security settings before updating.')
        return perform_update(project, channel=channel, expected_version=expected_version,
                              progress=progress, upstream=upstream)


def perform_update(project, channel=None, expected_version=None, progress=None, *, upstream=False):
    raw_progress = progress or (lambda phase: None)
    def safe_progress(phase):
        try:
            raw_progress(phase)
        except Exception:
            pass
    progress = safe_progress
    progress('checking')
    url, uid, gid = service_url(project)
    configuration = service_configuration(project)
    tls_handler = update_tls_handler(project, configuration)
    venv = project / 'venv'
    if venv.is_symlink() or not (venv / 'bin/python3').is_file():
        raise RuntimeError('Expected a real project-local venv directory.')
    current = data_layout(project, configuration, (project / 'webclock/app.py').is_file())
    target_layout = current
    git_prefix, old_head, target, revisions = None, None, None, []
    if (project / '.git').exists():
        owner_uid = (project / '.git').stat().st_uid
        owner = pwd.getpwuid(owner_uid).pw_name
        if os.geteuid() not in (0, owner_uid):
            raise RuntimeError('The updater and Git checkout must have the same owner.')
        git_prefix = (['runuser', '-u', owner, '--'] if os.geteuid() == 0 and owner != 'root' else []) + ['git']
        dirty = run(git_prefix + ['status', '--porcelain', '--untracked-files=normal'], cwd=project)
        if any(line != '?? .webclock-update.lock' for line in dirty.splitlines()):
            raise RuntimeError('Uncommitted/untracked files found. Commit or move them before updating.')
        old_head = run(git_prefix + ['rev-parse', 'HEAD'], cwd=project)
        progress('downloading')
        if upstream:
            target = update_target(project, git_prefix, channel=channel, expected_version=expected_version, upstream=True)
        else:
            target = update_target(project, git_prefix, channel=channel, expected_version=expected_version)
        if target is None or target == old_head:
            progress('complete')
            return 'up_to_date'
        try:
            run(git_prefix + ['merge-base', '--is-ancestor', old_head, target], cwd=project)
        except subprocess.CalledProcessError as error:
            raise RuntimeError('Target commit does not descend from the installed version; refusing non-fast-forward update or downgrade.') from error
        revisions = [run(git_prefix + ['ls-tree', '-r', '--name-only', ref], cwd=project).splitlines()
                     for ref in (old_head, target)]
        check_git_version_upgrade(git_prefix, project, old_head, target, revisions[0], revisions[1],
                                  allow_equal=upstream)
        target_layout = data_layout(project, configuration, 'webclock/app.py' in revisions[1])
    else:
        if channel is not None or upstream:
            raise RuntimeError('One-click and upstream upgrades require a Git installation.')
        print('No Git repository: using files already copied here; old source cannot be recovered.', flush=True)

    paths = protected_paths(project, current, target_layout)
    auth = authorization_state(current[0])
    target_auth = authorization_state(target_layout[0])
    protected = is_protected(auth)
    mode = (auth or {}).get('mode', 'self')
    control_data = has_control_data(current[0]) or has_control_data(target_layout[0])
    if is_protected(target_auth) and not protected:
        raise RuntimeError('Target data is protected but the running installation is not. Recover on the host.')
    for tracked in revisions:
        for name in tracked:
            path = project / name
            if (name.startswith(('.webclock-update', 'venv/')) or name == 'venv'
                    or any(path == data or data in path.parents or path in data.parents for data in paths)):
                raise RuntimeError('Git version tracks installation data; refusing to overwrite it.')
    if protected:
        check_public_health(url, deployment_mode=mode, tls_handler=tls_handler)
    snapshot = (read_json(active_data_layout(current)[0] / 'settings.json', None) if protected
                else http_json(url + '/api/status', tls_handler=tls_handler)['settings'])
    check_saved_data(current, target_layout, snapshot)
    backup = Path(tempfile.mkdtemp(prefix='.webclock-update-', dir=project))
    print('Backup: ' + str(backup), flush=True)
    stopped = changed = packages_changed = False
    entries = []
    try:
        progress('backing_up')
        run(['cp', '-a', str(venv), str(backup / 'venv')])
        if not protected:
            snapshot = http_json(url + '/api/status', tls_handler=tls_handler)['settings']
        print('Stopping service and preserving installation data...', flush=True)
        stopped = True
        run(['systemctl', 'stop', 'webclock'])
        stopped_auth = authorization_state(current[0], required=protected)
        protected = protected or is_protected(stopped_auth)
        mode = (stopped_auth or {}).get('mode', 'self')
        authorization_state(target_layout[0], required=protected)
        # Read the final persisted settings after stop, so a last-minute edit is retained.
        snapshot = read_json(active_data_layout(current)[0] / 'settings.json', snapshot)
        notes = check_saved_data(current, target_layout, snapshot)
        migrated = migrated_settings(snapshot)
        entries = snapshot_data(paths, backup, old_head)
        changed = True
        if git_prefix:
            run(git_prefix + ['merge', '--ff-only', target], cwd=project)
        if protected and not supports_authorization(project, stopped_auth):
            raise RuntimeError('Updated code does not support protected authorization state.')
        prepare_data(target_layout, migrated, notes, uid, gid)
        print('Installing and checking Python packages...', flush=True)
        progress('installing')
        packages_changed = True
        run([str(venv / 'bin/python3'), '-m', 'pip', 'install', '-r', 'requirements.txt'], cwd=project)
        run([str(venv / 'bin/python3'), '-m', 'pip', 'check'], cwd=project)
        if protected:
            verify_protected_data(project, target_layout[0])
        else:
            verify_control_data(project, target_layout[0])
        progress('restarting')
        run(['systemctl', 'start', 'webclock'])
        print('Checking service health, reminders and management APIs...', flush=True)
        progress('health_check')
        if protected:
            authorization_state(target_layout[0], required=True)
            check_saved_data(target_layout, target_layout, migrated)
            wait_healthy(url, migrated, deployment_mode=mode, tls_handler=tls_handler)
        else:
            wait_healthy(url, migrated, tls_handler=tls_handler)
        verify_server(project, url, target_layout, notes, configuration, tls_handler=tls_handler)
    except BaseException as error:
        error.rollback_succeeded = None
        if stopped:
            error.rollback_succeeded = False
            try:
                progress('rolling_back')
            except Exception:
                pass
            print('Update failed; restoring the previous source, environment and data.', flush=True)
            try:
                run(['systemctl', 'stop', 'webclock'])
                latest_auth = authorization_state(target_layout[0], required=protected)
                protected = protected or is_protected(latest_auth)
                mode = (latest_auth or {}).get('mode', 'self')
                preserve_control = control_data or has_control_data(target_layout[0])
                if changed:
                    if git_prefix:
                        run(git_prefix + ['reset', '--keep', old_head], cwd=project)
                    if packages_changed:
                        shutil.move(str(venv), str(backup / 'failed-venv'))
                        run(['cp', '-a', str(backup / 'venv'), str(venv)])
                    # Program credentials in self mode need the same revocation floor.
                    # Preserve latest data rather than reviving revoked tokens from backup.
                    if not protected and not preserve_control:
                        restore_data(entries, backup)
                if protected and not supports_authorization(project, latest_auth):
                    raise RuntimeError('Previous code cannot enforce authorization. Service remains stopped; recover on the host.')
                if protected:
                    verify_protected_data(project, target_layout[0])
                elif preserve_control:
                    verify_control_data(project, target_layout[0])
                run(['systemctl', 'start', 'webclock'])
                # Older releases kept settings only in memory. Avoid rewriting saved files otherwise.
                if protected:
                    wait_healthy(url, snapshot, deployment_mode=mode, tls_handler=tls_handler)
                else:
                    for attempt in range(15):
                        try:
                            if not settings_match(http_json(url + '/api/status', tls_handler=tls_handler)['settings'], snapshot):
                                http_json(url + '/api/control', snapshot, tls_handler=tls_handler)
                            break
                        except (OSError, ValueError):
                            time.sleep(2)
                    wait_healthy(url, snapshot, tls_handler=tls_handler)
                print('Previous service and data restored.', flush=True)
                error.rollback_succeeded = True
            except Exception as rollback_error:
                try:
                    run(['systemctl', 'stop', 'webclock'])
                except Exception as stop_error:
                    print('Could not stop the unverified service: ' + str(stop_error), file=sys.stderr)
                print('Automatic recovery failed: ' + str(rollback_error), file=sys.stderr)
        print('Backup retained at: ' + str(backup), file=sys.stderr)
        raise
    shutil.rmtree(backup)
    progress('complete')
    print('Update Complete: service, settings, reminders and APIs verified.', flush=True)
    return 'updated'


def set_channel(project, channel):
    """Record the channel as the checkout owner so Git files keep their ownership."""
    repository = project / '.git'
    if repository.is_symlink() or not repository.is_dir():
        raise RuntimeError('Release channels require an official Git installation.')
    owner = pwd.getpwuid(repository.stat().st_uid).pw_name
    git = (['runuser', '-u', owner, '--'] if os.geteuid() == 0 and owner != 'root' else []) + ['git']
    run(git + ['config', 'webclock.releaseChannel', channel], cwd=project)
    print('Release channel: ' + channel, flush=True)


def refresh_update_service(project):
    """Install or refresh the background updater shipped with the installed release."""
    script = project / 'scripts/enable_updates.sh'
    if (os.geteuid() != 0 or not script.is_file() or script.is_symlink()
            or not (project / '.git').is_dir() or shutil.which('systemctl') is None):
        return
    try:
        subprocess.run(['bash', str(script)], check=True)
    except (OSError, subprocess.CalledProcessError):
        # WebClock itself is updated and verified; only web/automatic updates are unavailable.
        print('Warning: automatic updates could not be enabled. Run: sudo bash scripts/enable_updates.sh',
              file=sys.stderr, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('project', nargs='?', type=Path, default=Path(__file__).resolve().parent.parent)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--channel', choices=('stable', 'beta'),
                       help='switch this installation to the stable or beta release channel first')
    group.add_argument('--upstream', action='store_true',
                       help='update from the checkout\'s already-configured Git upstream (for example Gitea) without changing releaseChannel')
    args = parser.parse_args()
    if os.geteuid() != 0:
        sys.exit('Please run: sudo python3 update_clock.py')
    def interrupted(signum, frame):
        raise KeyboardInterrupt('Update interrupted')
    signal.signal(signal.SIGTERM, interrupted)
    project = args.project.resolve()
    try:
        result = update(project, channel=args.channel, upstream=args.upstream)
        if args.channel:
            set_channel(project, args.channel)
        if result == 'up_to_date':
            print('WebClock is already up to date.', flush=True)
    except (Exception, KeyboardInterrupt) as error:
        print('Update failed: ' + str(error), file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError):
            print(error.stdout, file=sys.stderr)
            print(error.stderr, file=sys.stderr)
        sys.exit(1)
    refresh_update_service(project)


if __name__ == '__main__':
    main()
