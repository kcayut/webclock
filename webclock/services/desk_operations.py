"""Durable receipts for edits made on a device's own daily alarm."""
from datetime import datetime
import os
from pathlib import Path
import re

from .control_service import ControlError, read_control_requests
from .schedule_service import TAIPEI, read_schedules, replace_retired_sound, store_schedule_rows, validate_schedule
from .storage import load_json, revision, save_json, storage_lock


HISTORY = 'desk-operations.json'
PENDING = 'desk-operations-pending.json'
MAX_OPERATIONS = 10000
MAX_DEVICE_OPERATIONS = 2048


def _sync_directory(directory):
    fd = os.open(directory, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def _operation(row):
    if (not isinstance(row, dict) or set(row) != {'sequence', 'value', 'skip', 'kind'}
            or any(type(row[key]) is not int for key in ('sequence', 'value', 'skip'))
            or row['kind'] not in ('set', 'skip', 'resume') or row['kind'] != 'set' and not row['skip']
            or not 1 <= row['sequence'] <= 2**32 - 1 or not 0 <= row['value'] < 2880
            or not 0 <= row['skip'] <= 2**31 - 1
            or row['skip'] and (row['value'] < 1440 or (row['skip'] + 480) % 1440 != row['value'] - 1440)):
        raise ValueError('Invalid desk alarm operation')
    return row


def _apply_daily(row, operation, now):
    value, skip = operation['value'], operation['skip']
    minute = value % 1440
    when = f'{minute // 60:02}:{minute % 60:02}'
    expired = bool(skip and skip < int(now.timestamp()) // 60)
    stamp = datetime.fromtimestamp(skip * 60, TAIPEI).isoformat() if skip else None
    past = [entry for entry in row['skipped_occurrences'] if datetime.fromisoformat(entry) <= now]
    if operation['kind'] == 'set':
        if stamp and not expired:
            past.append(stamp)
        return validate_schedule(dict(row, time=when, enabled=value >= 1440, skipped_occurrences=past[-3660:])), 'applied'
    if expired:
        return row, 'skip_expired'
    if row['time'] != when or not row['enabled']:
        return row, 'superseded'
    if operation['kind'] == 'resume':
        skips = [entry for entry in row['skipped_occurrences'] if entry != stamp or entry in past]
    else:
        # The desk can represent one upcoming skip. Preserve a distinct Server skip.
        if any(entry not in past and entry != stamp and entry[11:19] == when + ':00'
               for entry in row['skipped_occurrences']):
            return row, 'superseded'
        skips = past + [stamp]
    return validate_schedule(dict(row, skipped_occurrences=skips[-3660:])), 'applied'


def _receipt_key(receipt):
    if (not isinstance(receipt, dict) or set(receipt) != {'operation', 'owner_id', 'item_id', 'stream',
                'generation', 'result', 'received_at', 'server_before'}
                or not all(isinstance(receipt[key], str) and receipt[key] for key in ('owner_id', 'item_id', 'stream'))
                or not re.fullmatch(r'ctl_[0-9a-f]{48}', receipt['item_id'])
                or not re.fullmatch(r'[0-9a-f]{64}', receipt['stream'])
                or type(receipt['generation']) is not int or not 0 <= receipt['generation'] <= 2**32 - 1
                or receipt['result'] not in ('applied', 'superseded', 'detached', 'skip_expired')
                or not isinstance(receipt['received_at'], str)
                or datetime.fromisoformat(receipt['received_at']).utcoffset() is None):
        raise ValueError('Invalid desk operation receipt')
    prior = receipt['server_before']
    if prior is not None and (not isinstance(prior, dict) or set(prior) != {'time', 'enabled'}
            or not isinstance(prior['time'], str) or not re.fullmatch(r'(?:[01][0-9]|2[0-3]):[0-5][0-9]', prior['time'])
            or type(prior['enabled']) is not bool):
        raise ValueError('Invalid previous desk schedule')
    operation = _operation(receipt['operation'])
    return revision([receipt['stream'], operation['sequence']])


def read_history(directory):
    rows = load_json(Path(directory) / HISTORY, {})
    if (not isinstance(rows, dict) or len(rows) > MAX_OPERATIONS
            or any(key != _receipt_key(row) for key, row in rows.items())):
        raise ValueError('Invalid desk operations history')
    return rows


def commit_desk_slot(controller, key):
    # Readers finish this specific creation before a later edit or deletion can take place.
    save_json(controller.directory / PENDING, {'create': key})
    _sync_directory(controller.directory)
    save_json(controller.path, controller.requests())
    _sync_directory(controller.directory)
    read_schedules(controller.directory)


def recover_desk_operations(path, raw, rows):
    """Complete the authorized write before another reader/editor sees schedules."""
    pending_path = path.with_name(PENDING)
    pending = load_json(pending_path, None)
    if isinstance(pending, dict) and set(pending) == {'create'}:
        key = pending['create']
        if not isinstance(key, str) or not re.fullmatch(r'[0-9a-f]{64}', key):
            raise ValueError('Invalid pending desk key')
        record = read_control_requests(path.parent).get(key)
        # A crash before the receipt was saved leaves only the reservation. A retry can start over.
        if record:
            item_id = 'ctl_' + key[:48]
            device_id = record['client_id'].removeprefix('desk-')
            expected = validate_schedule(dict(_initial_alarm(device_id, record), id=item_id))
            if (record['client_id'] != 'desk-' + device_id or record['kind'] != 'schedules'
                    or record['candidate'] != expected or record['response'] is None):
                raise ValueError('Invalid pending desk creation')
            current = next((row for row in rows if row['id'] == item_id), None)
            if current is None:
                rows.append(expected)
                store_schedule_rows(path, raw, rows, source='clock')
            elif current != expected:
                raise ValueError('Pending desk creation conflicts with stored schedule')
        _sync_directory(path.parent)
        pending_path.unlink()
        _sync_directory(path.parent)
        return rows
    if not isinstance(pending, dict) or set(pending) != {'before', 'after', 'receipts', 'item_id'}:
        raise ValueError('Invalid pending desk operation')
    history = read_history(path.parent)
    item_id, receipts = pending['item_id'], pending['receipts']
    if (not isinstance(receipts, dict) or not 1 <= len(receipts) <= 64
            or any(key != _receipt_key(row) or row['item_id'] != item_id
                   or (key in history and history[key] != row) for key, row in receipts.items())
            or len(history.keys() | receipts.keys()) > MAX_OPERATIONS):
        raise ValueError('Invalid pending desk receipts')
    before, after = (replace_retired_sound(pending[key]) for key in ('before', 'after'))
    for row in (before, after):
        if row is not None and (validate_schedule(row) != row or row['id'] != item_id):
            raise ValueError('Invalid pending desk schedule')
    current = next((row for row in rows if row['id'] == item_id), None)
    if current != after:
        if current is None or current != before or after is None:
            raise ValueError('Pending desk alarm conflicts with stored schedule')
        rows = [after if row['id'] == item_id else row for row in rows]
        _sync_directory(path.parent)
        store_schedule_rows(path, raw, rows, source='clock')
    _sync_directory(path.parent)
    if any(key not in history for key in receipts):
        save_json(path.with_name(HISTORY), dict(history, **receipts))
    _sync_directory(path.parent)
    pending_path.unlink()
    _sync_directory(path.parent)
    return rows


def _initial_alarm(device_id, record=None):
    # The original label is part of the creation fingerprint, including on a retry after upgrade.
    legacy = '桌鐘每日鬧鐘 ' + device_id
    name = legacy if record and record['candidate'].get('name') == legacy else '裝置每日鬧鐘 ' + device_id
    return {'name': name, 'time': '07:00', 'enabled': False}


def device_daily_alarm(controller, device_id, generation, *, create=False, operations=None):
    """A native device can only access its own current daily slot."""
    if type(generation) is not int or not 0 <= generation <= 2**32 - 1:
        raise ValueError('Invalid desk generation')
    owner, client = controller.client['owner_id'], controller.client['id']

    if (controller.directory / PENDING).exists():
        read_schedules(controller.directory)

    def reservation(number):
        return controller.requests().get(revision([owner, client, f'{device_id}-daily-{number}']))

    if reservation(generation + 1):
        raise ControlError('desk_slot_detached', 404)
    if create:
        prior = reservation(generation)
        if generation and not prior:
            previous = _slot(controller, device_id, generation - 1)
            row = next((r for r in read_schedules(controller.directory) if r['id'] == previous), None)
            if not _detached(controller, previous, row):
                raise ControlError('desk_slot_active', 409)
        return controller.create('schedules', dict(request_id=f'{device_id}-daily-{generation}',
                                                   schedule=_initial_alarm(device_id, prior)), desk_slot=True)
    if operations is not None:
        return apply_operations(controller, dict(device_id=device_id, generation=generation, operations=operations)), 200
    return read_desk_alarm(controller, device_id, generation), 200


def _slot(controller, device_id, generation):
    controller.require('schedules:read')
    controller.require('schedules:write')
    if (not isinstance(device_id, str) or not re.fullmatch(r'[A-Za-z0-9_-]{1,64}', device_id)
            or type(generation) is not int or not 0 <= generation <= 2**32 - 1):
        raise ValueError('Invalid desk daily slot')
    owner, client = controller.client['owner_id'], controller.client['id']
    slot = controller.requests().get(revision([owner, client, f'{device_id}-daily-{generation}']))
    if (not slot or slot['kind'] != 'schedules' or slot['owner_id'] != owner or slot['client_id'] != client
            or slot['response'] is None or slot['candidate'] != validate_schedule(
                dict(_initial_alarm(device_id, slot), id=slot['item_id']))):
        raise ControlError('desk_slot_not_found', 404)
    return slot['item_id']


def _detached(controller, item_id, row):
    if (row is None or row['rule'] or row.get('calendar_link') or row['skip_holidays']
            or row.get('targets') or row['browser_sound'] == 'silent' or not row['browser_volume']):
        return True
    owner = controller.client['owner_id']
    # Group and per-device content may assign this row without using schedule.targets.
    return (any(item_id in group['content']['schedule_ids'] for group in controller.access.list_groups(owner))
            or any(item_id in device['content_settings']['content_overrides'].get('schedule_ids', [])
                   for device in controller.access.list_devices(owner)))


def read_desk_alarm(controller, device_id, generation):
    item_id = _slot(controller, device_id, generation)
    row = next((row for row in read_schedules(controller.directory) if row['id'] == item_id), None)
    if _detached(controller, item_id, row):
        raise ControlError('desk_slot_detached', 404)
    return controller.result('schedules', row)


def apply_operations(controller, body):
    if not isinstance(body, dict) or set(body) != {'device_id', 'generation', 'operations'}:
        raise ValueError('Invalid desk operation batch')
    device_id, generation, operations = body['device_id'], body['generation'], body['operations']
    if not isinstance(operations, list) or not 1 <= len(operations) <= 64:
        raise ValueError('Invalid desk operation batch')
    sequence = [_operation(row)['sequence'] for row in operations]
    if sequence != sorted(set(sequence)):
        raise ValueError('Desk operations must be ordered and unique')

    owner, client = controller.client['owner_id'], controller.client['id']
    directory = controller.directory
    with storage_lock:
        rows = read_schedules(directory)
        item_id = _slot(controller, device_id, generation)
        stream = revision([owner, client, device_id])
        history = read_history(directory)
        high = max((r['operation']['sequence'] for r in history.values() if r['stream'] == stream), default=0)
        keys = [revision([stream, value]) for value in sequence]
        fresh = {}
        for key, operation in zip(keys, operations):
            prior = history.get(key)
            if prior is not None:
                if prior['operation'] != operation or prior['generation'] != generation:
                    raise ControlError('idempotency_conflict', 409)
            elif operation['sequence'] <= high:
                raise ControlError('desk_order_conflict', 409)
            else:
                fresh[key] = operation
        if (len(history) + len(fresh) > MAX_OPERATIONS or
                (fresh and client.startswith('desk-') and
                 sum(r['stream'] == stream for r in history.values()) + len(fresh) > MAX_DEVICE_OPERATIONS)):
            raise ControlError('desk_history_full', 507)
        if fresh:
            current = next((row for row in rows if row['id'] == item_id), None)
            detached = _detached(controller, item_id, current)
            now = datetime.now(TAIPEI)
            last_applied = None
            desired = current
            for key, operation in fresh.items():
                status = 'detached'
                if not detached:
                    desired, status = _apply_daily(desired, operation, now)
                if status == 'applied':
                    last_applied = key
                history[key] = dict(operation=operation, generation=generation, owner_id=owner, item_id=item_id,
                                    stream=stream, result=status, received_at=now.isoformat(), server_before=None)
            if last_applied is not None:
                history[last_applied]['server_before'] = {field: current[field] for field in ('time', 'enabled')}
                minute = int(desired['time'][:2]) * 60 + int(desired['time'][3:])
                saved = minute + (1440 if desired['enabled'] else 0)
                for key, operation in fresh.items():
                    if history[key]['result'] != 'applied':
                        continue
                    skip = operation['skip']
                    kept = saved == operation['value']
                    if operation['kind'] != 'set':
                        stamp = datetime.fromtimestamp(skip * 60, TAIPEI).isoformat()
                        kept = kept and ((stamp in desired['skipped_occurrences']) == (operation['kind'] == 'skip'))
                    if not kept:
                        history[key]['result'] = 'superseded'
            # A reader must finish a prepared write before editing this schedule.
            if desired != current:
                save_json(directory / PENDING, dict(before=current, after=desired, item_id=item_id,
                                                    receipts={key: history[key] for key in fresh}))
                read_schedules(directory)
            else:
                save_json(directory / HISTORY, history)
                _sync_directory(directory)
        return dict(item_id=item_id, receipts=[dict(sequence=row['operation']['sequence'], result=row['result'])
                                              for row in (history[key] for key in keys)])
