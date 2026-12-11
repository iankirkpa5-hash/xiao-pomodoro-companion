#!/usr/bin/env python3
"""Lightweight local HTTP webhook receiver for XIAO Pomodoro v2.1 events."""
import argparse
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import threading

MAX_BODY_BYTES = 4096
MAX_RECENT_EVENTS = 100


class EventStore:
    def __init__(self, log_path=None):
        self.log_path = Path(log_path) if log_path else None
        self.events = []
        self._lock = threading.Lock()

    def record(self, payload, remote_ip, path):
        entry = {
            "received_utc": datetime.now(timezone.utc).isoformat(),
            "remote_ip": remote_ip,
            "path": path,
            "payload": payload,
        }
        with self._lock:
            self.events.append(entry)
            if len(self.events) > MAX_RECENT_EVENTS:
                self.events = self.events[-MAX_RECENT_EVENTS:]
            if self.log_path is not None:
                self.log_path.parent.mkdir(parents=True, exist_ok=True)
                with self.log_path.open("a", encoding="utf-8") as fh:
                    fh.write(json.dumps(entry, ensure_ascii=False) + "\n")
        return entry

    def snapshot(self):
        with self._lock:
            return list(self.events)


def make_handler(store, quiet=False):
    class WebhookHandler(BaseHTTPRequestHandler):
        def _send_json(self, code, obj):
            raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def log_message(self, fmt, *args):
            if not quiet:
                super().log_message(fmt, *args)

        def do_GET(self):
            if self.path == "/health":
                self._send_json(200, {"ok": True, "events": len(store.snapshot())})
                return
            if self.path == "/events":
                self._send_json(200, {"ok": True, "events": store.snapshot()})
                return
            self._send_json(404, {"ok": False, "error": "not_found"})

        def do_POST(self):
            try:
                content_len = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self._send_json(400, {"ok": False, "error": "invalid_content_length"})
                return
            if content_len <= 0 or content_len > MAX_BODY_BYTES:
                self._send_json(400, {"ok": False, "error": "invalid_body_size"})
                return

            raw = self.rfile.read(content_len)
            try:
                payload = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                self._send_json(400, {"ok": False, "error": "invalid_json"})
                return

            if not isinstance(payload, dict) or not isinstance(payload.get("event"), str):
                self._send_json(400, {"ok": False, "error": "missing_event_field"})
                return

            remote_ip = self.client_address[0] if self.client_address else "unknown"
            entry = store.record(payload, remote_ip, self.path)
            if not quiet:
                print(
                    f"[{entry['received_utc']}] {payload.get('event')} | "
                    f"device={payload.get('device')} mode={payload.get('mode')} "
                    f"running={payload.get('running')} rem={payload.get('remaining')}s "
                    f"done={payload.get('done')} rssi={payload.get('rssi')}dBm "
                    f"time={payload.get('time')}",
                    flush=True,
                )
            self._send_json(200, {"ok": True, "event": payload["event"]})

    return WebhookHandler


def create_server(host, port, log_path=None, quiet=False):
    store = EventStore(log_path=log_path)
    server = ThreadingHTTPServer((host, port), make_handler(store, quiet=quiet))
    return server, store


def main(argv=None):
    parser = argparse.ArgumentParser(description="Local XIAO Pomodoro webhook receiver")
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=8787, help="Port (default: 8787)")
    parser.add_argument("--log", default=None, help="Optional JSONL output file path")
    args = parser.parse_args(argv)

    server, _ = create_server(args.host, args.port, log_path=args.log, quiet=False)
    print(f"Listening on http://{args.host}:{args.port}/events (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
