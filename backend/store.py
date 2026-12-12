"""G-06B SQLite storage. Dedup key (device_id, seq_epoch, seq_id)
is the primary key, so an identical retransmitted batch (lost ACK)
inserts no duplicates and earns the same ACK. A retransmit whose
payload differs for an existing key is a conflict (seq reuse /
corruption): the whole batch is rolled back and reported as a
conflict so the caller answers 409 with NO ACK and the device
retains everything. Inserts run record by record: if the database
fails mid-batch, the already-stored contiguous prefix is committed
and reported (partial ACK); if that commit itself fails, roll back
and report 0 so the ACK never covers unstored records."""
import os
import sqlite3
import threading

_SCHEMA = """
CREATE TABLE IF NOT EXISTS records (
    device_id     TEXT    NOT NULL,
    seq_epoch     INTEGER NOT NULL,
    seq_id        INTEGER NOT NULL,
    timestamp     INTEGER NOT NULL,
    temperature_c REAL,
    humidity_rh   REAL,
    lux           INTEGER NOT NULL,
    voc_index     INTEGER,
    nox_index     INTEGER,
    peak_voc      INTEGER,
    status_flags  INTEGER NOT NULL,
    received_at   TEXT NOT NULL DEFAULT (datetime('now')),
    PRIMARY KEY (device_id, seq_epoch, seq_id)
)
"""

_INSERT = """
INSERT OR IGNORE INTO records
    (device_id, seq_epoch, seq_id, timestamp, temperature_c,
     humidity_rh, lux, voc_index, nox_index, peak_voc, status_flags)
VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
"""

_SELECT = """
SELECT timestamp, temperature_c, humidity_rh, lux, voc_index,
       nox_index, peak_voc, status_flags
FROM records WHERE device_id = ? AND seq_epoch = ? AND seq_id = ?
"""

_PAYLOAD_FIELDS = ("timestamp", "temperature_c", "humidity_rh", "lux",
                   "voc_index", "nox_index", "peak_voc", "status_flags")


class RecordStore:
    def __init__(self, db_path):
        parent = os.path.dirname(os.path.abspath(db_path))
        os.makedirs(parent, exist_ok=True)
        self._conn = sqlite3.connect(db_path, check_same_thread=False)
        self._lock = threading.Lock()
        with self._lock:
            self._conn.execute(_SCHEMA)
            self._conn.commit()

    def insert_batch(self, device_id, seq_epoch, records):
        """Store records in order. Returns (accepted, conflict_seq):
        accepted = leading records confirmed stored (new or identical
        retransmit); conflict_seq = seq_id whose stored payload
        differs (batch rolled back, accepted=0), else None. Stops at
        the first database error and commits only the prefix."""
        accepted = 0
        with self._lock:
            for rec in records:
                try:
                    row = self._conn.execute(
                        _SELECT, (device_id, seq_epoch,
                                  rec["seq_id"])).fetchone()
                    if row is not None:
                        incoming = tuple(rec[f] for f in _PAYLOAD_FIELDS)
                        if tuple(row) != incoming:
                            self._conn.rollback()
                            return 0, rec["seq_id"]
                        accepted += 1
                        continue
                    self._conn.execute(_INSERT, (
                        device_id, seq_epoch, rec["seq_id"],
                        rec["timestamp"], rec["temperature_c"],
                        rec["humidity_rh"], rec["lux"], rec["voc_index"],
                        rec["nox_index"], rec["peak_voc"],
                        rec["status_flags"]))
                except sqlite3.Error:
                    break
                accepted += 1
            try:
                self._conn.commit()
            except sqlite3.Error:
                self._conn.rollback()
                return 0, None
        return accepted, None

    def count(self, device_id=None):
        with self._lock:
            if device_id is None:
                row = self._conn.execute(
                    "SELECT COUNT(*) FROM records").fetchone()
            else:
                row = self._conn.execute(
                    "SELECT COUNT(*) FROM records WHERE device_id = ?",
                    (device_id,)).fetchone()
        return row[0]

    def close(self):
        with self._lock:
            self._conn.close()
