#!/usr/bin/env python3
"""XIAO Pomodoro v3.0 Local Gateway server (SQLite + REST API + Dashboard)."""
import argparse
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import socket
import struct
import sys
import threading
import time
from urllib.parse import parse_qs, urlparse

# Support running as `python gateway/server.py` or `python -m gateway.server`.
if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from gateway.ai_brain import AIBrain
from gateway.db import GatewayDB, utc_now_iso
from gateway.device_client import (
    XiaoDeviceClient,
    format_companion_message,
    format_companion_payload,
    validate_command,
)
from gateway.mqtt_bridge import MqttBridge
from gateway.nl_adapter import format_status_reply, parse_natural_command

STATIC_DIR = Path(__file__).resolve().parent / "static"
MAX_BODY_BYTES = 16384


def detect_local_lan_ip(target_host="192.168.1.1"):
    """Return local LAN IP address routed toward target_host without sending packets."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect((target_host or "192.168.1.1", 80))
        ip = sock.getsockname()[0]
        if ip and not ip.startswith("127."):
            return ip
    except OSError:
        pass
    finally:
        sock.close()
    return "127.0.0.1"


def query_mdns_ipv4(hostname="xiao-pomodoro.local", timeout_s=1.5):
    """Send a bounded RFC 6762 mDNS A-record multicast query directly on LAN (bypasses system DNS/proxy)."""
    labels = [p.encode("ascii") for p in hostname.strip(".").split(".") if p]
    if not labels:
        return []
    qname = b"".join(bytes([len(p)]) + p for p in labels) + b"\x00"
    # Header: ID=0, Flags=0, QDCOUNT=1; QTYPE=A(1), QCLASS=IN(1)|QU(0x8000)
    packet = struct.pack("!HHHHHH", 0, 0, 1, 0, 0, 0) + qname + struct.pack("!HH", 1, 0x8001)

    ips = []
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    try:
        sock.settimeout(0.4)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
        lan_ip = detect_local_lan_ip()
        if lan_ip and not lan_ip.startswith("127."):
            try:
                sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(lan_ip))
            except OSError:
                pass
        sock.sendto(packet, ("224.0.0.251", 5353))
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            try:
                data, addr = sock.recvfrom(1500)
            except socket.timeout:
                continue
            except OSError:
                break
            # Parse any IPv4 A records in the mDNS response packet; also note responder IP.
            if len(data) >= 12:
                idx = 12
                qdcount = struct.unpack("!H", data[4:6])[0]
                ancount = struct.unpack("!H", data[6:8])[0]
                arcount = struct.unpack("!H", data[10:12])[0]
                def _skip_name(buf, pos):
                    while pos < len(buf):
                        ln = buf[pos]
                        if ln == 0:
                            return pos + 1
                        if (ln & 0xC0) == 0xC0:
                            return pos + 2
                        pos += 1 + ln
                    return len(buf)
                for _ in range(qdcount):
                    idx = _skip_name(data, idx) + 4
                for _ in range(ancount + arcount):
                    idx = _skip_name(data, idx)
                    if idx + 10 > len(data):
                        break
                    rtype, _, _, rdlen = struct.unpack("!HHIH", data[idx:idx + 10])
                    idx += 10
                    if rtype == 1 and rdlen == 4 and idx + 4 <= len(data):
                        ip = socket.inet_ntoa(data[idx:idx + 4])
                        if ip not in ips and not ip.startswith("127."):
                            ips.append(ip)
                    idx += rdlen
            if addr and addr[0] and addr[0] not in ips and not addr[0].startswith("127."):
                ips.append(addr[0])
            if ips:
                break
    except OSError:
        pass
    finally:
        sock.close()
    return ips


class GatewayRuntime:
    def __init__(
        self,
        db,
        client=None,
        default_device_id="xiao-pomodoro",
        default_host=None,
        poll_interval_s=5.0,
        listen_port=8800,
        ai_opener=None,
    ):
        self.db = db
        self.client = client or XiaoDeviceClient()
        self.default_device_id = default_device_id
        self.poll_interval_s = poll_interval_s
        self.listen_port = int(listen_port)
        self._stop_event = threading.Event()
        self._poll_thread = None
        self._companion_lock = threading.Lock()
        self._stream_lock = threading.Lock()
        self._stream_active = False
        self._last_stream_jpeg = None
        self._last_stream_size = ""
        self._last_stream_ts = 0.0
        self._companion_state = {
            "state": "idle",
            "task": "",
            "message": "Ready",
            "updated_utc": utc_now_iso(),
        }
        self._last_xiao_voice = {
            "seq": 0,
            "reply_zh": "",
            "display": "",
            "actions": "",
            "peak": 0,
            "utc": "",
        }
        self._last_poll_mono = {}
        if default_host:
            self.db.upsert_device(default_device_id, default_host, online=False)
        self.mqtt = MqttBridge(on_inbound=self._handle_mqtt_inbound, device_id=default_device_id)
        saved_mqtt = self.db.get_setting("mqtt_config")
        if isinstance(saved_mqtt, dict):
            self.mqtt.configure(saved_mqtt)
        self.ai = AIBrain(opener=ai_opener)
        saved_ai = self.db.get_setting("ai_config")
        if isinstance(saved_ai, dict):
            self.ai.configure(saved_ai)

    def _handle_mqtt_inbound(self, parsed):
        if not isinstance(parsed, dict):
            return
        if parsed.get("kind") == "command":
            self.dispatch_command(
                self.default_device_id,
                parsed.get("action"),
                parsed.get("text", ""),
                source="mqtt",
            )
        elif parsed.get("kind") == "companion":
            self.update_companion(
                parsed.get("state"),
                task=parsed.get("task", ""),
                device_id=self.default_device_id,
                push=True,
                source="mqtt",
            )

    def _publish_mqtt_telemetry(self, status_obj=None, online=True, force=False):
        if status_obj is None:
            dev = self.db.get_device(self.default_device_id)
            if dev:
                status_obj = dev.get("status")
                online = bool(dev.get("online"))
        if not isinstance(status_obj, dict):
            return
        wifi = status_obj.get("wifi") or {}
        comp_state = self.get_companion_state().get("state", "idle")
        dev_comp = status_obj.get("companion") or {}
        if dev_comp.get("active") and dev_comp.get("state"):
            comp_state = dev_comp.get("state")
        state_payload = {
            "device": self.default_device_id,
            "online": bool(online),
            "mode": status_obj.get("mode", "Focus"),
            "running": bool(status_obj.get("running", False)),
            "remaining": int(status_obj.get("remaining") or 0),
            "done": int(status_obj.get("done") or 0),
            "focus_minutes": int(status_obj.get("focus_minutes") or 25),
            "brightness": int(status_obj.get("brightness") or 60),
            "mic": str(status_obj.get("mic") or "Quiet"),
            "rssi": int(wifi.get("rssi") or 0),
            "companion": comp_state,
        }
        self.mqtt.publish_state(state_payload, force=force)
        daily = self.db.daily_focus_summary(days=7)
        today_cnt = daily[-1]["focus_completed"] if daily else 0
        week_cnt = sum(d["focus_completed"] for d in daily)
        stats_payload = {
            "done": state_payload["done"],
            "today_focus_completed": today_cnt,
            "week_focus_completed": week_cnt,
        }
        self.mqtt.publish_stats(stats_payload, force=force)

    def configure_mqtt(self, body):
        existing = self.db.get_setting("mqtt_config") or {}
        new_cfg = dict(existing)
        for key in ("enabled", "host", "port", "username", "prefix", "ha_discovery", "ha_prefix"):
            if key in body and body[key] is not None:
                new_cfg[key] = body[key]
        if body.get("clear_password"):
            new_cfg["password"] = ""
        elif "password" in body and body["password"]:
            new_cfg["password"] = str(body["password"])
        self.db.set_setting("mqtt_config", new_cfg)
        self.mqtt.configure(new_cfg)
        self._publish_mqtt_telemetry(force=True)
        return self.mqtt.status_snapshot()

    def configure_ai(self, body):
        existing = self.db.get_setting("ai_config") or {}
        new_cfg = dict(existing)
        for key in ("enabled", "provider", "model", "base_url"):
            if key in body and body[key] is not None:
                new_cfg[key] = body[key]
        if body.get("clear_api_key"):
            new_cfg["api_key"] = ""
        elif "api_key" in body and str(body["api_key"]).strip():
            new_cfg["api_key"] = str(body["api_key"]).strip()
        self.db.set_setting("ai_config", new_cfg)
        self.ai.configure(new_cfg)
        return self.ai.status_snapshot()

    def _build_ai_device_context(self, device_id=None):
        target_id = device_id or self.default_device_id
        dev = self.db.get_device(target_id)
        st = (dev or {}).get("status") or {}
        wifi = st.get("wifi") or {}
        daily = self.db.daily_focus_summary(days=7)
        return {
            "online": bool((dev or {}).get("online")),
            "mode": st.get("mode", "Focus"),
            "running": bool(st.get("running", False)),
            "remaining_seconds": int(st.get("remaining") or 0),
            "done_today": int(st.get("done") or 0),
            "focus_minutes": int(st.get("focus_minutes") or 25),
            "brightness": int(st.get("brightness") or 60),
            "mic": st.get("mic", "Quiet"),
            "rssi_dbm": wifi.get("rssi"),
            "companion_state": self.get_companion_state().get("state", "idle"),
            "week_focus_completed": sum(d["focus_completed"] for d in daily),
            "daily_7d": [{"date": d["date"], "completed": d["focus_completed"]} for d in daily],
        }

    def capture_camera_jpeg(self, size="VGA", prefer_live_grab=True, device_id=None):
        safe_size = str(size or "VGA").upper()
        if safe_size not in ("QVGA", "VGA", "SVGA", "UXGA"):
            safe_size = "VGA"
        if prefer_live_grab and safe_size in ("QVGA", "VGA"):
            live_bytes, live_sz = self.get_last_stream_jpeg(max_age_s=6.0)
            if live_bytes:
                return 200, "image/jpeg", live_bytes, {"X-Camera-Mode": "live-grab", "X-Camera-Size": live_sz or safe_size}

        cam_headers = (
            "X-Camera-Width",
            "X-Camera-Height",
            "X-Camera-Capture-Ms",
            "X-Camera-Temp-C",
        )
        if self.is_stream_active():
            self.proxy_device_http("POST", "/api/camera/stream/stop", device_id=device_id, timeout_s=4.0)
            time.sleep(1.55)
        code, ctype, raw, hdrs = self.proxy_device_http(
            "GET",
            f"/api/camera/snapshot?size={safe_size}",
            device_id=device_id,
            timeout_s=10.0,
            extra_header_names=cam_headers,
        )
        retries = 0
        while code in (409, 429) and retries < 4:
            if code == 409:
                self.proxy_device_http("POST", "/api/camera/stream/stop", device_id=device_id, timeout_s=4.0)
            time.sleep(0.45)
            retries += 1
            code, ctype, raw, hdrs = self.proxy_device_http(
                "GET",
                f"/api/camera/snapshot?size={safe_size}",
                device_id=device_id,
                timeout_s=10.0,
                extra_header_names=cam_headers,
            )
        return code, ctype, raw, hdrs

    def run_ai_vision(self, prompt="", size="VGA", prefer_live_grab=True, device_id=None):
        if not self.ai.is_ready():
            return 400, {"ok": False, "reason": "ai_not_configured", "answer_zh": "請先在底部卡片填入 Gemini API Key 並啟用 AI。"}
        code, ctype, raw, hdrs = self.capture_camera_jpeg(
            size=size, prefer_live_grab=prefer_live_grab, device_id=device_id
        )
        if code != 200 or "jpeg" not in str(ctype).lower() or not raw.startswith(b"\xff\xd8"):
            return 502, {"ok": False, "reason": f"camera_capture_failed_http_{code}", "answer_zh": "無法從 XIAO 相機擷取畫面，請確認設備在線。"}

        ctx = self._build_ai_device_context(device_id)
        ok, answer, err = self.ai.analyze_image(raw, prompt=prompt, device_context=ctx)
        if not ok:
            return 502, {"ok": False, "reason": err, "answer_zh": f"Gemini 視覺分析失敗：{err}"}

        snap = self.ai.status_snapshot()
        saved = self.db.record_event(
            {
                "device": device_id or self.default_device_id,
                "event": "AI_VISION",
                "mode": snap["provider"],
                "prompt": str(prompt or "")[:80],
                "answer": answer[:160],
            },
            source="ai_vision",
        )
        self.mqtt.publish_event(saved)
        return 200, {
            "ok": True,
            "provider": snap["provider"],
            "model": snap["model"],
            "prompt": str(prompt or ""),
            "answer_zh": answer,
            "image_bytes": len(raw),
            "size": hdrs.get("X-Camera-Size") or size,
        }

    def run_ai_voice(self, audio_bytes, mime_type="audio/webm", device_id=None):
        if not self.ai.is_ready():
            return 400, {"ok": False, "reason": "ai_not_configured", "reply_zh": "請先啟用 Gemini AI。"}
        target_id = device_id or self.default_device_id
        ctx = self._build_ai_device_context(target_id)
        ok_ai, plan, err_ai = self.ai.interpret_audio(audio_bytes, mime_type=mime_type, device_context=ctx)
        if not ok_ai or plan is None:
            return 502, {"ok": False, "reason": err_ai, "reply_zh": f"語音理解失敗：{err_ai}"}

        results = []
        overall_ok = True
        if plan.get("companion") is not None:
            c = plan["companion"]
            code_c, res_c = self.update_companion(
                c["state"], task=c.get("task", ""), device_id=target_id, push=True, source="ai_voice"
            )
            results.append({"action": "SET_COMPANION", "http_status": code_c, "result": res_c})
        for cmd in plan.get("commands") or []:
            code_d, res_d = self.dispatch_command(
                target_id, cmd["action"], cmd.get("text", ""), source="ai_voice"
            )
            results.append({"action": cmd["action"], "text": cmd.get("text", ""), "http_status": code_d, "result": res_d})
            if not res_d.get("ok"):
                overall_ok = False
        snap = self.ai.status_snapshot()
        return (200 if overall_ok else 502), {
            "ok": overall_ok,
            "engine": snap["provider"],
            "model": snap["model"],
            "intent": "ai_voice_plan",
            "commands": plan.get("commands") or [],
            "companion": plan.get("companion"),
            "ui_action": plan.get("ui_action"),
            "reply_zh": plan.get("reply_zh", "已處理。"),
            "results": results,
        }

    def record_xiao_audio(self, seconds=4, device_id=None):
        try:
            sec = int(seconds)
        except (TypeError, ValueError):
            sec = 4
        sec = max(1, min(5, sec))
        audio_headers = (
            "X-Audio-Sample-Rate",
            "X-Audio-Duration-Ms",
            "X-Audio-Peak",
            "X-Audio-Raw-Peak",
            "X-Audio-Size-Bytes",
        )
        return self.proxy_device_http(
            "GET",
            f"/api/audio/record?sec={sec}",
            device_id=device_id,
            timeout_s=float(sec) + 8.0,
            extra_header_names=audio_headers,
        )

    def run_xiao_mic_voice(self, seconds=4, device_id=None):
        if not self.ai.is_ready():
            return 400, {
                "ok": False,
                "reason": "ai_not_configured",
                "reply_zh": "請先在底部卡片填入 Gemini API Key 並啟用 AI。",
            }
        try:
            sec = max(1, min(5, int(seconds)))
        except (TypeError, ValueError):
            sec = 4

        target_id = device_id or self.default_device_id
        code, ctype, raw, hdrs = self.record_xiao_audio(seconds=sec, device_id=target_id)
        if code != 200 or not raw.startswith(b"RIFF") or b"WAVE" not in raw[:16]:
            reason = f"http_{code}"
            try:
                err_obj = json.loads(raw.decode("utf-8", errors="ignore"))
                if isinstance(err_obj, dict) and err_obj.get("reason"):
                    reason = str(err_obj["reason"])
            except Exception:
                pass
            if code == 409:
                msg = "XIAO 麥克風或相機目前忙線中（請先停止相機 Live 串流），稍後再試。"
            elif code == 404:
                msg = "XIAO 韌體尚未支援 /api/audio/record，請先燒錄 v4.7 韌體。"
            else:
                msg = f"向 XIAO 麥克風收音失敗（{reason}），請確認設備連線正常。"
            return (code if code >= 400 else 502), {
                "ok": False,
                "reason": f"xiao_audio_failed:{reason}",
                "reply_zh": msg,
            }

        def _hdr_int(name):
            try:
                return int(hdrs.get(name) or 0)
            except (TypeError, ValueError):
                return 0

        peak = _hdr_int("X-Audio-Peak")
        raw_peak = _hdr_int("X-Audio-Raw-Peak")

        vcode, vres = self.run_ai_voice(raw, mime_type="audio/wav", device_id=target_id)
        # Keep XIAO Round Display crisp: shift from blue "Listening..." to green "Replied" or idle.
        if vcode == 200:
            if not vres.get("commands") and not vres.get("companion"):
                try:
                    self.dispatch_command(target_id, "SET_COMPANION", "done|Gemini Replied", source="xiao_mic")
                except Exception:
                    pass
            saved = self.db.record_event(
                {
                    "device": target_id,
                    "event": "XIAO_MIC_VOICE",
                    "mode": str(vres.get("engine") or "gemini"),
                    "seconds": sec,
                    "audio_bytes": len(raw),
                    "audio_peak": peak,
                    "reply": str(vres.get("reply_zh") or "")[:120],
                },
                source="xiao_mic",
            )
            self.mqtt.publish_event(saved)
        else:
            try:
                self.dispatch_command(target_id, "SET_COMPANION", "idle", source="xiao_mic")
            except Exception:
                pass

        vres = dict(vres)
        vres.update(
            {
                "source": "xiao_mic",
                "seconds": sec,
                "audio_bytes": len(raw),
                "audio_peak": peak,
                "audio_raw_peak": raw_peak,
            }
        )
        return vcode, vres

    def get_last_xiao_voice(self):
        with self._companion_lock:
            return dict(self._last_xiao_voice)

    def handle_xiao_uploaded_audio(self, wav_bytes, peak=0, raw_peak=0, duration_ms=0, device_id=None):
        """Process raw audio/wav uploaded directly by XIAO after tapping [AI MIC] on its Round Display."""
        if not self.ai.is_ready():
            return 400, {
                "ok": False,
                "reason": "No Gemini Key",
                "display": "Setup Gemini Key",
                "reply_zh": "請先在電腦中控台啟用 Gemini API Key。",
            }
        if not wav_bytes or not wav_bytes.startswith(b"RIFF") or b"WAVE" not in wav_bytes[:16]:
            return 400, {
                "ok": False,
                "reason": "Invalid WAV",
                "display": "Invalid Audio",
            }
        target_id = device_id or self.default_device_id
        ctx = self._build_ai_device_context(target_id)
        ok_ai, plan, err_ai = self.ai.interpret_audio(
            wav_bytes, mime_type="audio/wav", device_context=ctx
        )
        if not ok_ai or plan is None:
            return 502, {
                "ok": False,
                "reason": str(err_ai or "AI Error")[:28],
                "display": "AI Unavailable",
                "reply_zh": f"語音辨識失敗：{err_ai}",
            }

        cmds = plan.get("commands") or []
        actions_str = ",".join(c["action"] for c in cmds if c.get("action"))
        msg_str = next((c.get("text", "") for c in cmds if c.get("action") == "SHOW_MESSAGE"), "")
        comp_str = ""
        if plan.get("companion") is not None:
            c = plan["companion"]
            if c.get("state") != "idle":
                comp_str = format_companion_payload(c["state"], c.get("task", "")) or ""

        display_str = str(plan.get("display_en") or "").strip()
        if not display_str:
            if "|" in comp_str:
                display_str = comp_str.split("|", 1)[1]
            elif msg_str:
                display_str = msg_str[:24]
            elif actions_str:
                display_str = actions_str.replace("SET_", "").replace("_", " ")[:24]
            else:
                display_str = "Gemini Replied"

        reply_zh = str(plan.get("reply_zh") or "已執行。")
        snap = self.ai.status_snapshot()

        saved = self.db.record_event(
            {
                "device": target_id,
                "event": "XIAO_TOUCH_VOICE",
                "mode": snap["provider"],
                "actions": actions_str,
                "display": display_str,
                "audio_bytes": len(wav_bytes),
                "audio_peak": int(peak or 0),
                "duration_ms": int(duration_ms or 0),
                "reply": reply_zh[:120],
            },
            source="xiao_touch",
        )
        self.mqtt.publish_event(saved)
        for cmd in cmds:
            self.db.record_command(
                target_id, cmd["action"], cmd.get("text", ""), 200, True, True, "xiao_touch_local", "xiao_touch"
            )

        with self._companion_lock:
            next_seq = int(self._last_xiao_voice.get("seq") or 0) + 1
            self._last_xiao_voice = {
                "seq": next_seq,
                "reply_zh": reply_zh,
                "display": display_str,
                "actions": actions_str,
                "peak": int(peak or 0),
                "raw_peak": int(raw_peak or 0),
                "ui_action": plan.get("ui_action"),
                "utc": utc_now_iso(),
            }

        return 200, {
            "ok": True,
            "actions": actions_str,
            "message": msg_str,
            "companion": comp_str,
            "display": display_str[:28],
            "reply_zh": reply_zh,
            "reason": "ok",
        }

    def get_companion_state(self):
        with self._companion_lock:
            return dict(self._companion_state)

    def set_stream_active(self, active):
        with self._stream_lock:
            self._stream_active = bool(active)

    def is_stream_active(self):
        with self._stream_lock:
            return self._stream_active

    def set_last_stream_jpeg(self, jpeg_bytes, size_label=""):
        with self._stream_lock:
            self._last_stream_jpeg = bytes(jpeg_bytes)
            self._last_stream_size = str(size_label or "")
            self._last_stream_ts = time.monotonic()

    def get_last_stream_jpeg(self, max_age_s=6.0):
        with self._stream_lock:
            if not self._last_stream_jpeg:
                return None, ""
            if (time.monotonic() - self._last_stream_ts) > max_age_s:
                return None, ""
            return self._last_stream_jpeg, self._last_stream_size

    def poll_all_devices(self):
        results = []
        for dev in self.db.list_devices():
            t0 = time.monotonic()
            ok, status_obj, _ = self.client.fetch_status(dev["host"])
            t1 = time.monotonic()
            self.db.upsert_device(dev["device_id"], dev["host"], online=ok, status_obj=status_obj)
            if ok and status_obj:
                self._last_poll_mono[dev["device_id"]] = (t0 + t1) * 0.5
            if dev["device_id"] == self.default_device_id and ok and status_obj:
                self._publish_mqtt_telemetry(status_obj=status_obj, online=True)
            results.append({"device_id": dev["device_id"], "host": dev["host"], "online": ok})
        return results

    def start_poller(self):
        if self._poll_thread is not None or self.poll_interval_s <= 0:
            return

        def _loop():
            while not self._stop_event.is_set():
                try:
                    self.poll_all_devices()
                except Exception:
                    pass
                self._stop_event.wait(self.poll_interval_s)

        self._poll_thread = threading.Thread(target=_loop, name="xiao-poller", daemon=True)
        self._poll_thread.start()

    def stop_poller(self):
        self._stop_event.set()
        if self._poll_thread is not None:
            self._poll_thread.join(timeout=2.0)
            self._poll_thread = None

    def get_default_host(self, device_id=None):
        dev = self.db.get_device(device_id or self.default_device_id)
        return dev["host"] if dev else None

    def proxy_device_http(self, method, path, body=None, device_id=None, timeout_s=None, extra_header_names=()):
        host = self.get_default_host(device_id)
        if not host:
            raw = json.dumps({"ok": False, "reason": "device_not_found"}).encode("utf-8")
            return 404, "application/json; charset=utf-8", raw, {}
        return self.client.proxy_request(
            host,
            method,
            path,
            body=body,
            timeout_s=timeout_s,
            extra_header_names=extra_header_names,
        )

    def dispatch_command(self, device_id, action, text="", source="gateway"):
        dev = self.db.get_device(device_id)
        if dev is None:
            return 404, {"ok": False, "applied": False, "reason": "device_not_found"}

        valid, err_reason, clean_text = validate_command(action, text)
        if not valid:
            self.db.record_command(device_id, str(action), str(text or ""), False, False, 400, err_reason, source)
            return 400, {"ok": False, "applied": False, "reason": err_reason}

        res = self.client.send_command(dev["host"], action, clean_text)
        self.db.record_command(
            device_id,
            action,
            clean_text,
            res["ok"],
            res["applied"],
            res["http_status"],
            res["reason"],
            source,
        )
        # Refresh device status right after a successful command.
        if res["ok"]:
            t0 = time.monotonic()
            ok, status_obj, _ = self.client.fetch_status(dev["host"])
            t1 = time.monotonic()
            if ok:
                self.db.upsert_device(device_id, dev["host"], online=True, status_obj=status_obj)
                self._last_poll_mono[device_id] = (t0 + t1) * 0.5
                if device_id == self.default_device_id:
                    self._publish_mqtt_telemetry(status_obj=status_obj, online=True)
        return res["http_status"], res

    def update_companion(self, state, task="", device_id=None, push=True, source="companion"):
        msg = format_companion_message(state, task)
        if msg is None:
            return 400, {"ok": False, "reason": "invalid_companion_state"}

        key = str(state).strip().lower()
        target_id = device_id or self.default_device_id
        with self._companion_lock:
            self._companion_state = {
                "state": key,
                "task": str(task or "").strip()[:64],
                "message": msg,
                "updated_utc": utc_now_iso(),
            }
            snapshot = dict(self._companion_state)

        saved_ev = self.db.record_event(
            {
                "device": target_id,
                "event": f"COMPANION_{key.upper()}",
                "mode": "Companion",
                "task": snapshot["task"],
                "message": msg,
            },
            source=source,
        )
        self.mqtt.publish_event(saved_ev)

        push_result = None
        if push and self.db.get_device(target_id) is not None:
            comp_payload = format_companion_payload(key, task)
            _, push_result = self.dispatch_command(target_id, "SET_COMPANION", comp_payload, source=source)
            # Graceful fallback to SHOW_MESSAGE for older firmware without SET_COMPANION.
            if push_result and not push_result.get("ok") and push_result.get("reason") == "unknown_action":
                _, push_result = self.dispatch_command(target_id, "SHOW_MESSAGE", msg, source=source)

        self._publish_mqtt_telemetry(force=True)
        return 200, {"ok": True, "companion": snapshot, "push": push_result}

    def suggested_webhook_url(self, device_id=None):
        host = self.get_default_host(device_id) or "192.168.1.1"
        lan_ip = detect_local_lan_ip(host)
        return f"http://{lan_ip}:{self.listen_port}/api/events"

    def sync_device_webhook(self, custom_url=None, device_id=None, send_test=True):
        host = self.get_default_host(device_id)
        if not host:
            return 404, {"ok": False, "reason": "device_not_found"}
        target_url = str(custom_url or "").strip() or self.suggested_webhook_url(device_id)
        code, _, raw, _ = self.client.proxy_request(
            host, "POST", "/api/webhook/set", body={"url": target_url}, timeout_s=5.0
        )
        try:
            set_res = json.loads(raw.decode("utf-8"))
        except Exception:
            set_res = {"ok": False, "reason": "invalid_device_response"}
        if code != 200 or not set_res.get("ok"):
            return code, {"ok": False, "url": target_url, "reason": set_res.get("reason", "webhook_set_failed")}

        test_queued = False
        if send_test:
            tcode, _, traw, _ = self.client.proxy_request(host, "POST", "/api/webhook/test", timeout_s=4.0)
            try:
                tres = json.loads(traw.decode("utf-8"))
                test_queued = tcode == 200 and bool(tres.get("queued"))
            except Exception:
                test_queued = False

        ok_st, status_obj, _ = self.client.fetch_status(host)
        if ok_st:
            self.db.upsert_device(device_id or self.default_device_id, host, online=True, status_obj=status_obj)
        return 200, {
            "ok": True,
            "url": target_url,
            "target": set_res.get("target", target_url),
            "test_queued": test_queued,
        }

    def execute_natural_language(self, text, device_id=None, source="nl", use_ai=True):
        target_id = device_id or self.default_device_id
        clean_text = str(text or "").strip()
        if not clean_text:
            return 400, {**parse_natural_command(""), "engine": "rules"}

        ai_fallback_reason = None
        if use_ai and self.ai.is_ready():
            ctx = self._build_ai_device_context(target_id)
            ok_ai, plan, err_ai = self.ai.interpret_command(clean_text, ctx)
            if ok_ai and plan is not None:
                results = []
                overall_ok = True
                if plan.get("companion") is not None:
                    c = plan["companion"]
                    code_c, res_c = self.update_companion(
                        c["state"], task=c.get("task", ""), device_id=target_id, push=True, source="ai"
                    )
                    results.append({"action": "SET_COMPANION", "http_status": code_c, "result": res_c})
                for cmd in plan.get("commands") or []:
                    code_d, res_d = self.dispatch_command(
                        target_id, cmd["action"], cmd.get("text", ""), source="ai"
                    )
                    results.append({"action": cmd["action"], "text": cmd.get("text", ""), "http_status": code_d, "result": res_d})
                    if not res_d.get("ok"):
                        overall_ok = False
                snap = self.ai.status_snapshot()
                return (200 if overall_ok else 502), {
                    "ok": overall_ok,
                    "engine": snap["provider"],
                    "model": snap["model"],
                    "intent": "ai_plan",
                    "commands": plan.get("commands") or [],
                    "companion": plan.get("companion"),
                    "ui_action": plan.get("ui_action"),
                    "query_status": False,
                    "reply_zh": plan.get("reply_zh", "已處理。"),
                    "reply_en": "",
                    "rejected_actions": plan.get("rejected_actions") or [],
                    "results": results,
                    "reason": "ok",
                }
            ai_fallback_reason = err_ai

        parsed = parse_natural_command(clean_text)
        if not parsed["ok"]:
            if ai_fallback_reason:
                parsed["ai_fallback_reason"] = ai_fallback_reason
            parsed["engine"] = "rules"
            return 400, parsed

        results = []

        if parsed["query_status"]:
            dev = self.db.get_device(target_id)
            st = dev["status"] if dev else None
            if dev and dev.get("host"):
                ok_st, live_st, _ = self.client.fetch_status(dev["host"])
                if ok_st and live_st:
                    self.db.upsert_device(target_id, dev["host"], online=True, status_obj=live_st)
                    st = live_st
            zh, en = format_status_reply(st)
            parsed["reply_zh"] = zh
            parsed["reply_en"] = en
            return 200, {**parsed, "engine": "rules", "ai_fallback_reason": ai_fallback_reason, "results": results}

        if parsed["companion"] is not None:
            c = parsed["companion"]
            code, res = self.update_companion(
                c["state"], task=c.get("task", ""), device_id=target_id, push=True, source=source
            )
            results.append({"action": "SET_COMPANION", "http_status": code, "result": res})
            return code, {**parsed, "engine": "rules", "ai_fallback_reason": ai_fallback_reason, "results": results}

        overall_ok = True
        for cmd in parsed["commands"]:
            code, res = self.dispatch_command(target_id, cmd["action"], cmd.get("text", ""), source=source)
            results.append({"action": cmd["action"], "text": cmd.get("text", ""), "http_status": code, "result": res})
            if not res.get("ok"):
                overall_ok = False
                if res.get("reason") == "device_busy":
                    parsed["reply_zh"] = "XIAO 目前正在設定或相機畫面中，請先返回番茄鐘主頁。"
                    parsed["reply_en"] = "XIAO is currently busy in a local menu or camera view."

        return (200 if overall_ok else 502), {
            **parsed,
            "ok": overall_ok,
            "engine": "rules",
            "ai_fallback_reason": ai_fallback_reason,
            "results": results,
        }

    def discover_device(self, hostname="xiao-pomodoro.local", device_id=None, resolver=None):
        target_id = device_id or self.default_device_id
        candidates = []
        if resolver is not None:
            try:
                infos = resolver(hostname, 80, socket.AF_INET, socket.SOCK_STREAM)
                for info in infos:
                    ip = info[4][0]
                    if ip and not ip.startswith("127.") and all(c[1] != ip for c in candidates):
                        candidates.append(("mdns", ip))
            except OSError:
                pass
        else:
            for ip in query_mdns_ipv4(hostname, timeout_s=1.5):
                if ip and not ip.startswith("127.") and all(c[1] != ip for c in candidates):
                    candidates.append(("mdns", ip))

        existing_host = self.get_default_host(target_id)
        if existing_host and all(ip != existing_host for _, ip in candidates):
            candidates.append(("cached_host", existing_host))

        for method, ip in candidates:
            ok, status_obj, _ = self.client.fetch_status(ip)
            if ok and isinstance(status_obj, dict) and status_obj.get("device") == "xiao-pomodoro":
                self.db.upsert_device(target_id, ip, online=True, status_obj=status_obj)
                return 200, {
                    "ok": True,
                    "method": method,
                    "hostname": hostname,
                    "device_id": target_id,
                    "ip": ip,
                    "online": True,
                }

        return 404, {
            "ok": False,
            "hostname": hostname,
            "reason": "device_not_discovered",
        }


def make_handler(runtime, quiet=False):
    class GatewayHandler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            if not quiet:
                super().log_message(fmt, *args)

        def _send_raw(self, code, content_type, raw_bytes, extra_headers=None):
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(raw_bytes)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Access-Control-Allow-Origin", "*")
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, str(v))
            self.end_headers()
            self.wfile.write(raw_bytes)

        def _send_json(self, code, obj):
            raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(raw)

        def _read_json_body(self, max_bytes=MAX_BODY_BYTES):
            try:
                length = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                return None, "invalid_content_length"
            if length <= 0 or length > max_bytes:
                return None, "invalid_body_size"
            raw = self.rfile.read(length)
            try:
                obj = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                return None, "invalid_json"
            if not isinstance(obj, dict):
                return None, "json_object_required"
            return obj, None

        def do_OPTIONS(self):
            self.send_response(204)
            self.send_header("Access-Control-Allow-Origin", "*")
            self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
            self.send_header("Access-Control-Allow-Headers", "Content-Type")
            self.end_headers()

        def do_GET(self):
            parsed = urlparse(self.path)
            path = parsed.path
            qs = parse_qs(parsed.query)

            if path == "/" or path == "/index.html":
                index_file = STATIC_DIR / "index.html"
                if not index_file.exists():
                    self._send_json(404, {"ok": False, "reason": "dashboard_missing"})
                    return
                body = index_file.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)
                return

            if path == "/api/health":
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "db": str(runtime.db.db_path),
                        "devices": len(runtime.db.list_devices()),
                    },
                )
                return

            if path == "/api/overview":
                days = int(qs.get("days", ["7"])[0])
                now_mono = time.monotonic()
                devices_out = []
                for dev in runtime.db.list_devices():
                    dcopy = dict(dev)
                    pm = runtime._last_poll_mono.get(dev["device_id"])
                    dcopy["status_age_ms"] = int(max(0.0, (now_mono - pm) * 1000.0)) if pm is not None else 0
                    devices_out.append(dcopy)
                self._send_json(
                    200,
                    {
                        "ok": True,
                        "devices": devices_out,
                        "daily_stats": runtime.db.daily_focus_summary(days=days),
                        "recent_events": runtime.db.recent_events(limit=30),
                        "recent_commands": runtime.db.recent_commands(limit=20),
                        "companion": runtime.get_companion_state(),
                        "gateway_webhook_url": runtime.suggested_webhook_url(),
                        "mqtt": runtime.mqtt.status_snapshot(),
                        "ai": runtime.ai.status_snapshot(),
                        "last_xiao_voice": runtime.get_last_xiao_voice(),
                    },
                )
                return

            if path == "/api/stats/daily":
                days = int(qs.get("days", ["7"])[0])
                self._send_json(200, {"ok": True, "daily_stats": runtime.db.daily_focus_summary(days=days)})
                return

            if path == "/api/events":
                limit = int(qs.get("limit", ["40"])[0])
                self._send_json(200, {"ok": True, "events": runtime.db.recent_events(limit=limit)})
                return

            if path == "/api/mqtt/status":
                self._send_json(200, {"ok": True, "mqtt": runtime.mqtt.status_snapshot()})
                return

            if path == "/api/ai/status":
                self._send_json(200, {"ok": True, "ai": runtime.ai.status_snapshot()})
                return

            if path == "/api/ai/models":
                ok_m, models, err_m = runtime.ai.list_models()
                self._send_json(200 if ok_m else 400, {"ok": ok_m, "models": models, "reason": err_m})
                return

            if path == "/api/export/events.csv":
                days = max(1, min(int(qs.get("days", ["30"])[0]), 365))
                csv_text = runtime.db.export_events_csv(days=days)
                self._send_raw(
                    200,
                    "text/csv; charset=utf-8",
                    csv_text.encode("utf-8"),
                    {"Content-Disposition": f'attachment; filename="xiao-events-{days}d.csv"'},
                )
                return

            if path == "/api/export/summary.csv":
                days = max(1, min(int(qs.get("days", ["30"])[0]), 30))
                csv_text = runtime.db.export_summary_csv(days=days)
                self._send_raw(
                    200,
                    "text/csv; charset=utf-8",
                    csv_text.encode("utf-8"),
                    {"Content-Disposition": f'attachment; filename="xiao-focus-summary-{days}d.csv"'},
                )
                return

            if path == "/api/export/report.json":
                days = max(1, min(int(qs.get("days", ["30"])[0]), 30))
                report = {
                    "exported_utc": utc_now_iso(),
                    "days": days,
                    "devices": runtime.db.list_devices(),
                    "daily_summary": runtime.db.daily_focus_summary(days=days),
                    "events": runtime.db.events_since_days(days=days),
                    "commands": runtime.db.recent_commands(limit=100),
                }
                raw = json.dumps(report, ensure_ascii=False, indent=2).encode("utf-8")
                self._send_raw(
                    200,
                    "application/json; charset=utf-8",
                    raw,
                    {"Content-Disposition": f'attachment; filename="xiao-focus-report-{days}d.json"'},
                )
                return

            if path == "/api/wifi/scan":
                code, ctype, raw, hdrs = runtime.proxy_device_http("GET", "/api/wifi/scan", timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/camera/snapshot":
                size = str(qs.get("size", ["QVGA"])[0]).upper()
                code, ctype, raw, hdrs = runtime.capture_camera_jpeg(size=size, prefer_live_grab=False)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/audio/record":
                sec_raw = qs.get("sec", ["4"])[0]
                code, ctype, raw, hdrs = runtime.record_xiao_audio(seconds=sec_raw)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/camera/live-grab":
                jpeg_bytes, size_lbl = runtime.get_last_stream_jpeg(max_age_s=6.0)
                if not jpeg_bytes:
                    self._send_json(404, {"ok": False, "reason": "no_active_live_frame"})
                    return
                self._send_raw(
                    200,
                    "image/jpeg",
                    jpeg_bytes,
                    {"X-Camera-Mode": "live-grab", "X-Camera-Size": size_lbl or "QVGA"},
                )
                return

            if path == "/api/camera/stream":
                size = str(qs.get("size", ["QVGA"])[0]).upper()
                host = runtime.get_default_host()
                if not host:
                    self._send_json(404, {"ok": False, "reason": "device_not_found"})
                    return
                try:
                    upstream = runtime.client.open_camera_stream(host, size=size, timeout_s=8.0)
                except Exception as exc:
                    self._send_json(502, {"ok": False, "reason": f"stream_error: {exc}"})
                    return
                try:
                    runtime.set_stream_active(True)
                    ctype = upstream.headers.get(
                        "Content-Type", "multipart/x-mixed-replace; boundary=xiaoframe"
                    )
                    self.send_response(200)
                    self.send_header("Content-Type", ctype)
                    self.send_header("Cache-Control", "no-store")
                    self.send_header("Access-Control-Allow-Origin", "*")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    frame_buf = bytearray()
                    while True:
                        chunk = upstream.read1(4096) if hasattr(upstream, "read1") else upstream.read(2048)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                        self.wfile.flush()
                        # Extract latest complete JPEG frame (SOI..EOI) for instant 0ms live-grab shutter.
                        frame_buf.extend(chunk)
                        if len(frame_buf) > 131072:
                            del frame_buf[:-65536]
                        soi = frame_buf.find(b"\xff\xd8")
                        if soi != -1:
                            eoi = frame_buf.find(b"\xff\xd9", soi + 2)
                            if eoi != -1:
                                runtime.set_last_stream_jpeg(frame_buf[soi:eoi + 2], size)
                                del frame_buf[:eoi + 2]
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
                    pass
                finally:
                    runtime.set_stream_active(False)
                    try:
                        upstream.close()
                    except Exception:
                        pass
                return

            self._send_json(404, {"ok": False, "reason": "not_found"})

        def do_POST(self):
            parsed = urlparse(self.path)
            path = parsed.path

            if path == "/api/poll":
                res = runtime.poll_all_devices()
                self._send_json(200, {"ok": True, "results": res})
                return

            if path == "/api/discover":
                hostname = "xiao-pomodoro.local"
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = 0
                if length > 0:
                    body, err = self._read_json_body()
                    if err is not None:
                        self._send_json(400, {"ok": False, "reason": err})
                        return
                    hostname = str(body.get("hostname") or hostname).strip()
                code, res = runtime.discover_device(hostname=hostname)
                self._send_json(code, res)
                return

            if path == "/api/camera/stream/stop":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/camera/stream/stop", timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/wifi/scan":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/wifi/scan", timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/wifi/clear":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/wifi/clear", timeout_s=5.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/wifi/netcheck":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/wifi/netcheck", timeout_s=10.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/webhook/clear":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/webhook/clear", timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/webhook/test":
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", "/api/webhook/test", timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/mqtt/discovery":
                sent = runtime.mqtt.publish_ha_discovery()
                runtime._publish_mqtt_telemetry(force=True)
                self._send_json(200, {"ok": sent > 0, "entities_queued": sent, "mqtt": runtime.mqtt.status_snapshot()})
                return

            if path == "/api/ai/test":
                ok_t, msg_t = runtime.ai.test_connection()
                self._send_json(200 if ok_t else 502, {"ok": ok_t, "message": msg_t, "ai": runtime.ai.status_snapshot()})
                return

            if path == "/api/ai/reset":
                runtime.ai.reset_history()
                self._send_json(200, {"ok": True, "history_turns": 0})
                return

            if path == "/api/ai/live-session":
                client_ip = (self.client_address[0] if self.client_address else "")
                if client_ip not in ("127.0.0.1", "::1"):
                    self._send_json(403, {"ok": False, "reason": "loopback_only"})
                    return
                live_model = None
                voice_name = "Aoede"
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = 0
                if length > 0:
                    body, err = self._read_json_body()
                    if err is not None:
                        self._send_json(400, {"ok": False, "reason": err})
                        return
                    live_model = body.get("live_model")
                    voice_name = str(body.get("voice_name") or "Aoede")
                ctx = runtime._build_ai_device_context()
                ok_l, sess, err_l = runtime.ai.build_live_session(
                    device_context=ctx, live_model=live_model, voice_name=voice_name
                )
                if not ok_l:
                    self._send_json(400, {"ok": False, "reason": err_l})
                    return
                self._send_json(200, {"ok": True, **sess})
                return

            if path == "/api/ai/voice":
                body, err = self._read_json_body(max_bytes=2097152)
                if err is not None:
                    self._send_json(400, {"ok": False, "reason": err})
                    return
                b64 = str(body.get("audio_b64") or "").strip()
                mime = str(body.get("mime_type") or "audio/webm")
                try:
                    audio_bytes = base64.b64decode(b64)
                except Exception:
                    self._send_json(400, {"ok": False, "reason": "invalid_base64"})
                    return
                code, res = runtime.run_ai_voice(audio_bytes, mime_type=mime)
                self._send_json(code, res)
                return

            if path == "/api/ai/xiao-voice":
                sec = 4
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = 0
                if length > 0:
                    body, err = self._read_json_body()
                    if err is not None:
                        self._send_json(400, {"ok": False, "reason": err})
                        return
                    sec = body.get("seconds", 4)
                code, res = runtime.run_xiao_mic_voice(seconds=sec)
                self._send_json(code, res)
                return

            if path == "/api/ai/xiao-upload":
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = 0
                if length <= 44 or length > 524288:
                    self._send_json(400, {"ok": False, "reason": "bad_audio_length"})
                    return
                wav_bytes = self.rfile.read(length)
                def _h_int(hname):
                    try:
                        return int(self.headers.get(hname, "0"))
                    except ValueError:
                        return 0
                code, res = runtime.handle_xiao_uploaded_audio(
                    wav_bytes,
                    peak=_h_int("X-Audio-Peak"),
                    raw_peak=_h_int("X-Audio-Raw-Peak"),
                    duration_ms=_h_int("X-Audio-Duration-Ms"),
                )
                self._send_json(code, res)
                return

            if path == "/api/xiao/ai-config":
                body, err = self._read_json_body()
                if err is not None:
                    self._send_json(400, {"ok": False, "reason": err})
                    return
                # Ensure all fields are string-encoded for ESP32 flat JSON parser.
                payload = {}
                for k in ("mode", "url", "api_key", "model", "seconds"):
                    if k in body and body[k] is not None:
                        payload[k] = str(body[k])
                code, ctype, raw, hdrs = runtime.proxy_device_http(
                    "POST", "/api/ai-voice/config", body=payload, timeout_s=5.0
                )
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/xiao/ai-trigger":
                qs_sec = parse_qs(parsed.query).get("sec", [""])[0]
                tpath = f"/api/ai-voice/trigger?sec={qs_sec}" if qs_sec else "/api/ai-voice/trigger"
                code, ctype, raw, hdrs = runtime.proxy_device_http("POST", tpath, timeout_s=4.0)
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/webhook/sync":
                custom_url = None
                send_test = True
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                except ValueError:
                    length = 0
                if length > 0:
                    body, err = self._read_json_body()
                    if err is not None:
                        self._send_json(400, {"ok": False, "reason": err})
                        return
                    custom_url = body.get("url")
                    send_test = bool(body.get("test", True))
                code, res = runtime.sync_device_webhook(custom_url=custom_url, send_test=send_test)
                self._send_json(code, res)
                return

            body, err = self._read_json_body()
            if err is not None:
                self._send_json(400, {"ok": False, "reason": err})
                return

            if path == "/api/wifi/connect":
                ssid = str(body.get("ssid") or "").strip()
                password = str(body.get("password") or "")
                code, ctype, raw, hdrs = runtime.proxy_device_http(
                    "POST",
                    "/api/wifi/connect",
                    body={"ssid": ssid, "password": password},
                    timeout_s=5.0,
                )
                self._send_raw(code, ctype, raw, hdrs)
                return

            if path == "/api/events":
                if not isinstance(body.get("event"), str) or not body["event"].strip():
                    self._send_json(400, {"ok": False, "reason": "missing_event"})
                    return
                saved = runtime.db.record_event(body, source="webhook")
                # Immediately reflect physical XIAO timer transitions in cached device status (0ms lag).
                dev_id = saved["device_id"]
                existing_dev = runtime.db.get_device(dev_id)
                if existing_dev and isinstance(existing_dev.get("status"), dict):
                    st_patch = dict(existing_dev["status"])
                    changed = False
                    if "running" in body:
                        st_patch["running"] = bool(body["running"])
                        changed = True
                    if "remaining" in body and isinstance(body["remaining"], (int, float)):
                        st_patch["remaining"] = int(body["remaining"])
                        changed = True
                    if "mode" in body and isinstance(body["mode"], str):
                        st_patch["mode"] = body["mode"]
                        changed = True
                    if "done" in body and isinstance(body["done"], (int, float)):
                        st_patch["done"] = int(body["done"])
                        changed = True
                    if changed:
                        runtime.db.upsert_device(dev_id, existing_dev["host"], online=True, status_obj=st_patch)
                        runtime._last_poll_mono[dev_id] = time.monotonic()
                runtime.mqtt.publish_event(saved)
                runtime._publish_mqtt_telemetry(force=True)
                if not quiet:
                    print(
                        f"[EVENT] {saved['event']} device={saved['device_id']} "
                        f"mode={body.get('mode')} done={body.get('done')}",
                        flush=True,
                    )
                self._send_json(200, {"ok": True, "id": saved["id"], "event": saved["event"]})
                return

            if path == "/api/devices/register":
                device_id = str(body.get("device_id") or runtime.default_device_id).strip()
                host = str(body.get("host") or "").strip()
                if not device_id or not host:
                    self._send_json(400, {"ok": False, "reason": "missing_host"})
                    return
                ok, status_obj, _ = runtime.client.fetch_status(host)
                runtime.db.upsert_device(device_id, host, online=ok, status_obj=status_obj)
                self._send_json(200, {"ok": True, "device_id": device_id, "host": host, "online": ok})
                return

            if path == "/api/command":
                device_id = str(body.get("device_id") or runtime.default_device_id).strip()
                action = body.get("action")
                text = body.get("text", "")
                source = str(body.get("source") or "dashboard")
                code, res = runtime.dispatch_command(device_id, action, text, source=source)
                self._send_json(code, res)
                return

            if path == "/api/companion/state":
                state = body.get("state")
                task = body.get("task", "")
                device_id = body.get("device_id") or runtime.default_device_id
                push = bool(body.get("push", True))
                source = str(body.get("source") or "companion")
                code, res = runtime.update_companion(
                    state, task=task, device_id=device_id, push=push, source=source
                )
                self._send_json(code, res)
                return

            if path == "/api/nl/execute":
                text = body.get("text", "")
                device_id = body.get("device_id") or runtime.default_device_id
                source = str(body.get("source") or "nl")
                use_ai = bool(body.get("use_ai", True))
                code, res = runtime.execute_natural_language(
                    text, device_id=device_id, source=source, use_ai=use_ai
                )
                self._send_json(code, res)
                return

            if path == "/api/mqtt/config":
                snap = runtime.configure_mqtt(body)
                self._send_json(200, {"ok": True, "mqtt": snap})
                return

            if path == "/api/ai/config":
                snap = runtime.configure_ai(body)
                self._send_json(200, {"ok": True, "ai": snap})
                return

            if path == "/api/ai/models":
                # Allow querying live models right after pasting a key, even before saving.
                if body.get("api_key") or body.get("provider"):
                    runtime.configure_ai({**body, "enabled": True})
                ok_m, models, err_m = runtime.ai.list_models()
                self._send_json(200 if ok_m else 400, {"ok": ok_m, "models": models, "reason": err_m})
                return

            if path == "/api/ai/vision":
                prompt = body.get("prompt", "")
                size = body.get("size", "VGA")
                prefer_live = bool(body.get("prefer_live_grab", True))
                code, res = runtime.run_ai_vision(prompt=prompt, size=size, prefer_live_grab=prefer_live)
                self._send_json(code, res)
                return

            self._send_json(404, {"ok": False, "reason": "not_found"})

    return GatewayHandler


def create_gateway_server(
    host="0.0.0.0",
    port=8800,
    db_path="test-runs/gateway.db",
    device_host=None,
    device_id="xiao-pomodoro",
    poll_interval_s=5.0,
    client=None,
    ai_opener=None,
    quiet=False,
):
    db = GatewayDB(db_path)
    runtime = GatewayRuntime(
        db=db,
        client=client,
        default_device_id=device_id,
        default_host=device_host,
        poll_interval_s=poll_interval_s,
        listen_port=port,
        ai_opener=ai_opener,
    )
    server = ThreadingHTTPServer((host, port), make_handler(runtime, quiet=quiet))
    runtime.listen_port = int(server.server_address[1])
    return server, runtime


def main(argv=None):
    parser = argparse.ArgumentParser(description="XIAO Pomodoro v3.0 Local Gateway")
    parser.add_argument("--host", default="0.0.0.0", help="Bind host (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=8800, help="Port (default: 8800)")
    parser.add_argument("--db", default="test-runs/gateway.db", help="SQLite DB path")
    parser.add_argument("--device-host", default="192.168.1.6", help="XIAO LAN IP or mDNS host")
    parser.add_argument("--poll", type=float, default=2.0, help="Device poll interval seconds (0=off)")
    parser.add_argument("--mqtt-host", default=None, help="Optional MQTT broker host")
    parser.add_argument("--mqtt-port", type=int, default=1883, help="MQTT broker port (default: 1883)")
    parser.add_argument("--mqtt-user", default="", help="Optional MQTT username")
    parser.add_argument("--mqtt-pass", default="", help="Optional MQTT password")
    parser.add_argument("--mqtt-prefix", default="xiao/pomodoro", help="MQTT topic prefix")
    args = parser.parse_args(argv)

    server, runtime = create_gateway_server(
        host=args.host,
        port=args.port,
        db_path=args.db,
        device_host=args.device_host,
        poll_interval_s=args.poll,
        quiet=False,
    )
    if args.mqtt_host:
        runtime.configure_mqtt(
            {
                "enabled": True,
                "host": args.mqtt_host,
                "port": args.mqtt_port,
                "username": args.mqtt_user,
                "password": args.mqtt_pass,
                "prefix": args.mqtt_prefix,
                "ha_discovery": True,
            }
        )
    runtime.start_poller()
    print(
        f"XIAO v3.0 Gateway listening at http://127.0.0.1:{args.port}/ "
        f"(device={args.device_host}, db={args.db})",
        flush=True,
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping gateway...")
    finally:
        runtime.mqtt.stop()
        runtime.stop_poller()
        server.server_close()
        runtime.db.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
