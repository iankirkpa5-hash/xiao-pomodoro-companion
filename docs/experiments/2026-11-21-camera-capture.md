# On-Demand Camera Capture, Live Preview, And High-Res Still Study

Date: 2026-11-21 (updated 2026-12-10 with repaired Round Display regression and on-screen viewfinder).
Branch: `feature/camera-capture`, based on `main` (`5231dec`).
Status: **Real-device verification completed with repaired Round Display attached (Pomodoro, touch, SVGA camera + PCM coexistence, and 240×240 Round Display live viewfinder + touch freeze verified).**

## Hardware And Conditions

- Board: Seeed Studio XIAO ESP32S3 Sense + Sense expansion board + removable OV2640 camera module + added heatsink on the camera/module assembly.
- Round Display: **not connected** (out for repair during this session).
- Power / link: USB-C to Windows host (`COM11`), 115200 baud (ESP32-S3 native USB CDC).
- Ambient conditions: cool indoor room temperature; temperature acceptability below applies to this setup and ambient condition, not an always-on or warm-room certification.
- Firmware configuration: `platformio.ini`, Pomodoro timer/UI logic, touch IRQ gating, and microphone thresholds remain unchanged.

## What Was Built

- **Firmware (`src/camera_capture.h/.cpp`, `src/serial_commands.h/.cpp`, `src/pcm_capture.h/.cpp`, `src/main.cpp`)**:
  - Camera stays completely off at boot (`setup()` never initializes it).
  - Shared non-blocking USB serial command router serving both `PCM` and `CAM` protocols without interfering with each other; `CAM CAPTURE` and `CAM STREAM` return `BUSY` while a `PCM` recording holds a buffer.
  - Single-frame `CAM CAPTURE <id> [QVGA|VGA|SVGA|UXGA]`: uses verified `v1.7-camera-test` pinout and `LEDC_CHANNEL_1` / `LEDC_TIMER_1`, discards 2 warmup frames for OV2640 AEC/AWB settling, copies raw JPEG (up to 256 KiB in PSRAM), and **immediately calls `esp_camera_deinit()`** on both success and every error path.
  - Fast Base64 `CAM DUMP <id>` (120 raw bytes / 160 Base64 chars per line, fitting under ESP32-S3 HWCDC's 256-byte TX ring buffer) alongside chunked hex `CAM READ <id> <offset>` fallback, verified with IEEE CRC32 and JPEG SOI/EOI checks.
  - Bounded live preview `CAM STREAM START <id> [interval_ms] [FAST]` / `PING` / `STOP`: default `10 MHz` single buffer (`fb_count=1`, `CAMERA_GRAB_WHEN_EMPTY`); opt-in `FAST` mode (`20 MHz`, `fb_count=2`, `CAMERA_GRAB_LATEST`). Enforces a 180 s `MAX_TIME` limit and 10 s `WATCHDOG` auto-`deinit`, and reports ESP32-S3 internal die temperature (`temperatureRead()`).
  - Hardware OV2640 tuning `CAM TUNE GET / SET / RESET` (`BRIGHTNESS`, `CONTRAST`, `SATURATION`, `AE`, `WB`, `HMIRROR`, `VFLIP`), passive when idle and applied live while streaming as well as on still captures.
- **Host Tools**:
  - CLI evidence capture: `tools/capture_camera.py` (with `--size QVGA|VGA|SVGA|UXGA`) saving `frame.jpg`, `serial.log`, and `report.json` under ignored `test-runs/`.
  - Local Web Serial viewer: `tools/camera-monitor/` (`127.0.0.1:8766`, zero external dependencies, strict CSP + `Permissions-Policy: serial=(self), camera=(), microphone=()`), supporting live preview, speed selection, high-res still shutter, live OV2640 tuning sliders, display-only rotate/mirror, 6-shot history strip, JPEG download, and bounded timed interval capture (with camera `deinit` between shots).

## Real-Device Observations (Headless, With Heatsink)

1. **Boot without Round Display**: confirmed headless operation without display attached (`TOUCH_INT` `INPUT_PULLUP` kept touch idle; SPI writes did not block boot).
2. **Single-frame & high-res capture**:
   - Verified end-to-end JPEG capture and viewing through `tools/camera-monitor`.
   - Operator confirmed high-resolution still capture (`SVGA` / `UXGA`) is noticeably sharper than `320×240` live preview ("效果很棒，拍的時候比預覽還要清晰").
3. **Live preview frame-rate comparison (QVGA 320×240 JPEG, USB serial Base64 + per-frame IEEE CRC32)**:

| Preview Mode | XCLK | Frame Buffers | Requested Interval | Measured FPS | Notes |
| --- | ---: | --- | ---: | ---: | --- |
| Power-saving | 10 MHz | 1 (`GRAB_WHEN_EMPTY`) | 150 ms | **6.4 FPS** | Dominated by 150 ms wait (~6 ms USB TX) |
| Standard (default) | 10 MHz | 1 (`GRAB_WHEN_EMPTY`) | 0 ms | **6.9 FPS** | Limited by 10 MHz sensor period + single-buffer VSYNC wait |
| Fast benchmark (`FAST`) | 20 MHz | 2 (`GRAB_LATEST`) | 0 ms | **27.8 FPS** | ~4× speedup: 2× from 20 MHz XCLK + ~2× from double buffering |

4. **Thermal observation**:
   - Operator reported temperature was acceptable with the added heatsink in the current cool ambient room temperature.
   - Hardware boundary unchanged: `PWDN` and `RESET` remain `-1`, so `esp_camera_deinit()` stops the driver and XCLK without proving sensor rail power-off. Warm-ambient thermal testing and long-duration testing remain separate.

## Offline And Automated Verification

- Firmware build: `pio run` (`seeed_xiao_esp32s3`) — PASS (RAM 7.5% / 24,720 B, Flash 12.3% / 410,497 B).
- C++ host regression tests (`-Wall -Wextra -Werror -fsanitize=address,undefined`):
  - `tools/camera-tests/test.cpp`: 8/8 groups PASS
  - `tools/pcm-tests/test.cpp`: 5/5 groups PASS
  - `tools/microphone-tests/test.cpp`: 8/8 groups PASS
  - `tools/input-tests/test.cpp`: 7/7 groups PASS
- Node.js tests:
  - `tools/camera-monitor/protocol.test.mjs`: 8/8 PASS
  - `tools/microphone-monitor/telemetry.test.mjs`: 6/6 PASS
- Python unit tests: `python3 -m unittest discover -s tools/tests -v` — 64/64 PASS (including 8 camera tests).

## Post-Repair Round Display Regression & On-Screen Viewfinder (2026-12-10)

With the repaired Round Display reattached (USB-C `COM11`, OV2640 module attached, `KE` backlight switch ON):

1. **Daily Pomodoro & Boot Verification**:
   - `hardware_loop.py cycle` (`20261210T140334Z-963c7a42`): build/upload PASS, boot logged `I2C device found: 0x51`, `Display initialized`, NVS preserved (`focus=45 min`, `brightness=60%`, `completed_focus=6`), 30 s capture `PASS_SERIAL_SMOKE` (57 valid rows, 0 I2C errors, 0 mic read errors).
   - Operator confirmed touch controls (Start/Pause, Settings, Bright, Save) operated normally.
2. **Camera + PCM Coexistence With Round Display Attached**:
   - Single-frame SVGA capture (`cam-20261210T140956-598fa412`): `PASS_CAMERA_CAPTURE` (`800×600`, `13,994 B`, `979 ms`, `retries=0`, `i2c_error_count=0`, `buffer_released=true`).
   - Immediate 3 s PCM recording (`pcm-20261210T141007-b899996b`): `PASS_PCM_TRANSFER` (`48,000/48,000 samples`, `max_frame_gap_ms=10`, `read_errors=0`, `retries=0`, `i2c_error_count=0`).
   - Post-test 10 s serial check (`20261210T141041Z-e856f448`): `PASS_SERIAL_SMOKE` (20 rows, 0 I2C errors, 0 mic read errors).
3. **Round Display 240×240 RGB565 Viewfinder (`Settings -> Camera`)**:
   - Added on-screen live viewfinder (`FRAMESIZE_240X240`, `PIXFORMAT_RGB565`, `LEDC_CHANNEL_1`, `40 MHz` LCD SPI, OV2640 `bpc`/`wpc`/`raw_gma`/`lenc`/`dcw` enabled, strip-rendered in 80-pixel rows so touch and PDM mic polling stay responsive).
   - Dual speed modes with live FPS badge at top of screen (tap top band to toggle):
     - **`ECO` (default on every entry)**: `10 MHz` XCLK, `fb_count=2`, `CAMERA_GRAB_LATEST` — measured **10.7–12.5 FPS** on real device (up from **5.3–6.2 FPS** with `fb_count=1` due to eliminating missed VSYNC waits, without raising sensor clock).
     - **`FAST` (opt-in standby)**: `20 MHz` XCLK, `fb_count=2`, `CAMERA_GRAB_LATEST` — measured **22.2–22.3 FPS** on real device.
   - Short tap on main area freezes (`SHOT`) and **immediately calls `esp_camera_deinit()`** to cool down; short tap again resumes live preview; long press exits and restores Pomodoro state (and resets mode to `ECO`); 60 s auto-timeout guards both live and frozen states; mutual exclusion blocks overlapping USB `CAM` / `PCM` requests.
   - Added 16×16 tiled transpose (`dst[y][x] = src[x][y]`) so the rear Sense OV2640 sensor aligns upright and unmirrored with the Round Display's normal 3-o'clock USB-C orientation.
   - Operator confirmed on real hardware: clear color rendering, upright orientation, responsive short-tap freeze and long-press exit, and stable 40 MHz SPI across both `ECO` and `FAST`.
   - Firmware build PASS (`RAM 7.6% / 24,752 B`, `Flash 12.4% / 415,241 B`); `hardware_loop.py cycle` (`20261210T144551Z-dc886445`) `PASS_SERIAL_SMOKE`.
   - Note: `tools/camera-tests/test.cpp` was extended with Group 9 (viewfinder lifecycle, stale-timestamp underflow guard, transpose, `ECO`/`FAST` switching, freeze-deinit, timeout), ready to run on Linux/WSL with `g++`.

## Ongoing Notes

- Re-check camera warmth under normal/warmer room temperatures if continuous `FAST` USB preview or repeated 60 s on-screen viewfinder sessions are used frequently.
