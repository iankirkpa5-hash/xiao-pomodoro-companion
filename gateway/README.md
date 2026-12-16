# XIAO Pomodoro v3.0 Local Gateway & Coding Companion

Zero-dependency Python (`stdlib` + `sqlite3`) local gateway for **XIAO ESP32S3 Sense + Round Display**.
It turns the standalone Pomodoro desk terminal into a persistent focus-analytics hub and an AI/shell **Coding Companion** while keeping the XIAO firmware offline-safe and strictly allowlisted.

## Features

- **SQLite WAL Persistence (`gateway/db.py`)**: Stores device snapshots, inbound Pomodoro webhooks, Coding Companion events, command audit logs, and 7-day focus summaries (default DB: `test-runs/gateway.db`, git-ignored).
- **Proxy-Free LAN Client (`gateway/device_client.py`)**: Talks directly to `http://<XIAO_IP>/api/status` and `POST /api/command` using `ProxyHandler({})` so local Clash/system proxies never break LAN requests.
- **Multi-Threaded REST API + Poller (`gateway/server.py`)**: Polls device health, ingests XIAO outbound webhooks (`POST /api/events`), dispatches allowlisted remote commands (`POST /api/command`), and serves the v3.1 Web Control Room (`gateway/static/index.html`).
- **Coding Companion CLI (`gateway/companion_hook.py`)**: Push `thinking / working / done / error / idle` states to the XIAO Round Display (`SHOW_MESSAGE`, <=32 ASCII chars) or wrap any build/test command automatically.

## Quick Start

Start the gateway (using PlatformIO's Python 3.11 or any system Python 3.9+):

```powershell
python gateway/server.py --device-host 192.168.1.6 --port 8800
```

Open the Web Control Room in your browser:

- **Control Room**: `http://127.0.0.1:8800/`
- **Health Check**: `http://127.0.0.1:8800/api/health`
- **Overview JSON**: `http://127.0.0.1:8800/api/overview`

## Coding Companion CLI (`companion_hook.py`)

Push status directly to the gateway and XIAO Round Display:

```powershell
python gateway/companion_hook.py status thinking "Reviewing PR"
python gateway/companion_hook.py status working "Building FW"
python gateway/companion_hook.py status done "Tests green"
python gateway/companion_hook.py status error "Build failed"
python gateway/companion_hook.py status idle
```

Wrap any shell command (`Working` -> `Done <elapsed>s` or `Error rc=<code>`, preserving the exact exit code even if the gateway is offline):

```powershell
python gateway/companion_hook.py run --label "UnitTests" -- python -m unittest discover -s tools/tests
```

Send an allowlisted remote command via the gateway:

```powershell
python gateway/companion_hook.py cmd START
python gateway/companion_hook.py cmd SHOW_MESSAGE "Take a break"
```

Environment variable override: set `XIAO_GATEWAY_URL` (default `http://127.0.0.1:8800`) to point hooks at another host/port.

## Optional: Connect XIAO Outbound Webhook to Gateway

On the XIAO serial console (`115200 baud`), configure the webhook target to your PC's LAN IP (make sure Windows Firewall allows inbound TCP on port `8800` for your Private LAN):

```text
WEBHOOK SET http://<PC_LAN_IP>:8800/api/events
WEBHOOK TEST
```

## REST API Summary

| Method | Path | Purpose |
| --- | --- | --- |
| `GET` | `/` | v3.1 Gateway Web Control Room |
| `GET` | `/api/health` | Gateway health & DB status |
| `GET` | `/api/overview?days=7` | Live devices, 7-day stats, recent events/commands, companion state |
| `GET` | `/api/stats/daily?days=7` | Daily focus completion & companion event buckets |
| `GET` | `/api/events?limit=40` | Recent persisted events |
| `POST` | `/api/events` | Webhook receiver (`{"device":"...","event":"FOCUS_COMPLETED",...}`) |
| `POST` | `/api/devices/register` | Register/update a XIAO host (`{"device_id":"xiao-pomodoro","host":"192.168.1.6"}`) |
| `POST` | `/api/poll` | Immediately poll all registered devices |
| `POST` | `/api/command` | Dispatch allowlisted command (`{"action":"START"}` or `{"action":"SHOW_MESSAGE","text":"Hi"}`) |
| `POST` | `/api/companion/state` | Update companion state & optionally push to XIAO LCD (`{"state":"working","task":"Tests","push":true}`) |
