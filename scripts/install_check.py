"""Checks shared by fresh systemd and Compose installs; never initialize application data."""
import argparse
import json
import os
import re
from pathlib import Path
import socket
import ssl
import sys
import tempfile
import time

from dotenv import dotenv_values

if __package__ in (None, ''):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts.update_clock import authorization_state, check_public_health, protected_paths, update_tls_handler


MARKER = '.webclock-install.json'


def configuration(project, docker=False):
    values = dotenv_values(project / '.env')
    port = int((values.get('WEBCLOCK_HTTP_PORT') or '80') if docker else (values.get('PORT') or '5000'))
    if not 1 <= port <= 65535:
        raise ValueError('PORT / WEBCLOCK_HTTP_PORT must be between 1 and 65535.')
    host = '0.0.0.0' if docker else (values.get('HOST') or '0.0.0.0')
    state = project / ('webclock_state' if docker else (values.get('WEBCLOCK_STATE_DIR') or 'webclock_state'))
    if docker and values.get('WEBCLOCK_STATE_DIR') not in (None, '', '/app/webclock_state'):
        raise ValueError('Docker installs require WEBCLOCK_STATE_DIR=/app/webclock_state and its existing Compose mount.')
    result = {'port': port, 'host': host, 'state': str(state.absolute())}
    notes = state / 'manual_notes.json' if docker else project / (values.get('NOTES_FILE') or str(state / 'manual_notes.json'))
    result['notes'] = str(notes.absolute())
    allow_http = values.get('WEBCLOCK_ALLOW_HTTP', '0')
    if allow_http not in ('0', '1'):
        raise ValueError('WEBCLOCK_ALLOW_HTTP must be 0 or 1.')
    result['WEBCLOCK_ALLOW_HTTP'] = allow_http
    management_port = values.get('WEBCLOCK_MANAGEMENT_HTTP_PORT')
    if management_port:
        management_port = int(management_port)
        if docker or not 1 <= management_port <= 65535 or management_port == port:
            raise ValueError('The HTTP management entry requires a separate Linux port.')
        result['management_http_port'] = management_port
    for key in ('WEBCLOCK_TLS_CERT', 'WEBCLOCK_TLS_KEY', 'WEBCLOCK_UPDATE_HOST', 'WEBCLOCK_UPDATE_CA'):
        value = values.get(key)
        if value:
            if key != 'WEBCLOCK_UPDATE_HOST':
                if docker:
                    if not value.startswith('/app/tls/') or '..' in Path(value).parts:
                        raise ValueError(key + ' must be inside /app/tls for Docker.')
                    value = str(project / 'tls' / value[len('/app/tls/'):])
                else:
                    value = str((project / value).absolute())
            result[key] = value
    pairing_port = values.get('WEBCLOCK_PAIRING_PORT')
    if pairing_port:
        if docker or not 1 <= int(pairing_port) <= 65535 or int(pairing_port) == port:
            raise ValueError('The local pairing entry requires a separate Linux port.')
        pairing = {'port': int(pairing_port)}
        for key in ('CERT', 'KEY', 'CA', 'HOST'):
            value = values.get('WEBCLOCK_PAIRING_' + key)
            if not value:
                raise ValueError('The local pairing TLS configuration is incomplete.')
            pairing[key] = value if key == 'HOST' else str((project / value).absolute())
        result['pairing'] = pairing
    return result


def validate_tls(config, managed):
    cert, key = config.get('WEBCLOCK_TLS_CERT'), config.get('WEBCLOCK_TLS_KEY')
    if bool(cert) != bool(key) or (managed and not cert and config.get('WEBCLOCK_ALLOW_HTTP') != '1'):
        raise ValueError('Managed setup needs valid HTTPS or explicit HTTP confirmation: --tls-cert FILE --tls-key FILE --tls-host NAME [--tls-ca FILE].')
    if not cert:
        return
    server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    server.load_cert_chain(cert, key)
    client = ssl.create_default_context(cafile=config.get('WEBCLOCK_UPDATE_CA'))
    name = config.get('WEBCLOCK_UPDATE_HOST') or local_host(config['host'])
    # Verify the pair, trust chain, expiry and hostname before creating credentials.
    client_in, client_out, server_in, server_out = (ssl.MemoryBIO() for _ in range(4))
    endpoints = (client.wrap_bio(client_in, client_out, server_hostname=name),
                 server.wrap_bio(server_in, server_out, server_side=True))
    completed = set()
    for _ in range(10):
        for index, endpoint in enumerate(endpoints):
            try:
                endpoint.do_handshake()
                completed.add(index)
            except ssl.SSLWantReadError:
                pass
        server_in.write(client_out.read())
        client_in.write(server_out.read())
        if len(completed) == 2:
            return
    raise ValueError('TLS certificate validation did not complete.')


def configure_transport(project, docker=False):
    """Ask twice before persisting the host's explicit HTTP choice."""
    config = configuration(project, docker)
    if config.get('WEBCLOCK_TLS_CERT') or config.get('WEBCLOCK_TLS_KEY'):
        validate_tls(config, True)
        if config['WEBCLOCK_ALLOW_HTTP'] == '0':
            return
        choice = '0'
    elif config['WEBCLOCK_ALLOW_HTTP'] == '1':
        print('已設定允許 HTTP：連線未加密，僅限可信任內網。 / HTTP enabled for trusted LAN use.')
        return
    else:
        print('未設定 TLS 憑證。 / No TLS certificate configured.')
        try:
            answer = input('需要啟用 TLS / HTTPS 嗎？[Y/n] / Enable TLS? [Y/n]: ').strip().lower()
            if answer != 'n':
                raise ValueError('請準備有效 HTTPS 憑證後重試 / Configure valid HTTPS: --tls-cert FILE --tls-key FILE --tls-host NAME [--tls-ca FILE].')
            print('HTTP 不加密密碼、登入憑證及私人資料；只適用於可信任內網，請勿對 Internet 開放。')
            print('HTTP sends passwords, credentials and private data unencrypted. Use only on a trusted LAN, never expose it to the Internet.')
            answer = input('確定不使用 TLS？輸入 HTTP 確認，其他輸入取消 / Type HTTP to confirm, otherwise cancel: ').strip()
            if answer != 'HTTP':
                raise ValueError('已取消，未啟用 HTTP。 / Cancelled; HTTP was not enabled.')
        except EOFError as error:
            raise ValueError('需要互動確認或有效 HTTPS 憑證；未啟用 HTTP。 / Interactive confirmation or valid HTTPS is required.') from error
        choice = '1'
    save_tls_environment(project, {'WEBCLOCK_ALLOW_HTTP': choice})


def save_tls_environment(project, values):
    path = project / '.env'
    if path.is_symlink() or not path.is_file():
        raise ValueError('.env must be a regular file.')
    contents = path.read_text()
    for key, value in values.items():
        contents = re.sub(r'^[ \t]*(?:export[ \t]+)?' + key + r'[ \t]*=.*(?:\n|$)', '', contents, flags=re.MULTILINE)
        if value is None:
            continue
        if any(char.isspace() or char in '\"\'\\' for char in value):
            raise ValueError('TLS settings must not contain whitespace, quotes or backslashes.')
        contents = contents.rstrip('\n') + f'\n{key}={value}\n'
    if contents == path.read_text():
        return
    with tempfile.NamedTemporaryFile(mode='w', dir=project, prefix='.env.transport.', delete=False) as stream:
        temporary = Path(stream.name)
        try:
            stream.write(contents)
            stream.flush()
            os.fsync(stream.fileno())
            os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


def configure_local_https(project, docker, hostname, *, dual=False):
    from scripts.local_tls import create, lan_host, sync_directory, validate_lan_binding

    host, _ = lan_host(hostname)
    config = configuration(project, docker)
    if dual and (docker or 'pairing' in config):
        raise ValueError('Full dual mode needs a Linux setup without a separate pairing listener.')
    relative = {'WEBCLOCK_TLS_CERT': 'cert.pem', 'WEBCLOCK_TLS_KEY': 'key.pem', 'WEBCLOCK_UPDATE_CA': 'ca.pem'}
    files = {key: str(project / 'tls/local' / name) for key, name in relative.items()}
    if any(config.get(key) not in (None, filename) for key, filename in files.items()):
        raise ValueError('Local HTTPS cannot replace an existing TLS identity.')
    if config.get('WEBCLOCK_UPDATE_HOST') not in (None, host):
        raise ValueError('Local HTTPS cannot change an existing TLS hostname.')
    values = dict(WEBCLOCK_ALLOW_HTTP='0', WEBCLOCK_UPDATE_HOST=host)
    if dual:
        try:
            validate_lan_binding(host, config['host'])
        except OSError as error:
            raise ValueError(f'Cannot serve {host} on this host. Use its LAN IP or a .local name that resolves to it.') from error
        create(project, host, 443)
        values.update(PORT='443', WEBCLOCK_MANAGEMENT_HTTP_PORT='80', WEBCLOCK_LAN_HTTP='1')
    else:
        create(project, host, config['port'])
    validate_tls(dict(config, **files, **values), True)
    prefix = '/app/tls/local' if docker else str(project / 'tls/local')
    save_tls_environment(project, dict(values, **{key: f'{prefix}/{name}' for key, name in relative.items()}))
    if dual:
        sync_directory(project)


def configure_pairing_https(project, hostname, port):
    from scripts.local_tls import create, lan_host

    host, _ = lan_host(hostname)
    config = configuration(project)
    if not 1 <= port <= 65535 or port == config['port']:
        raise ValueError('The pairing HTTPS port must differ from the existing web port.')
    if 'pairing' not in config:
        try:
            with socket.socket() as probe:
                probe.bind((host, port))
        except OSError as error:
            raise ValueError(f'Cannot bind pairing HTTPS to {host}:{port}. Check the LAN address and port.') from error
    create(project, host, port, 'pairing')
    folder = project / 'tls/pairing'
    validate_tls(dict(config, WEBCLOCK_TLS_CERT=str(folder / 'cert.pem'),
                      WEBCLOCK_TLS_KEY=str(folder / 'key.pem'), WEBCLOCK_UPDATE_CA=str(folder / 'ca.pem'),
                      WEBCLOCK_UPDATE_HOST=host), True)
    save_tls_environment(project, {'WEBCLOCK_PAIRING_PORT': str(port),
                                   'WEBCLOCK_PAIRING_CERT': str(folder / 'cert.pem'),
                                   'WEBCLOCK_PAIRING_KEY': str(folder / 'key.pem'),
                                   'WEBCLOCK_PAIRING_CA': str(folder / 'ca.pem'),
                                   'WEBCLOCK_PAIRING_HOST': host})
    print('Desktop pairing profile: ' + str(folder / 'pairing.json'))
    print('Mobile pairing QR page: ' + str(folder / 'pairing.html'))


def local_host(host):
    return {'0.0.0.0': '127.0.0.1', '::': '::1'}.get(host, host)


def prepare(project, kind, mode, project_id, existing, guard_only=False):
    marker = project / MARKER
    config = configuration(project, kind == 'docker')
    state = Path(config['state'])
    if state.is_symlink() or state.resolve() != state.absolute() or state == project or state in project.parents:
        raise ValueError('State directory must not be a symlink or overlap the project root.')
    for reserved in (project / '.git', project / 'venv', project / 'scripts'):
        if state == reserved or reserved in state.parents:
            raise ValueError('State directory overlaps installed program files.')
    if state.exists() and not state.is_dir():
        raise ValueError('State directory must be a directory.')
    try:
        protected_paths(project, (state, Path(config['notes'])))
    except RuntimeError as error:
        raise ValueError(str(error)) from error
    expected = {'version': 1, 'kind': kind, 'mode': mode, 'project': project_id, 'config': config}
    if marker.is_symlink():
        raise ValueError('Install marker must not be a symlink.')
    if marker.exists():
        saved = json.loads(marker.read_text())
        if (not isinstance(saved, dict)
                or any(saved.get(key) != expected[key] for key in ('version', 'kind', 'mode', 'project'))
                or not isinstance(saved.get('config'), dict)
                or any(saved['config'].get(key) != config[key] for key in ('state', 'notes'))):
            raise ValueError('Unfinished install identity or state directory differs. Restore its options and .env before retrying.')
        auth = authorization_state(state)
        if auth and auth['mode'] == 'managed' and mode != 'managed':
            raise ValueError('Protected data cannot be installed in self mode.')
    else:
        if existing or (state.exists() and any(state.iterdir())):
            raise ValueError('Existing installation/data found. Use the updater or documented mode-change procedure.')
        for notes in (project / 'manual_notes.json', Path(config['notes'])):
            if notes.is_symlink() or (notes.exists() and (not notes.is_file() or json.loads(notes.read_text()) != [])):
                raise ValueError('Existing reminder data found; back it up and use the documented migration procedure.')
    if guard_only:
        return
    validate_tls(config, mode == 'managed')
    if not existing and kind == 'systemd':
        family = socket.AF_INET6 if ':' in config['host'] else socket.AF_INET
        for setting, port in (('PORT', config['port']), ('WEBCLOCK_MANAGEMENT_HTTP_PORT', config.get('management_http_port'))):
            if port is None:
                continue
            with socket.socket(family) as listener:
                listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                try:
                    listener.bind((config['host'], port))
                except OSError as exc:
                    advice = 'Stop the conflicting service'
                    if not config.get('management_http_port'):
                        advice += f' or change {setting} in .env'
                    raise ValueError(f"Port {port} is unavailable. {advice}: {exc}") from exc
    if not marker.exists() or saved != expected:
        # Port/TLS corrections may resume an incomplete install; identity and data stay fixed.
        with tempfile.NamedTemporaryFile(mode='w', dir=project, prefix=MARKER + '.', delete=False) as stream:
            json.dump(expected, stream)
        Path(stream.name).replace(marker)
    print(config['state'])


def wait_ready(project, record, timeout=60, *, verify_advertised_host=False):
    config = record['config']
    version = (project / 'VERSION').read_text().strip()
    host = 'host.docker.internal' if record['kind'] == 'docker' else local_host(config['host'])
    if verify_advertised_host and config.get('management_http_port'):
        host = config.get('WEBCLOCK_UPDATE_HOST') or host
    if ':' in host:
        host = '[' + host + ']'
    url = '{}://{}:{}'.format('https' if config.get('WEBCLOCK_TLS_CERT') else 'http', host, config['port'])
    targets = [(url, update_tls_handler(project, config))]
    if config.get('management_http_port'):
        targets.append((f"http://{host}:{config['management_http_port']}", None))
    pairing = config.get('pairing')
    if pairing:
        pairing_tls = update_tls_handler(project, dict(WEBCLOCK_TLS_CERT=pairing['CERT'],
                                                        WEBCLOCK_UPDATE_CA=pairing['CA'],
                                                        WEBCLOCK_UPDATE_HOST=pairing['HOST']))
        targets.append((f"https://{pairing['HOST']}:{pairing['port']}", pairing_tls))
    deadline, last_error = time.monotonic() + timeout, 'No response'
    while time.monotonic() < deadline:
        try:
            for url, tls in targets:
                health = check_public_health(url, deployment_mode=record['mode'], tls_handler=tls)
                if health.get('version') != version:
                    raise RuntimeError('Running version does not match the installed release.')
            return
        except (OSError, ValueError, RuntimeError) as error:
            last_error = str(error)
        time.sleep(min(1, max(0, deadline - time.monotonic())))
    raise RuntimeError('HTTP(S) /api/health did not become ready: ' + last_error)


def print_urls(record):
    config = record['config']
    tls = bool(config.get('WEBCLOCK_TLS_CERT'))
    hosts = [config.get('WEBCLOCK_UPDATE_HOST')] if tls else []
    if not hosts or not hosts[0]:
        host = config['host']
        if host not in ('0.0.0.0', '::'):
            hosts = [host]
        elif record['kind'] == 'docker':
            # The helper runs in a container; only the caller can identify the host.
            hosts = [os.environ.get('WEBCLOCK_INSTALL_HOST') or 'localhost']
        else:
            try:
                hosts = sorted({entry[4][0] for entry in socket.getaddrinfo(socket.gethostname(), None)
                                if not entry[4][0].startswith(('127.', '::1'))})
            except socket.gaierror:
                hosts = []
            if not hosts:
                hosts = [socket.gethostname()]
    for host in hosts:
        if ':' in host:
            host = '[' + host + ']'
        base = '{}://{}:{}'.format('https' if tls else 'http', host, config['port'])
        print('Clock: ' + base + '/')
        print('Management: ' + base + '/admin')
        if config.get('management_http_port'):
            print("LAN management: http://{}:{}/admin".format(host, config['management_http_port']))
    if record['kind'] == 'docker' and hosts == ['localhost']:
        print('Other devices: replace localhost with this Docker host\'s LAN IP address.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('guard', 'prepare', 'transport', 'auth-needed', 'wait', 'complete', 'port',
                                           'tls-files', 'local-https', 'pairing-https'))
    parser.add_argument('--project', type=Path, default=Path.cwd())
    parser.add_argument('--kind', choices=('docker', 'systemd'), default='systemd')
    parser.add_argument('--mode', choices=('self', 'managed'), default='self')
    parser.add_argument('--project-id')
    parser.add_argument('--existing', action='store_true')
    parser.add_argument('--tls-host')
    parser.add_argument('--dual', action='store_true', help='enable full HTTP and HTTPS during local HTTPS setup')
    parser.add_argument('--pairing-port', type=int, default=8443)
    args = parser.parse_args()
    project = args.project.resolve()
    if args.action == 'pairing-https':
        if args.kind != 'systemd':
            raise ValueError('The bundled Docker setup does not publish a separate pairing port.')
        configure_pairing_https(project, args.tls_host or '', args.pairing_port)
        return
    if args.action == 'local-https':
        configure_local_https(project, args.kind == 'docker', args.tls_host or '', dual=args.dual)
        return
    if args.action == 'transport':
        configure_transport(project, args.kind == 'docker')
        return
    if args.action in ('guard', 'prepare'):
        prepare(project, args.kind, args.mode, args.project_id or str(project), args.existing, args.action == 'guard')
        return
    record = json.loads((project / MARKER).read_text())
    if args.action == 'port':
        print(record['config']['port'])
    elif args.action == 'tls-files':
        for key in ('WEBCLOCK_TLS_CERT', 'WEBCLOCK_TLS_KEY'):
            if record['config'].get(key):
                print(record['config'][key])
        if 'pairing' in record['config']:
            for key in ('CERT', 'KEY', 'CA'):
                print(record['config']['pairing'][key])
    elif args.action == 'auth-needed':
        auth = authorization_state(Path(record['config']['state']))
        if auth and auth['mode'] == 'managed':
            if record['mode'] != 'managed':
                raise ValueError('Protected data cannot be installed in self mode.')
            print('no')
        else:
            print('yes')
    elif args.action == 'wait':
        wait_ready(project, record, verify_advertised_host=True)
    else:
        print_urls(record)
        (project / MARKER).unlink()


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, RuntimeError) as error:
        sys.exit('Install check failed: ' + str(error))
