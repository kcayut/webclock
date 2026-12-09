"""A bounded local record of security actions from the web app and host worker."""
from contextlib import closing
from datetime import datetime, timezone
import logging
import os
import re
import sqlite3


DISPLAY_LIMIT = 25
RETAIN_LIMIT = 250
TARGET = re.compile(r'[A-Za-z0-9_-]{1,64}')
SCOPE = re.compile(r'(?:self|managed):[A-Za-z0-9_-]{1,128}')


def database_path(directory, notes):
    try:
        notes = notes.resolve()
        for name in ('security-activity.sqlite3', 'security-events.sqlite3'):
            files = ((directory / (name + suffix)).resolve() for suffix in ('', '-journal', '-wal', '-shm'))
            if not any(notes == path or notes in path.parents or path in notes.parents for path in files):
                return directory / name
    except (OSError, RuntimeError):
        pass
    return None


def record(path, scope, actor, action, result, target=None):
    if path is None or not scope or not SCOPE.fullmatch(scope):
        return
    try:
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        if path.is_symlink():
            raise OSError('Invalid security activity file')
        try:
            descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        except FileExistsError:
            pass
        else:
            os.close(descriptor)
        stamp = datetime.now(timezone.utc).isoformat(timespec='seconds')
        target = target if isinstance(target, str) and TARGET.fullmatch(target) else None
        with closing(sqlite3.connect(path, timeout=0.5)) as db, db:
            db.execute('''CREATE TABLE IF NOT EXISTS security_events (
                id INTEGER PRIMARY KEY, stamp TEXT NOT NULL, scope TEXT NOT NULL,
                actor TEXT NOT NULL, action TEXT NOT NULL, result TEXT NOT NULL, target TEXT)''')
            db.execute('CREATE INDEX IF NOT EXISTS security_events_scope ON security_events(scope, id)')
            db.execute('''INSERT INTO security_events(stamp, scope, actor, action, result, target)
                VALUES (?, ?, ?, ?, ?, ?)''', (stamp, scope, actor, action, result, target))
            db.execute('''DELETE FROM security_events WHERE scope = ? AND id < (
                SELECT id FROM security_events WHERE scope = ? ORDER BY id DESC LIMIT 1 OFFSET ?
            )''', (scope, scope, RETAIN_LIMIT - 1))
    except (OSError, sqlite3.Error):
        logging.getLogger(__name__).warning('Could not save the security event')


def recent(path, scope):
    if path is None or path.is_symlink():
        raise OSError('Invalid security activity file')
    if not path.exists():
        return []
    with closing(sqlite3.connect(path.absolute().as_uri() + '?mode=ro', uri=True, timeout=0.5)) as db:
        db.row_factory = sqlite3.Row
        rows = db.execute('''SELECT stamp, actor, action, result, target FROM security_events
            WHERE scope = ? ORDER BY id DESC LIMIT ?''', (scope, DISPLAY_LIMIT))
        return [dict(row) for row in rows]
