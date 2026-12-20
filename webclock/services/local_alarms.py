"""Wire format and revision rules for eight device-local alarm mirrors."""
import re
import unicodedata

from .storage import revision


SLOT_COUNT = 8
MAX_REVISION = 2147483647
MAX_BODY = 8192
VALUE_FIELDS = {'name', 'time', 'days', 'enabled', 'tone'}


class LocalAlarmConflict(ValueError):
    """The submitted revision no longer permits changing this slot."""


def scope(identity):
    return revision([identity['owner_id'], identity['device_id'], identity['credential_generation']])


def empty_slots():
    return [{'rev': 0, 'value': None} for _ in range(SLOT_COUNT)]


def _valid_revision(value):
    return type(value) is int and 0 <= value <= MAX_REVISION


def _validate_value(value):
    if value is None:
        return
    if not isinstance(value, dict) or set(value) != VALUE_FIELDS:
        raise ValueError('Invalid local alarm fields')
    name, at, days, enabled, tone = (value[key] for key in ('name', 'time', 'days', 'enabled', 'tone'))
    if (not isinstance(name, str) or len(name.encode('utf-8')) > 48
            or any(unicodedata.category(char) == 'Cc' for char in name)
            or not isinstance(at, str) or not re.fullmatch(r'(?:[01][0-9]|2[0-3]):[0-5][0-9]', at)
            or type(days) is not int or not 1 <= days <= 127
            or type(enabled) is not bool
            or type(tone) is not int or tone not in (0, 1)):
        raise ValueError('Invalid local alarm value')


def validate_change(change):
    if (not isinstance(change, dict) or set(change) != {'slot', 'rev', 'base', 'value'}
            or type(change['slot']) is not int or not 0 <= change['slot'] < SLOT_COUNT
            or not _valid_revision(change['rev'])):
        raise ValueError('Invalid local alarm change')
    _validate_value(change['base'])
    _validate_value(change['value'])


def validate_changes(changes):
    if not isinstance(changes, list) or len(changes) > SLOT_COUNT:
        raise ValueError('Invalid local alarm changes')
    for change in changes:
        validate_change(change)
    if len({change['slot'] for change in changes}) != len(changes):
        raise ValueError('Duplicate local alarm slot')


def validate_mirror(mirror):
    if (not isinstance(mirror, dict) or set(mirror) != {'scope', 'slots'}
            or not isinstance(mirror['scope'], str) or not re.fullmatch(r'[a-f0-9]{64}', mirror['scope'])
            or not isinstance(mirror['slots'], list) or len(mirror['slots']) != SLOT_COUNT):
        raise ValueError('Invalid local alarm mirror')
    for slot in mirror['slots']:
        if (not isinstance(slot, dict) or set(slot) != {'rev', 'value'} or not _valid_revision(slot['rev'])
                or (slot['rev'] == 0 and slot['value'] is not None)):
            raise ValueError('Invalid stored local alarm slot')
        _validate_value(slot['value'])


def apply_changes(slots, changes, *, strict):
    updated = False
    for change in changes:
        index, expected, value = change['slot'], change['rev'], change['value']
        current = slots[index]
        if (current['rev'] != expected or current['value'] != change['base']
                or (expected == MAX_REVISION and current['value'] != value)):
            if strict:
                raise LocalAlarmConflict()
            continue
        if current['value'] != value:
            slots[index] = {'rev': expected + 1, 'value': value}
            updated = True
    return updated
