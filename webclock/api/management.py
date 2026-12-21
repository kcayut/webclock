"""Browser-facing schedule and device management routes."""
from contextlib import nullcontext
from datetime import datetime, timedelta
from pathlib import Path
import base64
import ipaddress
import os
import re
import uuid

from cryptography import x509
from cryptography.exceptions import UnsupportedAlgorithm
from cryptography.x509.verification import PolicyBuilder, Store, VerificationError
from cryptography.hazmat.primitives.serialization import Encoding

from flask import Blueprint, abort, current_app, g, jsonify, render_template, request

from webclock.services.device_access_service import AccessError
from webclock.services.device_service import DeviceService
from webclock.services.desk_operations import read_history
from webclock.services.display_service import browser_alarm_payload
from webclock.services.schedule_service import BROWSER_SOUNDS, TAIPEI, available_alarm_sound, read_schedules, read_legacy_schedules, save_schedules, schedule_origins, validate_schedule, next_occurrence, prefetch_calendar_sources
from webclock.services import local_alarms, ringtones
from webclock.services.storage import revision, storage_lock
from webclock.translations.schedules import SCHEDULE_TRANSLATIONS


def desk_connection():
    """Only offer a trust anchor from the HTTPS listener serving this page."""
    if not request.is_secure or request.script_root or os.getenv('WEBCLOCK_HA_APP') == '1':
        return None
    url = request.host_url.rstrip('/')
    ca = os.getenv('WEBCLOCK_UPDATE_CA')
    if not ca or not os.getenv('WEBCLOCK_TLS_CERT'):
        return {'url': url}
    try:
        host = request.host.split(':')[0].lower()
        if host.endswith('.local'):
            name = x509.DNSName(host)
        else:
            ip = ipaddress.IPv4Address(host)
            if not any(ip in ipaddress.ip_network(net) for net in ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')):
                return None
            name = x509.IPAddress(ip)
        roots = x509.load_pem_x509_certificates(Path(ca).read_bytes())
        leaf, *intermediates = x509.load_pem_x509_certificates(Path(os.environ['WEBCLOCK_TLS_CERT']).read_bytes())
        verifier = PolicyBuilder().store(Store(roots)).build_server_verifier(name)
        root = verifier.verify(leaf, intermediates)[-1]
        encoded = base64.b64encode(root.public_bytes(Encoding.DER)).decode('ascii')
        if not root.extensions.get_extension_for_class(x509.BasicConstraints).value.ca or len(encoded) > 640:
            return None
        return {'url': url, 'ca': encoded}
    except (OSError, ValueError, TypeError, VerificationError, UnsupportedAlgorithm, x509.ExtensionNotFound):
        return None


def taipei_now():
    return datetime.now(TAIPEI)


def check_revision(current, required=True):
    value = request.headers.get('If-Match')
    if value is None and required:
        raise AccessError('Send the last observed revision in If-Match', 428, 'precondition_required')
    if value is not None and value != f'"{current}"':
        raise AccessError('Reload before retrying this change', 409, 'revision_conflict')


def management_api(state_directory, holidays, template_context, calendar_events=None, calendar_sources=None,
                   device_access=None, owner_id=None, scope_started=None):
    api = Blueprint('management', __name__)

    def schedules():
        return read_schedules(state_directory())

    def store(rows, *, sound_edit=None):
        source = 'mobile' if getattr(g, 'mobile_authenticated', False) else 'server'
        save_schedules(state_directory(), rows, source=source, sound_edit=sound_edit)

    def devices():
        directory = device_access().path.parent if device_access else Path(state_directory())
        return DeviceService(directory / 'devices.json')

    def check_device(device_id):
        if device_access:
            access = device_access()
            if getattr(g, 'deployment_mode', 'self') != 'self' or device_id in access.device_ids():
                access.authorize_management_device(owner_id(), device_id)

    def source_catalog():
        sources = calendar_sources() if calendar_sources else []
        return [dict(id='local', name='本地備忘', provider='local')] + [
            {key: row[key] for key in ('id', 'name', 'provider')} for row in sources]

    def check_sound(row):
        if row.get('custom_sound') and row['custom_sound'] not in {tone['id'] for tone in ringtones.catalog(state_directory())}:
            raise ValueError('Unknown ringtone')

    def check_sources(row):
        link = row.get('calendar_link')
        if link and set(link['source_ids']) - {source['id'] for source in source_catalog()}:
            raise ValueError('Selected calendar source no longer exists')

    def check_targets(row):
        targets = row.get('targets')
        if not targets:
            return
        if device_access is None:
            raise ValueError('Schedule targets are unavailable')
        access = device_access()
        owner = owner_id()
        mobile = getattr(g, 'mobile_authenticated', False)
        groups = {group['id'] for group in access.list_groups(owner) if not mobile or group['enabled']}
        devices = {device['id'] for device in access.list_devices(owner, include_legacy=False)
                   if not mobile or device['enabled'] and device['group_enabled'] and not device['rejoin_required']}
        if set(targets['group_ids']) - groups or set(targets['device_ids']) - devices:
            raise ValueError('Selected schedule target no longer exists')

    def apply_default_sound(row, submitted):
        if 'browser_sound' in submitted or 'custom_sound' in submitted:
            return
        sound = available_alarm_sound(template_context()['default_alarm_sound'], ringtones.catalog(state_directory()))
        row['browser_sound' if sound in BROWSER_SOUNDS else 'custom_sound'] = sound

    def validate_mobile_create(row, submitted):
        if not row.get('targets'):
            raise ValueError('Select at least one Server alarm target')
        apply_default_sound(row, submitted)
        check_sound(row)
        check_sources(row)
        check_targets(row)

    def mobile_alarm_result(row):
        event = next_occurrence(row, holidays, taipei_now(), calendar_events)
        response = jsonify(schedule=row, revision=revision(row),
                           next_occurrence=event['datetime'] if event else None, timezone='Asia/Taipei')
        response.set_etag(revision(row))
        return response

    def skip_occurrence(row, event, now, expected=None):
        if any(datetime.fromisoformat(value) >= now for value in row['skipped_occurrences']):
            raise ValueError('Occurrence already skipped; wait for resume')
        if expected is not None and (event is None or event['datetime'] != expected):
            if getattr(g, 'mobile_authenticated', False):
                raise AccessError('Preview the next occurrence again', 409, 'occurrence_changed')
            raise ValueError('Occurrence changed; preview again')
        if event is None:
            raise ValueError('No upcoming occurrence to skip')
        # Browser alarms include the current minute, so keep its skips too.
        minute = now.replace(second=0, microsecond=0)
        row['skipped_occurrences'] = [value for value in row['skipped_occurrences']
                                      if datetime.fromisoformat(value) >= minute] + [event['datetime']]
        validate_schedule(row)

    @api.route('/schedules')
    def management():
        context = template_context()
        clips = ringtones.catalog(state_directory())
        context['default_alarm_sound'] = available_alarm_sound(context['default_alarm_sound'], clips)
        return render_template('schedules.html', schedule_translations=SCHEDULE_TRANSLATIONS[context['language']],
                               schedule_languages=SCHEDULE_TRANSLATIONS, browser_sounds=BROWSER_SOUNDS,
                               ringtones=clips, desk_connection=desk_connection(), **context)

    @api.route('/api/v1/calendar-events')
    def calendar_event_catalog():
        source_ids = request.args.getlist('source_id')
        if (not source_ids or len(source_ids) > 50 or set(request.args) - {'source_id'}
                or set(source_ids) - {source['id'] for source in source_catalog()}):
            raise ValueError('Select an existing calendar source')
        start = taipei_now().replace(hour=0, minute=0, second=0, microsecond=0)
        events = calendar_events(start=start, end=start + timedelta(days=366),
                                 source_ids=sorted(set(source_ids)), strict=True) if calendar_events else []
        fields = ('source_id', 'uid', 'text', 'starts_at', 'ends_at', 'all_day', 'recurring', 'recurrence_id')
        return jsonify(events=[{key: event[key] for key in fields if key in event}
                               for event in events if event.get('source_id') in source_ids],
                       server_time=taipei_now().isoformat())

    @api.route('/api/v1/schedules', methods=['GET', 'POST'])
    def schedule_collection():
        mobile = getattr(g, 'mobile_authenticated', False)
        with storage_lock:
            if request.method == 'POST':
                data = request.get_json()
                if mobile:
                    return current_app.extensions['webclock_mobile_create_alarm'](
                        data, lambda row: validate_mobile_create(row, data['schedule']))
                if not isinstance(data, dict):
                    raise ValueError('Expected a schedule object')
                apply_default_sound(data, data)
                row = validate_schedule(dict(data, id=data.get('id', uuid.uuid4().hex)))
                check_sound(row)
                check_sources(row)
                check_targets(row)
                rows = schedules()
                if len(rows) >= 1000 or any(item['id'] == row['id'] for item in rows):
                    raise ValueError('Duplicate schedule ID or schedule limit reached')
                rows.append(row)
                store(rows)
                return jsonify(row), 201
            rows = schedules()
            origins = {} if mobile else schedule_origins(state_directory())
        # Calendar I/O must not hold the schedule storage lock.
        now = taipei_now()
        enriched, upcoming = [], []
        prefetch_calendar_sources(rows, now, calendar_events)
        for row in rows:
            event = next_occurrence(row, holidays, now, calendar_events)
            enriched.append(dict(row, next_occurrence=event['datetime'] if event else None))
            if mobile:
                enriched[-1]['revision'] = revision(row)
            if event:
                upcoming.append(event)
        clips = ringtones.catalog(state_directory())
        context = template_context()
        return jsonify(schedules=enriched, ringtones=clips, **({} if mobile else {'origins': origins}),
                       next_event=min(upcoming, key=lambda event: (event['datetime'], event['id']), default=None),
                       calendar_sources=source_catalog(),
                       day=holidays.get_day_type(now.date()), server_time=now.isoformat(),
                       holiday_coverage=holidays.export()['coverage'], timezone='Asia/Taipei',
                       time_format=context['time_format'],
                       **({} if mobile else {'default_alarm_sound': available_alarm_sound(context['default_alarm_sound'], clips)}))

    @api.route('/api/v1/schedules/preview', methods=['POST'])
    def preview_schedule():
        data = request.get_json()
        if not isinstance(data, dict):
            raise ValueError('Expected a schedule object')
        skip = data.pop('skip_next', False)
        if type(skip) is not bool:
            raise ValueError('Invalid skip preview setting')
        old = next((row for row in schedules() if row['id'] == data['id']), {}) if 'id' in data else {}
        row = validate_schedule(dict(old, **data))
        check_sound(row)
        if not old or 'calendar_link' in data:
            check_sources(row)
        if 'targets' in data:
            check_targets(row)
        now = taipei_now()
        event = next_occurrence(row, holidays, now, calendar_events)
        result = dict(server_time=now.isoformat(), timezone='Asia/Taipei')
        if skip:
            result['skipped_occurrence'] = event['datetime'] if event else None
            if event:
                skip_occurrence(row, event, now)
                event = next_occurrence(row, holidays, now, calendar_events)
        result['next_occurrence'] = event['datetime'] if event else None
        return jsonify(result)

    @api.route('/api/v1/schedules/<schedule_id>', methods=['PUT', 'DELETE'])
    def schedule_item(schedule_id):
        mobile = getattr(g, 'mobile_authenticated', False)
        with storage_lock:
            rows = schedules()
            old = next((row for row in rows if row['id'] == schedule_id), None)
            if old is None:
                abort(404)
            if request.method in ('GET', 'HEAD'):
                return mobile_alarm_result(old)
            check_revision(revision(old), required=mobile)
            if request.method == 'DELETE':
                cleanup = (device_access().remove_content(owner_id(), schedule_ids={schedule_id})
                           if device_access else nullcontext())
                with cleanup:
                    store([row for row in rows if row['id'] != schedule_id])
                return jsonify(status='deleted')
            data = request.get_json()
            if not isinstance(data, dict) or data.get('id', schedule_id) != schedule_id:
                raise ValueError('Invalid schedule object or ID')
            skip = 'skip_next' in data
            expected = data.pop('skip_next', None)
            if skip and not isinstance(expected, str):
                raise ValueError('Expected the occurrence to skip')
            row = validate_schedule(dict(old, **data))
            check_sound(row)
            if 'calendar_link' in data:
                check_sources(row)
            if 'targets' in data:
                if mobile and not row.get('targets'):
                    raise ValueError('Select at least one Server alarm target')
                check_targets(row)
            if skip:
                now = taipei_now()
                skip_occurrence(row, next_occurrence(row, holidays, now, calendar_events), now, expected)
            rows[rows.index(old)] = row
            store(rows, sound_edit=schedule_id if 'browser_sound' in data else None)
            if mobile:
                return mobile_alarm_result(row)
            return jsonify(row)

    @api.route('/api/v1/browser-alarms')
    def browser_alarms():
        payload = browser_alarm_payload(read_legacy_schedules(state_directory()), holidays, taipei_now(), calendar_events,
                                        not_before=scope_started() if scope_started else 0)
        return jsonify(dict(payload, server_timestamp=int(taipei_now().timestamp() * 1000)))

    @api.get('/api/v1/schedules/<schedule_id>/desk-operations')
    def desk_history(schedule_id):
        offset = request.args.get('offset', '0')
        if not offset.isascii() or not offset.isdecimal() or len(offset) > 5:
            raise ValueError('Expected a non-negative offset')
        start = int(offset)
        with storage_lock:
            schedules()  # Recover any interrupted operation before returning its receipt.
            owner = owner_id()
            rows = [row for row in read_history(state_directory()).values()
                    if row['owner_id'] == owner and row['item_id'] == schedule_id]
            rows.sort(key=lambda row: (row['received_at'], row['stream'], row['operation']['sequence']), reverse=True)
            fields = ('operation', 'generation', 'result', 'received_at', 'server_before')
            return jsonify(operations=[{field: row[field] for field in fields} for row in rows[start:start + 100]],
                           next_offset=start + 100 if start + 100 < len(rows) else None)

    @api.route('/api/v1/schedules/<schedule_id>/skip-next', methods=['POST'])
    def skip_next(schedule_id):
        mobile = getattr(g, 'mobile_authenticated', False)
        data = request.get_json() if request.data else {}
        if (not isinstance(data, dict) or set(data) - {'expected_occurrence'}
                or ('expected_occurrence' in data and not isinstance(data['expected_occurrence'], str))):
            raise ValueError('Expected the occurrence to skip')
        with storage_lock:
            rows = schedules()
            row = next((row for row in rows if row['id'] == schedule_id), None)
            if row is None:
                abort(404)
            check_revision(revision(row), required=mobile)
            if mobile and not data.get('expected_occurrence'):
                raise ValueError('Expected the occurrence to skip')
            now = taipei_now()
            event = next_occurrence(row, holidays, now, calendar_events)
            skip_occurrence(row, event, now, data.get('expected_occurrence'))
            store(rows)
            result = dict(skipped=event, next_event=next_occurrence(row, holidays, now, calendar_events))
            if mobile:
                result['revision'] = revision(row)
            return jsonify(result)

    @api.route('/api/v1/holidays')
    def holiday_day():
        return jsonify(holidays.get_day_type(request.args.get('date', taipei_now().date().isoformat())))

    @api.route('/api/v1/devices')
    def list_devices():
        if device_access:
            access = device_access()
            with storage_lock:
                owner = owner_id()
                rows = access.list_devices(owner, include_legacy=getattr(g, 'deployment_mode', 'self') == 'self')
                return jsonify(devices=rows, unpaired=access.list_unpaired(owner))
        return jsonify(devices=[dict(row, can_revoke=False, reported=True) for row in devices().list()], unpaired=[])

    @api.route('/api/v1/devices/pairing-code', methods=['GET', 'POST', 'DELETE'])
    def device_pairing_code():
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        access, owner = device_access(), owner_id()
        mobile = getattr(g, 'mobile_authenticated', False)
        with storage_lock:
            if request.method == 'POST':
                data = request.get_json()
                if not isinstance(data, dict) or set(data) - {'capacity'}:
                    raise ValueError('Expected pairing code options')
                issued = access.create_invite(owner, None, capacity=data.get('capacity', 1),
                                              replace=not (mobile or request.if_none_match.star_tag))
                result = jsonify(dict(issued, revision=revision({key: value for key, value in issued.items()
                                                                 if key != 'code'})))
                result.status_code = 201
            else:
                invite = access.get_invite(owner, None)
                if request.method == 'DELETE':
                    if mobile:
                        check_revision(revision(invite))
                    elif 'If-Match' in request.headers and not request.if_match.contains(revision(invite)):
                        raise AccessError('The pairing code changed', 412, 'invite_changed')
                    invite = access.close_invite(owner, None)
                result = jsonify(invite=dict(invite, revision=revision(invite)) if invite is not None else None)
                if invite is not None:
                    result.set_etag(revision(invite))
        result.headers['Cache-Control'] = 'no-store'
        return result

    @api.route('/api/v1/devices/<device_id>/unpair', methods=['POST'])
    def unpair_device(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        device_access().unpair(owner_id(), device_id)
        return jsonify(status='unpaired')

    @api.route('/api/v1/devices/unpaired/<device_id>', methods=['DELETE'])
    def delete_unpaired_record(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        device_access().delete_unpaired_record(owner_id(), device_id)
        return jsonify(status='deleted')

    @api.route('/api/v1/devices/<device_id>', methods=['PATCH', 'DELETE'])
    def rename_device(device_id):
        with storage_lock:
            if request.method == 'DELETE':
                if device_access is None:
                    abort(503, description='Device authorization is unavailable')
                access = device_access()
                access.revoke(owner_id(), device_id)
                return jsonify(status='revoked')
            check_device(device_id)
            return jsonify(device=devices().rename(device_id, request.get_json()))

    @api.route('/api/v1/devices/<device_id>/authorization', methods=['PATCH'])
    def device_authorization(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        access = device_access()
        with storage_lock:
            device = access.update_device(owner_id(), device_id, request.get_json())
            return jsonify(device=device, display_settings=access.get_device_display(owner_id(), device_id),
                           content_settings=access.get_device_content(owner_id(), device_id))

    @api.route('/api/v1/devices/<device_id>/display-settings', methods=['GET', 'PATCH'])
    def device_display_settings(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        access = device_access()
        if request.method == 'PATCH':
            return jsonify(access.update_device_display(owner_id(), device_id, request.get_json()))
        return jsonify(access.get_device_display(owner_id(), device_id))

    @api.route('/api/v1/devices/<device_id>/content-settings', methods=['GET', 'PATCH'])
    def device_content_settings(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        access = device_access()
        if request.method == 'PATCH':
            return jsonify(access.update_device_content(owner_id(), device_id, request.get_json()))
        return jsonify(access.get_device_content(owner_id(), device_id))

    @api.route('/api/v1/devices/<device_id>/local-alarms', methods=['GET', 'PATCH'])
    def device_local_alarms(device_id):
        if device_access is None:
            abort(503, description='Device authorization is unavailable')
        if request.args:
            raise ValueError('Unexpected local alarm query')
        changes = []
        expected_scope = None
        if request.method == 'PATCH':
            request.max_content_length = local_alarms.MAX_BODY
            body = request.get_json()
            if (not isinstance(body, dict) or not isinstance(body.get('scope'), str)
                    or not re.fullmatch(r'[a-f0-9]{64}', body['scope'])):
                raise ValueError('Expected the last observed device scope')
            expected_scope = body.pop('scope')
            changes = [body]
        with storage_lock:
            identity = device_access().management_identity(owner_id(), device_id)
            scope = local_alarms.scope(identity)
            try:
                if expected_scope is not None and expected_scope != scope:
                    raise local_alarms.LocalAlarmConflict()
                return jsonify(scope=scope, **devices().exchange_local_alarms(identity, changes, include_origins=True))
            except KeyError as error:
                raise AccessError('Local alarms are unavailable for this device', 404, 'not_found') from error
            except local_alarms.LocalAlarmConflict as error:
                raise AccessError('Reload before retrying this change', 409, 'revision_conflict') from error

    @api.route('/api/v1/devices/<device_id>/commands', methods=['POST'])
    def device_command(device_id):
        data = request.get_json()
        if not isinstance(data, dict) or set(data) != {'action'}:
            raise ValueError('Expected one command action')
        with storage_lock:
            check_device(device_id)
            return jsonify(command=devices().command(device_id, data['action'])), 202

    return api
