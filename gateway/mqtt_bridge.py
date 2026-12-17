"""Zero-dependency MQTT 3.1.1 client and Home Assistant Auto-Discovery bridge.

Implements OASIS MQTT 3.1.1 over TCP (CONNECT/CONNACK, PUBLISH, SUBSCRIBE/SUBACK,
PINGREQ/PINGRESP, DISCONNECT, and LWT availability) using Python stdlib only.
"""
from datetime import datetime, timezone
import json
import queue
import select
import socket
import struct
import threading
import time

from gateway.device_client import ALLOWED_ACTIONS

# MQTT 3.1.1 Control Packet Types (high nibble)
PKT_CONNECT = 1
PKT_CONNACK = 2
PKT_PUBLISH = 3
PKT_SUBSCRIBE = 8
PKT_SUBACK = 9
PKT_PINGREQ = 12
PKT_PINGRESP = 13
PKT_DISCONNECT = 14

CONNACK_REASONS = {
    0: "accepted",
    1: "unacceptable_protocol",
    2: "identifier_rejected",
    3: "server_unavailable",
    4: "bad_credentials",
    5: "not_authorized",
}

FRIENDLY_ACTION_ALIASES = {
    "25": "SET_FOCUS_25",
    "25m": "SET_FOCUS_25",
    "25 min": "SET_FOCUS_25",
    "45": "SET_FOCUS_45",
    "45m": "SET_FOCUS_45",
    "45 min": "SET_FOCUS_45",
    "50": "SET_FOCUS_50",
    "50m": "SET_FOCUS_50",
    "50 min": "SET_FOCUS_50",
    "30%": "SET_BRIGHTNESS_30",
    "60%": "SET_BRIGHTNESS_60",
    "100%": "SET_BRIGHTNESS_100",
}


def _utc_now_iso():
    return datetime.now(timezone.utc).isoformat()


def encode_remaining_length(length):
    if length < 0:
        raise ValueError("negative remaining length")
    out = bytearray()
    while True:
        byte = length % 128
        length //= 128
        if length > 0:
            byte |= 0x80
        out.append(byte)
        if length == 0:
            break
    return bytes(out)


def encode_utf8(text):
    raw = str(text).encode("utf-8")
    return struct.pack("!H", len(raw)) + raw


def build_connect_packet(
    client_id,
    keepalive_s=30,
    username="",
    password="",
    will_topic="",
    will_message="",
    will_retain=True,
):
    var_header = encode_utf8("MQTT") + bytes([0x04])  # Protocol Level 4 = MQTT 3.1.1
    flags = 0x02  # Clean Session
    payload = bytearray(encode_utf8(client_id))

    if will_topic:
        flags |= 0x04  # Will Flag (QoS 0)
        if will_retain:
            flags |= 0x20
        payload.extend(encode_utf8(will_topic))
        payload.extend(encode_utf8(will_message))

    if username:
        flags |= 0x80
        payload.extend(encode_utf8(username))
        if password:
            flags |= 0x40
            payload.extend(encode_utf8(password))

    var_header += struct.pack("!BH", flags, int(keepalive_s))
    body = var_header + bytes(payload)
    return bytes([PKT_CONNECT << 4]) + encode_remaining_length(len(body)) + body


def build_publish_packet(topic, payload, retain=False):
    raw_payload = payload if isinstance(payload, (bytes, bytearray)) else str(payload).encode("utf-8")
    body = encode_utf8(topic) + bytes(raw_payload)
    header_byte = (PKT_PUBLISH << 4) | (0x01 if retain else 0x00)
    return bytes([header_byte]) + encode_remaining_length(len(body)) + body


def build_subscribe_packet(packet_id, topics):
    body = bytearray(struct.pack("!H", int(packet_id) & 0xFFFF))
    for topic in topics:
        body.extend(encode_utf8(topic))
        body.append(0x00)  # QoS 0
    return bytes([(PKT_SUBSCRIBE << 4) | 0x02]) + encode_remaining_length(len(body)) + bytes(body)


def build_pingreq_packet():
    return bytes([PKT_PINGREQ << 4, 0x00])


def build_disconnect_packet():
    return bytes([PKT_DISCONNECT << 4, 0x00])


def _recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("socket_closed")
        buf.extend(chunk)
    return bytes(buf)


def read_mqtt_packet(sock):
    """Read one complete MQTT 3.1.1 control packet from a blocking socket."""
    first = _recv_exact(sock, 1)[0]
    pkt_type = (first >> 4) & 0x0F
    flags = first & 0x0F

    multiplier = 1
    rem_len = 0
    for _ in range(4):
        b = _recv_exact(sock, 1)[0]
        rem_len += (b & 0x7F) * multiplier
        if (b & 0x80) == 0:
            break
        multiplier *= 128
    else:
        raise ValueError("malformed_remaining_length")

    body = _recv_exact(sock, rem_len) if rem_len > 0 else b""
    return pkt_type, flags, body


def parse_publish_body(flags, body):
    """Extract (topic, payload_str) from an inbound PUBLISH packet body."""
    if len(body) < 2:
        return None, ""
    tlen = struct.unpack("!H", body[0:2])[0]
    if 2 + tlen > len(body):
        return None, ""
    topic = body[2:2 + tlen].decode("utf-8", errors="replace")
    pos = 2 + tlen
    qos = (flags >> 1) & 0x03
    if qos > 0:
        pos += 2  # Skip Packet Identifier for QoS 1/2
    payload = body[pos:].decode("utf-8", errors="replace")
    return topic, payload


def build_ha_discovery_configs(prefix="xiao/pomodoro", device_id="xiao-pomodoro", ha_prefix="homeassistant"):
    """Build Home Assistant MQTT Discovery (topic, config_dict) pairs."""
    pfx = prefix.strip("/")
    ha = ha_prefix.strip("/")
    safe_id = device_id.replace("-", "_")
    avail_topic = f"{pfx}/availability"
    state_topic = f"{pfx}/state"
    cmd_topic = f"{pfx}/command"
    comp_cmd_topic = f"{pfx}/companion/set"

    device_meta = {
        "identifiers": [device_id],
        "name": "XIAO Pomodoro Companion",
        "manufacturer": "Seeed Studio",
        "model": "XIAO ESP32S3 Sense + Round Display",
        "sw_version": "v4.3",
    }

    configs = []

    def _add(component, obj_id, cfg):
        full = {
            "unique_id": f"{safe_id}_{obj_id}",
            "availability_topic": avail_topic,
            "payload_available": "online",
            "payload_not_available": "offline",
            "device": device_meta,
            **cfg,
        }
        configs.append((f"{ha}/{component}/{safe_id}/{obj_id}/config", full))

    # Sensors
    _add("sensor", "mode", {
        "name": "Pomodoro Mode",
        "state_topic": state_topic,
        "value_template": "{{ value_json.mode }}",
        "icon": "mdi:timer-outline",
    })
    _add("sensor", "remaining", {
        "name": "Time Remaining",
        "state_topic": state_topic,
        "value_template": "{{ value_json.remaining }}",
        "unit_of_measurement": "s",
        "device_class": "duration",
        "icon": "mdi:timer-sand",
    })
    _add("sensor", "done", {
        "name": "Focus Sessions Done",
        "state_topic": state_topic,
        "value_template": "{{ value_json.done }}",
        "state_class": "total_increasing",
        "icon": "mdi:check-circle-outline",
    })
    _add("sensor", "mic", {
        "name": "Ambient Sound",
        "state_topic": state_topic,
        "value_template": "{{ value_json.mic }}",
        "icon": "mdi:microphone",
    })
    _add("sensor", "rssi", {
        "name": "Wi-Fi Signal",
        "state_topic": state_topic,
        "value_template": "{{ value_json.rssi }}",
        "unit_of_measurement": "dBm",
        "device_class": "signal_strength",
        "entity_category": "diagnostic",
    })
    _add("sensor", "companion", {
        "name": "Coding Companion State",
        "state_topic": state_topic,
        "value_template": "{{ value_json.companion }}",
        "icon": "mdi:robot-happy-outline",
    })

    # Binary sensor
    _add("binary_sensor", "running", {
        "name": "Timer Running",
        "state_topic": state_topic,
        "value_template": "{{ 'ON' if value_json.running else 'OFF' }}",
        "payload_on": "ON",
        "payload_off": "OFF",
        "icon": "mdi:play-circle-outline",
    })

    # Action buttons
    for btn_id, name, payload, icon in (
        ("start", "Start Timer", "START", "mdi:play"),
        ("pause", "Pause Timer", "PAUSE", "mdi:pause"),
        ("reset", "Reset Timer", "RESET", "mdi:restart"),
        ("clear_stats", "Clear Done Stats", "CLEAR_STATS", "mdi:delete-sweep-outline"),
    ):
        _add("button", btn_id, {
            "name": name,
            "command_topic": cmd_topic,
            "payload_press": payload,
            "icon": icon,
        })

    # Select controls
    _add("select", "focus_duration", {
        "name": "Focus Duration",
        "state_topic": state_topic,
        "value_template": "{{ value_json.focus_minutes }} min",
        "command_topic": cmd_topic,
        "options": ["25 min", "45 min", "50 min"],
        "icon": "mdi:clock-edit-outline",
    })
    _add("select", "brightness", {
        "name": "Screen Brightness",
        "state_topic": state_topic,
        "value_template": "{{ value_json.brightness }}%",
        "command_topic": cmd_topic,
        "options": ["30%", "60%", "100%"],
        "icon": "mdi:brightness-6",
    })
    _add("select", "companion_mode", {
        "name": "Coding Companion Mode",
        "state_topic": state_topic,
        "value_template": "{{ value_json.companion }}",
        "command_topic": comp_cmd_topic,
        "options": ["idle", "thinking", "working", "done", "error"],
        "icon": "mdi:monitor-eye",
    })

    return configs


def parse_inbound_mqtt_message(topic, payload_text, prefix="xiao/pomodoro"):
    """Parse an inbound MQTT command into a structured dispatch dict or None."""
    pfx = prefix.strip("/")
    raw = str(payload_text or "").strip()
    if not raw:
        return None

    if topic == f"{pfx}/companion/set":
        try:
            obj = json.loads(raw)
            if isinstance(obj, dict) and obj.get("state"):
                return {
                    "kind": "companion",
                    "state": str(obj.get("state")).strip().lower(),
                    "task": str(obj.get("task") or "").strip(),
                }
        except json.JSONDecodeError:
            pass
        if "|" in raw:
            st, task = raw.split("|", 1)
            return {"kind": "companion", "state": st.strip().lower(), "task": task.strip()}
        return {"kind": "companion", "state": raw.lower(), "task": ""}

    if topic == f"{pfx}/command":
        # 1. JSON payload: {"action":"START","text":"..."}
        if raw.startswith("{"):
            try:
                obj = json.loads(raw)
                if isinstance(obj, dict) and isinstance(obj.get("action"), str):
                    return {
                        "kind": "command",
                        "action": obj["action"].strip(),
                        "text": str(obj.get("text") or ""),
                    }
            except json.JSONDecodeError:
                return None

        # 2. Friendly Home Assistant select alias ("45 min", "60%")
        alias = FRIENDLY_ACTION_ALIASES.get(raw.lower())
        if alias:
            return {"kind": "command", "action": alias, "text": ""}

        # 3. Plain text command: "START" or "SHOW_MESSAGE Hello"
        parts = raw.split(" ", 1)
        act = parts[0].strip().upper()
        arg = parts[1].strip() if len(parts) > 1 else ""
        if act in ALLOWED_ACTIONS:
            return {"kind": "command", "action": act, "text": arg}

    return None


class MqttBridge:
    """Background MQTT 3.1.1 bridge connecting GatewayRuntime to an MQTT / HA broker."""

    def __init__(self, on_inbound=None, device_id="xiao-pomodoro"):
        self.on_inbound = on_inbound
        self.device_id = device_id
        self._lock = threading.RLock()
        self._config = {
            "enabled": False,
            "host": "",
            "port": 1883,
            "username": "",
            "password": "",
            "prefix": "xiao/pomodoro",
            "ha_discovery": True,
            "ha_prefix": "homeassistant",
            "client_id": f"{device_id}-gw",
        }
        self._state = {
            "connected": False,
            "published_count": 0,
            "received_count": 0,
            "reconnect_count": 0,
            "last_error": "",
            "last_connected_utc": None,
            "discovery_sent": False,
        }
        self._outbox = queue.Queue(maxsize=128)
        self._stop_event = threading.Event()
        self._reload_event = threading.Event()
        self._thread = None
        self._packet_id = 1
        self._last_state_json = None
        self._last_stats_json = None

    def configure(self, cfg):
        with self._lock:
            merged = dict(self._config)
            for key in ("enabled", "host", "port", "username", "password", "prefix", "ha_discovery", "ha_prefix", "client_id"):
                if key in cfg and cfg[key] is not None:
                    merged[key] = cfg[key]
            merged["enabled"] = bool(merged["enabled"])
            merged["host"] = str(merged["host"]).strip()
            merged["port"] = max(1, min(65535, int(merged["port"] or 1883)))
            merged["prefix"] = str(merged["prefix"] or "xiao/pomodoro").strip().strip("/") or "xiao/pomodoro"
            merged["ha_prefix"] = str(merged["ha_prefix"] or "homeassistant").strip().strip("/") or "homeassistant"
            merged["ha_discovery"] = bool(merged["ha_discovery"])
            self._config = merged
            self._last_state_json = None
            self._last_stats_json = None
        self._reload_event.set()
        if self._config["enabled"] and self._config["host"]:
            self.start()

    def _get_config_public_locked(self):
        return {
            "enabled": self._config["enabled"],
            "host": self._config["host"],
            "port": self._config["port"],
            "username": self._config["username"],
            "has_password": bool(self._config["password"]),
            "prefix": self._config["prefix"],
            "ha_discovery": self._config["ha_discovery"],
            "ha_prefix": self._config["ha_prefix"],
        }

    def get_config_public(self):
        with self._lock:
            return self._get_config_public_locked()

    def status_snapshot(self):
        with self._lock:
            return {
                **self._get_config_public_locked(),
                "connected": self._state["connected"],
                "published_count": self._state["published_count"],
                "received_count": self._state["received_count"],
                "reconnect_count": self._state["reconnect_count"],
                "last_error": self._state["last_error"],
                "last_connected_utc": self._state["last_connected_utc"],
                "discovery_sent": self._state["discovery_sent"],
            }

    def start(self):
        with self._lock:
            if self._thread is not None and self._thread.is_alive():
                return
            self._stop_event.clear()
            self._thread = threading.Thread(target=self._run_loop, name="xiao-mqtt", daemon=True)
            self._thread.start()

    def stop(self):
        self._stop_event.set()
        self._reload_event.set()
        t = self._thread
        if t is not None and t.is_alive():
            t.join(timeout=3.0)
        self._thread = None

    def enqueue_publish(self, topic, payload, retain=False):
        with self._lock:
            if not self._config["enabled"] or not self._config["host"]:
                return False
        raw = payload if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False)
        try:
            self._outbox.put_nowait((topic, raw, bool(retain)))
            return True
        except queue.Full:
            return False

    def publish_state(self, state_dict, force=False):
        raw = json.dumps(state_dict, ensure_ascii=False, sort_keys=True)
        with self._lock:
            if not self._config["enabled"] or not self._config["host"]:
                return False
            if not force and raw == self._last_state_json:
                return False
            self._last_state_json = raw
            prefix = self._config["prefix"]
        return self.enqueue_publish(f"{prefix}/state", raw, retain=True)

    def publish_stats(self, stats_dict, force=False):
        raw = json.dumps(stats_dict, ensure_ascii=False, sort_keys=True)
        with self._lock:
            if not self._config["enabled"] or not self._config["host"]:
                return False
            if not force and raw == self._last_stats_json:
                return False
            self._last_stats_json = raw
            prefix = self._config["prefix"]
        return self.enqueue_publish(f"{prefix}/stats", raw, retain=True)

    def publish_event(self, event_dict):
        with self._lock:
            if not self._config["enabled"] or not self._config["host"]:
                return False
            prefix = self._config["prefix"]
        return self.enqueue_publish(f"{prefix}/event", event_dict, retain=False)

    def publish_ha_discovery(self):
        with self._lock:
            if not self._config["enabled"] or not self._config["host"]:
                return 0
            prefix = self._config["prefix"]
            ha_prefix = self._config["ha_prefix"]
        configs = build_ha_discovery_configs(prefix=prefix, device_id=self.device_id, ha_prefix=ha_prefix)
        sent = 0
        for topic, cfg in configs:
            if self.enqueue_publish(topic, cfg, retain=True):
                sent += 1
        with self._lock:
            self._state["discovery_sent"] = sent > 0
        return sent

    def _next_pkt_id(self):
        pid = self._packet_id
        self._packet_id = 1 if self._packet_id >= 65535 else self._packet_id + 1
        return pid

    def _run_loop(self):
        backoff = 2.0
        while not self._stop_event.is_set():
            self._reload_event.clear()
            with self._lock:
                cfg = dict(self._config)
            if not cfg["enabled"] or not cfg["host"]:
                with self._lock:
                    self._state["connected"] = False
                self._reload_event.wait(1.0)
                continue

            sock = None
            try:
                sock = socket.create_connection((cfg["host"], cfg["port"]), timeout=5.0)
                sock.settimeout(5.0)
                avail_topic = f"{cfg['prefix']}/availability"
                conn_pkt = build_connect_packet(
                    client_id=cfg["client_id"],
                    keepalive_s=30,
                    username=cfg["username"],
                    password=cfg["password"],
                    will_topic=avail_topic,
                    will_message="offline",
                    will_retain=True,
                )
                sock.sendall(conn_pkt)
                pkt_type, _, body = read_mqtt_packet(sock)
                if pkt_type != PKT_CONNACK or len(body) < 2 or body[1] != 0:
                    rc = body[1] if len(body) >= 2 else -1
                    reason = CONNACK_REASONS.get(rc, f"connack_{rc}")
                    raise ConnectionError(f"broker_rejected: {reason}")

                # Subscribe to command & companion topics
                sub_topics = [f"{cfg['prefix']}/command", f"{cfg['prefix']}/companion/set"]
                sock.sendall(build_subscribe_packet(self._next_pkt_id(), sub_topics))

                # Publish online availability + HA discovery
                sock.sendall(build_publish_packet(avail_topic, "online", retain=True))
                with self._lock:
                    self._state["connected"] = True
                    self._state["last_error"] = ""
                    self._state["last_connected_utc"] = _utc_now_iso()
                    self._state["published_count"] += 1
                backoff = 2.0

                if cfg["ha_discovery"]:
                    for d_topic, d_cfg in build_ha_discovery_configs(
                        prefix=cfg["prefix"], device_id=self.device_id, ha_prefix=cfg["ha_prefix"]
                    ):
                        sock.sendall(
                            build_publish_packet(d_topic, json.dumps(d_cfg, ensure_ascii=False), retain=True)
                        )
                        with self._lock:
                            self._state["published_count"] += 1
                    with self._lock:
                        self._state["discovery_sent"] = True

                # Re-push cached state/stats on reconnect
                with self._lock:
                    cached_state = self._last_state_json
                    cached_stats = self._last_stats_json
                if cached_state:
                    sock.sendall(build_publish_packet(f"{cfg['prefix']}/state", cached_state, retain=True))
                if cached_stats:
                    sock.sendall(build_publish_packet(f"{cfg['prefix']}/stats", cached_stats, retain=True))

                last_ping = time.monotonic()
                while not self._stop_event.is_set() and not self._reload_event.is_set():
                    # Flush queued outbound messages
                    while True:
                        try:
                            topic, raw, retain = self._outbox.get_nowait()
                        except queue.Empty:
                            break
                        sock.sendall(build_publish_packet(topic, raw, retain=retain))
                        with self._lock:
                            self._state["published_count"] += 1

                    now = time.monotonic()
                    if now - last_ping >= 20.0:
                        sock.sendall(build_pingreq_packet())
                        last_ping = now

                    readable, _, _ = select.select([sock], [], [], 0.2)
                    if readable:
                        sock.settimeout(3.0)
                        ptype, pflags, pbody = read_mqtt_packet(sock)
                        if ptype == PKT_PUBLISH:
                            in_topic, in_payload = parse_publish_body(pflags, pbody)
                            with self._lock:
                                self._state["received_count"] += 1
                            parsed = parse_inbound_mqtt_message(in_topic, in_payload, prefix=cfg["prefix"])
                            if parsed is not None and self.on_inbound is not None:
                                try:
                                    self.on_inbound(parsed)
                                except Exception:
                                    pass

                # Graceful disconnect on stop/reload
                try:
                    sock.sendall(build_publish_packet(avail_topic, "offline", retain=True))
                    sock.sendall(build_disconnect_packet())
                except OSError:
                    pass
            except Exception as exc:
                with self._lock:
                    self._state["connected"] = False
                    self._state["last_error"] = str(exc)
                    self._state["reconnect_count"] += 1
                if not self._stop_event.is_set() and not self._reload_event.is_set():
                    self._reload_event.wait(backoff)
                    backoff = min(30.0, backoff * 1.8)
            finally:
                with self._lock:
                    self._state["connected"] = False
                if sock is not None:
                    try:
                        sock.close()
                    except OSError:
                        pass
