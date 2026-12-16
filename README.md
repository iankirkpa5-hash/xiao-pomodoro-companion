# XIAO Pomodoro Companion

A physical Pomodoro desk companion built with a **Seeed Studio XIAO ESP32S3 Sense** and the **Seeed Round Display for XIAO**.

The project prioritizes an offline-first, rock-solid embedded workflow: PlatformIO, Arduino framework, 240×240 round LCD rendering, touch input, NVS persistent settings, passive PDM microphone sensing, on-demand OV2640 camera capture/viewfinder, and a non-blocking Wi-Fi enhancement layer (status/antenna scanner, NTP clock, outbound event webhooks, and an allowlisted LAN Web Dashboard).

## Current Status

`main` builds on the verified **v1.6** offline Pomodoro + microphone baseline and now integrates both the **on-demand camera** subsystem and the **Wi-Fi v2.0 / v2.1 / v2.3** enhancement layer while keeping offline Pomodoro operation fully independent of network or camera availability:

* **Offline Pomodoro & Audio Core**: Focus / Break timer, break-acknowledgment hold, round progress ring, touch controls, Settings menu, NVS persistence, passive PDM microphone indicator (`Quiet / Normal / Loud`), timestamped serial telemetry, and bounded 5-second raw PCM/WAV capture ([pcm-recording.md](docs/pcm-recording.md), [2026-10-20](docs/experiments/2026-10-20-pcm-wav.md), [2026-10-22 FFT](docs/experiments/2026-10-22-wav-fft.md), [2026-10-23 low-cut](docs/experiments/2026-10-23-lowcut-comparison.md)).
* **On-Demand OV2640 Camera (USB, Round Display & Wi-Fi Live/Snapshot)**: Off by default at boot with immediate `esp_camera_deinit()` on still capture, freeze, exit, and timeout. Supports USB serial JPEG capture (`QVGA / VGA / SVGA / UXGA`), browser Web Serial viewer (`tools/camera-monitor/`), Round Display 240×240 live viewfinder (`Settings -> Camera`, 40 MHz LCD SPI, `ECO` / `FAST` FPS modes), and thermal-safe **Wi-Fi LAN snapshot (`GET /api/camera/snapshot`) + bounded 60 s Port-81 live MJPEG streaming (`http://<IP>:81/stream`)** integrated into both dashboards. See [camera-capture.md](docs/camera-capture.md), [2026-11-21 / 2026-12-10 record](docs/experiments/2026-11-21-camera-capture.md), and [2026-12-16 Wi-Fi camera record](docs/experiments/2026-12-16-wifi-camera-snapshot.md).
* **Wi-Fi v2.0 Status, Antenna Scan & NTP**: Non-blocking STA association with bounded exponential backoff (`2s`–`30s`), top-of-screen 4-bar signal indicator, dedicated Round Display Wi-Fi status page (`Settings -> Wi-Fi`) with live RSSI dBm, IP/Gateway, non-blocking `CST-8` NTP sync, async 2.4 GHz AP scan (via zero-initialized `esp_wifi_scan_start`), and on-demand DNS/TCP reachability check. See [2026-12-11 Wi-Fi v2.0 record](docs/experiments/2026-12-11-wifi-v2-status.md).
* **Wi-Fi v2.1 Outbound Event Webhook**: Non-blocking FreeRTOS Core-0 background worker (`0 ms` main-loop enqueue) posting Pomodoro lifecycle events (`FOCUS_STARTED`, `FOCUS_PAUSED`, `FOCUS_COMPLETED`, `BREAK_STARTED`, `BREAK_PAUSED`, `BREAK_COMPLETED`, `DONE_CHANGED`, `STATS_CLEARED`) over HTTP/HTTPS with NVS URL storage, token masking, and a local Python receiver (`tools/webhook_receiver.py`). See [2026-12-11 Wi-Fi v2.1 record](docs/experiments/2026-12-11-wifi-v2.1-webhook.md).
* **Wi-Fi v2.3 Unified LAN Dashboard & Limited Remote Control**: Built-in `WebServer` (`http://<IP>/`) + mDNS (`http://xiao-pomodoro.local/`) serving an All-in-One mobile-friendly dark dashboard combining Pomodoro control, Wireless Camera (Live MJPEG + Photo/Save), and Wi-Fi & Antenna management (2.4 GHz scan, NVS credential switch, Internet check). Enforces a strict 11-command allowlist with local state-machine authority (`HTTP 409 device_busy`) and a 5-second circular `SHOW_MESSAGE` overlay. See [2026-12-11 Wi-Fi v2.3 record](docs/experiments/2026-12-11-wifi-v2.3-remote-control.md).
* **BLE 5.0 Companion, Wi-Fi Provisioning & Coexistence**: Shares the 2.4 GHz U.FL antenna for zero-hotspot Bluetooth control (`XIAO-Pomodoro` GATT service with 1 Hz status notify, shared 11-command allowlist, and result notify), zero-reflash **BLE Wi-Fi provisioning** (2.4 GHz AP scan + NVS SSID/password persistence), an on-demand 3-second BLE scanner, a Round Display `Settings -> BLE` page, and a Web Bluetooth desktop/Android monitor (`tools/ble-monitor/`). See [2026-12-16 BLE 5.0 record](docs/experiments/2026-12-16-ble-5.0-companion.md) and [BLE Wi-Fi provisioning record](docs/experiments/2026-12-16-ble-wifi-provisioning.md).
* **v3.0 Local Python Gateway, All-in-One Bento Control Room & Coding Companion**: Zero-dependency Python (`stdlib` + `sqlite3` WAL) local gateway (`gateway/server.py`) serving a unified desktop Control Room (`http://127.0.0.1:8800/`) that combines Pomodoro remote controls, proxy-free OV2640 Live MJPEG / UXGA photo capture, dual-channel LAN + Web Bluetooth Wi-Fi provisioning, Coding Companion status (`Thinking / Working / Done / Error / Idle`) pushed to the Round Display, 7-day SQLite focus history, and a CLI command wrapper (`gateway/companion_hook.py`). See [gateway/README.md](gateway/README.md) and [2026-12-16 v3.0 Gateway record](docs/experiments/2026-12-16-v3-local-gateway.md).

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
* **Audio**: Passive PDM microphone indicator (`Quiet / Normal / Loud`), continuous serial telemetry, Web Serial curve monitor, and bounded 5-second raw PCM/WAV recording + offline FFT/low-cut preview tools
* **Camera**: On-demand OV2640 `QVGA / VGA / SVGA / UXGA` JPEG capture over USB serial and Wi-Fi (`GET /api/camera/snapshot`, 1.5 s cooldown), thermal-safe bounded 60 s Port-81 Wi-Fi live MJPEG stream (`http://<IP>:81/stream`, 72 °C cutoff), Web Serial camera monitor, and Round Display 240×240 live viewfinder (`ECO` / `FAST` FPS toggle, touch freeze, auto-timeout)
* **Wi-Fi & Antenna (`v2.0`)**: Non-blocking STA connection & backoff reconnect, top-of-screen signal bars, dedicated Round Display Wi-Fi status page (IP, Gateway, RSSI dBm, channel, NTP CST clock, touch 2.4 GHz AP scan, DNS+TCP netcheck)
* **Outbound Webhooks (`v2.1`)**: Non-blocking FreeRTOS background worker sending structured JSON Pomodoro events over HTTP/HTTPS with NVS URL override, token masking, and a local Python receiver
* **Unified LAN Dashboard & Remote Control (`v2.3`)**: Built-in All-in-One mobile Web UI (`http://<IP>/`) + mDNS (`http://xiao-pomodoro.local/`) combining Pomodoro control, Wireless Camera (Live/Photo/Save), and Wi-Fi & Antenna setup (`POST /api/wifi/scan|connect|clear|netcheck`), strict 11-command allowlist, local state-machine guardrails, and 5-second Round Display `SHOW_MESSAGE` overlay
* **BLE 5.0 Companion & Wi-Fi Provisioning (`XIAO-Pomodoro`)**: Zero-hotspot GATT peripheral (`Status` 1 Hz notify, shared 11-command `Command` write, `Result` notify, `Wi-Fi Provisioning` 2.4 GHz scan + NVS SSID/password write), 3-second BLE scanner, Round Display `Settings -> BLE` status page, and Web Bluetooth monitor (`tools/ble-monitor/`) coexisting with Wi-Fi on the same 2.4 GHz antenna
* **v3.0 Local Gateway & Coding Companion (`gateway/`)**: Multi-threaded local Python gateway with SQLite WAL persistence (7-day focus stats, inbound webhooks, command audit logs), proxy-free LAN camera/Wi-Fi forwarding, All-in-One Bento Web Control Room (`http://127.0.0.1:8800/`), and `companion_hook.py` CLI to push AI/build states (`Thinking / Working / Done / Error`) to the Round Display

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

### Normal Pomodoro Screen

| Action     | Result                       |
| ---------- | ---------------------------- |
| Short tap  | Start / pause / resume timer (or wake from idle / dismiss message) |
| Long press | Enter Settings               |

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
6. **v3.0 Local Gateway & All-in-One Control Room (Recommended Desktop Hub)**:
   ```powershell
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" gateway/server.py --device-host 192.168.1.6 --port 8800
   ```
   Open `http://127.0.0.1:8800/` for the unified Bento Control Room (Pomodoro + Camera Live/Photo + LAN/BLE Wi-Fi Provisioning + Coding Companion + 7-day SQLite analytics). Push build/AI status from any terminal via:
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

# Host Python regression tests (69 tests)
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" -m unittest discover -s tools/tests -p "test_*.py"
```

## Project Structure

```text
src/
+-- main.cpp                     # setup, loop, and local state machine
+-- app_state.h/.cpp             # Pomodoro state
+-- pomodoro_timer.h/.cpp        # countdown timer logic
+-- input.h/.cpp                 # IRQ-gated touch events
+-- ui.h/.cpp                    # Round Display rendering (Home, Settings, Camera, Wi-Fi, Message)
+-- config.h/.cpp                # NVS-backed Pomodoro settings
+-- microphone.h/.cpp            # PDM microphone sound level indicator
+-- pcm_capture.h/.cpp           # bounded 5 s raw PCM recording / USB transfer
+-- camera_capture.h/.cpp        # on-demand OV2640 JPEG capture and Round Display viewfinder
+-- wifi_status.h/.cpp           # non-blocking Wi-Fi STA, NTP sync, 2.4 GHz scan, netcheck
+-- webhook_client.h/.cpp        # non-blocking FreeRTOS outbound event webhook (HTTP/HTTPS)
+-- remote_control.h/.cpp        # allowlisted LAN HTTP API, mDNS, and PROGMEM Web Dashboard
+-- ble_service.h/.cpp           # BLE 5.0 GATT peripheral, 3 s scanner, and Wi-Fi RF coexistence
+-- serial_commands.h/.cpp       # shared USB serial command router (PCM/CAM/WIFI/WEBHOOK/REMOTE/BLE)
+-- wifi_credentials.example.h   # local Wi-Fi/webhook template (real header is git-ignored)
+-- prompts.h/.cpp               # break wellness prompts
+-- stats.h/.cpp                 # completed Focus counter
+-- version.h                    # app version string
+-- driver.h                     # display driver reference/config

gateway/
+-- server.py                    # v3.0 local HTTP gateway, poller, webhook receiver & LAN proxy
+-- db.py                        # SQLite WAL persistence (devices, events, commands, 7-day focus stats)
+-- device_client.py             # proxy-free LAN client, 11-command allowlist & companion formatter
+-- companion_hook.py            # CLI & shell command wrapper pushing Working/Done/Error to XIAO
+-- static/index.html            # All-in-One Bento Control Room (Pomodoro, Camera, Wi-Fi/BLE, SQLite)
+-- README.md                    # gateway architecture, REST API & hook usage guide

tools/
+-- wifi_diag.py                 # USB serial CLI for Wi-Fi, BLE, scan, NTP, netcheck, webhook, remote
+-- ble-monitor/                 # Web Bluetooth zero-hotspot dashboard & BLE Wi-Fi provisioning
+-- webhook_receiver.py          # local HTTP webhook receiver with JSONL logging
+-- camera-monitor/              # Web Serial camera viewer & motion auto-capture
+-- microphone-monitor/          # Web Serial microphone curve monitor & CSV export
+-- capture_camera.py            # CLI verified JPEG capture
+-- record_pcm.py                # CLI verified 5 s PCM/WAV recorder
+-- tests/                       # Python regression test suite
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

* Use [Release Checklist](docs/release-checklist.md) before cutting the next release tag (e.g., `v3.0`)
* `v2.2`: Optional MQTT state/event publishing for Home Assistant / multi-device integration
* `v4.0 / v4.1`: Natural-language AI Command Adapter & Browser Voice Control / TTS feedback via the v3.0 Gateway
* `v4.3+`: Dedicated Round Display Coding Companion UI screen & live agent hooks (Claude Code / Codex / shell)
* Hardware candidates: `v1.8-hardware-feedback` (buzzer/vibration), LiPo battery management, and 3D-printed desk stand/enclosure
* Use the [Flexible Learning Map](docs/esp32-flexible-learning-roadmap.md) for parallel audio DSP, TinyML, circuits, and FPGA experiments
