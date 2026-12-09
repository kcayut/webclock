"""Web controls for the local WebClock connection settings."""
import hashlib
import hmac
import ipaddress
import os

from flask import Blueprint, Response, abort, g, jsonify, render_template, request

from webclock.api.updates import platform_info, updater_request
from webclock.csrf import same_origin
from webclock.services.auth_service import AuthError
from webclock.translations.security import SECURITY_TRANSLATIONS


LAN = tuple(ipaddress.ip_network(block) for block in ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', 'fc00::/7'))


def is_lan(address):
    try:
        source = ipaddress.ip_address(address)
    except ValueError:
        return False
    if source.version == 6 and source.ipv4_mapped is not None:
        source = source.ipv4_mapped
    return source.is_loopback or source.is_link_local or any(source in network for network in LAN)


def key_hash():
    value = os.getenv('WEBCLOCK_SELF_UPDATE_KEY_SHA256', '')
    return value if len(value) == 64 and all(code in '0123456789abcdef' for code in value) else ''


def register_security(app, auth, context, devices, access):
    api = Blueprint('security', __name__)

    @app.before_request
    def restrict_plain_http():
        if os.getenv('WEBCLOCK_LAN_HTTP') == '1' and not request.is_secure:
            if not is_lan(request.remote_addr) or request.headers.get('Forwarded') or request.headers.get('X-Forwarded-For'):
                abort(403)

    @api.before_request
    def authorize():
        if not same_origin():
            return jsonify(code='cross_origin_forbidden'), 403
        if g.deployment_mode == 'managed' and auth().is_admin(getattr(g, 'owner_id', None)):
            return None
        if g.deployment_mode != 'self':
            return jsonify(code='admin_required'), 403

    @api.after_request
    def private(response):
        response.headers['Cache-Control'] = 'no-store'
        return response

    def available():
        return platform_info()['update_provider'] == 'systemd'

    def host_request(action, values=None):
        if not available():
            return {'ok': False, 'error': 'unsupported', 'status': {}}
        try:
            return updater_request('security_' + action, **(values or {}))
        except (OSError, ValueError):
            return {'ok': False, 'error': 'updater_unavailable', 'status': {}}

    @api.get('/security')
    def page():
        view = context()
        return render_template('security.html', **view, labels=SECURITY_TRANSLATIONS[view['language']],
                               security_languages=SECURITY_TRANSLATIONS)

    @api.get('/api/security')
    def status():
        reply = host_request('status')
        state = reply['status']
        if reply['ok']:
            state.update(devices().transport_summary(access(read_only=True).device_ids()))
        state.update(available=reply['ok'], reason=reply.get('error'),
                     secure=request.is_secure, self_mode=g.deployment_mode == 'self',
                     writable=reply['ok'] and request.is_secure
                              and (g.deployment_mode == 'managed' or bool(key_hash())))
        return jsonify(state)

    @api.get('/api/security/ca')
    def ca():
        if not request.is_secure:
            return jsonify(code='https_required'), 403
        reply = host_request('ca')
        if not reply['ok']:
            return jsonify(code=reply['error']), 404
        return Response(reply['status']['ca'], mimetype='application/x-pem-file',
                        headers={'Content-Disposition': 'attachment; filename="webclock-ca.pem"'})

    @api.post('/api/security/<action>')
    def change(action):
        if action not in ('apply', 'confirm', 'revert'):
            abort(404)
        if not request.is_secure:
            return jsonify(code='https_required'), 403
        if not request.is_json or not request.content_length or request.content_length > 48000:
            return jsonify(code='invalid_request'), 400
        data = request.get_json(silent=True)
        fields = {'mode', 'revision', 'http_port', 'hostname', 'source', 'material',
                  'confirm_http', 'confirm_identity'} if action == 'apply' else {'revision'}
        if not isinstance(data, dict) or set(data) != fields | {'credential'}:
            return jsonify(code='invalid_request'), 400
        credential = data.pop('credential')
        if not isinstance(data['revision'], str) or len(data['revision']) != 64:
            return jsonify(code='invalid_request'), 400
        if not isinstance(credential, str) or not 1 <= len(credential) <= 512:
            return jsonify(code='reauthentication_required'), 403
        if g.deployment_mode == 'self':
            if not key_hash() or not hmac.compare_digest(hashlib.sha256(credential.encode()).hexdigest(), key_hash()):
                return jsonify(code='reauthentication_required'), 403
        else:
            username = next(account['username'] for account in auth().list_accounts()
                            if account['owner_id'] == g.owner_id)
            try:
                auth().verify_admin(username, credential, request.remote_addr)
            except AuthError as error:
                return jsonify(code=error.code), error.status
        if action == 'apply' and (type(data['http_port']) is not int
                                  or any(not isinstance(data[field], str)
                                         for field in ('mode', 'source', 'hostname', 'revision'))):
            return jsonify(code='invalid_request'), 400
        reply = host_request(action, data)
        if not reply['ok']:
            return jsonify(code=reply['error']), 409
        return jsonify(reply['status']), 202

    app.register_blueprint(api)
