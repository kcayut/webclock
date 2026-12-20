"""Persist scoped voice actions through WebClock's existing item stores."""

from datetime import timedelta
from pathlib import Path
import re

from .control_service import ControlError, ControlService, read_control_requests
from .event_service import VOICE_CREATOR_PREFIX
from .schedule_service import TAIPEI
from .storage import load_json, revision, save_json
from .voice_time import VoiceTimeError, repeat_rule, resolve_date, resolve_time


_ALARM_NAMES = {'zh': '語音鬧鐘', 'en': 'Voice alarm', 'ja': '音声アラーム'}
REMINDER_REQUESTS_FILENAME = 'voice-reminder-requests.json'
_RECEIPT_ID = re.compile(r'[0-9a-f]{64}')
_RECEIPT_LIMIT = 10000


class VoiceItemError(ValueError):
    def __init__(self, code):
        super().__init__(code)
        self.code = code


def read_reminder_requests(directory):
    records = load_json(Path(directory) / REMINDER_REQUESTS_FILENAME, {})
    if not isinstance(records, dict) or len(records) > _RECEIPT_LIMIT:
        raise ControlError('control_not_ready', 503)
    for key, row in records.items():
        if (not _RECEIPT_ID.fullmatch(key) or not isinstance(row, dict) or set(row) != {'fingerprint', 'note_id'}
                or not isinstance(row['fingerprint'], str) or not _RECEIPT_ID.fullmatch(row['fingerprint'])
                or (row['note_id'] is not None and (type(row['note_id']) is not int or row['note_id'] < 1))):
            raise ControlError('control_not_ready', 503)
    return records


def _save_voice_reminder(directory, records, key, target_id, title, due_date, save_reminder):
    if key in read_control_requests(directory):
        raise ControlError('idempotency_conflict', 409)
    fingerprint = revision([target_id, title, due_date])
    prior = records.get(key)
    if prior:
        if prior['fingerprint'] != fingerprint:
            raise ControlError('idempotency_conflict', 409)
        if prior['note_id'] is None:
            raise ControlError('request_incomplete', 409)
        return prior['note_id']
    if len(records) >= _RECEIPT_LIMIT:
        raise ControlError('capacity_reached', 409)
    path = Path(directory) / REMINDER_REQUESTS_FILENAME
    # Reserve the turn before the note write, so an interrupted save cannot be repeated.
    records[key] = dict(fingerprint=fingerprint, note_id=None)
    save_json(path, records)
    note, _ = save_reminder(target_id, title, due_date)
    records[key]['note_id'] = note['id']
    save_json(path, records)
    return note['id']


def recurrence_for(action, arguments, transcript):
    recurrence = repeat_rule(arguments, transcript)
    if recurrence and action != 'alarm.create':
        raise VoiceTimeError('Only alarms support repeating voice schedules')
    return recurrence


def reminder_date(spec, now):
    if {'hour', 'minute', 'period', 'offset_minutes'} & spec.keys():
        return resolve_time(spec, now).strftime('%Y-%m-%d %H:%M')
    return resolve_date(spec, now).isoformat()


def calendar_span(arguments, now):
    spec = arguments.get('time', {})
    end_spec = arguments.get('end')
    duration = arguments.get('duration_minutes')
    all_day = arguments.get('all_day', False)
    if duration is not None and (end_spec is not None or all_day):
        raise VoiceTimeError('Choose an end time or duration')
    try:
        if all_day:
            start = resolve_date(spec, now)
            end = resolve_date(end_spec, now) if end_spec is not None else start + timedelta(days=1)
        else:
            start = resolve_time(spec, now)
            if end_spec is not None:
                # With no stated date, resolve the end clock relative to the event start.
                end = resolve_time(end_spec, now if {'date', 'day', 'weekday'} & end_spec.keys() else start)
            else:
                end = start + timedelta(minutes=60 if duration is None else duration)
    except OverflowError as error:
        raise VoiceTimeError('The event exceeds the supported date range') from error
    if end <= start:
        raise VoiceTimeError('The event end must be after its start')
    return start, end


def preview_schedule(action, arguments, transcript, now):
    recurrence = recurrence_for(action, arguments, transcript)
    spec = arguments.get('time', {})
    if action == 'reminder.create':
        return dict(due_date=reminder_date(spec, now))
    if action == 'alarm.create':
        return dict(starts_at=resolve_time(spec, now, repeat=recurrence).isoformat(), repeat=recurrence)
    start, end = calendar_span(arguments, now)
    return dict(starts_at=start.isoformat(), ends_at=end.isoformat())


def execute_item(action, arguments, transcript, device, turn_id, now, language, *,
                 directory, access, holidays, save_reminder, calendar_available):
    if 'target' in arguments:
        raise VoiceItemError('target_unavailable')
    target_id = device['device_id']
    now = now.astimezone(TAIPEI)
    targets = dict(group_ids=[], device_ids=[target_id])
    title = arguments.get('title', '').strip()
    spec = arguments.get('time', {})
    recurrence = recurrence_for(action, arguments, transcript)
    request_scope = VOICE_CREATOR_PREFIX + device['device_id']
    request_key = revision([device['owner_id'], request_scope, turn_id])
    reminder_requests = read_reminder_requests(directory)
    if action == 'reminder.create':
        due_date = reminder_date(spec, now)
        if not title:
            raise VoiceItemError('invalid_request')
        item_id = _save_voice_reminder(directory, reminder_requests, request_key, target_id, title, due_date, save_reminder)
        return dict(action=action, item_id=item_id, target_id=target_id, text=title, due_date=due_date)

    if request_key in reminder_requests:
        raise ControlError('idempotency_conflict', 409)
    client = dict(id=request_scope, owner_id=device['owner_id'],
                  scopes={'schedules:write', 'events:write', 'assignments:write'},
                  device_ids=[target_id], group_ids=[])
    control = ControlService(directory, client, access, holidays, None, (), alarm_source='clock')
    if action == 'alarm.create':
        start = resolve_time(spec, now, repeat=recurrence)
        schedule = dict(name=title or _ALARM_NAMES.get(language, _ALARM_NAMES['zh']),
                        time=start.strftime('%H:%M'), rule=recurrence or {'dates': [start.date().isoformat()]},
                        targets=targets)
        minute = now.replace(second=0, microsecond=0)
        if recurrence and minute.isoweekday() in recurrence['weekdays'] and minute.time() == start.time():
            # Displays can ring in the whole current minute even after the resolved start moved forward.
            schedule['skipped_occurrences'] = [minute.isoformat()]
        saved, _ = control.create('schedules', dict(request_id=turn_id, schedule=schedule), request_scope=request_scope)
        return dict(action=action, item_id=saved['schedule']['id'], target_id=target_id,
                    text=saved['schedule']['name'], starts_at=start.isoformat(), repeat=bool(recurrence))
    if action != 'calendar.create':
        raise VoiceItemError('unsupported_action')
    if not calendar_available:
        raise VoiceItemError('calendar_source_conflict')
    start, end = calendar_span(arguments, now)
    all_day = arguments.get('all_day', False)
    event = dict(title=title, start=start.isoformat(), end=end.isoformat(), all_day=all_day)
    if all_day:
        event['display_window'] = dict(mode='relative', before_minutes=0, end='event_end')
    saved, _ = control.create('events', dict(request_id=turn_id, event=event),
                              target='device:' + target_id, request_scope=request_scope)
    return dict(action=action, item_id=saved['event']['id'], target_id=target_id,
                text=saved['event']['title'], starts_at=start.isoformat(), ends_at=end.isoformat(), all_day=all_day)
