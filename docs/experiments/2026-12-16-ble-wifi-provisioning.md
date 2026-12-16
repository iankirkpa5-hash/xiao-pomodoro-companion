# BLE Wi-Fi Provisioning (NVS Credentials & 2.4 GHz AP Picker)

Date: 2026-12-16 (Asia/Shanghai).
Branch: `feature/ble-wifi-provisioning`, branched from `main` (`85bf176`).

## Scope

Adds zero-reflash Wi-Fi provisioning over the existing `XIAO-Pomodoro` BLE 5.0 GATT service and Web Bluetooth monitor (`http://127.0.0.1:8767`):

- **NVS Wi-Fi Credential Storage** (`src/wifi_status.h` / `src/wifi_status.cpp`):
  - Stores runtime credentials in ESP32 Preferences namespace `xiao_wifi` (`ssid` max 32 bytes, `pass` empty for open AP or 8–63 bytes for WPA2/WPA3).
  - Load priority at boot: NVS override (`source=nvs`) -> compile-time `src/wifi_credentials.h` fallback (`source=header`) -> offline (`source=none`).
  - Never prints SSID or password over serial and never exposes passwords over BLE or HTTP; clears transient stack/queue buffers with `memset` right after saving.
  - Caches deduplicated top 2.4 GHz scan APs and formats compact JSON (`wifi_format_scan_json`) fitting within a single 247-byte BLE MTU notification.
  - Added `WIFI CRED STATUS` and `WIFI CRED CLEAR` serial diagnostic commands.
- **BLE Provisioning GATT Characteristic** (`src/ble_service.h` / `src/ble_service.cpp`):
  - Characteristic UUID `7869616f-706f-4d6f-8001-000000000005` (`READ | WRITE | WRITE_NR | NOTIFY` + `BLE2902`).
  - Supports `SCAN` (triggers async 2.4 GHz Wi-Fi scan and pushes AP JSON list on completion), `SET\n<ssid>\n<password>` (saves to NVS and connects immediately), and `CLEAR` (removes NVS override and falls back to header).
  - Extended 1 Hz `Status` JSON (`...0002`) with `"ws"`, `"ip"`, and `"src"` so the browser displays live connection progress and a direct link to the device's LAN dashboard once connected.
- **Web Bluetooth Provisioning UI** (`tools/ble-monitor/index.html`):
  - Added Wi-Fi setup card with 2.4 GHz AP scanner list (click to auto-fill SSID), password input with show/hide toggle, Save & Connect button, Reset Default button, and live IP link.

## Build And Verification

- PlatformIO build (`seeed_xiao_esp32s3`): **SUCCESS**, zero warnings.
  - RAM: 77,804 / 327,680 bytes (23.7%)
  - Flash: 1,677,921 / 3,342,336 bytes (50.2%)
- Uploaded to `COM11`: **SUCCESS**.
- Python regression suite (`unittest discover -s tools/tests`): **58 tests OK** (4 skipped for optional audio/POSIX deps).
- Live device verification on `COM11`: `WIFI CRED source=header ssid_len=3`, `BLE STATUS state=adv name=XIAO-Pomodoro adv=on`, `CAM INFO` valid, mic CSV telemetry running cleanly, and `http://127.0.0.1:8767/` verified serving `WIFI_PROV_UUID`.
