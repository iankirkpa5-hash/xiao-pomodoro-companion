import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import webhook_receiver
import wifi_diag


class WebhookReceiverTests(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.log_path = Path(self.tmpdir.name) / "events.jsonl"
        self.server, self.store = webhook_receiver.create_server(
            "127.0.0.1", 0, log_path=self.log_path, quiet=True
        )
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)
        self.tmpdir.cleanup()

    def _post(self, path, raw_bytes):
        req = Request(
            f"http://127.0.0.1:{self.port}{path}",
            data=raw_bytes,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urlopen(req, timeout=2.0) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))

    def test_valid_event_post_and_jsonl_log(self):
        payload = {
            "device": "xiao-pomodoro",
            "event": "FOCUS_COMPLETED",
            "mode": "Break",
            "running": False,
            "remaining": 300,
            "done": 3,
            "rssi": -23,
            "uptime_ms": 1520000,
            "time": "2026-12-11T22:55:00+08:00",
        }
        status, body = self._post("/events", json.dumps(payload).encode("utf-8"))
        self.assertEqual(status, 200)
        self.assertEqual(body, {"ok": True, "event": "FOCUS_COMPLETED"})

        with urlopen(f"http://127.0.0.1:{self.port}/health", timeout=2.0) as resp:
            health = json.loads(resp.read().decode("utf-8"))
        self.assertEqual(health, {"ok": True, "events": 1})

        with urlopen(f"http://127.0.0.1:{self.port}/events", timeout=2.0) as resp:
            listed = json.loads(resp.read().decode("utf-8"))
        self.assertEqual(len(listed["events"]), 1)
        self.assertEqual(listed["events"][0]["payload"]["done"], 3)

        lines = self.log_path.read_text(encoding="utf-8").strip().splitlines()
        self.assertEqual(len(lines), 1)
        saved = json.loads(lines[0])
        self.assertEqual(saved["payload"]["event"], "FOCUS_COMPLETED")

    def test_malformed_and_missing_event_rejected(self):
        for bad in (b"not-json", b'{"device":"xiao-pomodoro"}'):
            with self.assertRaises(HTTPError) as ctx:
                self._post("/events", bad)
            self.assertEqual(ctx.exception.code, 400)
        self.assertEqual(len(self.store.snapshot()), 0)

    def test_parse_webhook_status_and_result_lines(self):
        parsed = wifi_diag.parse_webhook_status_line(
            "WEBHOOK STATUS enabled=yes target=http://10.123.62.42:8787/events "
            "sent=2 fail=1 dropped=0 offline_skip=1 last_code=200 last_rtt_ms=145 "
            "last_event=FOCUS_COMPLETED"
        )
        self.assertIsNotNone(parsed)
        self.assertTrue(parsed["enabled"])
        self.assertEqual(parsed["sent"], 2)
        self.assertEqual(parsed["last_code"], 200)
        self.assertEqual(parsed["last_event"], "FOCUS_COMPLETED")

        sent = wifi_diag.parse_webhook_delivery_line(
            "WEBHOOK SENT event=WEBHOOK_TEST code=200 rtt_ms=192"
        )
        self.assertEqual(
            sent,
            {"ok": True, "event": "WEBHOOK_TEST", "code": 200, "rtt_ms": 192},
        )
        fail = wifi_diag.parse_webhook_delivery_line(
            "WEBHOOK FAIL event=WEBHOOK_TEST code=-1 rtt_ms=2501"
        )
        self.assertEqual(
            fail,
            {"ok": False, "event": "WEBHOOK_TEST", "code": -1, "rtt_ms": 2501},
        )


if __name__ == "__main__":
    unittest.main()
