"""SQLite persistence layer for the XIAO Pomodoro v3.0 Local Gateway."""
import csv
from datetime import datetime, timedelta, timezone
import io
import json
from pathlib import Path
import sqlite3
import threading

CST_TZ = timezone(timedelta(hours=8))


def utc_now_iso():
    return datetime.now(timezone.utc).isoformat()


def local_today_str():
    return datetime.now(CST_TZ).strftime("%Y-%m-%d")


class GatewayDB:
    def __init__(self, db_path):
        self.db_path = Path(db_path)
        self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.Lock()
        self._conn = sqlite3.connect(str(self.db_path), check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._init_schema()

    def close(self):
        with self._lock:
            self._conn.close()

    def _init_schema(self):
        with self._lock:
            self._conn.execute("PRAGMA journal_mode=WAL")
            self._conn.executescript(
                """
                CREATE TABLE IF NOT EXISTS devices (
                    device_id TEXT PRIMARY KEY,
                    host TEXT NOT NULL,
                    online INTEGER NOT NULL DEFAULT 0,
                    last_seen_utc TEXT,
                    rssi INTEGER,
                    done_count INTEGER,
                    last_status_json TEXT
                );

                CREATE TABLE IF NOT EXISTS events (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    received_utc TEXT NOT NULL,
                    local_date TEXT NOT NULL,
                    device_id TEXT NOT NULL,
                    event TEXT NOT NULL,
                    mode TEXT,
                    running INTEGER,
                    remaining INTEGER,
                    done INTEGER,
                    rssi INTEGER,
                    device_time TEXT,
                    source TEXT NOT NULL DEFAULT 'webhook',
                    payload_json TEXT NOT NULL
                );

                CREATE INDEX IF NOT EXISTS idx_events_date ON events(local_date);
                CREATE INDEX IF NOT EXISTS idx_events_device ON events(device_id);

                CREATE TABLE IF NOT EXISTS commands (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    created_utc TEXT NOT NULL,
                    device_id TEXT NOT NULL,
                    action TEXT NOT NULL,
                    text TEXT,
                    ok INTEGER NOT NULL,
                    applied INTEGER NOT NULL,
                    http_status INTEGER NOT NULL,
                    reason TEXT,
                    source TEXT NOT NULL DEFAULT 'gateway'
                );

                CREATE TABLE IF NOT EXISTS settings (
                    key TEXT PRIMARY KEY,
                    value_json TEXT NOT NULL
                );
                """
            )
            self._conn.commit()

    def upsert_device(self, device_id, host, online=False, status_obj=None):
        now = utc_now_iso()
        rssi = None
        done_count = None
        status_json = None
        if isinstance(status_obj, dict):
            wifi = status_obj.get("wifi") or {}
            rssi = wifi.get("rssi")
            done_count = status_obj.get("done")
            status_json = json.dumps(status_obj, ensure_ascii=False)

        with self._lock:
            existing = self._conn.execute(
                "SELECT last_seen_utc, rssi, done_count, last_status_json FROM devices WHERE device_id = ?",
                (device_id,),
            ).fetchone()
            last_seen = now if online else (existing["last_seen_utc"] if existing else None)
            if status_json is None and existing is not None:
                status_json = existing["last_status_json"]
                rssi = existing["rssi"]
                done_count = existing["done_count"]
            self._conn.execute(
                """
                INSERT INTO devices (device_id, host, online, last_seen_utc, rssi, done_count, last_status_json)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(device_id) DO UPDATE SET
                    host = excluded.host,
                    online = excluded.online,
                    last_seen_utc = excluded.last_seen_utc,
                    rssi = excluded.rssi,
                    done_count = excluded.done_count,
                    last_status_json = excluded.last_status_json
                """,
                (device_id, host, 1 if online else 0, last_seen, rssi, done_count, status_json),
            )
            self._conn.commit()

    def list_devices(self):
        with self._lock:
            rows = self._conn.execute(
                "SELECT device_id, host, online, last_seen_utc, rssi, done_count, last_status_json FROM devices ORDER BY device_id"
            ).fetchall()
        out = []
        for r in rows:
            status = None
            if r["last_status_json"]:
                try:
                    status = json.loads(r["last_status_json"])
                except json.JSONDecodeError:
                    status = None
            out.append(
                {
                    "device_id": r["device_id"],
                    "host": r["host"],
                    "online": bool(r["online"]),
                    "last_seen_utc": r["last_seen_utc"],
                    "rssi": r["rssi"],
                    "done_count": r["done_count"],
                    "status": status,
                }
            )
        return out

    def get_device(self, device_id):
        for dev in self.list_devices():
            if dev["device_id"] == device_id:
                return dev
        return None

    def record_event(self, payload, source="webhook", local_date=None):
        now = utc_now_iso()
        day = local_date or local_today_str()
        device_id = str(payload.get("device") or "xiao-pomodoro")
        event_name = str(payload.get("event") or "UNKNOWN")
        mode = payload.get("mode")
        running = payload.get("running")
        remaining = payload.get("remaining")
        done = payload.get("done")
        rssi = payload.get("rssi")
        device_time = payload.get("time")

        with self._lock:
            cur = self._conn.execute(
                """
                INSERT INTO events (
                    received_utc, local_date, device_id, event, mode,
                    running, remaining, done, rssi, device_time, source, payload_json
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    now,
                    day,
                    device_id,
                    event_name,
                    mode,
                    None if running is None else (1 if running else 0),
                    remaining,
                    done,
                    rssi,
                    device_time,
                    source,
                    json.dumps(payload, ensure_ascii=False),
                ),
            )
            self._conn.commit()
            return {
                "id": cur.lastrowid,
                "received_utc": now,
                "local_date": day,
                "device_id": device_id,
                "event": event_name,
                "source": source,
                "payload": payload,
            }

    def recent_events(self, limit=40):
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT id, received_utc, local_date, device_id, event, mode,
                       running, remaining, done, rssi, device_time, source, payload_json
                FROM events ORDER BY id DESC LIMIT ?
                """,
                (max(1, min(int(limit), 200)),),
            ).fetchall()
        out = []
        for r in rows:
            out.append(
                {
                    "id": r["id"],
                    "received_utc": r["received_utc"],
                    "local_date": r["local_date"],
                    "device_id": r["device_id"],
                    "event": r["event"],
                    "mode": r["mode"],
                    "running": None if r["running"] is None else bool(r["running"]),
                    "remaining": r["remaining"],
                    "done": r["done"],
                    "rssi": r["rssi"],
                    "device_time": r["device_time"],
                    "source": r["source"],
                }
            )
        return out

    def record_command(self, device_id, action, text, ok, applied, http_status, reason, source="gateway"):
        now = utc_now_iso()
        with self._lock:
            cur = self._conn.execute(
                """
                INSERT INTO commands (
                    created_utc, device_id, action, text, ok, applied, http_status, reason, source
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    now,
                    device_id,
                    action,
                    text or "",
                    1 if ok else 0,
                    1 if applied else 0,
                    int(http_status),
                    reason or "",
                    source,
                ),
            )
            self._conn.commit()
            return cur.lastrowid

    def recent_commands(self, limit=25):
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT id, created_utc, device_id, action, text, ok, applied,
                       http_status, reason, source
                FROM commands ORDER BY id DESC LIMIT ?
                """,
                (max(1, min(int(limit), 100)),),
            ).fetchall()
        return [
            {
                "id": r["id"],
                "created_utc": r["created_utc"],
                "device_id": r["device_id"],
                "action": r["action"],
                "text": r["text"],
                "ok": bool(r["ok"]),
                "applied": bool(r["applied"]),
                "http_status": r["http_status"],
                "reason": r["reason"],
                "source": r["source"],
            }
            for r in rows
        ]

    def daily_focus_summary(self, days=7):
        days = max(1, min(int(days), 30))
        today = datetime.now(CST_TZ).date()
        date_list = [(today - timedelta(days=i)).strftime("%Y-%m-%d") for i in range(days - 1, -1, -1)]
        start_date = date_list[0]

        with self._lock:
            rows = self._conn.execute(
                """
                SELECT local_date, event, COUNT(*) AS cnt, MAX(done) AS max_done
                FROM events
                WHERE local_date >= ?
                GROUP BY local_date, event
                """,
                (start_date,),
            ).fetchall()

        buckets = {
            d: {
                "date": d,
                "focus_completed": 0,
                "focus_started": 0,
                "break_completed": 0,
                "companion_events": 0,
                "total_events": 0,
                "max_done": 0,
            }
            for d in date_list
        }
        for r in rows:
            b = buckets.get(r["local_date"])
            if b is None:
                continue
            cnt = int(r["cnt"])
            ev = r["event"]
            b["total_events"] += cnt
            if r["max_done"] is not None and int(r["max_done"]) > b["max_done"]:
                b["max_done"] = int(r["max_done"])
            if ev == "FOCUS_COMPLETED":
                b["focus_completed"] += cnt
            elif ev == "FOCUS_STARTED":
                b["focus_started"] += cnt
            elif ev == "BREAK_COMPLETED":
                b["break_completed"] += cnt
            elif ev.startswith("COMPANION_"):
                b["companion_events"] += cnt

        return [buckets[d] for d in date_list]

    def get_setting(self, key, default=None):
        with self._lock:
            row = self._conn.execute(
                "SELECT value_json FROM settings WHERE key = ?",
                (str(key),),
            ).fetchone()
        if row is None:
            return default
        try:
            return json.loads(row["value_json"])
        except json.JSONDecodeError:
            return default

    def set_setting(self, key, value_obj):
        raw = json.dumps(value_obj, ensure_ascii=False)
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO settings (key, value_json) VALUES (?, ?)
                ON CONFLICT(key) DO UPDATE SET value_json = excluded.value_json
                """,
                (str(key), raw),
            )
            self._conn.commit()

    def events_since_days(self, days=30, limit=5000):
        days = max(1, min(int(days), 365))
        start_date = (datetime.now(CST_TZ).date() - timedelta(days=days - 1)).strftime("%Y-%m-%d")
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT id, received_utc, local_date, device_id, event, mode,
                       running, remaining, done, rssi, device_time, source
                FROM events
                WHERE local_date >= ?
                ORDER BY id DESC
                LIMIT ?
                """,
                (start_date, max(1, min(int(limit), 10000))),
            ).fetchall()
        return [
            {
                "id": r["id"],
                "received_utc": r["received_utc"],
                "local_date": r["local_date"],
                "device_id": r["device_id"],
                "event": r["event"],
                "mode": r["mode"],
                "running": None if r["running"] is None else bool(r["running"]),
                "remaining": r["remaining"],
                "done": r["done"],
                "rssi": r["rssi"],
                "device_time": r["device_time"],
                "source": r["source"],
            }
            for r in rows
        ]

    def export_events_csv(self, days=30):
        rows = self.events_since_days(days=days)
        buf = io.StringIO()
        buf.write("\ufeff")  # UTF-8 BOM for clean Excel opening on Windows
        writer = csv.writer(buf, lineterminator="\n")
        writer.writerow(
            [
                "id",
                "received_utc",
                "local_date",
                "device_id",
                "event",
                "mode",
                "running",
                "remaining",
                "done",
                "rssi",
                "device_time",
                "source",
            ]
        )
        for r in rows:
            writer.writerow(
                [
                    r["id"],
                    r["received_utc"],
                    r["local_date"],
                    r["device_id"],
                    r["event"],
                    "" if r["mode"] is None else r["mode"],
                    "" if r["running"] is None else ("true" if r["running"] else "false"),
                    "" if r["remaining"] is None else r["remaining"],
                    "" if r["done"] is None else r["done"],
                    "" if r["rssi"] is None else r["rssi"],
                    "" if r["device_time"] is None else r["device_time"],
                    r["source"],
                ]
            )
        return buf.getvalue()

    def export_summary_csv(self, days=30):
        summary = self.daily_focus_summary(days=days)
        buf = io.StringIO()
        buf.write("\ufeff")
        writer = csv.writer(buf, lineterminator="\n")
        writer.writerow(
            [
                "date",
                "focus_completed",
                "focus_started",
                "break_completed",
                "companion_events",
                "total_events",
                "max_done",
            ]
        )
        for d in summary:
            writer.writerow(
                [
                    d["date"],
                    d["focus_completed"],
                    d["focus_started"],
                    d["break_completed"],
                    d["companion_events"],
                    d["total_events"],
                    d["max_done"],
                ]
            )
        return buf.getvalue()
