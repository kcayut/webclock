"""Owner-scoped mobile management over the existing Server resources."""
from flask import Blueprint, g, jsonify, request
from werkzeug.exceptions import HTTPException

from webclock.api.management import check_revision
from webclock.services.control_service import ControlError
from webclock.services.device_access_service import AccessError
from webclock.services.storage import revision, storage_lock


def register_mobile(app, access_provider, device_provider, alarm_snapshot, save_device_reminder, display_now,
                    can_publish_memos, memo_list_revision, save_mobile_memo):
    api = Blueprint('mobile', __name__, url_prefix='/api/v1/mobile')

    @api.after_request
    def private_response(response):
        response.headers['Cache-Control'] = 'no-store'
        response.headers['X-Content-Type-Options'] = 'nosniff'
        return response

    @api.errorhandler(AccessError)
    @api.errorhandler(ControlError)
    def access_error(error):
        return jsonify(error=str(error), code=error.code), error.status

    @api.errorhandler(ValueError)
    def invalid(error):
        return jsonify(error=str(error), code='invalid_request'), 400

    @api.errorhandler(OSError)
    def storage_error(error):
        return jsonify(error='storage_failed', code='storage_failed'), 500

    @api.errorhandler(KeyError)
    def missing(error):
        return jsonify(error='not_found', code='not_found'), 404

    @api.errorhandler(HTTPException)
    def http_error(error):
        return jsonify(error=error.description, code=error.name.lower().replace(' ', '_')), error.code

    def management_view(endpoint):
        return app.view_functions['server_api.management.' + endpoint]

    def group_view(endpoint):
        return app.view_functions['groups.' + endpoint]

    for path, endpoint, methods in (
        ('/alarms', 'schedule_collection', ['GET', 'POST']),
        ('/alarms/preview', 'preview_schedule', ['POST']),
        ('/alarms/<schedule_id>', 'schedule_item', ['GET', 'PATCH', 'DELETE']),
        ('/alarms/<schedule_id>/skip-next', 'skip_next', ['POST']),
        ('/alarms/<schedule_id>/desk-operations', 'desk_history', ['GET']),
        ('/devices/pairing-code', 'device_pairing_code', ['GET', 'POST', 'DELETE']),
        ('/devices/<device_id>/display-settings', 'device_display_settings', ['GET', 'PATCH']),
        ('/devices/<device_id>/content-settings', 'device_content_settings', ['GET', 'PATCH']),
    ):
        api.add_url_rule(path, view_func=management_view(endpoint), methods=methods)

    for path, endpoint, methods in (
        ('/groups', 'groups', ['GET', 'POST']),
        ('/groups/<group_id>/members', 'members', ['GET']),
    ):
        api.add_url_rule(path, view_func=group_view(endpoint), methods=methods)

    @api.route('/retention', methods=['GET', 'POST'])
    def retention():
        data = (request.get_json() or {}) if request.method == 'POST' else None
        result, status = app.extensions['webclock_mobile_retention'](data)
        return jsonify(result), status

    @api.get('/me')
    def identity():
        return jsonify(client=g.control_client, mode=g.deployment_mode)

    @api.get('/capabilities')
    def capabilities():
        return jsonify(version=1, timezone='Asia/Taipei', device_alarm_sync=1)

    @api.post('/auth/revoke')
    def revoke():
        app.extensions['webclock_mobile_revoke'](g.control_client)
        return jsonify(status='revoked')

    def devices():
        rows = access_provider().list_devices(g.owner_id, include_legacy=g.deployment_mode == 'self')
        fields = ('id', 'admin_name', 'group_id', 'enabled', 'assignment_revision', 'authorization_status')
        return [dict(row, revision=revision([row.get(key) for key in fields])) for row in rows]

    def device(device_id):
        row = next((item for item in devices() if item['id'] == device_id), None)
        if row is None:
            raise AccessError('Device not found', 404, 'not_found')
        return row

    @api.get('/targets')
    def targets():
        audiences = ['paired', 'selected']
        if can_publish_memos():
            audiences.append('public')
        return jsonify(alarm_ring_duration=True, desk_pairing=True, device_pairing_code=True, desk_reminders=True,
                       memo_audiences=audiences,
                       groups=[row for row in access_provider().list_groups(g.owner_id) if row['enabled']],
                       devices=[row for row in devices() if row.get('group_enabled') and row.get('enabled')
                                and not row.get('rejoin_required')])

    @api.get('/devices')
    def list_devices():
        with storage_lock:
            rows = devices()
            service = device_provider()
            offers = {row['id']: offer for row in rows
                      if (offer := service.alarm_offer_status(g.owner_id, row)) is not None}
            return jsonify(devices=rows, alarm_offers=offers)

    @api.route('/devices/<device_id>', methods=['GET', 'PATCH', 'DELETE'])
    def device_item(device_id):
        with storage_lock:
            row = device(device_id)
            if request.method in ('GET', 'HEAD'):
                return jsonify(device=row)
            check_revision(row['revision'])
            if request.method == 'PATCH' and not row['reported']:
                raise AccessError('Wait for the device to report once', 409, 'device_not_reported')
            return management_view('rename_device')(device_id)

    @api.patch('/devices/<device_id>/authorization')
    def device_authorization(device_id):
        with storage_lock:
            check_revision(device(device_id)['revision'])
            return management_view('device_authorization')(device_id)

    @api.post('/devices/<device_id>/sync')
    def request_sync(device_id):
        with storage_lock:
            if not device(device_id)['reported']:
                raise AccessError('Wait for the device to report once', 409, 'device_not_reported')
            return management_view('device_command')(device_id)

    @api.route('/reminders', methods=['GET', 'POST'])
    @api.route('/devices/<device_id>/reminders', methods=['GET', 'POST'])
    def device_reminders(device_id=None):
        with storage_lock:
            client = app.extensions['webclock_control_authorize'](mobile=True)
            settings = None
            if device_id is not None:
                owner_id = client['owner_id']
                access = access_provider()
                access.management_identity(owner_id, device_id)
                settings = access.get_device_display(owner_id, device_id)['effective_settings']
            now = display_now(settings)
            today = now.date().isoformat()
            if request.method in ('GET', 'HEAD'):
                if device_id is None:
                    return jsonify(display_date=today, revision=memo_list_revision())
                return jsonify(display_date=today)
            body = request.get_json()
            if not isinstance(body, dict) or not isinstance(body.get('display_date'), str):
                raise ValueError('Expected reminder text and display date')
            if body['display_date'] != today:
                raise AccessError('Confirm the new display date before sending', 409, 'reminder_day_changed')
            if device_id is None:
                check_revision(memo_list_revision())
                reminder, created = save_mobile_memo(body, now)
            else:
                if set(body) != {'text', 'display_date'}:
                    raise ValueError('Expected reminder text and display date')
                reminder, created = save_device_reminder(device_id, body['text'], today)
        return jsonify(reminder=reminder), 201 if created else 200

    def device_sync(device_id):
        identity = access_provider().management_identity(g.owner_id, device_id)
        snapshot = alarm_snapshot(identity)
        report = device_provider().alarm_ack(device_id)
        state = 'pending'
        if report and report['revision'] == snapshot['revision']:
            state = 'applied' if report['clock_ready'] else 'clock_not_ready'
        return dict(state=state, desired_revision=snapshot['revision'], report=report,
                    schedule_ids=[row['id'] for row in snapshot['schedules']],
                    unsupported_schedule_ids=snapshot['unsupported_schedule_ids'])

    @api.get('/devices/<device_id>/alarm-sync')
    def device_sync_status(device_id):
        with storage_lock:
            return jsonify(device_sync(device_id))

    @api.get('/alarms/<schedule_id>/deliveries')
    def alarm_deliveries(schedule_id):
        device_ids = list(dict.fromkeys(request.args.getlist('device_id')))
        if not 1 <= len(device_ids) <= 10:
            raise ValueError('Supply one to ten device IDs')
        with storage_lock:
            results = []
            for device_id in device_ids:
                sync = device_sync(device_id)
                desired = schedule_id in sync['schedule_ids']
                unsupported = schedule_id in sync['unsupported_schedule_ids']
                results.append(dict(device_id=device_id, desired=desired or unsupported,
                                    state='unsupported' if unsupported else sync['state'],
                                    desired_revision=sync['desired_revision'], report=sync['report']))
            return jsonify(deliveries=results)

    @api.route('/groups/<group_id>', methods=['GET', 'PATCH', 'DELETE'])
    def group_item(group_id):
        with storage_lock:
            if request.method in ('PATCH', 'DELETE'):
                check_revision(access_provider().get_group(g.owner_id, group_id)['revision'])
            return group_view('group')(group_id)

    @api.route('/groups/<group_id>/invite', methods=['GET', 'POST', 'DELETE'])
    def group_invite(group_id):
        with storage_lock:
            invite = access_provider().get_invite(g.owner_id, group_id)
            if request.method == 'POST' and invite and invite['status'] == 'active':
                raise AccessError('Close the active invitation before issuing a new one', 409, 'invite_is_active')
            if request.method == 'DELETE':
                check_revision(revision(invite))
            if request.method in ('GET', 'HEAD'):
                version = revision(invite)
                response = jsonify(invite=invite, revision=version)
                response.set_etag(version)
                return response
            return group_view('invite')(group_id)

    app.register_blueprint(api)
