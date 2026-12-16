# Wireless On-Demand Camera Snapshot Over LAN Wi-Fi

Date: 2026-12-16 (Asia/Shanghai).
Branch: `feature/wifi-camera-snapshot`, branched from `main` (`9d08c5b`).

## Scope

Adds thermal-safe, on-demand wireless OV2640 JPEG snapshot capture to the built-in LAN Web Dashboard (`http://<IP>/`):

- **Thermal-safe snapshot helper** (`src/camera_capture.h` / `src/camera_capture.cpp`):
  - `camera_capture_wifi_snapshot(size_name, pcm_busy)` stays off at boot, enforces mutual exclusion with active PCM recording, USB serial camera capture, and Round Display live viewfinder (`HTTP 409 BUSY`), and enforces a 1.5-second cooldown between HTTP shots (`HTTP 429 COOLDOWN`).
  - Initializes OV2640 (`QVGA / VGA / SVGA / UXGA`), applies display quality & user tuning, discards 2 AEC/AWB warmup frames, copies verified JPEG (`0xFF 0xD8`) into PSRAM, and calls `esp_camera_deinit()` on every exit path before returning.
  - `camera_snapshot_free()` releases PSRAM immediately after streaming.
- **HTTP JPEG Streaming & Built-in Web UI** (`src/remote_control.cpp`):
  - `GET /api/camera/snapshot?size=QVGA|VGA|SVGA|UXGA` (default `VGA`): streams `image/jpeg` directly from PSRAM in 2 KiB chunks with `yield()`, returning `X-Camera-Width`, `X-Camera-Height`, `X-Camera-Capture-Ms`, `X-Camera-Size-Bytes`, and `X-Camera-Temp-C` headers.
  - Added **Wireless Camera (On-Demand)** card to `GET /` dashboard with resolution selector, **Take Photo**, live preview, metadata readout, and **Save** JPG download.
  - Added `REMOTE CAMTEST [size]` serial smoke test command.

## Build And End-to-End Hardware Verification

- PlatformIO build (`seeed_xiao_esp32s3`): **SUCCESS**, zero warnings.
  - RAM: 77,812 / 327,680 bytes (23.7%)
  - Flash: 1,683,713 / 3,342,336 bytes (50.4%)
- Python regression suite (`unittest discover -s tools/tests`): **58 tests OK** (4 skipped for optional audio/POSIX deps).
- Live verification on `COM11` & Home Wi-Fi LAN (`http://192.168.1.6/`, provisioned via BLE NVS `source=nvs`, `RSSI=-44 dBm`):
  - `REMOTE CAMTEST BADSIZE` -> `REMOTE CAMTEST ERR reason=BAD_SIZE`.
  - `REMOTE CAMTEST VGA` -> `REMOTE CAMTEST OK size=640x480 bytes=9950 ms=984 temp_deci_c=257` (25.7 °C).
  - Immediate retry -> `REMOTE CAMTEST ERR reason=COOLDOWN`.
  - Direct Wi-Fi HTTP fetch `GET http://192.168.1.6/api/camera/snapshot?size=VGA` -> **HTTP 200**, `9947 bytes`, valid JPEG `SOI/EOI = ffd8 / ffd9`, `640x480`, `983 ms`, `25.7 °C`.
  - Immediate HTTP retry -> **HTTP 429** `{"ok":false,"reason":"COOLDOWN"}`.
  - Post-capture `CAM INFO`: `free_psram=8371011` (zero PSRAM leak), microphone capture `read_errors=0`.
