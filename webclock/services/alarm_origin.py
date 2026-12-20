"""Provenance is assigned by the write path, never by an editor payload."""

SOURCES = ('clock', 'ble', 'mobile', 'server', 'api', 'unknown')


def validate(origin):
    if (not isinstance(origin, dict) or set(origin) != {'created', 'modified'}
            or any(value not in SOURCES for value in origin.values())):
        raise ValueError('Invalid alarm origin')
    return origin


def changed(previous, existed, source):
    # A first edit of an existing, unlabelled alarm cannot tell us who created it.
    creator = (previous or {}).get('created', 'unknown') if existed else source
    return validate(dict(created=creator, modified=source))
