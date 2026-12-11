"""Web controls for the local WebClock connection settings."""
import hashlib
import hmac
import ipaddress
import os
from pathlib import Path
import sqlite3
import time

from flask import Blueprint, Response, abort, g, jsonify, render_template, request, url_for

from webclock.api.updates import platform_info, updater_request
from webclock.auth import http_access_enabled
from webclock.csrf import same_origin
from webclock.services import security_activity
from webclock.services.auth_service import AuthError
from webclock.services.device_access_service import AccessError
from webclock.translations.security import SECURITY_TRANSLATIONS


LAN = tuple(ipaddress.ip_network(block) for block in ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16', 'fc00::/7'))
ACTIVITY_ROUTES = {
    ('POST', '/api/v1/devices/pairing-code'): 'invite_create',
    ('DELETE', '/api/v1/devices/pairing-code'): 'invite_close',
    ('POST', '/api/v1/mobile/devices/pairing-code'): 'invite_create',
    ('DELETE', '/api/v1/mobile/devices/pairing-code'): 'invite_close',
    ('POST', '/api/v1/groups/<group_id>/invite'): 'invite_create',
    ('DELETE', '/api/v1/groups/<group_id>/invite'): 'invite_close',
    ('POST', '/api/v1/mobile/groups/<group_id>/invite'): 'invite_create',
    ('DELETE', '/api/v1/mobile/groups/<group_id>/invite'): 'invite_close',
    ('POST', '/api/v2/device/join'): 'device_join',
    ('POST', '/api/v2/device/token/join'): 'device_join',
    ('POST', '/api/v1/devices/<device_id>/unpair'): 'device_unpair',
    ('DELETE', '/api/v1/devices/<device_id>'): 'device_revoke',
    ('DELETE', '/api/v1/mobile/devices/<device_id>'): 'device_revoke',
    ('POST', '/api/v2/device/token/unpair'): 'device_unpair',
    ('POST', '/api/v2/device/leave'): 'device_unpair',
    ('POST', '/api/v2/device/token/leave'): 'device_unpair',
    ('DELETE', '/api/v1/control-clients/<client_id>'): 'client_revoke',
    ('POST', '/api/v1/mobile/auth/revoke'): 'client_revoke',
}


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


def register_security(app, auth, context, devices, access, notes):
    api = Blueprint('security', __name__)

    def owner_id():
        return getattr(g, 'owner_id', None) or auth().owner_id()

    def scope(owner):
        return f'{g.deployment_mode}:{owner}'

    def history_path():
        return security_activity.database_path(devices().path.parent, Path(notes()))

    def actor():
        if getattr(g, 'control_client', None):
            return 'mobile'
        if request.blueprint == 'managed_device':
            return 'device'
        return 'self' if g.deployment_mode == 'self' else 'admin'

    @app.after_request
    def record_access_change(response):
        route = request.url_rule
        action = ACTIVITY_ROUTES.get((request.method, route.rule)) if route else None
        if not action or not (200 <= response.status_code < 300 or response.status_code == 412):
            return response
        if action == 'device_join' and response.status_code != 201:
            return response
        arguments = request.view_args or {}
        target = (arguments.get('group_id') or arguments.get('device_id') or arguments.get('client_id')
                  or getattr(g, 'security_target', None))
        owner = owner_id()
        if action == 'device_join':
            identity = (response.get_json(silent=True) or {}).get('identity', {})
            target, owner = identity.get('device_id'), identity.get('owner_id')
            if not owner or not target:
                return response
        if action == 'device_unpair' and request.blueprint == 'managed_device' and not target:
            return response  # A retried unpair acknowledgement changes no authorization.
        if action == 'client_revoke' and target is None:
            target = (getattr(g, 'control_client', None) or {}).get('id')
        security_activity.record(history_path(), scope(owner), actor(), action,
                                 'succeeded' if response.status_code < 300 else 'failed', target)
        return response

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
        service = access(read_only=True)
        device_state = devices()
        owner = owner_id()
        try:
            paired = service.device_ids(owner)
            other_owners = service.device_ids() - paired if g.deployment_mode == 'self' else None
            state.update(device_state.transport_summary(paired, exclude=other_owners))
        except (OSError, ValueError):
            state.update(https_online=None, https_known=None, unknown_devices=None)
        try:
            state['invites'] = [dict(invite, cancel_url=url_for('groups.invite', group_id=invite['group_id'])
                                    if invite['group_id'] else url_for('server_api.management.device_pairing_code'))
                                for invite in service.list_active_invites(owner)]
        except (AccessError, OSError, ValueError):
            state['invites'] = None
        try:
            events = security_activity.recent(history_path(), scope(owner))
        except (OSError, sqlite3.Error):
            events = None
        state['activity'] = events
        if events:
            try:
                group_names = {row['id']: row['name'] for row in service.list_groups(owner)}
                unpaired_names = {row['id']: row['name'] for row in service.list_unpaired(owner)}
                for event in events:
                    names = group_names if event['action'].startswith('invite_') else unpaired_names
                    event['target_name'] = names.get(event['target'])
            except (AccessError, OSError):
                pass
            if any(event['actor'] == 'admin' for event in events):
                state['administrator'] = next((account['username'] for account in auth().list_accounts()
                                               if account['owner_id'] == owner), None)
        state.update(available=reply['ok'], reason=reply.get('error'),
                     secure=request.is_secure, self_mode=g.deployment_mode == 'self',
                     server_time=int(time.time() * 1000),
                     http_login=http_access_enabled(), lan_http=os.getenv('WEBCLOCK_LAN_HTTP') == '1',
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
        if action == 'apply':
            data['activity_scope'] = scope(owner_id())
        reply = host_request(action, data)
        event = {'apply': 'connection_apply', 'confirm': 'connection_confirm', 'revert': 'connection_revert'}[action]
        if action == 'apply':
            event = {'import': 'certificate_import', 'generate': 'certificate_generate'}.get(data['source'], event)
        mode = data.get('mode')
        security_activity.record(history_path(), scope(owner_id()), actor(), event,
                                 'queued' if reply['ok'] else 'failed', mode if mode in ('http', 'https', 'dual') else None)
        if not reply['ok']:
            return jsonify(code=reply['error']), 409
        return jsonify(reply['status']), 202

    app.register_blueprint(api)
