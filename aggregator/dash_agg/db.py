"""SQLite history (APDCL readings now; P110 energy and Pi-hole later)."""
import os
import sqlite3
import threading

_lock = threading.Lock()
_conn = None

SCHEMA = """
CREATE TABLE IF NOT EXISTS apdcl (
  ts INTEGER NOT NULL, cons_no TEXT NOT NULL, label TEXT, bal REAL, y_units REAL, y_rs REAL,
  y_date TEXT, avg_rs REAL, days REAL
);
CREATE INDEX IF NOT EXISTS apdcl_cons_ts ON apdcl(cons_no, ts);
"""


def connect(data_dir: str) -> sqlite3.Connection:
    global _conn
    with _lock:
        if _conn is None:
            os.makedirs(data_dir, exist_ok=True)
            _conn = sqlite3.connect(os.path.join(data_dir, "dash.sqlite"), check_same_thread=False)
            _conn.row_factory = sqlite3.Row
            _conn.executescript(SCHEMA)
        return _conn


def execute(conn, sql, args=()):
    with _lock:
        cur = conn.execute(sql, args)
        conn.commit()
        return cur


def query(conn, sql, args=()):
    with _lock:
        return [dict(r) for r in conn.execute(sql, args).fetchall()]
