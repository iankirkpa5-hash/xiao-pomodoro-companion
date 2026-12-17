import json
from pathlib import Path
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
from urllib.request import ProxyHandler, Request, build_opener

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from gateway.mqtt_bridge import (
    PKT_CONNACK,
    PKT_CONNECT,
    PKT_DISCONNECT,
    PKT_PINGREQ,
    PKT_PINGRESP,
    PKT_PUBLISH,
    PKT_SUBACK,
    PKT_SUBSCRIBE,
    build_connect_packet,
    build_ha_discovery_configs,
    build_publish_packet,
    encode_remaining_length,
    parse_inbound_mqtt_message,
    parse_publish_body,
    read_mqtt_packet,
)
from gateway.server import create_gateway_server


class MiniMqttBroker:
    """Minimal in-memory MQTT 3.1.1 TCP broker for deterministic loopback verification."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.sock.settimeout(0.5)
        self.port = self.sock.getsockname()[1]
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self.published = []  # list of (topic, payload_str, retain)
        self.subscriptions = []
        self._clients = []
        self._thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._thread.start()

    def close(self):
        self._stop.set()
        with self._lock:
            for c in self._clients:
                try:
                    c.close()
                except OSError:
                    pass
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)

    def inject_publish(self, topic, payload):
        pkt = build_publish_packet(topic, payload, retain=False)
        with self._lock:
            for c in list(self._clients):
                try:
                    c.sendall(pkt)
                except OSError:
                    pass

    def _accept_loop(self):
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            conn.settimeout(2.0)
            with self._lock:
                self._clients.append(conn)
            threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()

    def _handle_client(self, conn):
        try:
            while not self._stop.is_set():
                try:
                    ptype, flags, body = read_mqtt_packet(conn)
                except socket.timeout:
                    continue
                if ptype == PKT_CONNECT:
                    conn.sendall(bytes([PKT_CONNACK << 4, 2, 0, 0]))
                elif ptype == PKT_SUBSCRIBE:
                    pid = struct.unpack("!H", body[0:2])[0]
                    pos = 2
                    topics = []
                    while pos + 2 <= len(body):
                        tlen = struct.unpack("!H", body[pos:pos + 2])[0]
                        pos += 2
                        topics.append(body[pos:pos + tlen].decode("utf-8"))
                        pos += tlen + 1
                    with self._lock:
                        self.subscriptions.extend(topics)
                    suback_body = struct.pack("!H", pid) + bytes([0] * len(topics))
                    conn.sendall(bytes([PKT_SUBACK << 4, len(suback_body)]) + suback_body)
                elif ptype == PKT_PUBLISH:
                    topic, payload = parse_publish_body(flags, body)
                    retain = bool(flags & 0x01)
                    with self._lock:
                        self.published.append((topic, payload, retain))
                elif ptype == PKT_PINGREQ:
                    conn.sendall(bytes([PKT_PINGRESP << 4, 0]))
                elif ptype == PKT_DISCONNECT:
                    break
        except Exception:
            pass
        finally:
            with self._lock:
                if conn in self._clients:
                    self._clients.remove(conn)
            try:
                conn.close()
            except OSError:
                pass


class FakeXiaoClient:
    def __init__(self):
        self.commands = []
        self.status_payload = {
            "device": "xiao-pomodoro",
            "mode": "Focus",
            "running": False,
            "remaining": 1500,
            "done": 5,
            "focus_minutes": 25,
            "brightness": 60,
            "mic": "Quiet",
            "wifi": {"connected": True, "rssi": -42, "ip": "192.168.1.6"},
            "companion": {"active": False, "state": "idle", "task": ""},
        }

    def fetch_status(self, host):
        return True, dict(self.status_payload), "ok"

    def send_command(self, host, action, text=None):
        self.commands.append({"action": action, "text": text})
        if action == "START":
            self.status_payload["running"] = True
        elif action == "SET_FOCUS_45":
            self.status_payload["focus_minutes"] = 45
        return {"ok": True, "applied": True, "http_status": 200, "reason": "applied"}


class MqttCodecAndDiscoveryTests(unittest.TestCase):
    def test_remaining_length_and_packet_codec(self):
        self.assertEqual(encode_remaining_length(0), b"\x00")
        self.assertEqual(encode_remaining_length(127), b"\x7f")
        self.assertEqual(encode_remaining_length(128), b"\x80\x01")
        self.assertEqual(encode_remaining_length(321), b"\xc1\x02")

        pkt = build_connect_packet(
            "xiao-test",
            username="ha",
            password="secret",
            will_topic="xiao/pomodoro/availability",
            will_message="offline",
        )
        self.assertEqual(pkt[0] >> 4, PKT_CONNECT)
        self.assertIn(b"MQTT", pkt)
        self.assertIn(b"xiao/pomodoro/availability", pkt)

    def test_ha_discovery_entities(self):
        configs = build_ha_discovery_configs("xiao/pomodoro", "xiao-pomodoro")
        self.assertEqual(len(configs), 14)
        topics = [t for t, _ in configs]
        self.assertIn("homeassistant/sensor/xiao_pomodoro/done/config", topics)
        self.assertIn("homeassistant/binary_sensor/xiao_pomodoro/running/config", topics)
        self.assertIn("homeassistant/button/xiao_pomodoro/start/config", topics)
        self.assertIn("homeassistant/select/xiao_pomodoro/focus_duration/config", topics)
        self.assertIn("homeassistant/select/xiao_pomodoro/companion_mode/config", topics)
        for _, cfg in configs:
            self.assertEqual(cfg["availability_topic"], "xiao/pomodoro/availability")
            self.assertEqual(cfg["device"]["identifiers"], ["xiao-pomodoro"])

    def test_inbound_command_parser(self):
        self.assertEqual(
            parse_inbound_mqtt_message("xiao/pomodoro/command", "START"),
            {"kind": "command", "action": "START", "text": ""},
        )
        self.assertEqual(
            parse_inbound_mqtt_message("xiao/pomodoro/command", "45 min"),
            {"kind": "command", "action": "SET_FOCUS_45", "text": ""},
        )
        self.assertEqual(
            parse_inbound_mqtt_message("xiao/pomodoro/command", "60%"),
            {"kind": "command", "action": "SET_BRIGHTNESS_60", "text": ""},
        )
        self.assertEqual(
            parse_inbound_mqtt_message("xiao/pomodoro/command", '{"action":"SHOW_MESSAGE","text":"Hi HA"}'),
            {"kind": "command", "action": "SHOW_MESSAGE", "text": "Hi HA"},
        )
        self.assertEqual(
            parse_inbound_mqtt_message("xiao/pomodoro/companion/set", '{"state":"working","task":"HA"}'),
            {"kind": "companion", "state": "working", "task": "HA"},
        )
        self.assertIsNone(parse_inbound_mqtt_message("xiao/pomodoro/command", "FORMAT_FLASH"))


class MqttGatewayEndToEndTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.broker = MiniMqttBroker()
        self.client = FakeXiaoClient()
        self.server, self.runtime = create_gateway_server(
            host="127.0.0.1",
            port=0,
            db_path=Path(self._tmp.name) / "gw_mqtt.db",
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
        self.broker.close()
        self._tmp.cleanup()

    def _post(self, path, payload=None):
        raw = json.dumps(payload).encode("utf-8") if payload is not None else b""
        req = Request(
            self.base_url + path,
            data=raw,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with self.opener.open(req, timeout=3.0) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))

    def _get(self, path):
        with self.opener.open(self.base_url + path, timeout=3.0) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))

    def test_mqtt_connect_discovery_state_and_reverse_control(self):
        # Poll once so device status is cached
        self._post("/api/poll")

        # Configure MQTT bridge to talk to our local TCP 3.1.1 broker
        code, res = self._post(
            "/api/mqtt/config",
            {
                "enabled": True,
                "host": "127.0.0.1",
                "port": self.broker.port,
                "username": "xiao",
                "password": "secret-password",
                "prefix": "xiao/pomodoro",
                "ha_discovery": True,
            },
        )
        self.assertEqual(code, 200)
        self.assertTrue(res["ok"])
        self.assertTrue(res["mqtt"]["has_password"])
        self.assertNotIn("password", res["mqtt"])

        # Wait up to 3s for MQTT handshake + 14 HA discovery topics + state/stats
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            if self.runtime.mqtt.status_snapshot()["connected"] and len(self.broker.published) >= 16:
                break
            time.sleep(0.05)

        snap = self.runtime.mqtt.status_snapshot()
        self.assertTrue(snap["connected"])
        self.assertTrue(snap["discovery_sent"])
        self.assertIn("xiao/pomodoro/command", self.broker.subscriptions)
        self.assertIn("xiao/pomodoro/companion/set", self.broker.subscriptions)

        pub_topics = [t for t, _, _ in self.broker.published]
        self.assertIn("xiao/pomodoro/availability", pub_topics)
        self.assertIn("xiao/pomodoro/state", pub_topics)
        self.assertIn("xiao/pomodoro/stats", pub_topics)
        self.assertIn("homeassistant/sensor/xiao_pomodoro/done/config", pub_topics)

        # Ingest webhook event -> published to xiao/pomodoro/event
        self._post("/api/events", {"device": "xiao-pomodoro", "event": "FOCUS_COMPLETED", "done": 6})
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            if any(t == "xiao/pomodoro/event" for t, _, _ in self.broker.published):
                break
            time.sleep(0.05)
        self.assertTrue(any(t == "xiao/pomodoro/event" for t, _, _ in self.broker.published))

        # Reverse control: broker publishes Home Assistant select + button + companion state -> Gateway -> XIAO
        self.client.commands.clear()
        self.broker.inject_publish("xiao/pomodoro/command", "45 min")
        self.broker.inject_publish("xiao/pomodoro/command", "START")
        self.broker.inject_publish("xiao/pomodoro/companion/set", '{"state":"working","task":"HA Flow"}')

        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            if len(self.client.commands) >= 3:
                break
            time.sleep(0.05)

        actions = [(c["action"], c["text"]) for c in self.client.commands]
        self.assertIn(("SET_FOCUS_45", ""), actions)
        self.assertIn(("START", ""), actions)
        self.assertIn(("SET_COMPANION", "working|HA Flow"), actions)


if __name__ == "__main__":
    unittest.main()
