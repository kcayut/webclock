"""Short-lived device observations. Call under storage_lock in the single server process."""
from collections import OrderedDict
import re
import time

from .device_access_service import AccessError
from .storage import revision


def event_scope(identity, state):
    policy = state.get('mode_policy', {}).get('device:' + identity['device_id'], {})
    return revision([identity['identity_revision'], state['generation'], policy.get('revision')])


class AlarmEvents:
    """Keep the latest state, never queue an obsolete start behind a stop."""
    def __init__(self):
        self._latest = OrderedDict()

    def _prune(self):
        now = time.monotonic()
        while self._latest and next(iter(self._latest.values()))[0] <= now:
            self._latest.popitem(last=False)

    def observe(self, identity, state, data):
        if not isinstance(data, dict) or set(data) != {
                'scope', 'session_id', 'sequence', 'event', 'changed_at', 'observed_at', 'snooze_minutes'}:
            raise ValueError('Invalid alarm event')
        session, seq, event = data['session_id'], data['sequence'], data['event']
        stamp, minutes, changed = data['observed_at'], data['snooze_minutes'], data['changed_at']
        now = int(time.time() * 1000)
        if (not isinstance(session, str) or not re.fullmatch('[0-9a-f]{32}', session)
                or type(seq) is not int or not 1 <= seq <= 2**32 - 1
                or event not in ('alarm_started', 'alarm_snoozed', 'alarm_dismissed', 'alarm_timeout', 'alarm_cancelled')
                or type(stamp) is not int or type(minutes) is not int or type(changed) is not int
                or not 0 < changed <= stamp or (event != 'alarm_started' and changed != stamp)
                or minutes not in ((5, 10, 15) if event == 'alarm_snoozed' else (0,))):
            raise ValueError('Invalid alarm event')
        scope = event_scope(identity, state)
        if data['scope'] != scope or not now - 10000 < stamp <= now + 2000:
            raise AccessError('Stale observation', 409, 'alarm_observation_changed')
        device = identity['device_id']
        self._prune()
        old = self._latest.get(device)
        if old and old[1] == scope:
            prior = old[2]
            same = prior['session_id'] == session
            if ((not same and changed <= prior['observed_at'])
                    or same and (seq < prior['sequence'] or seq == prior['sequence'] and (
                        event != prior['event'] or minutes != prior['snooze_minutes'] or changed != prior['changed_at'])
                        or seq > prior['sequence'] and prior['event'] in (
                            'alarm_dismissed', 'alarm_timeout', 'alarm_cancelled'))):
                raise AccessError('Stale observation', 409, 'alarm_observation_changed')
            if same and seq == prior['sequence'] and (event != 'alarm_started' or stamp <= prior['observed_at']):
                return prior['event_id']
        event_id = revision([scope, session, seq])
        row = dict(device_id=device, session_id=session, sequence=seq, event=event,
                   changed_at=changed, observed_at=stamp, snooze_minutes=minutes, event_id=event_id)
        self._latest[device] = (time.monotonic() + 30, scope, row)
        self._latest.move_to_end(device)
        if len(self._latest) > 1024:
            self._latest.popitem(last=False)
        return event_id

    def read(self, client, access, state):
        self._prune()
        now = int(time.time() * 1000)
        rows = []
        for device in set(client['device_ids']).intersection(self._latest):
            _, scope, row = self._latest[device]
            try:
                current = access.management_identity(client['owner_id'], device)
            except AccessError:
                continue
            if event_scope(current, state) == scope and now - 15000 < row['observed_at'] <= now + 2000:
                rows.append(row)
        return dict(server_timestamp=now, events=sorted(rows, key=lambda row: row['device_id']))
