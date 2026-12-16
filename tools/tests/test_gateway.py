import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from urllib.error import HTTPError
from urllib.request import ProxyHandler, Request, build_opener

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from gateway import companion_hook
from gateway.db import GatewayDB, local_today_str
from gateway.device_client import (
    ALLOWED_ACTIONS,
    format_companion_message,
    format_companion_payload,
    sanitize_ascii_message,
    validate_command,
)
from gateway.nl_adapter import format_status_reply, parse_natural_command
from gateway.server import create_gateway_server


class FakeXiaoClient:
    """In-memory mock of XiaoDeviceClient for deterministic HTTP tests."""

    def __init__(self, online=True):
        self.online = online
        self.commands = []
        self.status_payload = {
            "device": "xiao-pomodoro",
            "mode": "Focus",
            "running": False,
            "remaining": 1500,
            "done": 4,
            "wifi": {"connected": True, "rssi": -41, "ip": "192.168.1.6"},
        }

    def fetch_status(self, host):
        if not self.online:
            return False, None, "offline"
        return True, dict(self.status_payload), "ok"

    def send_command(self, host, action, text=None):
        self.commands.append({"host": host, "action": action, "text": text})
        if not self.online:
            return {"ok": False, "applied": False, "http_status": 502, "reason": "offline"}
        if action == "START":
            self.status_payload["running"] = True
        return {"ok": True, "applied": True, "http_status": 200, "reason": "applied"}

    def proxy_request(self, host, method, path, body=None, timeout_s=None, extra_header_names=()):
        self.commands.append({"host": host, "method": method, "path": path, "body": body})
        if path.startswith("/api/camera/snapshot"):
            return (
                200,
                "image/jpeg",
                b"\xff\xd8\xff\xe0FAKEJPEG\xff\xd9",
                {"X-Camera-Width": "320", "X-Camera-Height": "240", "X-Camera-Temp-C": "45.2"},
            )
        if path == "/api/wifi/scan" and method == "GET":
            return (
                200,
                "application/json",
                json.dumps({"scanning": False, "seq": 2, "aps": [{"s": "Home24", "r": -42, "c": 6, "o": False}]}).encode("utf-8"),
                {},
            )
        if path == "/api/webhook/set":
            return 200, "application/json", json.dumps({"ok": True, "enabled": True, "target": body["url"]}).encode("utf-8"), {}
        if path == "/api/webhook/test":
            return 200, "application/json", json.dumps({"ok": True, "queued": True}).encode("utf-8"), {}
        return 200, "application/json", json.dumps({"ok": True, "path": path}).encode("utf-8"), {}

    def open_camera_stream(self, host, size="QVGA", timeout_s=8.0):
        class _FakeStream(io.BytesIO):
            headers = {"Content-Type": "multipart/x-mixed-replace; boundary=xiaoframe"}

        return _FakeStream(b"--xiaoframe\r\nContent-Type: image/jpeg\r\n\r\n\xff\xd8\xff\xd9\r\n")


class DeviceClientUnitTests(unittest.TestCase):
    def test_validate_allowlisted_commands(self):
        for act in ALLOWED_ACTIONS:
            if act == "SHOW_MESSAGE":
                ok, reason, clean = validate_command(act, "  Hello   XIAO!  ")
                self.assertTrue(ok)
                self.assertEqual(reason, "")
                self.assertEqual(clean, "Hello XIAO!")
            elif act == "SET_COMPANION":
                ok, reason, clean = validate_command(act, "thinking|Review API")
                self.assertTrue(ok)
                self.assertEqual(reason, "")
                self.assertEqual(clean, "thinking|Review API")
            else:
                ok, reason, clean = validate_command(act)
                self.assertTrue(ok)
                self.assertEqual(reason, "")
                self.assertEqual(clean, "")

    def test_format_companion_payload(self):
        self.assertEqual(format_companion_payload("thinking", "Build | FW"), "thinking|Build FW")
        self.assertEqual(format_companion_payload("idle", "ignored"), "idle")
        self.assertIsNone(format_companion_payload("bogus", "x"))
        self.assertLessEqual(len(format_companion_payload("working", "X" * 80)), 48)

    def test_validate_rejects_unknown_and_empty_message(self):
        ok, reason, _ = validate_command("REBOOT_NOW")
        self.assertFalse(ok)
        self.assertEqual(reason, "unknown_action")

        ok2, reason2, _ = validate_command("SHOW_MESSAGE", "   ")
        self.assertFalse(ok2)
        self.assertEqual(reason2, "invalid_message")

        ok3, reason3, _ = validate_command("SHOW_MESSAGE", "中文測試")
        self.assertFalse(ok3)
        self.assertEqual(reason3, "invalid_message")

    def test_format_companion_message(self):
        self.assertEqual(format_companion_message("thinking"), "AI: Thinking...")
        self.assertEqual(format_companion_message("working", "Build FW"), "Work: Build FW")
        self.assertEqual(format_companion_message("done", "UnitTests 2s"), "Done: UnitTests 2s")
        self.assertEqual(format_companion_message("error", "Tests rc=1"), "Error: Tests rc=1")
        self.assertIsNone(format_companion_message("sleeping", "nope"))

        long_msg = format_companion_message("working", "A" * 60)
        self.assertLessEqual(len(long_msg), 32)
        self.assertEqual(sanitize_ascii_message("Hi\t\nThere"), "Hi There")


class GatewayDBUnitTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.db = GatewayDB(Path(self._tmp.name) / "test.db")

    def tearDown(self):
        self.db.close()
        self._tmp.cleanup()

    def test_device_upsert_preserves_last_status_when_offline(self):
        status = {"done": 3, "wifi": {"rssi": -42}}
        self.db.upsert_device("xiao-pomodoro", "192.168.1.6", online=True, status_obj=status)
        dev = self.db.get_device("xiao-pomodoro")
        self.assertTrue(dev["online"])
        self.assertEqual(dev["rssi"], -42)
        self.assertEqual(dev["done_count"], 3)
        last_seen = dev["last_seen_utc"]
        self.assertIsNotNone(last_seen)

        self.db.upsert_device("xiao-pomodoro", "192.168.1.6", online=False, status_obj=None)
        dev2 = self.db.get_device("xiao-pomodoro")
        self.assertFalse(dev2["online"])
        self.assertEqual(dev2["last_seen_utc"], last_seen)
        self.assertEqual(dev2["rssi"], -42)

    def test_events_commands_and_daily_summary(self):
        today = local_today_str()
        self.db.record_event({"device": "xiao-pomodoro", "event": "FOCUS_STARTED", "done": 1}, local_date=today)
        self.db.record_event({"device": "xiao-pomodoro", "event": "FOCUS_COMPLETED", "done": 2}, local_date=today)
        self.db.record_event({"device": "xiao-pomodoro", "event": "FOCUS_COMPLETED", "done": 3}, local_date=today)
        self.db.record_event({"device": "xiao-pomodoro", "event": "COMPANION_DONE"}, source="companion", local_date=today)

        summary = self.db.daily_focus_summary(days=7)
        self.assertEqual(len(summary), 7)
        today_bucket = summary[-1]
        self.assertEqual(today_bucket["date"], today)
        self.assertEqual(today_bucket["focus_started"], 1)
        self.assertEqual(today_bucket["focus_completed"], 2)
        self.assertEqual(today_bucket["companion_events"], 1)
        self.assertEqual(today_bucket["max_done"], 3)

        cmd_id = self.db.record_command("xiao-pomodoro", "START", "", True, True, 200, "applied", "test")
        self.assertGreater(cmd_id, 0)
        cmds = self.db.recent_commands(limit=5)
        self.assertEqual(len(cmds), 1)
        self.assertEqual(cmds[0]["action"], "START")


class GatewayServerIntegrationTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.client = FakeXiaoClient(online=True)
        self.server, self.runtime = create_gateway_server(
            host="127.0.0.1",
            port=0,
            db_path=Path(self._tmp.name) / "gw.db",
            device_host="192.168.1.6",
            poll_interval_s=0,
            client=self.client,
            quiet=True,
        )
        self.port = self.server.server_address[1]
        self.base_url = f"http://127.0.0.1:{self.port}"
        self.opener = build_opener(ProxyHandler({}))
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self._thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.runtime.db.close()
        self._tmp.cleanup()

    def _get(self, path):
        with self.opener.open(self.base_url + path, timeout=3.0) as resp:
            return resp.status, resp.read().decode("utf-8")

    def _post(self, path, payload=None):
        raw = json.dumps(payload).encode("utf-8") if payload is not None else b""
        req = Request(
            self.base_url + path,
            data=raw,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        try:
            with self.opener.open(req, timeout=3.0) as resp:
                return resp.status, json.loads(resp.read().decode("utf-8"))
        except HTTPError as he:
            return he.code, json.loads(he.read().decode("utf-8"))

    def test_dashboard_health_and_poll(self):
        code, html = self._get("/")
        self.assertEqual(code, 200)
        self.assertIn("XIAO Pomodoro", html)

        code, body = self._get("/api/health")
        self.assertEqual(code, 200)
        health = json.loads(body)
        self.assertTrue(health["ok"])
        self.assertEqual(health["devices"], 1)

        pcode, pres = self._post("/api/poll")
        self.assertEqual(pcode, 200)
        self.assertTrue(pres["results"][0]["online"])

    def test_events_ingestion_and_validation(self):
        code, res = self._post(
            "/api/events",
            {"device": "xiao-pomodoro", "event": "FOCUS_COMPLETED", "mode": "Focus", "done": 5},
        )
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])

        code_bad, res_bad = self._post("/api/events", {"mode": "Focus"})
        self.assertEqual(code_bad, 400)
        self.assertEqual(res_bad["reason"], "missing_event")

    def test_command_dispatch_and_allowlist(self):
        code, res = self._post("/api/command", {"action": "START"})
        self.assertEqual(code, 200)
        self.assertTrue(res["applied"])
        self.assertEqual(self.client.commands[-1]["action"], "START")

        code_bad, res_bad = self._post("/api/command", {"action": "FORMAT_FLASH"})
        self.assertEqual(code_bad, 400)
        self.assertEqual(res_bad["reason"], "unknown_action")

        code_404, res_404 = self._post("/api/command", {"device_id": "missing", "action": "START"})
        self.assertEqual(code_404, 404)
        self.assertEqual(res_404["reason"], "device_not_found")

    def test_companion_state_and_hook_wrapper(self):
        code, res = self._post(
            "/api/companion/state",
            {"state": "thinking", "task": "Inspecting API", "push": True},
        )
        self.assertEqual(code, 200)
        self.assertEqual(res["companion"]["message"], "Think: Inspecting API")
        self.assertEqual(self.client.commands[-1]["action"], "SET_COMPANION")
        self.assertEqual(self.client.commands[-1]["text"], "thinking|Inspecting API")

        # Wrap a succeeding command -> working + done
        self.client.commands.clear()
        rc_ok = companion_hook.run_wrapped_command(
            self.base_url,
            [sys.executable, "-c", "import sys; sys.exit(0)"],
            label="PyCheck",
            stderr=io.StringIO(),
        )
        self.assertEqual(rc_ok, 0)
        self.assertEqual(len(self.client.commands), 2)
        self.assertEqual(self.client.commands[0]["action"], "SET_COMPANION")
        self.assertEqual(self.client.commands[0]["text"], "working|PyCheck")
        self.assertTrue(self.client.commands[1]["text"].startswith("done|PyCheck"))

        # Wrap a failing command -> working + error, preserves exit code 3
        self.client.commands.clear()
        rc_fail = companion_hook.run_wrapped_command(
            self.base_url,
            [sys.executable, "-c", "import sys; sys.exit(3)"],
            label="PyFail",
            stderr=io.StringIO(),
        )
        self.assertEqual(rc_fail, 3)
        self.assertEqual(len(self.client.commands), 2)
        self.assertEqual(self.client.commands[1]["text"], "error|PyFail rc=3")

        # Overview reflects events and commands
        ocode, obody = self._get("/api/overview")
        self.assertEqual(ocode, 200)
        ov = json.loads(obody)
        self.assertTrue(ov["ok"])
        self.assertGreaterEqual(len(ov["recent_events"]), 5)
        self.assertGreaterEqual(len(ov["recent_commands"]), 5)

    def test_companion_hook_survives_offline_gateway(self):
        err_buf = io.StringIO()
        rc = companion_hook.run_wrapped_command(
            "http://127.0.0.1:1",
            [sys.executable, "-c", "import sys; sys.exit(0)"],
            label="OfflineSafe",
            timeout_s=0.3,
            stderr=err_buf,
        )
        self.assertEqual(rc, 0)
        self.assertIn("warn", err_buf.getvalue())

    def test_camera_and_wifi_proxy_endpoints(self):
        with self.opener.open(self.base_url + "/api/camera/snapshot?size=QVGA", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            self.assertEqual(resp.headers.get("Content-Type"), "image/jpeg")
            self.assertEqual(resp.headers.get("X-Camera-Width"), "320")
            self.assertTrue(resp.read().startswith(b"\xff\xd8"))

        with self.opener.open(self.base_url + "/api/camera/stream?size=QVGA", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            self.assertIn("multipart/x-mixed-replace", resp.headers.get("Content-Type", ""))
            self.assertIn(b"--xiaoframe", resp.read())

        with self.opener.open(self.base_url + "/api/camera/live-grab", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            self.assertEqual(resp.headers.get("Content-Type"), "image/jpeg")
            self.assertEqual(resp.read(), b"\xff\xd8\xff\xd9")

        code, res = self._post("/api/camera/stream/stop")
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])

        code, res = self._post("/api/wifi/scan")
        self.assertEqual(code, 200)
        code_g, raw_g = self._get("/api/wifi/scan")
        self.assertEqual(code_g, 200)
        self.assertEqual(json.loads(raw_g)["aps"][0]["s"], "Home24")

        code_c, res_c = self._post("/api/wifi/connect", {"ssid": "Home24", "password": "password123"})
        self.assertEqual(code_c, 200)
        self.assertTrue(res_c["ok"])

        code_n, res_n = self._post("/api/wifi/netcheck")
        self.assertEqual(code_n, 200)
        self.assertTrue(res_n["ok"])

        code_wh, res_wh = self._post("/api/webhook/sync")
        self.assertEqual(code_wh, 200)
        self.assertTrue(res_wh["ok"])
        self.assertTrue(res_wh["test_queued"])
        self.assertIn("/api/events", res_wh["url"])

    def test_natural_language_adapter_and_http_api(self):
        # Compound Chinese command: set 45m + START
        self.client.commands.clear()
        code, res = self._post("/api/nl/execute", {"text": "開始 45 分鐘專注", "source": "voice"})
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])
        self.assertEqual(res["intent"], "focus_45_start")
        self.assertEqual([c["action"] for c in self.client.commands], ["SET_FOCUS_45", "START"])

        # Brightness
        self.client.commands.clear()
        code_b, res_b = self._post("/api/nl/execute", {"text": "調亮螢幕"})
        self.assertEqual(code_b, 200)
        self.assertEqual(self.client.commands[-1]["action"], "SET_BRIGHTNESS_100")

        # Companion state via NL
        self.client.commands.clear()
        code_c, res_c = self._post("/api/nl/execute", {"text": "思考中 Build v4"})
        self.assertEqual(code_c, 200)
        self.assertEqual(self.client.commands[-1]["action"], "SET_COMPANION")
        self.assertEqual(self.client.commands[-1]["text"], "thinking|Build v4")

        # Camera UI action hint (no device command emitted)
        self.client.commands.clear()
        code_cam, res_cam = self._post("/api/nl/execute", {"text": "拍一張照片"})
        self.assertEqual(code_cam, 200)
        self.assertEqual(res_cam["ui_action"], "take_photo")
        self.assertEqual(len(self.client.commands), 0)

        # Live status query returns spoken zh-Hant summary
        code_st, res_st = self._post("/api/nl/execute", {"text": "現在還剩多久"})
        self.assertEqual(code_st, 200)
        self.assertTrue(res_st["query_status"])
        self.assertIn("25 分", res_st["reply_zh"])
        self.assertIn("4 次", res_st["reply_zh"])

        # Unrecognized/unsafe text is rejected with 400 and never touches device
        self.client.commands.clear()
        code_bad, res_bad = self._post("/api/nl/execute", {"text": "format flash and delete everything"})
        self.assertEqual(code_bad, 400)
        self.assertFalse(res_bad["ok"])
        self.assertEqual(res_bad["reason"], "unrecognized_intent")
        self.assertEqual(len(self.client.commands), 0)

    def test_mdns_auto_discovery(self):
        # Test runtime.discover_device with deterministic fake resolver
        def fake_resolver(host, port, family, socktype):
            return [(family, socktype, 0, "", ("192.168.1.99", port))]

        code, res = self.runtime.discover_device("xiao-pomodoro.local", resolver=fake_resolver)
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])
        self.assertEqual(res["method"], "mdns")
        self.assertEqual(res["ip"], "192.168.1.99")
        self.assertEqual(self.runtime.get_default_host(), "192.168.1.99")

        # HTTP endpoint works (falls back to cached_host if OS mDNS doesn't resolve)
        hcode, hres = self._post("/api/discover")
        self.assertEqual(hcode, 200)
        self.assertTrue(hres["ok"])


class NaturalLanguageUnitTests(unittest.TestCase):
    def test_english_and_message_intents(self):
        p1 = parse_natural_command("start 25 min focus")
        self.assertTrue(p1["ok"])
        self.assertEqual([c["action"] for c in p1["commands"]], ["SET_FOCUS_25", "START"])

        p2 = parse_natural_command("show Take a break!")
        self.assertTrue(p2["ok"])
        self.assertEqual(p2["commands"][0]["action"], "SHOW_MESSAGE")
        self.assertEqual(p2["commands"][0]["text"], "Take a break!")

        p3 = parse_natural_command("顯示 純中文不支援")
        self.assertFalse(p3["ok"])
        self.assertEqual(p3["reason"], "invalid_message")

        zh, en = format_status_reply({"mode": "Break", "running": True, "remaining": 125, "done": 7})
        self.assertIn("休息模式", zh)
        self.assertIn("2 分 5 秒", zh)
        self.assertIn("Break mode", en)


if __name__ == "__main__":
    unittest.main()
