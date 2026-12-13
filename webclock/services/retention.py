"""Owner-bound mode decisions. Only the protected auth file can grant access."""
import re
import secrets
import time

from .storage import load_json, revision, save_json, storage_lock

CATEGORIES = ('display', 'memos', 'calendar', 'alarms', 'ringtones')
STATES = ('active', 'paused', 'revoked')
REPORTS_FILE = 'retention-reports.json'
_activity = {}


def touch(row):
    # Keep heartbeats in memory. Only actual changes in reported data need a disk write.
    with storage_lock:
        _activity[binding(row)] = int(time.time() * 1000)
        if len(_activity) > 512:
            del _activity[min(_activity, key=_activity.get)]


def last_seen(row):
    return _activity.get(binding(row), 0)


def key(row):
    return ('client:' if 'digest' in row else 'device:') + row['id']


def binding(row):
    return revision([key(row), row['owner_id'], row.get('digest', row.get('credential_digest'))])


def valid_keep(value):
    return (isinstance(value, list) and len(value) <= len(CATEGORIES)
            and all(item in CATEGORIES for item in value) and len(set(value)) == len(value))


def valid_policy(auth):
    policies = auth.get('mode_policy', {})
    if not isinstance(policies, dict) or len(policies) > 4096:
        return False
    for subject, item in policies.items():
        if (not isinstance(subject, str) or not re.fullmatch(r'(device|client):[A-Za-z0-9_-]{1,128}', subject)
                or not isinstance(item, dict)
                or set(item) != {'binding', 'owner_id', 'kind', 'state', 'keep', 'public_memos', 'resume',
                                 'revision', 'cleared_at', 'changed_at', 'cleared'}
                or item['kind'] not in ('device', 'mobile', 'api')
                or not isinstance(item['owner_id'], str) or not re.fullmatch(r'[A-Za-z0-9_-]{1,128}', item['owner_id'])
                or not valid_keep(item['cleared']) or bool(item['cleared']) != bool(item['cleared_at'])
                or item['state'] not in STATES or not valid_keep(item['keep'])
                or any(type(item[field]) is not bool for field in ('public_memos', 'resume'))
                or any(not isinstance(item[field], str) or not re.fullmatch(r'[a-f0-9]{64}', item[field])
                       for field in ('binding', 'revision'))
                or type(item['changed_at']) is not int or item['changed_at'] < 0
                or type(item['cleared_at']) is not int or item['cleared_at'] < 0
                or (item['cleared_at'] and item['state'] != 'revoked')
                or (item['state'] == 'revoked' and (item['keep'] or item['public_memos'] or item['resume']))):
            return False
    return True


def eligible(auth, row):
    owner = row['owner_id']
    if auth['accounts'] and not auth['accounts'].get(owner, {}).get('enabled'):
        return False
    return ((auth['mode'] == 'managed' or owner == auth['owner_id'])
            and row.get('mode', auth['mode']) == auth['mode'])


def policy(auth, row):
    item = auth.get('mode_policy', {}).get(key(row))
    if item and item['binding'] != binding(row):
        # Cold restore removes device digests. Retain only the historical revocation.
        if not (item['state'] == 'revoked' and item['owner_id'] == row['owner_id']
                and 'credential_digest' in row and row['credential_digest'] is None):
            raise ValueError('Mismatched mode decision')
    return item


def status(auth, row):
    item = policy(auth, row)
    if item and item['state'] == 'revoked':
        return 'revoked'
    if not eligible(auth, row) or (item and item['state'] == 'paused' and not item['resume']):
        return 'paused'
    return 'active'


def invalidate_credentials(auth):
    # A cold restore must retain evidence of pending clears without preserving any access.
    auth['invite_secret'] = secrets.token_urlsafe(32)
    auth['scope_changed_at'] = int(time.time() * 1000)
    if 'control_secret' in auth:
        auth['control_secret'] = secrets.token_urlsafe(32)
        auth['control_not_before'] = auth['scope_changed_at']
        auth['mode_policy'] = {k: item for k, item in auth.get('mode_policy', {}).items()
                               if item['state'] == 'revoked'}


def decision(row, kind, state, keep=(), public_memos=False, resume=False):
    return dict(binding=binding(row), owner_id=row['owner_id'], kind=kind, cleared=[],
                state=state, keep=list(keep), public_memos=public_memos,
                resume=resume, revision=secrets.token_hex(32), changed_at=int(time.time() * 1000), cleared_at=0)


def snapshot(auth, row):
    item = policy(auth, row)
    state = status(auth, row)
    token = revision([binding(row), auth.get('scope_changed_at', 0), auth['mode'],
                      state, item and item['revision']])
    result = dict(state=state, revision=token, owner_id=row['owner_id'],
                  keep=list(CATEGORIES) if state == 'active' or not item else item['keep'],
                  public_memos=True if state == 'active' or not item else item['public_memos'],
                  server_timestamp=int(time.time() * 1000))
    result['client_id' if 'digest' in row else 'device_id'] = row['id']
    return result


def valid_counts(counts):
    return isinstance(counts, dict) and all(
        k in CATEGORIES and type(v) is int and 0 <= v <= (1 if k == 'display' else 1000000)
        for k, v in counts.items())


def reports(directory):
    path = directory / REPORTS_FILE
    if path.is_symlink():
        raise ValueError('Unsafe device report path')
    rows = load_json(path, {})
    if (not isinstance(rows, dict) or len(rows) > 4096
            or any(not isinstance(row, dict) or not valid_counts(row.get('counts'))
                   or type(row.get('at')) is not int or row['at'] < 0 for row in rows.values())):
        raise ValueError('Invalid device reports')
    return rows


def exchange(service, row, data=None):
    """Call with an authenticated, unexpired enrollment under the request scope lock."""
    with storage_lock:
        auth = service.state()
        item = policy(auth, row)
        if item and item['cleared_at']:
            return dict(code='authentication_required'), 401
        touch(row)
        view = snapshot(auth, row)
        if data is None:
            return view, 200
        if not isinstance(data, dict) or set(data) != {'state', 'revision', 'counts'}:
            raise ValueError('Invalid acknowledgement')
        if data['revision'] != view['revision'] or data['state'] != view['state']:
            return dict(code='retention_changed'), 409
        counts = data['counts']
        if not valid_counts(counts) or any(v and k not in view['keep'] for k, v in counts.items()):
            raise ValueError('Invalid retained counts')
        if view['state'] == 'revoked':
            # Persist terminal acknowledgement with the policy, never in disposable telemetry.
            try:
                previous = reports(service.path.parent).get(key(row), {})
            except (ValueError, OSError):
                previous = {}
            required = {k for k, v in previous.get('counts', {}).items()
                        if v and previous.get('binding') == binding(row)}
            if not counts or required - set(counts):
                raise ValueError('Explicit zero counts are required to acknowledge removal')
            item.update(cleared_at=view['server_timestamp'], cleared=sorted(counts))
            save_json(service.path, auth)
        else:
            directory = service.path.parent
            entries = reports(directory)
            record = dict(binding=binding(row), revision=view['revision'], counts=counts)
            existing = entries.get(key(row), {})
            if any(existing.get(k) != v for k, v in record.items()):
                entries[key(row)] = dict(record, at=view['server_timestamp'])
                if len(entries) > 4096:
                    del entries[min(entries, key=lambda k: entries[k]['at'])]
                save_json(directory / REPORTS_FILE, entries)
        return dict(status='acknowledged'), 200
