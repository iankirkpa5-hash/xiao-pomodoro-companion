# XIAO Pomodoro Companion

A physical Pomodoro desk companion built with a **Seeed Studio XIAO ESP32S3 Sense** and the **Seeed Round Display for XIAO**.

The project prioritizes an offline-first, rock-solid embedded workflow: PlatformIO, Arduino framework, 240×240 round LCD rendering, touch input, NVS persistent settings, passive PDM microphone sensing & wireless WAV capture, on-demand OV2640 camera capture/viewfinder, non-blocking Wi-Fi + BLE 5.0 coexistence, a zero-dependency local Python Gateway & Bento Control Room, MQTT/Home Assistant Auto-Discovery, and a **Google Gemini 3.5 multimodal AI & on-device touch voice (`● AI MIC`)** layer.

## Current Status

`main` builds on the verified **v1.6** offline Pomodoro + microphone baseline and integrates the full **v2.x–v4.8** hardware, gateway, MQTT, and multimodal Gemini AI voice stack while keeping offline Pomodoro operation 100% independent of network, camera, or cloud availability:

* **Offline Pomodoro & Audio Core**: Focus / Break timer, break-acknowledgment hold, round progress ring, touch controls, Settings menu, NVS persistence, passive PDM microphone indicator (`Quiet / Normal / Loud`), timestamped serial telemetry, and bounded 5-second raw PCM/WAV capture ([pcm-recording.md](docs/pcm-recording.md), [2026-10-20](docs/experiments/2026-10-20-pcm-wav.md), [2026-10-22 FFT](docs/experiments/2026-10-22-wav-fft.md), [2026-10-23 low-cut](docs/experiments/2026-10-23-lowcut-comparison.md)).
* **On-Demand OV2640 Camera (USB, Round Display & Wi-Fi Live/Snapshot)**: Off by default at boot with immediate `esp_camera_deinit()` on still capture, freeze, exit, and timeout. Supports USB serial JPEG capture (`QVGA / VGA / SVGA / UXGA`), browser Web Serial viewer (`tools/camera-monitor/`), Round Display 240×240 live viewfinder (`Settings -> Camera`, 40 MHz LCD SPI, `ECO` / `FAST` FPS modes), and thermal-safe **Wi-Fi LAN snapshot (`GET /api/camera/snapshot`) + bounded 60 s Port-81 live MJPEG streaming (`http://<IP>:81/stream`)** + Gateway 0 ms live-grab shutter. See [camera-capture.md](docs/camera-capture.md), [2026-11-21 / 2026-12-10 record](docs/experiments/2026-11-21-camera-capture.md), and [2026-12-16 Wi-Fi camera record](docs/experiments/2026-12-16-wifi-camera-snapshot.md).
* **Wi-Fi v2.0 / v2.1 / v2.3 & BLE 5.0 Coexistence**: Non-blocking STA association (`2s`–`30s` backoff), 4-bar signal indicator, `Settings -> Wi-Fi` & `Settings -> BLE` screens, NTP CST clock, 2.4 GHz AP scan, outbound event webhooks (`POST /api/webhook/set|clear|test`), built-in mobile LAN Dashboard (`http://<IP>/` + `http://xiao-pomodoro.local/`), and zero-hotspot BLE 5.0 GATT control + BLE Wi-Fi provisioning (`tools/ble-monitor/`). See [Wi-Fi v2.0](docs/experiments/2026-12-11-wifi-v2-status.md), [v2.1](docs/experiments/2026-12-11-wifi-v2.1-webhook.md), [v2.3](docs/experiments/2026-12-11-wifi-v2.3-remote-control.md), [BLE 5.0](docs/experiments/2026-12-16-ble-5.0-companion.md), and [BLE Wi-Fi Provisioning](docs/experiments/2026-12-16-ble-wifi-provisioning.md).
* **v3.0–v3.2 Local Python Gateway, Bento Control Room & Direct mDNS**: Zero-dependency Python (`stdlib` + `sqlite3` WAL) local hub (`gateway/server.py`) serving an All-in-One Bento Control Room (`http://127.0.0.1:8800/`) with proxy-free LAN forwarding, RFC 6762 direct multicast mDNS discovery (`xiao-pomodoro.local` in `<1s` even behind system proxies), dual-channel LAN/BLE Wi-Fi provisioning, and 7-day focus analytics. See [gateway/README.md](gateway/README.md), [v3.0 record](docs/experiments/2026-12-16-v3-local-gateway.md), and [v4.0–v4.2 / v3.2 record](docs/experiments/2026-12-16-v4-voice-nl-mdns.md).
* **v2.2 Zero-Dependency MQTT 3.1.1 & Home Assistant Auto-Discovery**: Pure-Python MQTT client (`gateway/mqtt_bridge.py`) publishing 14 Home Assistant MQTT Auto-Discovery entities (sensors, buttons, selects, companion state) with LWT availability and bidirectional allowlisted control, plus a local test broker & HA Simulator (`tools/mqtt_test_broker.py`). See [v2.2 MQTT record](docs/experiments/2026-12-17-v2.2-mqtt-home-assistant.md).
* **v4.3 Colored Round Display Coding Companion & v4.5 Desktop Daily-Driver Kit**: Full-circle animated Round Display companion screens (`Thinking` blue, `Working` amber, `Done` green, `Error` coral red) with mini Pomodoro countdown strip, one-click bidirectional Webhook sync, 30-day UTF-8 BOM CSV / JSON focus exports, offline-safe Claude Code / Agent hooks (`gateway/agent_hooks.py`, `tools/hooks/claude-hooks.example.json`), and 1-click Windows launcher (`start-xiao-control-room.bat`). See [v4.3 record](docs/experiments/2026-12-16-v4.3-companion-display-webhook.md) and [v4.5 record](docs/experiments/2026-12-17-v4.5-desktop-kit.md).
* **v4.4 / v4.6 Google Gemini AI Brain, Multimodal Vision & Dual Real-Time Voice**: Supports Google AI Studio keys (`AQ.` & `AIza` on `generativelanguage.googleapis.com`), live model discovery (`gemini-3.5-flash-lite` free tier with automatic 503 sibling fallback), OpenAI/Ollama local LLMs, 8-turn conversation memory, one-click **OV2640 AI Vision** (`POST /api/ai/vision`), hands-free **VAD continuous real-time voice**, and **Gemini Live** full-duplex WebSocket audio + Function Calling (`POST /api/ai/live-session`), with strict allowlist enforcement and automatic offline rule fallback (`gateway/nl_adapter.py`). See [v4.4 Gemini AI record](docs/experiments/2026-12-17-v4.4-gemini-ai-vision.md) and [v4.6 Real-Time Voice record](docs/experiments/2026-12-17-v4.6-realtime-voice.md).
* **v4.7 / v4.8 XIAO Onboard PDM Mic Wireless Voice & On-Device Round Display `● AI MIC` Touch**: Bounded 1–5 s 16 kHz WAV capture (`GET /api/audio/record`) with in-place DC removal, ~80 Hz high-pass filter, and bounded 16× auto-gain in PSRAM, plus a touchable **`● AI MIC`** pill button right on the XIAO Round Display (`src/ai_voice_client.h/.cpp`). Tapping **`● AI MIC`** on XIAO animates **Blue `Listening 4s...` → Amber `AI Thinking...` → Local Command Execution + Green ASCII Reply** without touching the PC browser, supporting both **Gateway Auto Mode** (auto-derived from NVS webhook for proxy/FlClash environments) and **Direct Cloud HTTPS Mode** (100% PC-free via `WiFiClientSecure` + NVS credentials). See [v4.7 XIAO Mic record](docs/experiments/2026-12-17-v4.7-xiao-mic-voice.md) and [v4.8 On-Device Touch AI record](docs/experiments/2026-12-17-v4.8-xiao-touch-ai-voice.md).

The [Flexible Learning Map](docs/esp32-flexible-learning-roadmap.md) connects this project with circuits, mathematics, sound data, embedded systems, FPGA, and AI. The [Engineering Roadmap](docs/roadmap.md) tracks completed layers and future product candidates.

## Hardware

* Seeed Studio XIAO ESP32S3 Sense (with Sense expansion board installed)
* Seeed Studio Round Display for XIAO
* External 2.4 GHz antenna connected to the XIAO ESP32S3 U.FL/IPEX connector
* USB-C data cable
* Optional: removable OV2640 camera module on the Sense FPC connector (off at boot; only initialized on demand)

Current development setup does not require a battery, microSD card, or RTC coin cell.

## Hardware Notes

The XIAO ESP32S3 Sense expansion board includes an onboard camera connector, a PDM digital microphone, and microSD-related circuitry that reserve or share several GPIO pins. Review the pin map before adding peripherals.

### Official Pinout References

* [XIAO ESP32S3 Sense front pinout](https://github.com/Seeed-Studio/OSHW-XIAO-Series/blob/main/pinout/XIAO_ESP32-S3_Sense_front_pinout.png)
* [XIAO ESP32S3 Sense back pinout](https://github.com/Seeed-Studio/OSHW-XIAO-Series/blob/main/pinout/XIAO_ESP32-S3_Sense_back_pinout.png)
* [OSHW XIAO Series pinout directory](https://github.com/Seeed-Studio/OSHW-XIAO-Series/tree/main/pinout)

### Currently Used in This Project

This firmware uses:

* Round Display (40 MHz SPI GC9A01) and capacitive touch input (IRQ-gated I2C)
* Onboard PDM microphone (passive sound indicator + bounded 5 s PCM capture)
* External 2.4 GHz U.FL antenna (non-blocking Wi-Fi STA, AP scanning, NTP, outbound webhooks, LAN HTTP/mDNS)
* On-demand OV2640 camera module (never initialized at boot; initialized only during explicit capture or `Settings -> Camera` viewfinder)
* ESP32 internal NVS storage for Pomodoro settings, stats, and optional webhook URL
* USB-C for power, flashing, and shared serial protocol (`PCM` / `CAM` / `WIFI` / `WEBHOOK` / `REMOTE`)

This firmware does **not** use:

* microSD card
* External battery
* RTC coin cell
* JTAG debugging

### Microphone Pins

| Function |   GPIO |
| -------- | -----: |
| PDM DATA | GPIO41 |
| PDM CLK  | GPIO42 |

These pins are reserved for the onboard microphone by default; do not treat GPIO41 / GPIO42 as ADC analog inputs.

### Camera Pins & Thermal Note

| Camera Signal |   GPIO |
| ------------- | -----: |
| XMCLK         | GPIO10 |
| DVP_Y8        | GPIO11 |
| DVP_Y7        | GPIO12 |
| DVP_PCLK      | GPIO13 |
| DVP_Y6        | GPIO14 |
| DVP_Y2        | GPIO15 |
| DVP_Y5        | GPIO16 |
| DVP_Y3        | GPIO17 |
| DVP_Y4        | GPIO18 |
| DVP_VSYNC     | GPIO38 |
| Camera SCL    | GPIO39 |
| Camera SDA    | GPIO40 |
| DVP_HREF      | GPIO47 |
| DVP_Y9        | GPIO48 |

On the XIAO ESP32S3 Sense, `PWDN` and `RESET` are not wired to ESP32S3 GPIOs (`-1`). Calling `esp_camera_deinit()` stops the driver and XCLK, but does not prove the sensor power rail is switched off. Monitor board warmth by touch during extended camera sessions; unplug USB before connecting or disconnecting the camera FPC ribbon. The earlier standalone thermal experiment remains preserved at tag [`v1.7-camera-test`](https://github.com/iankirkpa5-hash/xiao-pomodoro-companion/tree/v1.7-camera-test).

### microSD / SPI Pin Sharing

| Function   |   GPIO |
| ---------- | -----: |
| microSD CS | GPIO21 |
| SPI SCK    |  GPIO7 |
| SPI MISO   |  GPIO8 |
| SPI MOSI   |  GPIO9 |

The Round Display shares SPI communication; do not reassign these pins without reviewing the full pin map.

### Round Display KE Switch

Brightness control depends on the Round Display back-side **KE switch**. Set both switch positions to **ON / KE** so the firmware can control the backlight via `GPIO43` (`LCD_BL`). If changing `Bright` does not change physical brightness, check the KE switch first.

### Do Not Cut J1 / J2 / J3

Keep the Sense expansion board solder jumpers (`J1` / `J2` microphone, `J3` microSD/SPI) uncut and in their default state.

## Features

* **Pomodoro Core**: Focus / Break sessions, automatic switching, break-hold until acknowledged, round progress ring, idle screen, completed Focus counter (`Done`), wellness prompts, NVS-persisted settings (`25 / 45 / 50 min`, `30 / 60 / 100%` brightness)
* **Audio**: Passive PDM microphone indicator (`Quiet / Normal / Loud`), continuous serial telemetry, Web Serial curve monitor, bounded 5-second raw PCM/WAV USB recording, and Wi-Fi HTTP WAV recording (`GET /api/audio/record`, 1–5 s, DC-centered + ~80 Hz high-pass + bounded 16× auto-gain)
* **Camera**: On-demand OV2640 `QVGA / VGA / SVGA / UXGA` JPEG capture over USB serial and Wi-Fi (`GET /api/camera/snapshot`, 1.5 s cooldown), thermal-safe bounded 60 s Port-81 Wi-Fi live MJPEG stream (`http://<IP>:81/stream`, 72 °C cutoff), 0 ms Gateway live-grab shutter, Web Serial camera monitor, and Round Display 240×240 live viewfinder (`ECO` / `FAST` FPS toggle, touch freeze, auto-timeout)
* **Wi-Fi, BLE & MQTT (`v2.0`–`v2.3`)**: Non-blocking STA reconnect, Round Display `Wi-Fi` & `BLE` pages, BLE 5.0 GATT peripheral & zero-reflash Wi-Fi provisioning, built-in LAN Web UI (`http://<IP>/`) + mDNS (`http://xiao-pomodoro.local/`), bidirectional outbound Webhooks, and zero-dependency MQTT 3.1.1 with 14 Home Assistant Auto-Discovery entities
* **Desktop Gateway, Coding Companion & Hooks (`v3.0`–`v4.5`)**: Multi-threaded local Python hub with SQLite WAL persistence, All-in-One Bento Control Room (`http://127.0.0.1:8800/`), direct multicast mDNS discovery, colored animated Round Display Companion screens (`Thinking / Working / Done / Error`), 30-day CSV/JSON exports, `companion_hook.py` & `agent_hooks.py` (Claude Code/Agent hooks), and 1-click Windows launcher (`start-xiao-control-room.bat`)
* **Gemini AI Brain, Vision & On-Device Touch Voice (`v4.4`–`v4.8`)**: Google Gemini API (`AQ.`/`AIza`) & Ollama/OpenAI-compatible support, OV2640 AI Vision, 8-turn memory, VAD continuous real-time voice, Gemini Live WebSocket duplex audio, PC-to-XIAO mic recording, and **1-tap Round Display `● AI MIC` touch voice** (supporting both Gateway Auto Mode and 100% PC-free Direct Cloud HTTPS Mode) with strict allowlist enforcement and offline rule fallback

## Gallery

| Focus running | Focus paused | Settings |
| --- | --- | --- |
| ![Focus running](docs/images/focus-run.jpg) | ![Focus paused](docs/images/focus-pause.jpg) | ![Settings screen](docs/images/settings-v1.jpg) |

| Session stats | Break prompt | Focus transition |
| --- | --- | --- |
| ![Session stats](docs/images/settings-stats.png) | ![Break prompt](docs/images/break-prompt.jpg) | ![Focus transition](docs/images/focus-transition.jpg) |

| LAN Web Dashboard (Mobile) | Hardware assembly |
| --- | --- |
| ![LAN Web Dashboard](docs/images/web-dashboard.jpg) | ![Hardware assembly](docs/images/hardware-back.jpg) |

## Interaction

### Normal Pomodoro & Idle Screen

| Action                     | Result                                                                 |
| -------------------------- | ---------------------------------------------------------------------- |
| Short tap (center)         | Start / pause / resume timer (or wake from idle / dismiss message)     |
| Short tap bottom `● AI MIC`| Record 4 s on XIAO PDM mic → AI command & green summary on Round Display |
| Long press                 | Enter Settings                                                         |

### Settings Screen

| Action                   | Result                                         |
| ------------------------ | ---------------------------------------------- |
| Left-half tap            | Switch item: `Focus` / `Bright` / `Camera` / `Wi-Fi` / `BLE` / `Reset` / `Stats` / `Save` |
| Right-half tap on Focus  | Cycle `25 / 45 / 50` minutes                   |
| Right-half tap on Bright | Cycle `30 / 60 / 100` percent                  |
| Right-half tap on Camera | Enter 240×240 live viewfinder                  |
| Right-half tap on Wi-Fi  | Enter Wi-Fi & 2.4 GHz antenna status screen    |
| Right-half tap on BLE    | Enter BLE 5.0 status & scanner screen          |
| Right-half tap on Reset  | Reset Pomodoro and return to normal screen     |
| Right-half tap on Stats  | Clear completed Focus counter                  |
| Right-half tap on Save   | Save settings and exit                         |
| Long press               | Ignored on Settings screen                     |

### BLE 5.0 Status Screen (`Settings -> BLE`)

| Action         | Result                                                  |
| -------------- | ------------------------------------------------------- |
| Left-half tap  | Run 3 s async BLE scan (updates count, best dBm & name) |
| Right-half tap | Toggle BLE advertising ON / OFF                         |
| Long press     | Exit back to Pomodoro (restores paused/running snapshot)|

### Wi-Fi Status Screen (`Settings -> Wi-Fi`)

| Action         | Result                                                  |
| -------------- | ------------------------------------------------------- |
| Left-half tap  | Run async 2.4 GHz AP scan (updates AP count & best dBm) |
| Right-half tap | Run DNS/TCP Internet check + refresh NTP sync           |
| Long press     | Exit back to Pomodoro (restores paused/running snapshot)|

### Camera Viewfinder (`Settings -> Camera`)

| Action         | Result                                                 |
| -------------- | ------------------------------------------------------ |
| Top-area tap   | Toggle `ECO` (10 MHz) / `FAST` (20 MHz) preview mode   |
| Center/low tap | Freeze photo (immediate `esp_camera_deinit()`) / resume|
| Long press     | Exit back to Pomodoro (deinitializes camera)           |

## Wi-Fi, Webhook & LAN Web Dashboard Setup

Wi-Fi is strictly optional: without local credentials, the device runs completely offline with zero impact on Pomodoro, microphone, or camera features.

1. **Option A — Zero-reflash BLE Wi-Fi Provisioning (Recommended)**: Run `node tools/ble-monitor/serve.cjs`, open `http://127.0.0.1:8767` in Chrome/Edge, click **Connect XIAO (BLE)** -> **Scan 2.4 GHz Wi-Fi** -> pick your SSID, enter password, and click **Save & Connect**. Credentials are stored in ESP32 NVS (`xiao_wifi`) and passwords are never logged or readable.
   **Option B — Compile-time fallback header**: Copy `src/wifi_credentials.example.h` to `src/wifi_credentials.h` (ignored by Git; never commit secrets) and set your default 2.4 GHz `WIFI_SSID` / `WIFI_PASSWORD` (plus optional `WEBHOOK_URL`).
2. Build and upload the firmware. Once connected, check the IP on the Round Display (`Settings -> Wi-Fi`) or via serial CLI:
   ```powershell
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" tools/wifi_diag.py --port COM11 all
   ```
3. **LAN Web Dashboard**: Open `http://<XIAO_IP>/` or `http://xiao-pomodoro.local/` from a phone or computer on the same Wi-Fi/hotspot to monitor live status and send allowlisted commands:
   * Allowed `POST /api/command` actions: `START`, `PAUSE`, `RESET`, `SET_FOCUS_25`, `SET_FOCUS_45`, `SET_FOCUS_50`, `SET_BRIGHTNESS_30`, `SET_BRIGHTNESS_60`, `SET_BRIGHTNESS_100`, `CLEAR_STATS`, `SHOW_MESSAGE` (`text`, printable ASCII, max 32 chars).
   * The local state machine retains final authority and returns `HTTP 409 (device_busy)` if Settings, Camera, or Wi-Fi views are active.
4. **Outbound Webhooks**: Run the local receiver on a host on the same LAN and point XIAO at it via serial (persisted to NVS):
   ```powershell
   # Terminal 1: start local receiver
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" tools/webhook_receiver.py --port 8787 --log test-runs/webhook-events.jsonl

   # Terminal 2: configure target URL and send a test event
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" tools/wifi_diag.py --port COM11 webhook-set --url http://<HOST_LAN_IP>:8787/events
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" tools/wifi_diag.py --port COM11 webhook-test
   ```
5. **Zero-Hotspot BLE 5.0 Control (Web Bluetooth)**:
   ```powershell
   node tools/ble-monitor/serve.cjs
   ```
   Open `http://127.0.0.1:8767` in Chrome or Edge, click **Connect XIAO (BLE)**, and select `XIAO-Pomodoro`.
6. **Local Gateway, Bento Control Room & Gemini AI Hub (Recommended Desktop Hub)**:
   Double-click `start-xiao-control-room.bat` on Windows (or launch manually):
   ```powershell
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" gateway/server.py --device-host 192.168.1.6 --port 8800
   ```
   Open `http://127.0.0.1:8800/` for the unified Bento Control Room (Pomodoro + Camera Live/Photo/AI Vision + LAN/BLE Wi-Fi Provisioning + MQTT/Home Assistant + Gemini AI Chat & Real-Time Voice + 30-day CSV/JSON exports). Once Webhook is synced once, tapping **`● AI MIC`** directly on the XIAO Round Display works even with the browser closed. Push build/AI status from any terminal or Claude Code hook via:
   ```powershell
   python gateway/companion_hook.py status thinking "Reviewing API"
   python gateway/companion_hook.py run --label "UnitTests" -- python -m unittest discover -s tools/tests
   ```

## Settings & Persistence

Settings are saved in ESP32 Preferences / NVS (`focus_minutes`: `25 / 45 / 50`, `break_minutes`: `5`, `brightness_percent`: `30 / 60 / 100`, completed `Done` counter, and optional `webhook` URL).

When changing Focus duration during an active session (from Settings or via remote command):

* Brightness-only changes do not affect the countdown.
* Increasing Focus duration preserves elapsed time and extends the current session.
* Decreasing Focus duration recalculates remaining time only if current remaining time exceeds the new duration; otherwise current remaining time is preserved.

## Build, Upload, Monitor & Tests

From the project root (`platformio.ini` defaults to `COM11` on Windows):

```powershell
# Build
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run

# Upload
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run -t upload

# Serial monitor
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" device monitor

# Host Python regression tests (84 tests)
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" -m unittest discover -s tools/tests -p "test_*.py"
```

## Project Structure

```text
src/
+-- main.cpp                     # setup, loop, local state machine & on-device AI voice flow
+-- app_state.h/.cpp             # Pomodoro state
+-- pomodoro_timer.h/.cpp        # countdown timer logic
+-- input.h/.cpp                 # IRQ-gated touch events
+-- ui.h/.cpp                    # Round Display rendering (Home + AI MIC pill, Settings, Companion, Camera, Wi-Fi, BLE)
+-- config.h/.cpp                # NVS-backed Pomodoro settings
+-- microphone.h/.cpp            # PDM microphone sound level indicator
+-- pcm_capture.h/.cpp           # bounded 5 s raw PCM USB transfer & Wi-Fi WAV recording (HPF + auto-gain)
+-- ai_voice_client.h/.cpp       # non-blocking FreeRTOS dual-mode AI voice client (Gateway auto / Direct HTTPS)
+-- camera_capture.h/.cpp        # on-demand OV2640 JPEG capture and Round Display viewfinder
+-- wifi_status.h/.cpp           # non-blocking Wi-Fi STA, NTP sync, 2.4 GHz scan, netcheck
+-- webhook_client.h/.cpp        # non-blocking FreeRTOS outbound event webhook (HTTP/HTTPS)
+-- remote_control.h/.cpp        # allowlisted LAN HTTP API, mDNS, Port-81 MJPEG stream & PROGMEM Web UI
+-- ble_service.h/.cpp           # BLE 5.0 GATT peripheral, 3 s scanner, BLE Wi-Fi provisioning & RF coexistence
+-- serial_commands.h/.cpp       # shared USB serial command router (PCM/CAM/WIFI/WEBHOOK/REMOTE/BLE)
+-- wifi_credentials.example.h   # local Wi-Fi/webhook template (real header is git-ignored)
+-- prompts.h/.cpp               # break wellness prompts
+-- stats.h/.cpp                 # completed Focus counter
+-- version.h                    # app version string
+-- driver.h                     # display driver reference/config

gateway/
+-- server.py                    # local HTTP gateway, poller, webhook receiver, mDNS, camera/audio/AI endpoints
+-- ai_brain.py                  # Google Gemini API (AQ./AIza + Vision + Live) & OpenAI/Ollama allowlisted brain
+-- nl_adapter.py                # zero-dependency offline Chinese/English rule parser fallback
+-- mqtt_bridge.py               # pure-Python MQTT 3.1.1 client & 14 Home Assistant Auto-Discovery entities
+-- db.py                        # SQLite WAL persistence (devices, events, commands, 30-day CSV/JSON exports)
+-- device_client.py             # proxy-free LAN client, allowlist validator & companion payload formatter
+-- companion_hook.py            # CLI & shell command wrapper pushing Working/Done/Error to XIAO
+-- agent_hooks.py               # offline-safe Claude Code / AI coding agent stdin hook adapter
+-- static/index.html            # All-in-One Bento Control Room (Pomodoro, Camera/Vision, Wi-Fi/BLE, MQTT, Gemini)
+-- README.md                    # gateway architecture, REST API & hook usage guide

scripts/
+-- xiao_launcher.ps1            # Windows desktop daily-driver launcher (called by start-xiao-control-room.bat)

tools/
+-- wifi_diag.py                 # USB serial CLI for Wi-Fi, BLE, scan, NTP, netcheck, webhook, remote
+-- ble-monitor/                 # Web Bluetooth zero-hotspot dashboard & BLE Wi-Fi provisioning
+-- mqtt_test_broker.py          # local zero-dep MQTT 3.1.1 test broker + Home Assistant Simulator UI
+-- hooks/                       # Claude Code hook configuration examples
+-- webhook_receiver.py          # local HTTP webhook receiver with JSONL logging
+-- camera-monitor/              # Web Serial camera viewer & motion auto-capture
+-- microphone-monitor/          # Web Serial microphone curve monitor & CSV export
+-- capture_camera.py            # CLI verified JPEG capture
+-- record_pcm.py                # CLI verified 5 s PCM/WAV recorder
+-- tests/                       # Python regression test suite (84 tests)
```

## Version Milestones

| Tag                        | Summary                                         |
| -------------------------- | ----------------------------------------------- |
| `v0.1-baseline`            | First working PlatformIO / display baseline     |
| `v0.2-stable-touch`        | Touch, reset, and partial refresh stabilization |
| `v0.3-modular`             | Modular source structure                        |
| `v0.4-session-feedback`    | Focus / Break transition feedback               |
| `v0.5-settings-nvs`        | Persistent configuration layer                  |
| `v0.6-settings-ui`         | Focus duration settings UI                      |
| `v0.7-brightness-settings` | Brightness configuration and settings UI        |
| `v0.8-wellness-prompts`    | Break wellness prompts                          |
| `v0.9-settings-reset-item` | Reset item in Settings                          |
| `v1.0-polish`              | README, gallery, hardware notes, and v1.0 UI version display |
| `v1.1-idle-screen`         | Idle screen for paused inactivity               |
| `v1.2-session-stats`       | Completed Focus session counter                 |
| `v1.3-stats-reset`         | Clear completed Focus counter from Settings     |
| `v1.4-settings-save-item`  | Explicit Save item to avoid Settings long-press misfires |
| `v1.4.1-idle-reset-fix`    | Idle state cleanup after Settings Reset         |
| `v1.4.2-timer-continuity`  | Active-session Settings Save timer continuity   |
| `v1.5-stability-pass`      | Real-device stability pass for daily desk use   |
| `v1.5.1-stability-pass`    | Stability pass including timer continuity regression checks |
| `v1.6-microphone-test`     | Verified onboard PDM microphone and passive Quiet / Normal / Loud indicator |

Historical notes:
* [`v1.7-camera-test`](https://github.com/iankirkpa5-hash/xiao-pomodoro-companion/tree/v1.7-camera-test) preserves the earlier standalone camera thermal test on `feature/camera-test`. On-demand camera capture and the Round Display viewfinder were later re-engineered with strict boot-off and immediate-deinit boundaries and merged into `main`.
* Tag `v1.6-microphone-test` points to `b033798` (displaying `v1.5`); commit `fc32445` updated `APP_VERSION` to `v1.6`.

## Next Steps

* Cut a clean release tag (e.g., `v4.8`) following [Release Checklist](docs/release-checklist.md)
* Hardware feedback & standalone audio: external I2S amplifier/speaker (e.g., MAX98357A) so XIAO can speak Gemini TTS replies physically on the desk, buzzer/vibration motor (`v1.8-hardware-feedback`), LiPo battery management, and a 3D-printed desk stand/enclosure
* Standalone domestic/router-direct AI presets (e.g., Qwen-Audio / Doubao / local Ollama voice pipeline) using the built-in `direct` HTTPS mode
* Use the [Flexible Learning Map](docs/esp32-flexible-learning-roadmap.md) for parallel audio DSP, TinyML, circuits, and FPGA experiments
