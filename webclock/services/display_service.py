"""Shared browser alarm projection; recurrence stays in schedule_service."""
from datetime import datetime, timedelta

from webclock.services.schedule_service import DEFAULT_RING_DURATION_MINUTES, LEGACY_DEVICE_SOUNDS, TAIPEI, next_occurrence, prefetch_calendar_sources


def parse_display_window(values):
    mode = values.get('display_mode', 'range')
    if mode not in ('range', 'daily'):
        raise ValueError('Invalid display mode')
    start = values.get('display_start', '')
    end = values.get('display_end', '')
    if not start and not end:
        return '', ''
    for value in (start, end):
        parsed = datetime.strptime(value, '%H:%M' if mode == 'daily' else '%Y-%m-%dT%H:%M')
        normalized = parsed.strftime('%H:%M') if mode == 'daily' else parsed.isoformat(timespec='minutes')
        if normalized != value:
            raise ValueError('Invalid display datetime')
    if end == start or (mode == 'range' and end < start):
        raise ValueError('Invalid display window order')
    return start, end


def browser_alarm_payload(schedules, holidays, now, calendar_events=None, not_before=0):
    now = now.astimezone(TAIPEI)
    minute = now.replace(second=0, microsecond=0)
    rows = [row for row in schedules if row['enabled'] and row['type'] == 'alarm']
    alarms, windows = [], {}

    def lookup(start, end, source_ids):
        key = (start, end, tuple(source_ids))
        if key not in windows:
            windows[key] = calendar_events(start=start, end=end, source_ids=source_ids) if calendar_events else []
        return windows[key]

    prefetch_calendar_sources(rows, now, lookup)
    for row in rows:
        cursor = minute
        # Keep distinct linked events within the current minute.
        while len(alarms) < 1000:
            event = next_occurrence(row, holidays, cursor, lookup)
            if not event:
                break
            stamp = datetime.fromisoformat(event['datetime'])
            if int(stamp.timestamp() * 1000) > not_before:
                sound = event['browser_sound']
                alarm = dict(occurrence_id=event['occurrence_id'], id=event['id'], name=event['name'],
                             sound=sound, volume=event['browser_volume'], starts_at=int(stamp.timestamp() * 1000),
                             ring_duration_minutes=event.get('ring_duration_minutes', DEFAULT_RING_DURATION_MINUTES))
                if sound not in LEGACY_DEVICE_SOUNDS:
                    # Already-open older pages reject the whole queue on an unknown sound.
                    alarm.update(sound='beep', browser_sound=sound)
                if event.get('custom_sound'):
                    alarm['custom_sound'] = event['custom_sound']
                alarms.append(alarm)
            if not row.get('calendar_link') or stamp > now:
                break
            cursor = stamp + timedelta(microseconds=1)
    alarms.sort(key=lambda event: (event['starts_at'], event['id']))
    return dict(enabled_count=len(rows), enabled_ids=sorted(row['id'] for row in rows),
                alarms=alarms, holiday_coverage=holidays.coverage,
                holiday_known=holidays.get_day_type(now.date())['known'])
