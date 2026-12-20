"""Versioned display-device transport; administrator cookies never grant access."""
import hmac
import re
import time

from flask import Blueprint, current_app, g, jsonify, request
from webclock import __version__

from webclock.auth import client_transport_allowed
from webclock.csrf import same_origin
from webclock.services import local_alarms, retention as mode_retention
from webclock.services.alarm_events import event_scope
from webclock.services.auth_service import AuthStateError
from webclock.services.control_service import ControlError
from webclock.services.device_access_service import AccessError
from webclock.services.device_service import REPORT_FIELDS, _capabilities, _identifier, _text
from webclock.services.storage import storage_lock, revision


DEVICE_COOKIE = 'webclock_device'
COOKIE_SECONDS = 365 * 24 * 60 * 60
NATIVE_ENDPOINTS = {'managed_device.token_prepare', 'managed_device.token_join', 'managed_device.token_leave',
                    'managed_device.token_unpair'}


def managed_device_api(access_provider, device_provider, auth_provider, display_provider, alarms_provider,
                       display_revision_provider=None, ringtone_provider=None, alarm_snapshot_provider=None):
    api = Blueprint('managed_device', __name__, url_prefix='/api/v2/device')

    def failure(error):
        response = jsonify(code=error.code, error=str(error))
        response.status_code = error.status
        if error.retry_after:
            response.headers['Retry-After'] = str(error.retry_after)
        return response

    api.register_error_handler(AccessError, failure)

    @api.errorhandler(AuthStateError)
    def invalid_auth(error):
        return failure(AccessError('Authorization state requires host recovery', 503, 'access_not_ready'))

    @api.errorhandler(OSError)
    def storage_failure(error):
        return failure(AccessError('Unable to save device state', 500, 'storage_failure'))

    @api.errorhandler(ValueError)
    @api.errorhandler(TypeError)
    def invalid_input(error):
        return failure(AccessError('Invalid device request', 400, 'invalid_request'))

    @api.after_request
    def private_response(response):
        response.headers.setdefault('Cache-Control', 'private, no-cache' if request.method in ('GET', 'HEAD')
                                    and response.status_code in (200, 304) else 'no-store')
        if request.endpoint in ('managed_device.identity', 'managed_device.prepare', 'managed_device.join',
                                'managed_device.retention'):
            response.headers['Cache-Control'] = 'no-store'
        if request.endpoint == 'managed_device.identity' and response.status_code in (401, 403):
            # A rejected credential must never qualify for the legacy shared fallback.
            if DEVICE_COOKIE in request.cookies or request.headers.get('Authorization'):
                response.headers['X-WebClock-Deployment-Mode'] = 'restricted'
            elif response.status_code == 401 or g.deployment_mode == 'managed':
                response.headers['X-WebClock-Deployment-Mode'] = (
                    'managed' if request.environ.get('webclock.surface') == 'display' else g.deployment_mode)
        if (display_revision_provider and request.endpoint == 'managed_device.display'
                and response.status_code in (200, 304)):
            response.headers['X-WebClock-Display-Revision'] = display_revision_provider()
        response.headers['X-Content-Type-Options'] = 'nosniff'
        response.headers.pop('Access-Control-Allow-Origin', None)
        return response

    def owner():
        auth = auth_provider()
        access = access_provider()
        token = getattr(g, 'device_token', None)
        digest = access._credential_digest(token)
        state = access._load()
        row = access._device_for_digest(state, digest)
        if row is not None:
            g.retention_row = row
            retiring = request.endpoint in ('managed_device.leave', 'managed_device.token_leave',
                                            'managed_device.token_unpair', 'managed_device.unpair_ack')
            access._check_mode(row, retention_only=retiring)
            if retiring:
                g.owner_id = row['owner_id']
                return g.owner_id
        if row is None and request.endpoint not in ('managed_device.prepare', 'managed_device.join',
                                                     'managed_device.token_prepare', 'managed_device.token_join'):
            unpaired = access._unpaired_for_digest(state, digest)
            if unpaired is not None:
                # A retired credential may receive only its terminal response, even if its owner is dormant.
                g.owner_id = unpaired['owner_id']
                return g.owner_id
        if row is None and digest:
            row = next((value for value in state['attempts'].values()
                        if value['credential_digest'] == digest), None)
            if row and row['device_id'] is None and access._predates_scope(row):
                row = None
        selected = row['owner_id'] if row else auth.owner_id()
        if not auth.owner_active(selected):
            raise AccessError('Data owner is dormant', 403, 'device_authorization_revoked')
        g.owner_id = selected
        return selected

    def identity_scope(identity):
        value = dict(identity)
        state = auth_provider().state()
        item = state.get('mode_policy', {}).get('device:' + identity['device_id'], {})
        if state.get('scope_changed_at') or item:
            value['identity_revision'] = revision([value['identity_revision'], state['generation'], item.get('revision')])
        return value

    def cookie_path():
        return request.script_root.rstrip('/') + '/api/v2/device'

    def authorize():
        """Called by the app guard before its CSRF check, including in self mode."""
        g.device_bearer_authenticated = False
        if not same_origin():
            raise AccessError('Cross-origin device access is forbidden', 403, 'cross_origin_forbidden')
        if auth_provider().mode() == 'managed' and not client_transport_allowed():
            raise AccessError('HTTPS is required for device access', 403, 'https_required')
        authorization = request.headers.get('Authorization')
        if request.endpoint in NATIVE_ENDPOINTS:
            if request.endpoint == 'managed_device.token_unpair' and not request.is_secure:
                raise AccessError('HTTPS is required to unpair a device', 403, 'https_required')
            # This separate JSON transport never accepts ambient browser cookies.
            # The marker is not authentication: prepare grants no authority, and
            # join still needs both the prepared secret and a valid invitation.
            if (not request.is_json or request.headers.get('X-WebClock-Client') != 'native-v1'
                    or request.headers.get('Cookie') or request.headers.get('Origin')
                    or request.headers.get('Referer')
                    or any(key.lower().startswith('sec-fetch-') for key in request.headers.keys())):
                raise AccessError('A native JSON client is required', 403, 'native_client_required')
            if authorization and not authorization.startswith('Bearer '):
                raise AccessError('A device credential is required', 401, 'device_authentication_required')
            g.device_token = authorization[7:] if authorization else None
            if request.endpoint == 'managed_device.token_leave':
                access_provider().authorize_leave(g.device_token, owner())
            g.device_native_request = True
            return None
        token = request.cookies.get(DEVICE_COOKIE)
        if request.endpoint == 'managed_device.retention':
            if authorization and not authorization.startswith('Bearer '):
                raise AccessError('A device credential is required', 401, 'device_authentication_required')
            g.retention_row = access_provider().retention_row(authorization[7:] if authorization else token)
            g.owner_id = g.retention_row['owner_id']
            g.device_bearer_authenticated = bool(authorization)
            return None
        if authorization:
            if (request.endpoint in ('managed_device.prepare', 'managed_device.join', 'managed_device.leave',
                                     'managed_device.unpair_ack')
                    or not authorization.startswith('Bearer ')):
                raise AccessError('A device credential is required', 401, 'device_authentication_required')
            token = authorization[7:]
            g.device_token = token
            g.device_identity = access_provider().authenticate(token, owner())
            g.device_bearer_authenticated = True
        g.device_token = token
        if request.endpoint in ('managed_device.voice_upload', 'managed_device.voice_result',
                                'managed_device.voice_pending', 'managed_device.voice_training',
                                'managed_device.voice_feedback', 'managed_device.voice_phrase'):
            if not g.device_bearer_authenticated:
                raise AccessError('A device Bearer credential is required', 401, 'device_authentication_required')
            if not request.is_secure:
                raise AccessError('HTTPS is required for voice upload', 403, 'https_required')
        if request.endpoint == 'managed_device.leave':
            return access_provider().authorize_leave(token, owner())
        if request.endpoint == 'managed_device.unpair_ack':
            return access_provider().authorize_unpair_ack(token, owner())
        if request.endpoint in ('managed_device.prepare', 'managed_device.join'):
            return None
        if request.endpoint == 'managed_device.identity':
            g.device_identity_result = access_provider().identity(token, owner())
        elif not g.device_bearer_authenticated:
            g.device_identity = access_provider().authenticate(token, owner())
        return None

    @api.record_once
    def install_authorizer(state):
        state.app.extensions['webclock_device_authorize'] = authorize

    def body(fields, required=()):
        value = request.get_json()
        if not isinstance(value, dict) or set(value) - set(fields) or set(required) - set(value):
            raise ValueError('Invalid device fields')
        return value

    @api.route('/retention', methods=['GET', 'POST'])
    def retention():
        data = body(('state', 'revision', 'counts')) if request.method == 'POST' else None
        result, status = mode_retention.exchange(auth_provider(), g.retention_row, data)
        return jsonify(result), status

    @api.route('/token/prepare', methods=['POST'])
    def token_prepare():
        value = body(('restart',))
        restart = value.get('restart', False)
        if type(restart) is not bool or (restart and not g.device_token):
            raise ValueError('Restart requires the previous device token')
        result = access_provider().prepare(owner(), request.remote_addr, g.device_token, replace_pending=restart)
        return jsonify(attempt_id=result['attempt_id'], expires_at=result['expires_at'],
                       token=result['token'] or g.device_token), 201 if result['created'] else 200

    @api.route('/token/join', methods=['POST'])
    def token_join():
        value = body(('attempt_id', 'code', 'group_id'), ('attempt_id', 'code'))
        group_id = value.get('group_id')
        if group_id is not None and (not isinstance(group_id, str) or not re.fullmatch(r'[a-f0-9]{32}', group_id)):
            raise ValueError('Invalid pairing group')
        scope = {'expected_group_id': group_id} if 'group_id' in value else {}
        result = access_provider().join(owner(), g.device_token, value['attempt_id'], value['code'],
                                        request.remote_addr, owner_allowed=auth_provider().owner_active,
                                        **scope)
        result['identity'] = identity_scope(result['identity'])
        return jsonify(schema_version=3, identity=result['identity'], server_timestamp=int(time.time() * 1000)), \
            201 if result['created'] else 200

    @api.route('/token/leave', methods=['POST'])
    def token_leave():
        body(())
        g.security_target = access_provider().leave(g.device_token, owner())
        return jsonify(status='left')

    @api.route('/token/unpair', methods=['POST'])
    def token_unpair():
        body(())
        with storage_lock:
            g.security_target = access_provider().unpair_token(g.device_token, owner())
        return jsonify(status='unpaired')

    @api.route('/unpair/ack', methods=['POST'])
    def unpair_ack():
        body(())
        with storage_lock:
            access_provider().unpair_token(g.device_token, owner(), acknowledge_only=True)
        return jsonify(status='unpaired')

    @api.route('/join/prepare', methods=['POST'])
    def prepare():
        body(())
        result = access_provider().prepare(owner(), request.remote_addr, g.device_token)
        response = jsonify(attempt_id=result['attempt_id'], expires_at=result['expires_at'])
        response.status_code = 201 if result['created'] else 200
        if result['token'] is not None:
            response.set_cookie(DEVICE_COOKIE, result['token'], max_age=COOKIE_SECONDS,
                secure=request.is_secure, httponly=True, samesite='Lax',
                path=cookie_path())
        return response

    @api.route('/identity')
    def identity():
        result = access_provider().identity(g.device_token, owner())
        if 'identity' in result:
            result['identity'] = identity_scope(result['identity'])
        return jsonify(result)

    @api.route('/join', methods=['POST'])
    def join():
        value = body(('attempt_id', 'code'), ('attempt_id', 'code'))
        result = access_provider().join(owner(), g.device_token, value['attempt_id'], value['code'],
                                        request.remote_addr, owner_allowed=auth_provider().owner_active)
        result['identity'] = identity_scope(result['identity'])
        return jsonify(schema_version=3, identity=result['identity'], server_timestamp=int(time.time() * 1000)), \
            201 if result['created'] else 200

    @api.route('/leave', methods=['POST'])
    def leave():
        body(())
        g.security_target = access_provider().leave(g.device_token, owner())
        response = jsonify(status='left')
        response.delete_cookie(DEVICE_COOKIE, path=cookie_path(),
                              secure=request.is_secure, httponly=True, samesite='Lax')
        return response

    def scoped_response(provider):
        identity = identity_scope(access_provider().authenticate(g.device_token, owner()))
        result = provider(identity)
        # A slow calendar request must not return a formerly authorized body/304.
        with storage_lock:
            current = identity_scope(access_provider().authenticate(g.device_token, owner()))
            if current['identity_revision'] != identity['identity_revision']:
                raise AccessError('Device assignment changed', 403, 'device_authorization_revoked')
            return result

    def alarm_lease_token(version, expires):
        secret = auth_provider().invite_secret().encode()
        payload = f'webclock-alarm-sync-v1:{version}:{expires}'.encode()
        return f'{expires}.{hmac.digest(secret, payload, "sha256").hex()}'

    @api.route('/display')
    def display():
        return scoped_response(display_provider)

    @api.route('/browser-alarms')
    def browser_alarms():
        return scoped_response(alarms_provider)

    @api.route('/daily-alarm', methods=['GET', 'POST'])
    def daily_alarm():
        if not g.device_bearer_authenticated:
            raise AccessError('A device credential is required', 401, 'device_authentication_required')
        if not request.is_secure:
            raise AccessError('HTTPS is required for daily alarms', 403, 'https_required')
        options = {}
        if request.method == 'POST':
            if request.args:
                raise ValueError('Unexpected alarm query')
            data = body(('generation', 'operations'), ('generation',))
            generation = data['generation']
            if 'operations' in data:
                if not isinstance(data['operations'], list):
                    raise ValueError('Invalid operations')
                options['operations'] = data['operations']
            else:
                options['create'] = True
        else:
            value = request.args.get('generation', '')
            if set(request.args) != {'generation'} or not re.fullmatch('[0-9]{1,10}', value):
                raise ValueError('Invalid generation')
            generation = int(value)
        with storage_lock:
            identity = access_provider().authenticate(g.device_token, owner())
            try:
                result, status = current_app.extensions['webclock_device_daily_alarm'](identity, generation, **options)
            except ControlError as error:
                return jsonify(code=error.code), error.status
            return jsonify(result), status, {'Cache-Control': 'no-store'}

    @api.post('/local-alarms')
    def local_alarm_mirrors():
        if not g.device_bearer_authenticated:
            raise AccessError('A device credential is required', 401, 'device_authentication_required')
        if not request.is_secure:
            raise AccessError('HTTPS is required for local alarms', 403, 'https_required')
        request.max_content_length = local_alarms.MAX_BODY
        if request.args:
            raise ValueError('Unexpected local alarm query')
        data = body(('changes',), ('changes',))
        # Optional provenance for each slot. Old firmware has no reliable
        # way to distinguish an initial BLE edit from an account rebind.
        codes = request.headers.get('X-WebClock-Alarm-Origins')
        sources = local_alarms.decode_sources(codes) if codes is not None else None
        with storage_lock:
            access = access_provider()
            identity = access.authenticate(g.device_token, owner())
            authorized = access.device_ids if g.deployment_mode == 'managed' else None
            result = device_provider().exchange_local_alarms(identity, data['changes'], native=True, sources=sources,
                                                             authorized_ids=authorized)
            return jsonify(result)

    @api.post('/alarm-events')
    def alarm_event():
        if not g.device_bearer_authenticated:
            raise AccessError('A device credential is required', 401, 'device_authentication_required')
        if not request.is_secure:
            raise AccessError('HTTPS is required', 403, 'https_required')
        with storage_lock:
            identity = access_provider().authenticate(g.device_token, owner())
            events = current_app.extensions['webclock_alarm_events']
            event_id = events.observe(identity, auth_provider().state(), request.get_json())
            return jsonify(event_id=event_id)

    @api.route('/alarm-sync', methods=['GET', 'POST'])
    def alarm_sync():
        if alarm_snapshot_provider is None:
            return jsonify(code='not_found'), 404
        if not g.device_bearer_authenticated:
            raise AccessError('A device Bearer credential is required', 401, 'device_authentication_required')
        with storage_lock:
            identity = access_provider().authenticate(g.device_token, owner())
            device_id = identity['device_id']
            devices = device_provider()
            schedule_revisions = {} if request.method == 'GET' else None
            snapshot = alarm_snapshot_provider(identity, schedule_revisions=schedule_revisions)
            if request.method in ('GET', 'HEAD'):
                lease = alarm_lease_token(snapshot['revision'], snapshot['lease']['expires_at'])
                response = jsonify(dict(snapshot, lease_token=lease, report=devices.alarm_ack(device_id),
                                        event_scope=event_scope(identity, auth_provider().state()), daily_alarm=1))
                if schedule_revisions is not None:
                    devices.record_alarm_offer(identity, snapshot, schedule_revisions)
                return response, 200, {'Cache-Control': 'no-store'}
            fields = ('revision', 'sequence', 'clock_ready', 'lease_token')
            value = body(fields, fields)
            if (type(value['sequence']) is not int or not 1 <= value['sequence'] <= 2**53 - 1
                    or type(value['clock_ready']) is not bool
                    or not isinstance(value['revision'], str) or len(value['revision']) != 64):
                raise ValueError('Invalid alarm acknowledgement')
            if value['revision'] != snapshot['revision']:
                raise AccessError('Fetch the current alarm snapshot', 409, 'alarm_snapshot_changed')
            token = value['lease_token']
            if not isinstance(token, str) or not re.fullmatch(r'[0-9]{1,16}\.[a-f0-9]{64}', token):
                raise ValueError('Invalid alarm lease')
            expires = int(token.split('.')[0])
            if (not snapshot['server_timestamp'] < expires <= snapshot['lease']['expires_at']
                    or not hmac.compare_digest(token, alarm_lease_token(value['revision'], expires))):
                raise AccessError('Fetch a fresh alarm snapshot lease', 409, 'alarm_lease_invalid')
            if device_id not in devices.ids():
                authorized = access_provider().device_ids() if g.deployment_mode == 'managed' else None
                devices.register({'id': device_id, 'name': 'WebClock device'}, authorized)
            ack = devices.acknowledge_alarms(device_id, value['revision'], value['sequence'], value['clock_ready'])
            if ack is None:
                raise AccessError('Alarm acknowledgement would move backwards', 409, 'stale_alarm_ack')
            return jsonify(report=ack)

    @api.get('/ringtones/<key>')
    def ringtone(key):
        if ringtone_provider is None:
            return jsonify(code='not_found'), 404
        return scoped_response(lambda identity: ringtone_provider(identity, key))

    @api.route('/voice', methods=['GET', 'POST'])
    def voice_upload():
        submit = current_app.extensions.get('webclock_device_voice')
        if submit is None:
            return jsonify(code='not_found'), 404
        device_id = g.device_identity['device_id']
        if request.method == 'GET':
            return submit(device_id)
        row = next((row for row in device_provider().list() if row['id'] == device_id), {})
        return submit(row.get('name') or device_id)

    @api.route('/voice/training', methods=['GET', 'POST'])
    def voice_training():
        response = current_app.make_response(current_app.extensions['webclock_device_training']())
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.post('/voice/result')
    def voice_result():
        return current_app.extensions['webclock_device_voice_result']()

    @api.get('/voice/pending')
    def voice_pending():
        response = current_app.make_response(current_app.extensions['webclock_device_voice_pending']())
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.route('/voice/phrases/<kind>', methods=['GET', 'POST'])
    def voice_phrase(kind):
        response = current_app.make_response(current_app.extensions['webclock_device_phrase'](kind))
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.get('/voice/feedback/<clip_id>')
    def voice_feedback(clip_id):
        response = current_app.make_response(current_app.extensions['webclock_device_voice_feedback'](clip_id))
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.route('/status', methods=['POST'])
    def status():
        value = body(REPORT_FIELDS | {'name', 'device_type', 'capabilities', 'acknowledged_commands'})
        # Validate all fields before reconstructing or changing observation data.
        for key in REPORT_FIELDS & value.keys():
            _text(value[key], key)
        if 'name' in value:
            _text(value['name'], 'name', 100)
        if 'device_type' in value:
            _text(value['device_type'], 'device_type', 50)
        if 'capabilities' in value:
            _capabilities(value['capabilities'])
        acknowledgements = value.get('acknowledged_commands', [])
        if not isinstance(acknowledgements, list) or len(acknowledgements) > 100:
            raise ValueError('Invalid acknowledgements')
        for command_id in acknowledgements:
            _identifier(command_id)
        with storage_lock:
            identity = identity_scope(access_provider().authenticate(g.device_token, owner()))
            devices = device_provider()
            device_id = identity['device_id']
            existing = next((row for row in devices.list() if row['id'] == device_id), None)
            if existing is None or 'name' in value:
                authorized_ids = access_provider().device_ids() if auth_provider().mode() == 'managed' else None
                devices.register({'id': device_id, 'name': value.get('name', 'Browser display')}, authorized_ids)
            report = devices.report(dict({key: val for key, val in value.items() if key != 'name'}, id=device_id),
                                    secure=request.is_secure)
            allowed = REPORT_FIELDS | {'id', 'reported_name', 'device_type', 'capabilities',
                                       'capabilities_reported_at', 'registered_at', 'last_seen', 'online', 'sync_status'}
            safe = {key: val for key, val in report['device'].items() if key in allowed}
            return jsonify(schema_version=3, identity=identity, device=safe, commands=report['commands'],
                           server_timestamp=int(time.time() * 1000), server_version=__version__)

    return api
