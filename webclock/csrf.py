"""Origin and CSRF protection, independent of management/device authentication."""
import hmac
import secrets
from urllib.parse import urlsplit

from flask import g, jsonify, request, session


def same_origin():
    origin = request.headers.get('Origin')
    if origin is not None and origin != request.host_url.rstrip('/'):
        return False
    referer = request.headers.get('Referer')
    if referer:
        try:
            parsed = urlsplit(referer)
            if parsed.scheme + '://' + parsed.netloc != request.host_url.rstrip('/'):
                return False
        except ValueError:
            return False
    return request.headers.get('Sec-Fetch-Site') != 'cross-site'


def register_csrf(app):
    # Protected installations provide a durable key. Uninitialized self mode
    # may keep an ephemeral CSRF key without creating authorization state.
    if not app.secret_key:
        app.secret_key = secrets.token_bytes(32)
    app.config.update(SESSION_COOKIE_NAME='webclock_csrf', SESSION_COOKIE_HTTPONLY=True,
                      SESSION_COOKIE_SAMESITE='Lax')

    def token():
        generation = getattr(g, 'auth_generation', None)
        if 'csrf_token' not in session or (generation is not None and session.get('auth_generation') != generation):
            session.clear()
            session['csrf_token'] = secrets.token_urlsafe(32)
            session['auth_generation'] = generation
        return session['csrf_token']

    app.jinja_env.globals['csrf_token'] = token

    def rejected():
        return jsonify(error='CSRF validation failed; reload the management page.', code='csrf_failed'), 403

    @app.route('/api/csrf')
    def csrf_token():
        if not same_origin():
            return rejected()
        return jsonify(csrf_token=token())

    @app.before_request
    def protect_management_writes():
        if (request.method in ('GET', 'HEAD', 'OPTIONS') or request.endpoint is None
                or request.blueprint == 'server_api.device'):
            return None
        if (request.blueprint == 'control' and same_origin()
                and getattr(g, 'control_authenticated', False)):
            return None
        if request.blueprint == 'mobile' and getattr(g, 'mobile_authenticated', False) and same_origin():
            return None
        if (request.endpoint in ('managed_device.retention', 'managed_device.status', 'managed_device.alarm_sync', 'managed_device.alarm_event', 'managed_device.daily_alarm',
                                 'managed_device.voice_upload', 'managed_device.voice_result',
                                 'managed_device.voice_phrase', 'managed_device.voice_training',
                                 'managed_device.local_alarm_mirrors') and same_origin()
                and getattr(g, 'device_bearer_authenticated', False)):
            return None
        if (request.endpoint in {'managed_device.token_prepare', 'managed_device.token_join',
                                 'managed_device.token_leave', 'managed_device.token_unpair'}
                and getattr(g, 'device_native_request', False)):
            return None
        expected = session.get('csrf_token')
        supplied = request.headers.get('X-CSRF-Token', '')
        if not supplied and request.blueprint != 'voice':
            supplied = request.form.get('csrf_token', '')
        if (not same_origin() or not isinstance(expected, str) or not expected
                or (getattr(g, 'auth_generation', None) is not None
                    and session.get('auth_generation') != g.auth_generation)
                or not hmac.compare_digest(expected.encode('utf-8'), supplied.encode('utf-8'))):
            return rejected()
        return None
