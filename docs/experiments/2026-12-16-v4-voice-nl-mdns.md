# Experiment Log: v4.0/v4.1/v4.2 Voice & Natural-Language Control, TTS Feedback & v3.2 mDNS Discovery

- **Date**: 2026-12-16
- **Branch**: `feature/v4-voice-nl-mdns` (based on `main` `10d0f78`)
- **Hardware**: Seeed Studio XIAO ESP32S3 Sense + Seeed Round Display (`192.168.1.6`, `xiao-pomodoro.local`, firmware `10d0f78`)
- **Host Gateway**: `gateway/server.py` (`http://127.0.0.1:8800/`, Python 3.11.7 stdlib + sqlite3)

## Summary of Changes

1. **Natural-Language Command Adapter (`gateway/nl_adapter.py`)**:
   - Deterministic, zero-dependency bilingual (Chinese + English) parser mapping natural utterances into strictly validated allowlisted XIAO commands (`START`, `PAUSE`, `RESET`, `SET_FOCUS_25/45/50`, `SET_BRIGHTNESS_30/60/100`, `CLEAR_STATS`, `SHOW_MESSAGE`, `SET_COMPANION`), compound sequences (e.g., `"開始 45 分鐘專注"` -> `SET_FOCUS_45` + `START`), camera UI actions (`take_photo`, `start_live`, `stop_live`), and live spoken status summaries.
   - Unsafe or unrecognized text (e.g., `"format flash"`) is rejected with `HTTP 400 (unrecognized_intent)` and never forwarded to hardware.
2. **Direct RFC 6762 Multicast mDNS Discovery (`gateway/server.py`)**:
   - Added `query_mdns_ipv4("xiao-pomodoro.local", timeout_s=1.5)` sending direct UDP multicast (`224.0.0.251:5353`) A-record queries on the LAN interface, completely bypassing host system DNS/proxy layers (e.g., FlClash fake-IP DNS) that caused `socket.getaddrinfo` to block.
   - Exposed `POST /api/discover` (verifies `"device": "xiao-pomodoro"` via `/api/status` and auto-registers IP in SQLite) and `POST /api/nl/execute`.
3. **Control Room Voice, NL & TTS Integration (`gateway/static/index.html`)**:
   - Added `mDNS 搜尋` button in Top Command Bar.
   - Added Voice & Natural-Language Command Bar with Web Speech API (`SpeechRecognition`, `zh-TW`), text input, and `window.speechSynthesis` TTS toggle that speaks command replies and auto-announces incoming XIAO Pomodoro Webhook milestones (`FOCUS_STARTED`, `FOCUS_COMPLETED`, `BREAK_COMPLETED`).

## Verification

### 1. Automated Regression Suite
- Command: `python -m unittest discover -s tools/tests -p "test_*.py" -v`
- Result: **73 tests OK** (4 skipped for optional audio/POSIX deps), including new NL parser, HTTP `/api/nl/execute`, and mDNS discovery tests in `tools/tests/test_gateway.py`.

### 2. Live Hardware Verification (`xiao-pomodoro.local` / `192.168.1.6`)
- `POST /api/discover` -> `200 OK`: `{"ok": true, "method": "mdns", "hostname": "xiao-pomodoro.local", "ip": "192.168.1.6", "online": true}` (resolved via direct LAN multicast mDNS in <1 s).
- `POST /api/nl/execute` (`"現在還剩多久"`) -> `200 OK`, live spoken summary: `"目前為專注模式（進行中），剩餘 19 分 14 秒，今日已完成 11 次專注。"`
- `POST /api/nl/execute` (`"思考中 Voice Ready"`) -> `200 OK`, switched XIAO Round Display live to blue animated `THINKING` Companion screen.
- `POST /api/nl/execute` (`"亮度 60"`) -> `200 OK`, applied `SET_BRIGHTNESS_60`.
- `POST /api/nl/execute` (`"待機"`) -> `200 OK`, exited Companion screen cleanly back to Pomodoro Home.
- `POST /api/nl/execute` (`"format flash"`) -> `400 Bad Request` (`unrecognized_intent`), hardware untouched.
