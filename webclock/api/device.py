"""Hardware-neutral pull API; device execution belongs to an external client."""
from pathlib import Path

from flask import Blueprint, current_app, g, jsonify, request

from webclock.services.device_access_service import AccessError
from webclock.services.device_service import DeviceService
from webclock.services.schedule_service import LEGACY_DEVICE_SOUNDS, read_legacy_schedules
from webclock.services.storage import revision, storage_lock


def conditional(payload, digest=None):
    digest = digest or revision(payload)
    if request.args.get('revision') == digest or request.if_none_match.contains(digest):
        response = current_app.response_class(status=304)
    else:
        response = jsonify(payload)
    response.set_etag(digest)
    response.headers['Cache-Control'] = 'private, no-cache'
    return response


def device_api(state_directory, holidays, device_directory=None, device_access=None):
    api = Blueprint('device', __name__, url_prefix='/api/v1/device')

    def device_schedules():
        # Schema 2 clients cannot evaluate calendar links; never send a rule they
        # could mistake for an unconditional daily alarm.
        rows = []
        for row in read_legacy_schedules(state_directory()):
            if row.get('calendar_link'):
                continue
            projected = {key: value for key, value in row.items() if key not in ('calendar_link', 'custom_sound')}
            # Older firmware rejects the entire snapshot when it sees an unknown tone.
            if projected['browser_sound'] not in LEGACY_DEVICE_SOUNDS:
                projected['browser_sound'] = 'beep'
            rows.append(projected)
        return rows

    def devices():
        return DeviceService(Path((device_directory or state_directory)()) / 'devices.json')

    def legacy_report(data, write, **values):
        with storage_lock:
            device_id = data.get('id') if isinstance(data, dict) else None
            if device_access and isinstance(device_id, str) and device_id in device_access().device_ids():
                raise AccessError('This ID is reserved for a paired device', 409, 'device_id_reserved')
            return write(data, used_shared_key=g.legacy_device_used_shared_key, **values)

    @api.route('/config')
    def config():
        with storage_lock:
            payload = dict(schema_version=2, timezone='Asia/Taipei')
            payload.update(config_revision=revision(payload),
                           schedule_revision=revision(device_schedules()),
                           holiday_revision=revision(holidays.export()))
            return conditional(payload)

    @api.route('/schedules')
    def schedules():
        with storage_lock:
            rows = device_schedules()
            digest = revision(rows)
            return conditional(dict(revision=digest, schedules=rows), digest)

    @api.route('/holidays')
    def calendar():
        payload = holidays.export()
        digest = revision(payload)
        return conditional(dict(payload, revision=digest), digest)

    @api.route('/register', methods=['POST'])
    def register():
        return jsonify(device=legacy_report(request.get_json(), devices().register)), 201

    @api.route('/status', methods=['POST'])
    def report():
        return jsonify(legacy_report(request.get_json(), devices().report, secure=request.is_secure))

    return api
