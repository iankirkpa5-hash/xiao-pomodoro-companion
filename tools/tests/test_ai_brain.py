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

from gateway.ai_brain import (
    extract_json_object,
    is_local_or_lan_url,
    sanitize_ai_plan,
)
from gateway.server import create_gateway_server


class FakeHttpResponse:
    def __init__(self, status, obj):
        self.status = status
        self._raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")

    def read(self):
        return self._raw

    def __enter__(self):
        return self

    def __exit__(self, *args):
        return False


class FakeAiOpener:
    """Captures outgoing Gemini/OpenAI HTTP requests and returns deterministic responses."""

    def __init__(self):
        self.requests = []
        self.fail_next = False
        self.next_text = json.dumps(
            {
                "reply_zh": "好的，已調暗螢幕並開始 25 分鐘專注，加油！",
                "display_en": "Focus 25m Started!",
                "commands": [
                    {"action": "SET_BRIGHTNESS_30", "text": ""},
                    {"action": "FORMAT_FLASH", "text": ""},
                    {"action": "SET_FOCUS_25", "text": ""},
                    {"action": "START", "text": ""},
                ],
                "companion": {"state": "working", "task": "Focus 25m"},
                "ui_action": None,
            },
            ensure_ascii=False,
        )

    def open(self, req, timeout=10.0):
        body = json.loads(req.data.decode("utf-8")) if req.data else {}
        self.requests.append(
            {
                "url": req.full_url,
                "headers": dict(req.header_items()),
                "body": body,
            }
        )
        if self.fail_next:
            self.fail_next = False
            raise HTTPError(req.full_url, 500, "Server Error", {}, io.BytesIO(b'{"error":{"message":"quota_exceeded"}}'))

        # Detect vision request (contains image inline_data)
        parts = ((body.get("contents") or [{}])[0]).get("parts") or []
        is_vision = any(
            isinstance(p, dict) and isinstance(p.get("inline_data"), dict) and str(p["inline_data"].get("mime_type", "")).startswith("image/")
            for p in parts
        )
        out_text = "我看到一張乾淨的書桌，上面有一個咖啡杯與 XIAO 裝置。" if is_vision else self.next_text
        return FakeHttpResponse(
            200,
            {"candidates": [{"content": {"parts": [{"text": out_text}]}}]},
        )


class FakeXiaoClient:
    def __init__(self):
        self.commands = []
        self.audio_busy = False

    def fetch_status(self, host):
        return True, {
            "device": "xiao-pomodoro",
            "mode": "Focus",
            "running": False,
            "remaining": 1500,
            "done": 5,
            "focus_minutes": 25,
            "brightness": 60,
            "mic": "Quiet",
            "wifi": {"connected": True, "rssi": -40, "ip": "192.168.1.6"},
        }, "ok"

    def send_command(self, host, action, text=None):
        self.commands.append({"action": action, "text": text})
        return {"ok": True, "applied": True, "http_status": 200, "reason": "applied"}

    def proxy_request(self, host, method, path, body=None, timeout_s=None, extra_header_names=()):
        if path.startswith("/api/camera/snapshot"):
            return 200, "image/jpeg", b"\xff\xd8\xff\xe0FAKEVISION\xff\xd9", {"X-Camera-Width": "640", "X-Camera-Height": "480"}
        if path.startswith("/api/audio/record"):
            if self.audio_busy:
                return 409, "application/json", b'{"ok":false,"reason":"BUSY"}', {}
            fake_wav = b"RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00\x80\x3e\x00\x00\x00\x7d\x00\x00\x02\x00\x10\x00data\x00\x00\x00\x00"
            return 200, "audio/wav", fake_wav, {
                "X-Audio-Sample-Rate": "16000",
                "X-Audio-Duration-Ms": "3000",
                "X-Audio-Peak": "18500",
                "X-Audio-Raw-Peak": "2100",
            }
        return 200, "application/json", b'{"ok":true}', {}


class AiBrainUnitTests(unittest.TestCase):
    def test_proxy_routing_classification(self):
        self.assertTrue(is_local_or_lan_url("http://127.0.0.1:11434/v1"))
        self.assertTrue(is_local_or_lan_url("http://localhost:11434/v1"))
        self.assertTrue(is_local_or_lan_url("http://192.168.1.50:11434/v1"))
        self.assertFalse(is_local_or_lan_url("https://generativelanguage.googleapis.com/v1beta"))

    def test_extract_json_and_allowlist_sanitization(self):
        fenced = 'Sure!\n```json\n{"reply_zh":"你好","commands":[{"action":"START"},{"action":"DROP_DB"}]}\n```'
        obj = extract_json_object(fenced)
        self.assertIsNotNone(obj)
        plan = sanitize_ai_plan(obj)
        self.assertEqual(plan["reply_zh"], "你好")
        self.assertEqual(plan["commands"], [{"action": "START", "text": ""}])
        self.assertEqual(plan["rejected_actions"], ["DROP_DB"])


class GeminiGatewayIntegrationTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.xiao = FakeXiaoClient()
        self.ai_opener = FakeAiOpener()
        self.server, self.runtime = create_gateway_server(
            host="127.0.0.1",
            port=0,
            db_path=Path(self._tmp.name) / "ai.db",
            device_host="192.168.1.6",
            poll_interval_s=0,
            client=self.xiao,
            ai_opener=self.ai_opener,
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

    def _post(self, path, payload=None):
        raw = json.dumps(payload).encode("utf-8") if payload is not None else b""
        req = Request(
            self.base_url + path,
            data=raw,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        try:
            with self.opener.open(req, timeout=4.0) as resp:
                return resp.status, json.loads(resp.read().decode("utf-8"))
        except HTTPError as exc:
            return exc.code, json.loads(exc.read().decode("utf-8"))

    def test_gemini_config_chat_vision_and_offline_fallback(self):
        # 1. Configure Gemini API Key -> masked in response
        code, cfg = self._post(
            "/api/ai/config",
            {"enabled": True, "provider": "gemini", "model": "gemini-2.5-flash", "api_key": "AIzaSy-TEST-KEY"},
        )
        self.assertEqual(code, 200)
        self.assertTrue(cfg["ai"]["ready"])
        self.assertTrue(cfg["ai"]["has_api_key"])
        self.assertNotIn("api_key", cfg["ai"])

        # 2. Test connection sends header x-goog-api-key (never in URL)
        tcode, tres = self._post("/api/ai/test")
        self.assertEqual(tcode, 200)
        self.assertTrue(tres["ok"])
        last_req = self.ai_opener.requests[-1]
        self.assertNotIn("AIzaSy-TEST-KEY", last_req["url"])
        self.assertIn("generativelanguage.googleapis.com", last_req["url"])
        self.assertEqual(last_req["headers"].get("X-goog-api-key"), "AIzaSy-TEST-KEY")

        # 2b. Newer AI Studio key (prefix AQ.) also routes cleanly to generativelanguage.googleapis.com
        self._post("/api/ai/config", {"enabled": True, "provider": "gemini", "api_key": "AQ.TEST-STUDIO-KEY"})
        tcode2, tres2 = self._post("/api/ai/test")
        self.assertEqual(tcode2, 200)
        self.assertIn("generativelanguage.googleapis.com/v1beta/models/", self.ai_opener.requests[-1]["url"])
        self.assertEqual(self.ai_opener.requests[-1]["headers"].get("X-goog-api-key"), "AQ.TEST-STUDIO-KEY")
        # Restore AIza test key for remaining checks
        self._post("/api/ai/config", {"enabled": True, "provider": "gemini", "api_key": "AIzaSy-TEST-KEY"})

        # 3. Smart NL command via Gemini strips hallucinated FORMAT_FLASH and executes valid actions
        self.xiao.commands.clear()
        ncode, nres = self._post("/api/nl/execute", {"text": "我累了，調暗螢幕專注25分鐘"})
        self.assertEqual(ncode, 200)
        self.assertEqual(nres["engine"], "gemini")
        self.assertEqual(nres["rejected_actions"], ["FORMAT_FLASH"])
        sent_actions = [c["action"] for c in self.xiao.commands]
        self.assertIn("SET_COMPANION", sent_actions)
        self.assertIn("SET_BRIGHTNESS_30", sent_actions)
        self.assertIn("SET_FOCUS_25", sent_actions)
        self.assertNotIn("FORMAT_FLASH", sent_actions)

        # 4. Gemini Vision captures XIAO JPEG and returns spoken zh-Hant description
        vcode, vres = self._post("/api/ai/vision", {"prompt": "看看桌上有什麼", "size": "VGA"})
        self.assertEqual(vcode, 200)
        self.assertTrue(vres["ok"])
        self.assertIn("咖啡杯", vres["answer_zh"])
        self.assertGreater(vres["image_bytes"], 10)

        # 4b. Gemini native voice audio endpoint (/api/ai/voice) + multi-turn history check
        self.xiao.commands.clear()
        acode, ares = self._post(
            "/api/ai/voice",
            {"audio_b64": "UklGRiQAAABXQVZFZm10IBAAAAABAAEA", "mime_type": "audio/webm"},
        )
        self.assertEqual(acode, 200)
        self.assertTrue(ares["ok"])
        self.assertEqual(ares["engine"], "gemini")
        self.assertIn("SET_BRIGHTNESS_30", [c["action"] for c in self.xiao.commands])
        # Multi-turn history should include prior user/model turns inside Gemini contents
        self.assertGreaterEqual(len(self.ai_opener.requests[-1]["body"]["contents"]), 3)

        # 4c. Reset conversation memory (/api/ai/reset)
        rcode, rres = self._post("/api/ai/reset")
        self.assertEqual(rcode, 200)
        self.assertEqual(rres["history_turns"], 0)

        # 4d. Gemini Live duplex session payload (/api/ai/live-session)
        lcode, lres = self._post("/api/ai/live-session", {})
        self.assertEqual(lcode, 200)
        self.assertTrue(lres["ok"])
        self.assertIn("BidiGenerateContent", lres["ws_url"])
        decls = lres["setup"]["setup"]["tools"][0]["functionDeclarations"]
        decl_names = {d["name"] for d in decls}
        self.assertEqual(decl_names, {"control_xiao_device", "set_xiao_companion"})

        # 4e. XIAO onboard PDM mic wireless voice pipeline (/api/audio/record + /api/ai/xiao-voice)
        with self.opener.open(f"{self.base_url}/api/audio/record?sec=2", timeout=5) as resp:
            wav_raw = resp.read()
            self.assertEqual(resp.status, 200)
            self.assertTrue(wav_raw.startswith(b"RIFF"))
            self.assertIn(b"WAVE", wav_raw[:16])

        self.xiao.commands.clear()
        xcode, xres = self._post("/api/ai/xiao-voice", {"seconds": 3})
        self.assertEqual(xcode, 200)
        self.assertTrue(xres["ok"])
        self.assertEqual(xres["source"], "xiao_mic")
        self.assertEqual(xres["seconds"], 3)
        self.assertEqual(xres["audio_peak"], 18500)
        self.assertEqual(xres["audio_raw_peak"], 2100)
        self.assertIn("SET_FOCUS_25", [c["action"] for c in self.xiao.commands])

        # Busy XIAO mic/camera returns HTTP 409 cleanly
        self.xiao.audio_busy = True
        bcode, bres = self._post("/api/ai/xiao-voice", {"seconds": 2})
        self.xiao.audio_busy = False
        self.assertEqual(bcode, 409)
        self.assertFalse(bres["ok"])
        self.assertIn("BUSY", bres["reason"])

        # 4f. On-device XIAO touch voice upload (/api/ai/xiao-upload raw audio/wav -> flat local actions)
        fake_wav = b"RIFF\x28\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00\x80\x3e\x00\x00\x00\x7d\x00\x00\x02\x00\x10\x00data\x04\x00\x00\x00\x00\x01\x00\x02"
        up_req = Request(
            self.base_url + "/api/ai/xiao-upload",
            data=fake_wav,
            headers={
                "Content-Type": "audio/wav",
                "X-Audio-Peak": "19200",
                "X-Audio-Raw-Peak": "2400",
                "X-Audio-Duration-Ms": "4000",
            },
            method="POST",
        )
        with self.opener.open(up_req, timeout=5) as resp:
            ures = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(resp.status, 200)
            self.assertTrue(ures["ok"])
            self.assertEqual(ures["actions"], "SET_BRIGHTNESS_30,SET_FOCUS_25")
            self.assertEqual(ures["display"], "Focus 25m Started!")
            self.assertEqual(ures["companion"], "working|Focus 25m")
        with self.opener.open(self.base_url + "/api/overview", timeout=5) as resp:
            ov = json.loads(resp.read().decode("utf-8"))
            self.assertEqual(ov["last_xiao_voice"]["seq"], 1)
            self.assertEqual(ov["last_xiao_voice"]["display"], "Focus 25m Started!")

        # 5. If Gemini fails (HTTP 500), Gateway smoothly falls back to offline rule parser!
        self.xiao.commands.clear()
        self.ai_opener.fail_next = True
        fcode, fres = self._post("/api/nl/execute", {"text": "暫停"})
        self.assertEqual(fcode, 200)
        self.assertEqual(fres["engine"], "rules")
        self.assertIn("http_500", fres["ai_fallback_reason"])
        self.assertEqual(self.xiao.commands[-1]["action"], "PAUSE")


if __name__ == "__main__":
    unittest.main()
