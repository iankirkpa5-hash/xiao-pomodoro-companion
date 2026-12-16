# XIAO BLE 5.0 Web Bluetooth Monitor

Zero-hotspot browser dashboard for **XIAO Pomodoro Companion** using Web Bluetooth over the same 2.4 GHz U.FL antenna.

## Usage

From the repository root:

```powershell
node tools/ble-monitor/serve.cjs
```

Open `http://127.0.0.1:8767` in desktop Chrome or Edge (localhost is a Web Bluetooth secure context), click **Connect XIAO (BLE)**, and select `XIAO-Pomodoro`.

## GATT Service Profile

* Device Name: `XIAO-Pomodoro`
* Service UUID: `7869616f-706f-4d6f-8001-000000000001`
* Status (`...0002`, `READ | NOTIFY`): compact 1 Hz JSON status
* Command (`...0003`, `WRITE | WRITE_NR`): same 11 allowlisted commands as LAN HTTP (`START`, `PAUSE`, `RESET`, `SET_FOCUS_25/45/50`, `SET_BRIGHTNESS_30/60/100`, `CLEAR_STATS`, `SHOW_MESSAGE <text>`)
* Result (`...0004`, `READ | NOTIFY`): execution result JSON
