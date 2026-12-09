"""Create the private TLS identity and public enrollment material for a LAN install."""

import base64
from datetime import datetime, timedelta, timezone
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import tempfile

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID


def lan_host(value):
    value = value.lower()
    try:
        address = ipaddress.IPv4Address(value)
    except ValueError:
        if len(value) > 80 or not re.fullmatch(r'(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+local', value):
            raise ValueError('Local HTTPS requires a LAN IPv4 address or a resolvable .local hostname.')
        return value, x509.DNSName(value)
    if not any(address in ipaddress.ip_network(network) for network in ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')):
        raise ValueError('Local HTTPS requires a private LAN address.')
    return value, x509.IPAddress(address)


def validate_lan_binding(host, listener):
    family = socket.AF_INET6 if ':' in listener else socket.AF_INET
    flags = socket.AI_V4MAPPED if family == socket.AF_INET6 else 0
    address = socket.getaddrinfo(host, 0, family, socket.SOCK_STREAM, flags=flags)[0][4]
    ip = ipaddress.ip_address(address[0])
    if ip.version == 6 and ip.ipv4_mapped:
        ip = ip.ipv4_mapped
    if ip.is_loopback or ip.is_unspecified or ip.is_multicast:
        raise OSError('The advertised address is not reachable from the LAN.')
    with socket.socket(family) as probe:
        probe.bind(address)
        if listener not in ('0.0.0.0', '::'):
            addresses = socket.getaddrinfo(listener, 0, family, socket.SOCK_STREAM)
            if address[0] not in {entry[4][0] for entry in addresses}:
                raise OSError('The service listens on a different address.')


def sync_directory(directory):
    descriptor = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def create(project, hostname, port, directory='local'):
    host, san = lan_host(hostname)
    url = f'https://{host}' + (f':{port}' if port != 443 else '')
    tls = project / 'tls'
    target = tls / directory
    if tls.is_symlink() or target.is_symlink():
        raise ValueError('TLS directories must not be symlinks.')
    tls.mkdir(mode=0o700, exist_ok=True)
    if not tls.is_dir() or tls.stat().st_mode & 0o022:
        raise ValueError('The TLS parent directory must be writable only by its owner.')
    if target.exists():
        names = ('ca.pem', 'cert.pem', 'key.pem', 'pairing.json')
        if directory == 'local':
            names += ('pairing.html',)
        for name in names:
            path = target / name
            if path.is_symlink() or not path.is_file():
                raise ValueError('The saved local TLS identity is incomplete.')
        if target.stat().st_mode & 0o077 or (target / 'key.pem').stat().st_mode & 0o077:
            raise ValueError('The saved TLS directory and private key must be private.')
        root = x509.load_pem_x509_certificate((target / 'ca.pem').read_bytes())
        profile = pairing_profile(url, root)
        if json.loads((target / 'pairing.json').read_text()) != profile:
            raise ValueError('The saved pairing file does not match the TLS identity, address or port.')
        page = target / 'pairing.html'
        if page.is_symlink() or (page.exists() and (not page.is_file() or qr_profile(profile) not in page.read_text())):
            raise ValueError('The saved QR page does not match the TLS identity.')
        if not page.exists():
            # Older pairing-only installations saved just the USB profile.
            with tempfile.TemporaryDirectory(prefix='.qr-', dir=target) as temporary:
                write_qr_page(project, Path(temporary) / page.name, profile)
                (Path(temporary) / page.name).replace(page)
        return
    with tempfile.TemporaryDirectory(prefix='.local-', dir=tls) as temporary:
        staging = Path(temporary)
        now = datetime.now(timezone.utc)
        authority = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'WebClock Local')])
        issuer = ec.generate_private_key(ec.SECP256R1())
        key = ec.generate_private_key(ec.SECP256R1())

        def certificate(subject, public_key, days):
            return (x509.CertificateBuilder().subject_name(subject).issuer_name(authority)
                    .public_key(public_key).serial_number(x509.random_serial_number())
                    .not_valid_before(now - timedelta(days=1)).not_valid_after(now + timedelta(days=days)))

        root = (certificate(authority, issuer.public_key(), 3660)
                .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
                .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
                .add_extension(x509.SubjectKeyIdentifier.from_public_key(issuer.public_key()), critical=False)
                .sign(issuer, hashes.SHA256()))
        leaf = (certificate(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, host)]), key.public_key(), 3650)
                .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
                .add_extension(x509.SubjectAlternativeName([san]), critical=False)
                .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(issuer.public_key()), critical=False)
                .add_extension(x509.KeyUsage(True, False, False, False, False, False, False, False, False), critical=True)
                .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
                .sign(issuer, hashes.SHA256()))
        (staging / 'ca.pem').write_bytes(root.public_bytes(serialization.Encoding.PEM))
        (staging / 'cert.pem').write_bytes(leaf.public_bytes(serialization.Encoding.PEM))
        (staging / 'key.pem').write_bytes(key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
        # The one-time issuer key never leaves memory.
        profile = pairing_profile(url, root)
        (staging / 'pairing.json').write_text(json.dumps(profile, separators=(',', ':')) + '\n')
        write_qr_page(project, staging / 'pairing.html', profile)
        for path in staging.iterdir():
            path.chmod(0o600)
            with path.open('rb') as stream:
                os.fsync(stream.fileno())
        sync_directory(staging)
        staging.rename(target)
        sync_directory(tls)
        sync_directory(project)


def pairing_profile(url, root):
    der = root.public_bytes(serialization.Encoding.DER)
    return {'url': url, 'ca': base64.b64encode(der).decode('ascii')}


def qr_profile(profile):
    return 'const profile=' + json.dumps(profile) + ';'


def write_qr_page(project, path, profile):
    js = (project / 'static/vendor/qrcode.js').read_text()
    path.write_text(
        '<!doctype html><html lang="zh-Hant"><meta charset="utf-8"><title>WebClock Server</title>'
        '<h1>連結 WebClock Server</h1><p>請用 WebClock App 掃描伺服器 QR Code。</p>'
        '<p id="address"></p><div id="qr"></div><script>' + js + '</script><script>'
        + qr_profile(profile) +
        'document.getElementById("address").textContent=profile.url;'
        'const qr=qrcode(0,"L");qr.addData("WEBCLOCK-SERVER:" + JSON.stringify(profile));qr.make();'
        'document.getElementById("qr").innerHTML=qr.createSvgTag(5,20);</script></html>')
    path.chmod(0o600)
