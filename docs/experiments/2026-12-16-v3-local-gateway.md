# Experiment Log: v3.0 Local Python Gateway, SQLite Focus Analytics & Coding Companion

- **Date**: 2026-12-16
- **Branch**: `feature/v3-local-gateway` (based on `main` `58aa767`)
- **Hardware**: Seeed Studio XIAO ESP32S3 Sense + Round Display (`COM11`, LAN IP `192.168.1.6`, firmware `58aa767`)
- **Host Runtime**: Windows 11, Python 3.11.7 (`stdlib` + `sqlite3`, zero external pip dependencies)

## Goal

Build the v3.0 local companion gateway so the standalone XIAO Pomodoro terminal gains:
1. Persistent SQLite (WAL) event, command, device, and 7-day focus analytics storage (`gateway/db.py`).
2. Proxy-free LAN communication with strict 11-command allowlist validation (`gateway/device_client.py`).
3. Multi-threaded REST API, periodic device poller, webhook receiver (`POST /api/events`), and v3.1 Web Control Room (`gateway/server.py`, `gateway/static/index.html`).
4. Coding Companion CLI & shell command wrapper (`gateway/companion_hook.py`) pushing `Thinking / Working / Done / Error / Idle` banners to the XIAO Round Display via `SHOW_MESSAGE`.

## Verification

### 1. Automated Unit & Integration Tests

Command:
```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" -m unittest discover -s tools/tests -p "test_*.py" -v
```

Result:
- `Ran 68 tests in 5.162s — OK (skipped=4)`
- Includes 10 new tests in `tools/tests/test_gateway.py` covering `GatewayDB`, `validate_command`, `format_companion_message`, HTTP API endpoints (`/`, `/api/health`, `/api/poll`, `/api/events`, `/api/command`, `/api/companion/state`, `/api/overview`), and `companion_hook.run_wrapped_command` (success, non-zero exit preservation, and offline-gateway resilience).

### 2. Live Hardware End-to-End Verification (`192.168.1.6`)

Gateway started via:
```powershell
python gateway/server.py --device-host 192.168.1.6 --port 8800
```

Observed results against the live XIAO ESP32S3 on LAN:
- `GET http://127.0.0.1:8800/` -> `200 OK` (`13225` bytes HTML dashboard).
- `GET http://127.0.0.1:8800/api/health` -> `200 OK` (`{"ok": true, "db": "test-runs\\gateway.db", "devices": 1}`).
- `POST http://127.0.0.1:8800/api/poll` -> `200 OK`, device `xiao-pomodoro` (`192.168.1.6`) `online: true`, live `RSSI: -46 dBm`, `done_count: 11`.
- `python gateway/companion_hook.py status thinking "v3 Gateway"` -> `HTTP 200`, pushed `Think: v3 Gateway` to XIAO Round Display (`applied: true, reason: "message_shown"`).
- `python gateway/companion_hook.py run --label "v3Check" -- python -c "print('v3 ok')"` -> exited `0`, pushed `Work: v3Check` (`HTTP 200, applied: true`) followed by `Done: v3Check 0s` (`HTTP 200, applied: true`) to XIAO Round Display.
- `POST http://127.0.0.1:8800/api/events` (`FOCUS_COMPLETED`) -> `200 OK` (`id: 1`), reflected in `GET /api/overview` `daily_stats` and persisted in `test-runs/gateway.db`.

## Key Design Notes

- **Proxy Isolation**: Both `gateway/device_client.py` and `gateway/companion_hook.py` construct `urllib.request.build_opener(ProxyHandler({}))` so local/LAN requests (`127.0.0.1`, `192.168.1.6`) are unaffected by host system proxies (e.g. FlClash).
- **Offline Safety**: No XIAO firmware changes were required; the device remains fully autonomous if the gateway is stopped, and `companion_hook.py run` still executes wrapped commands and preserves exact exit codes even when the gateway is unreachable.
