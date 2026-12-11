# Wi-Fi v2.0 Status, Round Display UI, Antenna Scan, and NTP/NetCheck

Date: 2026-12-11 (Asia/Shanghai).
Branch: `feature/wifi-v2-status`, branched from `main` (`70307ae`).

## Scope

Integrates the non-blocking Wi-Fi STA state machine from `codex/wifi-status` onto the latest `main` (which includes the Round Display camera viewfinder and shared serial command router) and adds v2.0 diagnostics and UI:

- **Non-blocking Wi-Fi STA + exponential backoff reconnect** (`2s` to `30s`) with local credentials kept in ignored `src/wifi_credentials.h` (template in `src/wifi_credentials.example.h`, never read or printed).
- **Non-blocking NTP time synchronization** (`CST-8`, `ntp.aliyun.com` / `pool.ntp.org` / `time.nist.gov`) configured automatically on connect and polled every second without blocking the main loop.
- **On-demand async 2.4 GHz antenna scan** (`WIFI SCAN` or left tap on the Wi-Fi screen) reporting AP count, strongest RSSI, and top 8 APs sorted by RSSI, then freeing scan buffers immediately.
- **On-demand bounded Internet/DNS/TCP check** (`WIFI NETCHECK [host]` or right tap on the Wi-Fi screen) with 2500 ms TCP timeout.
- **Round Display UI**:
  - Subtle dirty-checked 4-bar Wi-Fi indicator at the top of the Pomodoro home screen (symmetric with `Mic:` at the bottom).
  - Settings menu `Wi-Fi` item (`OK` / `JOIN` / `RETRY` / `OFF`) entering a dedicated Round Display Wi-Fi & antenna status page (live RSSI dBm, 4-bar meter, channel, IP/gateway, NTP local time/date, scan summary, netcheck result; Left tap = Scan, Right tap = NetTest + NTP, Long press = Exit back to Pomodoro).
- **Host CLI helper**: `tools/wifi_diag.py` (`status`, `scan`, `ntp`, `netcheck`, `reconnect`, `all`) with parser unit tests in `tools/tests/test_wifi_diag.py`.

## Build And Automated Verification

- PlatformIO build (`seeed_xiao_esp32s3`): **SUCCESS**, zero warnings.
  - RAM: 50,820 / 327,680 bytes (15.5%)
  - Flash: 865,245 / 3,342,336 bytes (25.9%)
- Upload to `COM11`: **SUCCESS**.
- Python test suite (`unittest discover -s tools/tests`): **53 tests OK** (4 skipped for optional audio/POSIX deps).
- Live serial verification on `COM11` (offline / hotspot off):
  - `WIFI STATUS`: reported `state=reconnecting`, retries incrementing cleanly.
  - `WIFI NTP` / `WIFI NETCHECK`: returned `ERR NOT_CONNECTED` without blocking or crashing.
  - `WIFI SCAN`: async scan succeeded (`WIFI SCAN STARTED` -> `WIFI SCAN DONE`, detected 5 to 7 nearby 2.4 GHz APs down to `-93 dBm`).
  - `CAM INFO`: returned valid capability response (`CAM INFO 1 320 240 JPEG 262144 64 8372019`), confirming serial router coexistence.
  - `WIFI BOGUS`: returned `WIFI ERR BAD_CMD`.
  - Microphone capture remained uninterrupted (`frames=500 samples=80000 elapsed_ms=5000 read_errors=0`, zero I2C errors, zero faults).
- Live serial verification on `COM11` (online / phone hotspot enabled):
  - **Bug found & fixed during live online test**: Arduino-ESP32 2.0.17 `WiFi.scanNetworks(true, false)` leaves `wifi_scan_config_t.home_chan_dwell_time` uninitialized on the stack, causing `WIFI SCAN ERR code=-2` while STA is connected. Fixed in `src/wifi_status.cpp` by zero-initializing `wifi_scan_config_t` with `home_chan_dwell_time = 30`, calling `esp_wifi_scan_start(&cfg, false)`, and tracking `ARDUINO_EVENT_WIFI_SCAN_DONE`.
  - Post-fix `tools/wifi_diag.py --port COM11 all` passed with exit code 0:
    - `WIFI STATUS`: `state=connected`, local DHCP IP & gateway assigned, `RSSI=-23 dBm (4/4 bars)`, `Ch=6`, `Retries=0`, `Drops=0`, `NTP=synced`.
    - `WIFI NTP`: synced automatically on connect (`2026-12-11 22:45:35 CST`).
    - `WIFI NETCHECK`: DNS + TCP:80 reachability passed (`www.baidu.com`, RTT 235 ms / 487 ms across two runs).
    - `WIFI SCAN` while connected: `WIFI SCAN DONE count=10 best_rssi=-20` (signals down to `-93 dBm`), without dropping the active STA connection.

## Operator UI Reference

- Home screen top indicator shows 4-bar signal meter + `WiFi` / `Join` / `Off`.
- Long press -> Settings -> `Wi-Fi` -> dedicated Round Display Wi-Fi status page (Left tap: Scan APs, Right tap: NetTest + NTP, Long press: Exit back to Pomodoro).
