# XIAO BLE 5.0 Web Bluetooth Monitor & Wi-Fi Provisioning

Zero-hotspot browser dashboard and **BLE Wi-Fi Provisioning** tool for **XIAO Pomodoro Companion** over the shared 2.4 GHz U.FL antenna.

## Usage

From the repository root:

```powershell
node tools/ble-monitor/serve.cjs
```

Open `http://127.0.0.1:8767` in desktop Chrome or Edge (localhost is a Web Bluetooth secure context), click **Connect XIAO (BLE)**, and select `XIAO-Pomodoro`.

## GATT Service Profile

* Device Name: `XIAO-Pomodoro`
* Service UUID: `7869616f-706f-4d6f-8001-000000000001`
* Status (`...0002`, `READ | NOTIFY`): compact 1 Hz JSON status (including Wi-Fi state, IP, RSSI, credential source)
* Command (`...0003`, `WRITE | WRITE_NR`): same 11 allowlisted commands as LAN HTTP (`START`, `PAUSE`, `RESET`, `SET_FOCUS_25/45/50`, `SET_BRIGHTNESS_30/60/100`, `CLEAR_STATS`, `SHOW_MESSAGE <text>`)
* Result (`...0004`, `READ | NOTIFY`): execution result JSON
* Wi-Fi Provisioning (`...0005`, `READ | WRITE | NOTIFY`):
  * Write `SCAN`: runs async 2.4 GHz AP scan and notifies top SSIDs/RSSI/channels
  * Write `SET\n<ssid>\n<password>`: validates, persists credentials to ESP32 NVS (`xiao_wifi`), and connects immediately (password is never echoed or readable)
  * Write `CLEAR`: removes NVS override and falls back to `src/wifi_credentials.h`
