"""Retain individual write operations in the local state directory."""
from collections import deque
from contextlib import closing
from datetime import datetime, timedelta
import sqlite3
from threading import Lock
from zoneinfo import ZoneInfo


FLUSH_INTERVAL = 300
RETENTION_DAYS = 7
PAGE_SIZE = 100
PENDING_LIMIT = 10000
TAIPEI = ZoneInfo('Asia/Taipei')


def _today():
    return datetime.now(TAIPEI).date()


class ApiHistory:
    def __init__(self, path):
        self.path = path.absolute()
        self._guard = Lock()
        self._io_guard = Lock()
        self._pending = deque(maxlen=PENDING_LIMIT)
        self._pruned = None
        self.write_failed = False
        self._overflow = False

    @staticmethod
    def days():
        today = _today()
        return tuple((today - timedelta(days=age)).isoformat() for age in range(RETENTION_DAYS))

    def record(self, source, method, route, status, item_id, *, scope=''):
        with self._guard:
            self._overflow |= len(self._pending) == PENDING_LIMIT
            stamp = datetime.now(TAIPEI).isoformat(timespec='milliseconds')
            self._pending.append((stamp, source, method, route, status, item_id, scope))

    def flush(self):
        """Commit one batch and retain it in RAM for retry if storage fails."""
        with self._io_guard:
            cutoff = self.days()[-1]
            with self._guard:
                batch = self._pending
                self._pending = deque(maxlen=PENDING_LIMIT)
            try:
                if batch or (cutoff != self._pruned and self.path.exists()):
                    self.path.parent.mkdir(parents=True, exist_ok=True)
                    with closing(sqlite3.connect(self.path, timeout=0.5)) as db, db:
                        db.execute('''CREATE TABLE IF NOT EXISTS operations (
                            id INTEGER PRIMARY KEY, stamp TEXT NOT NULL, source TEXT NOT NULL,
                            method TEXT NOT NULL, route TEXT NOT NULL, status INTEGER NOT NULL, item_id TEXT,
                            scope TEXT NOT NULL DEFAULT '')''')
                        if not any(column[1] == 'scope' for column in db.execute('PRAGMA table_info(operations)')):
                            # Prior local candidates have no attributable authorization scope.
                            db.execute("ALTER TABLE operations ADD COLUMN scope TEXT NOT NULL DEFAULT ''")
                        db.execute('CREATE INDEX IF NOT EXISTS operations_stamp ON operations(stamp)')
                        if cutoff != self._pruned:
                            db.execute('DELETE FROM operations WHERE stamp < ?', (cutoff,))
                            # The earlier aggregate history ages out under its original retention rule.
                            if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='usage'").fetchone():
                                db.execute('DELETE FROM usage WHERE day < ?', (cutoff,))
                        db.executemany('''INSERT INTO operations(stamp, source, method, route, status, item_id, scope)
                            VALUES (?, ?, ?, ?, ?, ?, ?)''', (row for row in batch if row[0][:10] >= cutoff))
                self._pruned = cutoff
                self.write_failed = False
            except (OSError, sqlite3.Error):
                with self._guard:
                    batch = [row for row in batch if row[0][:10] >= cutoff]
                    free = PENDING_LIMIT - len(self._pending)
                    self._overflow |= len(batch) > free
                    if free:
                        self._pending.extendleft(reversed(batch[-free:]))
                self.write_failed = True
            return not self.write_failed

    def snapshot(self, first, last, page=1, *, scope=''):
        offset = (page - 1) * PAGE_SIZE
        failed = False
        with self._io_guard:
            with self._guard:
                queued = [row[:-1] for row in reversed(self._pending)
                          if row[-1] == scope and first <= row[0][:10] <= last]
            rows = queued[offset:offset + PAGE_SIZE + 1]
            if len(rows) <= PAGE_SIZE and self.path.exists():
                try:
                    with closing(sqlite3.connect(self.path.as_uri() + '?mode=ro', uri=True, timeout=0.5)) as db:
                        rows.extend(db.execute('''SELECT stamp, source, method, route, status, item_id FROM operations
                            WHERE scope = ? AND stamp >= ? AND stamp <= ? ORDER BY id DESC LIMIT ? OFFSET ?''',
                            (scope, first, last + 'T23:59:59.999+08:00',
                             PAGE_SIZE + 1 - len(rows), max(0, offset - len(queued)))))
                except sqlite3.Error:
                    failed = True
            return rows[:PAGE_SIZE], len(rows) > PAGE_SIZE, failed or self.write_failed or self._overflow
