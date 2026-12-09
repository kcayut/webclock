"""Change the Linux listeners without changing WebClock's device identity or data."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from uuid import uuid4

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from dotenv import dotenv_values

from scripts import install_check, local_tls, update_clock, update_settings
from webclock.services import security_activity
from webclock.services.auth_service import AuthService


TLS = ('WEBCLOCK_TLS_CERT', 'WEBCLOCK_TLS_KEY', 'WEBCLOCK_UPDATE_HOST', 'WEBCLOCK_UPDATE_CA')
PAIRING = tuple('WEBCLOCK_PAIRING_' + name for name in ('PORT', 'CERT', 'KEY', 'HOST', 'CA'))
SAVED = 'WEBCLOCK_SAVED_'
MODES = ('http', 'https', 'dual')
MAX_REQUEST = 65536


def port(value):
    number = int(value)
    if not 1 <= number <= 65535:
        raise ValueError('invalid_port')
    return number


def host_name(value):
    try:
        return str(ipaddress.ip_address(value))
    except ValueError:
        if isinstance(value, str) and len(value) <= 253 and re.fullmatch(
                r'[a-zA-Z0-9](?:[a-zA-Z0-9.-]*[a-zA-Z0-9])?', value):
            return value.lower()
        raise ValueError('invalid_host') from None


def snapshot(project):
    path = project / '.env'
    if path.is_symlink() or not path.is_file():
        raise ValueError('configuration_unavailable')
    return path.read_bytes()


def identity(values):
    if values.get(TLS[0]):
        return port(values.get('PORT') or 5000), {key: values.get(key) for key in TLS}
    if values.get(SAVED + TLS[0]):
        return port(values[SAVED + 'PORT']), {key: values.get(SAVED + key) for key in TLS}
    if values.get(PAIRING[0]):
        return port(values[PAIRING[0]]), dict(zip(TLS, (values.get(key) for key in PAIRING[1:])))
    return None, dict.fromkeys(TLS)


def http_port(values):
    if not values.get(TLS[0]):
        return port(values.get('PORT') or 5000)
    return port(values.get('WEBCLOCK_MANAGEMENT_HTTP_PORT') or values.get('WEBCLOCK_SAVED_HTTP_PORT') or 80)


def url(scheme, host, number):
    host = '[' + host + ']' if ':' in host else host
    return f'{scheme}://{host}' + (f':{number}' if number != (443 if scheme == 'https' else 80) else '')


def config_revision(values):
    keys = (*TLS, *PAIRING, 'PORT', 'HOST', 'WEBCLOCK_MANAGEMENT_HTTP_PORT', 'WEBCLOCK_LAN_HTTP',
            'WEBCLOCK_ALLOW_HTTP')
    settings = {key: value for key, value in values.items() if key in keys or key.startswith(SAVED)}
    return hashlib.sha256(json.dumps(settings, sort_keys=True).encode()).hexdigest()


def status(project):
    snapshot(project)
    values = dotenv_values(project / '.env')
    tls_port, credentials = identity(values)
    tls_active = bool(values.get(TLS[0]) or values.get(PAIRING[0]))
    http_active = bool(not values.get(TLS[0]) or values.get('WEBCLOCK_MANAGEMENT_HTTP_PORT'))
    cert = None
    filename = credentials[TLS[0]]
    if filename:
        try:
            certificate = x509.load_pem_x509_certificate((project / filename).read_bytes())
            cert = {'subject': certificate.subject.rfc4514_string(),
                    'issuer': certificate.issuer.rfc4514_string(),
                    'expires': certificate.not_valid_after_utc.isoformat(),
                    'fingerprint': certificate.fingerprint(hashes.SHA256()).hex(':')}
        except (OSError, ValueError):
            cert = {'unreadable': True}
    host = credentials[TLS[2]]
    return {'mode': 'dual' if tls_active and http_active else 'https' if tls_active else 'http',
            'legacy_pairing': bool(values.get(PAIRING[0]) and not values.get(TLS[0])),
            'revision': config_revision(values), 'certificate': cert, 'https_enabled': tls_active,
            'https_url': url('https', host_name(host), tls_port) if host and tls_port else '',
            'http_enabled': http_active, 'http_port': http_port(values),
            'has_ca': bool(credentials[TLS[3]])}


def public_ca(project):
    _, credentials = identity(dotenv_values(project / '.env'))
    if not credentials[TLS[3]]:
        raise ValueError('ca_unavailable')
    # Only serialize certificates. A wrongly configured path can never return a private key.
    certs = x509.load_pem_x509_certificates((project / credentials[TLS[3]]).read_bytes())
    return ''.join(cert.public_bytes(serialization.Encoding.PEM).decode('ascii') for cert in certs)


def new_identity(project, source, host, https_port, material):
    tls = project / 'tls'
    if tls.is_symlink():
        raise ValueError('invalid_tls')
    directory = 'security-' + uuid4().hex
    target = tls / directory
    try:
        if source == 'generate':
            local_tls.create(project, host, https_port, directory)
        else:
            if (not isinstance(material, dict) or set(material) != {'certificate', 'key', 'ca'}
                    or any(not isinstance(value, str) for value in material.values())
                    or not material['certificate'] or not material['key']):
                raise ValueError('invalid_tls')
            tls.mkdir(mode=0o700, exist_ok=True)
            target.mkdir(mode=0o700)
            for key, filename in (('certificate', 'cert.pem'), ('key', 'key.pem'), ('ca', 'ca.pem')):
                if material[key]:
                    write_private(target / filename, material[key].encode('utf-8'))
            local_tls.sync_directory(tls)
            local_tls.sync_directory(project)
        credentials = dict(zip(TLS, (str(target / 'cert.pem'), str(target / 'key.pem'), host,
                                    str(target / 'ca.pem') if (target / 'ca.pem').is_file() else None)))
        install_check.validate_tls(dict(credentials, host='0.0.0.0'), True)
    except (ValueError, OSError) as error:
        shutil.rmtree(target, ignore_errors=True)
        raise ValueError('invalid_tls') from error
    return credentials


def plan(project, values, payload):
    mode = payload['mode']
    if mode not in MODES or payload['source'] not in ('existing', 'generate', 'import'):
        raise ValueError('invalid_request')
    http = port(payload['http_port'])
    if payload['confirm_http'] is not True and (mode != 'https' or not values.get(TLS[0])
                                                or values.get('WEBCLOCK_MANAGEMENT_HTTP_PORT')):
        raise ValueError('http_confirmation_required')
    https, current = identity(values)
    https = https or 443
    pairing = {key: values.get(key) or values.get(SAVED + key) for key in PAIRING}
    old_tls = bool(current[TLS[0]])
    if mode == 'dual' and (http == https or pairing[PAIRING[0]] == str(http)):
        raise ValueError('port_conflict')
    source = payload['source']
    pairing_active = mode != 'http' and pairing[PAIRING[0]] != str(https)
    if mode != 'http' and pairing[PAIRING[0]] == str(https):
        bind = values.get('HOST') or '0.0.0.0'
        if bind not in ('0.0.0.0', pairing[PAIRING[3]]):
            raise ValueError('listener_address_conflict')
    if source != 'existing':
        if mode == 'http' or (old_tls and source == 'generate'):
            raise ValueError('invalid_request')
        host = host_name(payload['hostname'])
        # Normal mode changes reuse the saved identity. Replacement is always explicit.
        if old_tls and (payload['confirm_identity'] is not True
                        or current[TLS[2]] and host != current[TLS[2]]):
            raise ValueError('identity_confirmation_required')
        if source == 'generate':
            try:
                local_tls.validate_lan_binding(local_tls.lan_host(host)[0], values.get('HOST') or '0.0.0.0')
            except (OSError, ValueError) as error:
                raise ValueError('invalid_local_address') from error
        current = new_identity(project, source, host, https, payload['material'])
    if mode != 'http' and not current[TLS[0]]:
        raise ValueError('certificate_required')
    if mode != 'http' and source == 'existing':
        validate = dict(current, host=values.get('HOST') or '0.0.0.0')
        for key in (TLS[0], TLS[1], TLS[3]):
            if validate.get(key):
                validate[key] = str(project / validate[key])
        try:
            install_check.validate_tls(validate, True)
        except (OSError, ValueError) as error:
            raise ValueError('invalid_tls') from error
    allow_http = values.get('WEBCLOCK_ALLOW_HTTP') or '0'
    remembered_http = values.get(SAVED + 'ALLOW_HTTP')
    if values.get(TLS[0]) or values.get(PAIRING[0]):
        remembered_http = allow_http
    elif remembered_http is not None:
        allow_http = remembered_http
    return {'PORT': str(http if mode == 'http' else https),
            'WEBCLOCK_MANAGEMENT_HTTP_PORT': str(http) if mode == 'dual' else None,
            'WEBCLOCK_LAN_HTTP': '1' if mode != 'https' else None,
            'WEBCLOCK_ALLOW_HTTP': {'http': '1', 'https': '0', 'dual': allow_http}[mode],
            SAVED + 'ALLOW_HTTP': remembered_http,
            'WEBCLOCK_SAVED_HTTP_PORT': str(http),
            SAVED + 'PORT': str(https) if current[TLS[0]] else None,
            **{SAVED + key: value for key, value in (current | pairing).items()},
            **{key: value if mode != 'http' else None for key, value in current.items()},
            **{key: value if pairing_active else None for key, value in pairing.items()}}


def write_private(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as output:
        temporary = Path(output.name)
        try:
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
            os.replace(temporary, path)
            local_tls.sync_directory(path.parent)
        finally:
            temporary.unlink(missing_ok=True)


def clear_journal(journal):
    journal.unlink()
    local_tls.sync_directory(journal.parent)


def check_service_environment(project, values, config):
    actual = update_clock.service_configuration(project)
    keys = (*TLS, *PAIRING, 'WEBCLOCK_MANAGEMENT_HTTP_PORT', 'WEBCLOCK_LAN_HTTP', 'WEBCLOCK_ALLOW_HTTP')
    if (port(actual.get('PORT') or 5000) != config['port'] or (actual.get('HOST') or '0.0.0.0') != config['host']
            or any((actual.get(key) or None) != (values.get(key) or None) for key in keys)):
        raise ValueError('listener_settings_overridden')


def verify(project):
    config = install_check.configuration(project)
    mode = AuthService(Path(config['state']) / 'auth.json').mode()
    install_check.wait_ready(project, {'kind': 'systemd', 'mode': mode, 'config': config}, timeout=20)
    values = dotenv_values(project / '.env')
    check_service_environment(project, values, config)
    if (values.get(SAVED + PAIRING[0]) == str(config['port']) and config.get(TLS[0])
            and values.get(SAVED + PAIRING[3])):
        original_host = host_name(values[SAVED + PAIRING[3]])
        update_clock.check_public_health(url('https', original_host, config['port']), deployment_mode=mode,
                                         tls_handler=update_clock.update_tls_handler(project, config))


def assert_service(project):
    if Path(update_clock.service_property('WorkingDirectory')).resolve() != project:
        raise ValueError('wrong_service')


def restore(project, journal):
    assert_service(project)
    values = dotenv_values(project / '.env')
    old = dotenv_values(journal)
    update_clock.run(['systemctl', 'stop', 'webclock'])
    write_private(project / '.env', update_clock.security_journal_snapshot(journal)[1])
    update_clock.run(['systemctl', 'start', 'webclock'])
    verify(project)
    restored = {str((project / value).resolve()) for key, value in old.items()
                if key.endswith('_CERT') and value}
    certificate = values.get(TLS[0])
    if certificate:
        path = (project / certificate).resolve()
        directory = path.parent
        if (str(path) not in restored and directory.parent == project / 'tls'
                and re.fullmatch(r'security-[a-f0-9]{32}', directory.name)):
            shutil.rmtree(directory)
    clear_journal(journal)


def apply(project, journal, payload):
    assert_service(project)
    with update_clock.update_lock(project):
        if journal.exists():
            raise ValueError('change_pending')
        original = snapshot(project)
        values = dotenv_values(project / '.env')
        if payload['revision'] != config_revision(values):
            raise ValueError('configuration_changed')
        check_service_environment(project, values, install_check.configuration(project))
        changes = plan(project, values, payload)
        if snapshot(project) != original:
            raise ValueError('configuration_changed')
        scope = payload.get('activity_scope')
        header = update_clock.SECURITY_SCOPE_HEADER + scope.encode('ascii') + b'\n' if scope else b''
        write_private(journal, header + original)
        try:
            update_clock.run(['systemctl', 'stop', 'webclock'])
            install_check.save_tls_environment(project, changes)
            local_tls.sync_directory(project)
            observed = dotenv_values(project / '.env')
            if any(observed.get(key) != value for key, value in changes.items()):
                raise ValueError('configuration_changed')
            update_clock.run(['systemctl', 'start', 'webclock'])
            verify(project)
        except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
            restore(project, journal)
            raise ValueError('change_reverted') from error


def change(project, journal, action, payload):
    if action == 'apply':
        apply(project, journal, payload)
        return
    with update_clock.update_lock(project):
        if not journal.is_file() or journal.is_symlink():
            raise ValueError('no_pending_change')
        if payload.get('revision') is not None and payload['revision'] != status(project)['revision']:
            raise ValueError('configuration_changed')
        if action == 'confirm':
            assert_service(project)
            verify(project)
            clear_journal(journal)
        else:
            restore(project, journal)


def worker(project, journal, action, payload):
    if action == 'status':
        return status(project)
    if action == 'ca':
        return {'ca': public_ca(project)}
    audit_path = audit_scope = None
    try:
        values = dotenv_values(project / '.env')
        directory = project / (values.get('WEBCLOCK_STATE_DIR') or 'webclock_state')
        notes = project / (values.get('NOTES_FILE') or str(directory / 'manual_notes.json'))
        audit_path = security_activity.database_path(directory, notes)
        audit_scope = payload.get('activity_scope')
        if not audit_scope and action != 'apply' and journal.is_file():
            audit_scope = update_clock.security_journal_snapshot(journal)[0]
        if not audit_scope:
            auth = AuthService(directory / 'auth.json')
            audit_scope = f'{auth.mode()}:{auth.owner_id()}'
    except (OSError, ValueError, RuntimeError):
        pass
    if action == 'apply':
        if audit_scope and (not isinstance(audit_scope, str) or not security_activity.SCOPE.fullmatch(audit_scope)):
            raise ValueError('invalid_request')
        if audit_scope:
            payload = dict(payload, activity_scope=audit_scope)
    event, result = {'apply': ('connection_apply', 'pending'), 'confirm': ('connection_confirm', 'succeeded'),
                     'revert': ('connection_revert', 'reverted')}[action]
    if action == 'apply':
        event = {'import': 'certificate_import', 'generate': 'certificate_generate'}.get(payload.get('source'), event)
    target = payload.get('mode') if payload.get('mode') in MODES else None
    actor = 'automatic' if action == 'revert' and 'revision' not in payload else 'host'
    if payload.get('_interrupted') is True:
        security_activity.record(audit_path, audit_scope, actor, event, 'interrupted', target)
        return {}
    try:
        change(project, journal, action, payload)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        security_activity.record(audit_path, audit_scope, actor, event,
                                 'reverted' if str(error) == 'change_reverted' else 'failed', target)
        raise
    security_activity.record(audit_path, audit_scope, actor, event, result, target)
    return {}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('status', 'ca', 'apply', 'confirm', 'revert'))
    parser.add_argument('--worker', nargs=2, metavar=('PROJECT', 'JOURNAL'), help=argparse.SUPPRESS)
    parser.add_argument('--mode', choices=MODES)
    parser.add_argument('--http-port', type=int)
    parser.add_argument('--local-https', metavar='LAN_HOST')
    parser.add_argument('--confirm-http', action='store_true')
    args = parser.parse_args()
    try:
        if args.worker:
            project, journal = (Path(item) for item in args.worker)
            raw = sys.stdin.buffer.read(MAX_REQUEST + 1)
            if len(raw) > MAX_REQUEST:
                raise ValueError('invalid_request')
            print(json.dumps(worker(project, journal, args.action, json.loads(raw or b'{}'))))
            return
        socket_path = '/run/webclock-updater/control.sock'
        if args.action == 'apply':
            if not args.mode:
                parser.error('apply requires --mode')
            current = update_settings.request(socket_path, {'action': 'security_status'})
            command = {'action': 'security_apply', 'revision': current['revision'], 'mode': args.mode,
                       'http_port': args.http_port or current['http_port'], 'hostname': args.local_https or '',
                       'source': 'generate' if args.local_https else 'existing', 'material': None,
                       'confirm_http': args.confirm_http, 'confirm_identity': False}
        elif args.action == 'confirm':
            current = update_settings.request(socket_path, {'action': 'security_status'})
            command = {'action': 'security_' + args.action, 'revision': current['revision']}
        elif args.action == 'revert':
            command = {'action': 'security_revert', 'revision': None}
        else:
            command = {'action': 'security_' + args.action}
        result = update_settings.request(socket_path, command)
        if result.get('result') == 'changing':
            deadline = time.monotonic() + 145
            while result.get('result') == 'changing' and time.monotonic() < deadline:
                time.sleep(0.5)
                result = update_settings.request(socket_path, {'action': 'security_status'})
            expected = {'apply': 'awaiting_confirmation', 'confirm': 'saved', 'revert': 'reverted'}[args.action]
            if result.get('result') != expected:
                raise ValueError(result.get('result') or 'security_change_failed')
        print(json.dumps(result, ensure_ascii=False, indent=2))
    except (ValueError, OSError, RuntimeError, subprocess.SubprocessError) as error:
        code = str(error)
        if not re.fullmatch(r'[a-z][a-z_]{1,50}', code):
            code = 'security_change_failed'
        print(json.dumps({'error': code}))
        raise SystemExit(1) from None


if __name__ == '__main__':
    main()
