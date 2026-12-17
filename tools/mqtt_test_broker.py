#!/usr/bin/env python3
"""Lightweight local MQTT 3.1.1 test broker + Home Assistant Simulator UI.

Zero external dependencies (Python stdlib only). Lets you test Gateway v2.2
MQTT & Home Assistant Auto-Discovery end-to-end without installing Mosquitto/HA.

Usage:
  python tools/mqtt_test_broker.py --mqtt-port 1883 --ui-port 1884
"""
import argparse
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import socket
import struct
import sys
import threading

REPO_ROOT = Path(__file__).resolve().parents[1]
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
    build_publish_packet,
    parse_publish_body,
    read_mqtt_packet,
)

SIM_UI_HTML = r"""<!doctype html>
<html lang="zh-Hant">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Local MQTT Broker & Home Assistant Simulator</title>
<style>
:root{--bg:#07111e;--card:#0f1d33;--panel:#091322;--border:#213754;--ink:#eef5fb;--muted:#8aa6c4;--teal:#26a5be;--blue:#4fa6f8;--green:#45b86e;--amber:#f3b54d;--red:#e55b52}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);font-family:system-ui,-apple-system,"Segoe UI","Noto Sans TC",sans-serif;padding:16px}
.shell{max-width:1200px;margin:0 auto;display:flex;flex-direction:column;gap:14px}
.top{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:12px 16px;display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:10px}
.brand{font-size:16px;font-weight:800}
.pill{font-size:12px;padding:3px 10px;border-radius:999px;background:#162741;color:var(--muted)}
.pill.ok{background:rgba(69,184,110,.18);color:#7ee6a1}
.grid{display:grid;grid-template-columns:1fr 1.15fr;gap:14px}
@media(max-width:900px){.grid{grid-template-columns:1fr}}
.card{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:14px;display:flex;flex-direction:column;gap:10px}
.title{font-size:14px;font-weight:700}
.row{display:flex;gap:7px;flex-wrap:wrap}
button{flex:1;min-width:74px;border:1px solid var(--border);background:#15253d;color:var(--ink);padding:8px 10px;border-radius:9px;font-size:12px;font-weight:600;cursor:pointer}
button:hover{border-color:var(--blue)}
button.green{background:var(--green);border-color:var(--green);color:#04190c}
button.blue{background:var(--blue);border-color:var(--blue);color:#041221}
button.amber{background:var(--amber);border-color:var(--amber);color:#201302}
button.warn{background:rgba(229,91,82,.16);border-color:rgba(229,91,82,.45);color:#ff9f99}
input{flex:1;min-width:140px;background:var(--panel);border:1px solid var(--border);color:var(--ink);border-radius:9px;padding:8px 10px;font-size:12px}
.entities{display:grid;grid-template-columns:repeat(auto-fill,minmax(160px,1fr));gap:8px}
.ent{background:var(--panel);border:1px solid #1a2d47;border-radius:10px;padding:8px 10px}
.ent small{display:block;font-size:10.5px;color:var(--muted)}
.ent b{display:block;font-size:13px;margin-top:2px;color:#8ee8ff}
.log{max-height:300px;overflow:auto;background:var(--panel);border:1px solid #1a2d47;border-radius:10px;padding:8px;font-family:ui-monospace,Consolas,monospace;font-size:11.5px;line-height:1.5}
.log-row{border-bottom:1px solid #14243a;padding:4px 0;word-break:break-all}
.t-name{color:#7ee6a1;font-weight:700}
.muted{color:var(--muted);font-size:12px}
</style>
</head>
<body>
<div class="shell">
  <div class="top">
    <div>
      <div class="brand">本機 MQTT 3.1.1 測試 Broker & Home Assistant 模擬器</div>
      <div class="muted">先到控制室 <a href="http://127.0.0.1:8800/" target="_blank" style="color:#7ee6a1">http://127.0.0.1:8800/</a> 最下方填 <code>127.0.0.1</code> / <code>1883</code> 點「儲存並連線 MQTT」</div>
    </div>
    <span id="connPill" class="pill">Clients: 0</span>
  </div>

  <div class="grid">
    <div class="card">
      <div class="title">模擬 Home Assistant 反向控制 XIAO（發送真實 MQTT 封包）</div>
      <div class="muted">點擊以下按鈕會透過 MQTT <code>xiao/pomodoro/command</code> 與 <code>companion/set</code> 送到 Gateway → 控制桌上實體 XIAO！</div>
      <div class="row">
        <button class="green" onclick="pub('xiao/pomodoro/command','START')">HA: Start</button>
        <button onclick="pub('xiao/pomodoro/command','PAUSE')">HA: Pause</button>
        <button class="warn" onclick="pub('xiao/pomodoro/command','RESET')">HA: Reset</button>
      </div>
      <div class="row">
        <button onclick="pub('xiao/pomodoro/command','25 min')">Select: 25 min</button>
        <button onclick="pub('xiao/pomodoro/command','45 min')">Select: 45 min</button>
        <button onclick="pub('xiao/pomodoro/command','30%')">Bright: 30%</button>
        <button onclick="pub('xiao/pomodoro/command','100%')">Bright: 100%</button>
      </div>
      <div class="row">
        <button class="blue" onclick="pub('xiao/pomodoro/companion/set',JSON.stringify({state:'thinking',task:'From HA MQTT'}))">Companion: Thinking</button>
        <button class="amber" onclick="pub('xiao/pomodoro/companion/set',JSON.stringify({state:'working',task:'HA Automation'}))">Companion: Working</button>
        <button class="green" onclick="pub('xiao/pomodoro/companion/set',JSON.stringify({state:'done',task:'MQTT Success!'}))">Companion: Done</button>
        <button onclick="pub('xiao/pomodoro/companion/set','idle')">Companion: Idle</button>
      </div>
      <div class="row">
        <input id="customTopic" value="xiao/pomodoro/command" placeholder="Topic">
        <input id="customPayload" value="SHOW_MESSAGE Hello from MQTT!" placeholder="Payload">
        <button class="blue" style="flex:0 0 auto" onclick="pub($('customTopic').value,$('customPayload').value)">發送 MQTT</button>
      </div>

      <div class="title" style="margin-top:6px">自動發現的 Home Assistant 實體（<span id="haCount">0</span>）</div>
      <div id="haList" class="entities"><div class="muted">等待 Gateway 連線並推送 Discovery...</div></div>
    </div>

    <div class="card">
      <div class="title">即時設備狀態（<code>xiao/pomodoro/state</code>）</div>
      <div id="stateGrid" class="entities"><div class="muted">尚未收到狀態封包</div></div>
      <div class="title" style="margin-top:6px">即時 MQTT 封包日誌（最新在前）</div>
      <div id="logBox" class="log"></div>
    </div>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
async function pub(topic,payload){
  await fetch('/api/publish',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({topic,payload})});
  poll();
}
async function poll(){
  try{
    const r=await fetch('/api/state',{cache:'no-store'});
    const d=await r.json();
    $('connPill').textContent=`MQTT Clients: ${d.clients} · HA Entities: ${d.ha_entities.length} · Msgs: ${d.total_messages}`;
    $('connPill').className='pill '+(d.clients>0?'ok':'');
    $('haCount').textContent=d.ha_entities.length;
    if(d.ha_entities.length){
      $('haList').innerHTML=d.ha_entities.map(e=>`<div class="ent"><small>${e.component}</small><b>${e.name}</b><small>${e.unique_id}</small></div>`).join('');
    }
    if(d.latest_state){
      const s=d.latest_state;
      const items=[
        ['Availability',d.availability||'--'],['Mode',s.mode],['Running',s.running?'ON':'OFF'],
        ['Remaining',s.remaining+'s'],['Done',s.done],['Brightness',s.brightness+'%'],
        ['Mic',s.mic],['RSSI',s.rssi+' dBm'],['Companion',s.companion]
      ];
      $('stateGrid').innerHTML=items.map(([k,v])=>`<div class="ent"><small>${k}</small><b>${v}</b></div>`).join('');
    }
    $('logBox').innerHTML=(d.messages||[]).map(m=>`<div class="log-row"><span class="muted">[${m.ts}]</span> <span class="t-name">${m.topic}</span> ${m.retain?'<span class="muted">(R)</span> ':''}${m.payload.replace(/</g,'&lt;')}</div>`).join('')||'<div class="muted">等待封包中...</div>';
  }catch(_){}
}
poll();
setInterval(poll,1000);
</script>
</body>
</html>
"""


class LocalTestBroker:
    def __init__(self, host="127.0.0.1", port=1883):
        self.host = host
        self.port = port
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind((host, port))
        self._sock.listen(16)
        self._sock.settimeout(0.5)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._clients = {}  # conn -> set(topics)
        self._retained = {}  # topic -> payload
        self._messages = []  # newest first, max 120
        self._total = 0
        self._thread = threading.Thread(target=self._accept_loop, name="mqtt-broker", daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        with self._lock:
            for c in list(self._clients.keys()):
                try:
                    c.close()
                except OSError:
                    pass
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)

    def publish_from_ui(self, topic, payload):
        self._record_and_route(topic, payload, retain=False, sender=None)

    def snapshot(self):
        with self._lock:
            ha = []
            latest_state = None
            avail = None
            for topic, payload in sorted(self._retained.items()):
                if topic.startswith("homeassistant/") and topic.endswith("/config"):
                    parts = topic.split("/")
                    comp = parts[1] if len(parts) > 1 else "entity"
                    try:
                        cfg = json.loads(payload)
                        ha.append({
                            "component": comp,
                            "name": cfg.get("name", topic),
                            "unique_id": cfg.get("unique_id", ""),
                        })
                    except Exception:
                        pass
                elif topic.endswith("/state"):
                    try:
                        latest_state = json.loads(payload)
                    except Exception:
                        pass
                elif topic.endswith("/availability"):
                    avail = payload
            return {
                "clients": len(self._clients),
                "total_messages": self._total,
                "ha_entities": ha,
                "latest_state": latest_state,
                "availability": avail,
                "messages": list(self._messages[:60]),
            }

    def _record_and_route(self, topic, payload, retain=False, sender=None):
        ts = datetime.now(timezone.utc).strftime("%H:%M:%S")
        pkt = build_publish_packet(topic, payload, retain=retain)
        with self._lock:
            self._total += 1
            if retain:
                self._retained[topic] = payload
            preview = payload if len(payload) <= 220 else (payload[:220] + "...")
            self._messages.insert(0, {"ts": ts, "topic": topic, "payload": preview, "retain": retain})
            del self._messages[120:]
            targets = [c for c, subs in self._clients.items() if c is not sender and topic in subs]
        for c in targets:
            try:
                c.sendall(pkt)
            except OSError:
                pass

    def _accept_loop(self):
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            conn.settimeout(2.0)
            with self._lock:
                self._clients[conn] = set()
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
                        if conn in self._clients:
                            self._clients[conn].update(topics)
                    suback_body = struct.pack("!H", pid) + bytes([0] * len(topics))
                    conn.sendall(bytes([PKT_SUBACK << 4, len(suback_body)]) + suback_body)
                elif ptype == PKT_PUBLISH:
                    topic, payload = parse_publish_body(flags, body)
                    retain = bool(flags & 0x01)
                    if topic:
                        self._record_and_route(topic, payload, retain=retain, sender=conn)
                elif ptype == PKT_PINGREQ:
                    conn.sendall(bytes([PKT_PINGRESP << 4, 0]))
                elif ptype == PKT_DISCONNECT:
                    break
        except Exception:
            pass
        finally:
            with self._lock:
                self._clients.pop(conn, None)
            try:
                conn.close()
            except OSError:
                pass


def make_ui_handler(broker):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            if self.path == "/" or self.path.startswith("/index.html"):
                raw = SIM_UI_HTML.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return
            if self.path == "/api/state":
                raw = json.dumps(broker.snapshot(), ensure_ascii=False).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(raw)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(raw)
                return
            self.send_response(404)
            self.end_headers()

        def do_POST(self):
            if self.path == "/api/publish":
                length = int(self.headers.get("Content-Length", "0") or 0)
                body = json.loads(self.rfile.read(length).decode("utf-8"))
                topic = str(body.get("topic") or "").strip()
                payload = str(body.get("payload") or "")
                if topic:
                    broker.publish_from_ui(topic, payload)
                raw = b'{"ok":true}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return
            self.send_response(404)
            self.end_headers()

    return Handler


def main():
    parser = argparse.ArgumentParser(description="Local MQTT 3.1.1 test broker + Home Assistant Simulator UI")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--mqtt-port", type=int, default=1883)
    parser.add_argument("--ui-port", type=int, default=1884)
    args = parser.parse_args()

    broker = LocalTestBroker(args.host, args.mqtt_port)
    broker.start()
    http_srv = ThreadingHTTPServer((args.host, args.ui_port), make_ui_handler(broker))
    print(
        f"Local MQTT Test Broker listening on {args.host}:{args.mqtt_port} | "
        f"HA Simulator UI at http://{args.host}:{args.ui_port}/",
        flush=True,
    )
    try:
        http_srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        http_srv.server_close()
        broker.stop()


if __name__ == "__main__":
    main()
