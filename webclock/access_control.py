"""Deny private legacy and management entry points in protected installations."""
from contextlib import contextmanager
import os

from flask import abort, g, jsonify, redirect, request, session, url_for
from flask.sessions import SecureCookieSessionInterface
from werkzeug.exceptions import HTTPException

from webclock.auth import http_access_enabled, management_transport_allowed
from webclock.csrf import same_origin
from webclock.services.auth_service import AuthStateError
from webclock.services.storage import storage_lock


class RequestSessionInterface(SecureCookieSessionInterface):
    def get_cookie_secure(self, app):
        if http_access_enabled():
            return request.is_secure
        if (os.getenv('WEBCLOCK_HA_APP') == '1'
                and request.environ.get('webclock.surface') in ('ingress', 'display')):
            return request.is_secure
        return getattr(g, 'deployment_mode', None) in ('managed', 'recovery') or super().get_cookie_secure(app)


def register_access_control(app, service_getter):
    app.session_interface = RequestSessionInterface()
    public = {'index', 'status', 'public_time', 'health', 'service_worker', 'static'}

    def failure(code, status):
        return jsonify(error=code, code=code), status

    def time_only():
        return request.endpoint == 'public_time' and request.args.get('memos') != '1'

    @app.before_request
    def pin_data_scope():
        # ponytail: serialize private requests through mode commits; use a database
        # transaction before introducing multiple workers or long-running streams.
        if request.endpoint not in {'static', 'health', 'service_worker'} and not time_only():
            storage_lock.acquire()
            request.environ['webclock.scope_lock_held'] = True

    @app.teardown_request
    def release_data_scope(error):
        if request.environ.pop('webclock.scope_lock_held', False):
            storage_lock.release()

    @app.before_request
    def authorize():
        g.owner_id = None
        g.device_bearer_authenticated = False
        g.control_authenticated = False
        g.mobile_authenticated = False
        if request.endpoint in {'static', 'service_worker'} or time_only():
            return None
        try:
            service = service_getter()
            from webclock.services import portable_backup
            if portable_backup.pending(service.path.parent):
                g.deployment_mode = 'recovery'
                if request.endpoint in public:
                    return None
                return failure('restore_recovery_required', 503)
            g.deployment_mode = service.mode()
            state = service.state()
            g.auth_generation = state['generation']
            g.diagnostic_scope = f"{g.deployment_mode}:{g.auth_generation}:{state.get('scope_changed_at', 0)}"
        except (AuthStateError, OSError, ValueError):
            g.deployment_mode = 'recovery'
            if request.endpoint in public:
                return None
            return failure('auth_recovery_required', 503)

        if request.endpoint in public:
            return None
        # Unknown paths and HTTP method errors still use the normal 404/405;
        # they never invoke a data-bearing view.
        if request.endpoint is None:
            return None
        if request.endpoint in {'auth.login', 'auth.setup', 'csrf_token'}:
            return None
        if request.blueprint in ('control', 'mobile'):
            guard = app.extensions.get('webclock_control_authorize')
            if guard is None:
                return failure('control_not_ready', 503)
            guard(mobile=request.blueprint == 'mobile')
            return None
        if request.blueprint == 'managed_device':
            # The device guard validates its independent credential before CSRF;
            # an administrator session never substitutes for device identity.
            guard = app.extensions.get('webclock_device_authorize')
            if guard is None:
                return failure('access_not_ready', 503)
            return guard()
        if (os.getenv('WEBCLOCK_HA_APP') == '1'
                and (request.endpoint in {'mode.mode_preview', 'mode.switch'}
                     or (request.endpoint == 'mode.page' and g.deployment_mode != 'managed'))):
            return failure('mode_change_unavailable_in_ha', 409)
        if g.deployment_mode == 'self':
            return None
        if not same_origin():
            return failure('cross_origin_forbidden', 403)
        # Neither the shared schema-2 token nor an administrator cookie is a
        # per-device identity. Only the versioned API accepts those credentials.
        if request.path.startswith('/api/v1/device/'):
            return failure('legacy_device_api_disabled', 403)
        if request.path == '/api/v1/browser-alarms':
            return failure('device_authorization_required', 401)
        try:
            owner = service.authenticate(session.get('admin_token'))
        except (AuthStateError, OSError, ValueError):
            return failure('auth_recovery_required', 503)
        if not owner:
            if request.path.startswith('/api/') or request.is_json:
                return failure('authentication_required', 401)
            return redirect(url_for('auth.login'))
        if not management_transport_allowed():
            return failure('https_required', 403)
        g.owner_id = owner
        return None

    @app.errorhandler(HTTPException)
    def http_error(error):
        if request.path.startswith('/api/') or request.is_json:
            return jsonify(error=error.description, code=error.name.lower().replace(' ', '_')), error.code
        return error

    @app.context_processor
    def auth_context():
        owner = getattr(g, 'owner_id', None)
        mode = getattr(g, 'deployment_mode', 'recovery')
        ha_app = os.getenv('WEBCLOCK_HA_APP') == '1'
        account = service_getter().state()['accounts'].get(owner) if mode == 'managed' and owner else None
        role = account['role'] if account and account['enabled'] else None
        return {'management_authenticated': bool(role),
                'management_username': account['username'] if role else '',
                'management_role': role or mode,
                'system_management_available': mode == 'self' or role == 'admin',
                'mode_switch_available': not ha_app,
                'mode_management_available': (mode == 'self' and not ha_app) or role == 'admin'}

    @contextmanager
    def upload_window():
        """Read the upload outside the scope lock, then recheck authorization."""
        scope = (g.deployment_mode, g.auth_generation, g.owner_id, app.secret_key)
        storage_lock.release()
        try:
            yield
        finally:
            storage_lock.acquire()
        if authorize() is not None:
            abort(403)
        if scope != (g.deployment_mode, g.auth_generation, g.owner_id, app.secret_key):
            abort(409)

    return upload_window
