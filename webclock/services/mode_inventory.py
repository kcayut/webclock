"""Administrator preview of assignments, never private content or credentials."""
from datetime import datetime
import time

from . import retention
from .auth_service import AuthError
from .control_access_service import MOBILE_SCOPE
from .device_service import DeviceService


def _assigned(access, data, row, content):
    selected = access._device_content(data, row)['effective_content']
    notes, schedules = content
    def matches(item, field):
        targets = item.get('targets')
        if targets:
            return (item.get('audience') == 'paired' or row['id'] in targets.get('device_ids', [])
                    or row['group_id'] in targets.get('group_ids', []))
        return item.get('id') in selected[field]

    return dict(memos=sum(item.get('enabled', True) and item.get('audience') != 'public'
                          and matches(item, 'manual_note_ids') for item in notes),
                alarms=sum(item.get('enabled', True) and item.get('type', 'alarm') == 'alarm'
                           and matches(item, 'schedule_ids') for item in schedules),
                calendar=len(set(selected['calendar_source_ids']) |
                             {target['source_id'] for target in selected.get('calendar_targets', [])}))


def inventory(directory, state, target, access, data, clients, contents):
    observed = {row['id']: row for row in DeviceService(directory / 'devices.json').list()}
    try:
        reports = retention.reports(directory)
    except (ValueError, OSError):
        # Loss of telemetry must not prevent a revocation or make it look acknowledged.
        reports = {}
    now = int(time.time() * 1000)
    entries, subjects = [], {}
    for row in (*data['devices'].values(), *clients.values()):
        owner, identifier = row['owner_id'], row['id']
        account = state['accounts'].get(owner, {})
        subject = retention.key(row)
        subjects[subject] = row
        current = retention.status(state, row)
        item = retention.policy(state, row)
        reason = None
        if 'digest' in row:
            kind = 'mobile' if MOBILE_SCOPE in row['scopes'] else 'api'
            details = dict(name=row['name'], expires_at=int(row['expires_at'] * 1000),
                           issued_mode=row['mode'], scopes=row['scopes'])
            cutoff = state.get('control_not_before', state.get('scope_changed_at', 0))
            if row['expires_at'] * 1000 <= now:
                reason = 'expired'
            elif row['created_at'] * 1000 < cutoff:
                reason = 'retired'
        else:
            kind = 'device'
            group = data['groups'].get(row['group_id'], {})
            device = observed.get(identifier, {})
            details = dict(name=device.get('name') or identifier, device_type=device.get('device_type'),
                           group_id=row['group_id'], group_name=group.get('name'),
                           assigned=_assigned(access, data, row, contents.get(owner, ([], []))),
                           capabilities=device.get('capabilities'))
            if row['rejoin_required'] or row['credential_digest'] is None or row['status'] == 'revoked':
                reason = 'retired'
            elif not row['enabled'] or row['status'] != 'active' or not group.get('enabled', True):
                reason = 'disabled'
        if not account.get('enabled'):
            reason = 'disabled'
        frozen = bool(reason or current == 'revoked')
        available = not frozen and retention.eligible(target, row)
        recommended = current if frozen else retention.status(target, row)
        report = reports.get(subject, {})
        if report.get('binding') != retention.binding(row):
            report = {}
        view = retention.snapshot(state, row)
        known = report.get('at')
        last_seen = max(retention.last_seen(row), known or 0)
        if kind == 'device' and device.get('last_seen'):
            last_seen = max(last_seen, int(datetime.fromisoformat(device['last_seen']).timestamp() * 1000))
        cleared = item and item['cleared_at']
        if cleared:
            known = cleared
            report = dict(counts={k: 0 for k in item['cleared']})
        pending = (kind != 'api' and not reason and not cleared and (item or current == 'paused')
                   and report.get('revision') != view['revision'])
        entries.append(dict(key=subject, kind=kind, id=identifier, owner_id=owner,
                            username=account.get('username'), current=reason or current,
                            recommended=reason or recommended, locked=frozen, can_sync=available,
                            keep=[] if kind == 'api' else view['keep'],
                            public_memos=kind != 'api' and view['public_memos'],
                            last_seen=last_seen or None, online=0 <= now - last_seen < 120000 if last_seen else None,
                            counts=report.get('counts'), reported_at=known, pending=bool(pending),
                            reported_current=bool(cleared or report.get('revision') == view['revision']),
                            detached=bool(reason and current == 'revoked' and kind != 'api'),
                            cleared_at=cleared or None, **details))
    for subject, item in state.get('mode_policy', {}).items():
        if subject in subjects or item['state'] != 'revoked' or item['kind'] == 'api':
            continue
        # A legacy leave/unpair response is not evidence that the local copy was erased.
        identifier = subject.split(':', 1)[1]
        owner = item['owner_id']
        entries.append(dict(key=subject, kind=item['kind'], id=identifier, owner_id=owner,
                            username=state['accounts'].get(owner, {}).get('username'), name=identifier,
                            current='revoked', recommended='revoked', locked=True, can_sync=False, detached=True,
                            pending=False, cleared_at=item['cleared_at'] or None, keep=[], public_memos=False))
    history = access._load_unpaired(data)
    for identifier, device in observed.items():
        if identifier not in data['devices'] and identifier not in history:
            entries.append(dict(key='legacy:' + identifier, kind='legacy', id=identifier,
                                owner_id=None, username=None, name=device.get('name') or identifier,
                                device_type=device.get('device_type'), online=device.get('online'),
                                current='shared', recommended='shared' if target['mode'] == 'self' else 'disabled',
                                locked=True, can_sync=False, pending=False, keep=[], public_memos=False))
    return entries, subjects


def plan(auth, entries, subjects, changes, confirmed):
    if not isinstance(changes, dict) or set(changes) - set(subjects):
        raise AuthError('invalid_decisions', 'Review the selected connections.')
    policies, totals = {}, dict(active=0, paused=0, revoked=0)
    for entry in entries:
        key = entry['key']
        if entry['locked']:
            if key in changes:
                raise AuthError('invalid_decisions', 'This connection cannot be changed.')
            if key in auth.get('mode_policy', {}):
                policies[key] = auth['mode_policy'][key]
            continue
        change = changes.get(key, {})
        if not isinstance(change, dict) or set(change) - {'state', 'keep', 'public_memos'}:
            raise AuthError('invalid_decisions', 'Invalid retention settings.')
        state = change.get('state', entry['recommended'])
        keep = change.get('keep', entry['keep'])
        public = change.get('public_memos', entry['public_memos'])
        if (state not in retention.STATES or (state == 'active' and not entry['can_sync'])
                or (state != 'paused' and set(change) - {'state'})
                or not retention.valid_keep(keep) or set(keep) - set(entry['keep'])
                or type(public) is not bool or (entry['kind'] == 'api' and public)):
            raise AuthError('invalid_decisions', 'The selection exceeds available authorization.', 409)
        totals[state] += 1
        previous = auth.get('mode_policy', {}).get(key)
        if (state == entry['current'] and keep == entry['keep'] and public == entry['public_memos']
                and entry['recommended'] == state):
            if previous:
                policies[key] = previous
            continue
        if state == 'revoked' or (state == 'paused' and set(entry['keep']) - set(keep)):
            if confirmed is not True:
                raise AuthError('clear_confirmation_required', 'Confirm clearing the selected copies.', 409)
        if state == 'active':
            keep, public = list(retention.CATEGORIES), True
        elif state == 'revoked':
            keep, public = [], False
        manual_pause = previous and previous['state'] == 'paused' and not previous['resume']
        policies[key] = retention.decision(subjects[key], entry['kind'], state, keep, public,
                                          resume=state == 'paused' and not entry['can_sync'] and not manual_pause)
    detached = sorted((k for k in policies if k not in subjects), key=lambda k: policies[k]['changed_at'])
    for subject in detached[:-200]:
        del policies[subject]
    return policies, totals
