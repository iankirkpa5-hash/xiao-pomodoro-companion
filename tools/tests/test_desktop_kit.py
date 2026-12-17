import csv
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from urllib.request import ProxyHandler, Request, build_opener

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from gateway import agent_hooks
from gateway.server import create_gateway_server


class FakeXiaoClient:
    def __init__(self):
        self.commands = []

    def fetch_status(self, host):
        return True, {"device": "xiao-pomodoro", "mode": "Focus", "running": False, "remaining": 1500, "done": 4}, "ok"

    def send_command(self, host, action, text=None):
        self.commands.append({"action": action, "text": text})
        return {"ok": True, "applied": True, "http_status": 200, "reason": "applied"}


class AgentHooksUnitTests(unittest.TestCase):
    def test_map_claude_hook_events(self):
        self.assertEqual(agent_hooks.map_hook_payload({"hook_event_name": "UserPromptSubmit"}), ("thinking", "AI Prompt"))
        self.assertEqual(
            agent_hooks.map_hook_payload({"hook_event_name": "PreToolUse", "tool_name": "Bash"}),
            ("working", "Bash"),
        )
        self.assertEqual(
            agent_hooks.map_hook_payload({"hook_event_name": "PostToolUseFailure", "tool_name": "Edit"}),
            ("error", "Edit err"),
        )
        self.assertEqual(agent_hooks.map_hook_payload({"hook_event_name": "Stop"}), ("done", "AI Ready!"))
        self.assertEqual(agent_hooks.map_hook_payload({"state": "idle"}), ("idle", ""))
        self.assertEqual(agent_hooks.map_hook_payload({"hook_event_name": "UnknownEvent"}), (None, ""))

    def test_claude_settings_snippet_structure(self):
        cfg = agent_hooks.build_claude_settings_snippet("python", "gateway/agent_hooks.py")
        self.assertIn("hooks", cfg)
        for key in ("UserPromptSubmit", "PreToolUse", "PostToolUseFailure", "Stop", "Notification"):
            self.assertIn(key, cfg["hooks"])


class DesktopKitIntegrationTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.client = FakeXiaoClient()
        self.server, self.runtime = create_gateway_server(
            host="127.0.0.1",
            port=0,
            db_path=Path(self._tmp.name) / "desktop.db",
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
        self.runtime.mqtt.stop()
        self.server.shutdown()
        self.server.server_close()
        self.runtime.db.close()
        self._tmp.cleanup()

    def test_csv_and_json_exports(self):
        # Seed events via webhook endpoint
        for ev in ("FOCUS_STARTED", "FOCUS_COMPLETED"):
            req = Request(
                self.base_url + "/api/events",
                data=json.dumps({"device": "xiao-pomodoro", "event": ev, "mode": "Focus", "done": 7}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with self.opener.open(req, timeout=3.0) as resp:
                self.assertEqual(resp.status, 200)

        # Events CSV (UTF-8 BOM + valid CSV rows)
        with self.opener.open(self.base_url + "/api/export/events.csv?days=30", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            self.assertIn("attachment; filename=", resp.headers.get("Content-Disposition", ""))
            raw = resp.read().decode("utf-8")
            self.assertTrue(raw.startswith("\ufeff"))
            rows = list(csv.reader(io.StringIO(raw.lstrip("\ufeff"))))
            self.assertEqual(rows[0][0], "id")
            self.assertGreaterEqual(len(rows), 3)

        # Daily Summary CSV
        with self.opener.open(self.base_url + "/api/export/summary.csv?days=7", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            raw = resp.read().decode("utf-8").lstrip("\ufeff")
            rows = list(csv.reader(io.StringIO(raw)))
            self.assertEqual(rows[0], ["date", "focus_completed", "focus_started", "break_completed", "companion_events", "total_events", "max_done"])
            self.assertEqual(len(rows), 8)  # header + 7 days

        # JSON Report backup
        with self.opener.open(self.base_url + "/api/export/report.json?days=7", timeout=3.0) as resp:
            self.assertEqual(resp.status, 200)
            rep = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(rep["days"], 7)
            self.assertGreaterEqual(len(rep["events"]), 2)
            self.assertEqual(len(rep["daily_summary"]), 7)

    def test_agent_hook_cli_piped_and_offline_safe(self):
        fake_stdin = io.StringIO(json.dumps({"hook_event_name": "PreToolUse", "tool_name": "Bash"}))
        rc = agent_hooks.main(["--gateway", self.base_url], stdin_stream=fake_stdin)
        self.assertEqual(rc, 0)
        self.assertEqual(self.client.commands[-1]["action"], "SET_COMPANION")
        self.assertEqual(self.client.commands[-1]["text"], "working|Bash")

        # Offline gateway must STILL return 0 so coding agents are never blocked
        rc_off = agent_hooks.main(
            ["--gateway", "http://127.0.0.1:1", "--event", "Stop", "--timeout", "0.2"],
            stdin_stream=io.StringIO(""),
        )
        self.assertEqual(rc_off, 0)


if __name__ == "__main__":
    unittest.main()
