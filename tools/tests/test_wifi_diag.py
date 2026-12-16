import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import wifi_diag


class WifiDiagParserTests(unittest.TestCase):
    def test_parse_status_connected_and_offline(self):
        connected = wifi_diag.parse_status_line(
            "WIFI STATUS state=connected ip=192.168.43.102 gw=192.168.43.1 "
            "rssi=-52 bars=4 ch=6 retries=0 drops=1 ntp=synced "
            "time=2026-12-11T22:45:10 net=ok"
        )
        self.assertIsNotNone(connected)
        self.assertEqual(connected["state"], "connected")
        self.assertEqual(connected["ip"], "192.168.43.102")
        self.assertEqual(connected["rssi_dbm"], -52)
        self.assertEqual(connected["signal_bars"], 4)
        self.assertEqual(connected["channel"], 6)
        self.assertEqual(connected["drops"], 1)
        self.assertEqual(connected["ntp"], "synced")
        self.assertEqual(connected["net"], "ok")

        offline = wifi_diag.parse_status_line(
            "WIFI STATUS state=reconnecting ip=-- gw=-- rssi=0 bars=0 "
            "ch=0 retries=4 drops=0 ntp=off time=----/--/--T--:--:-- net=idle"
        )
        self.assertIsNotNone(offline)
        self.assertEqual(offline["state"], "reconnecting")
        self.assertEqual(offline["retries"], 4)

    def test_parse_scan_ap_line(self):
        ap = wifi_diag.parse_scan_ap_line(
            "WIFI AP 1 rssi=-40 ch=1 enc=WPA/2 ssid=Test_AP_2G"
        )
        self.assertEqual(
            ap,
            {
                "rank": 1,
                "rssi_dbm": -40,
                "channel": 1,
                "enc": "WPA/2",
                "ssid": "Test_AP_2G",
            },
        )
        self.assertIsNone(wifi_diag.parse_scan_ap_line("Pomodoro: Focus 1500s running=false"))

    def test_parse_netcheck_ok_fail_and_err(self):
        ok = wifi_diag.parse_netcheck_line(
            "WIFI NETCHECK OK host=www.baidu.com ip=180.101.50.242 port=80 rtt_ms=42"
        )
        self.assertEqual(
            ok,
            {
                "ok": True,
                "host": "www.baidu.com",
                "ip": "180.101.50.242",
                "port": 80,
                "rtt_ms": 42,
            },
        )
        fail = wifi_diag.parse_netcheck_line(
            "WIFI NETCHECK FAIL host=example.invalid reason=dns elapsed_ms=120"
        )
        self.assertEqual(fail["ok"], False)
        self.assertEqual(fail["reason"], "dns")

        err = wifi_diag.parse_netcheck_line("WIFI NETCHECK ERR NOT_CONNECTED")
        self.assertEqual(err, {"ok": False, "reason": "NOT_CONNECTED"})

    def test_parse_ntp_line(self):
        synced = wifi_diag.parse_ntp_line(
            "WIFI NTP state=synced date=2026-12-11 time=22:50:00"
        )
        self.assertEqual(
            synced,
            {"ok": True, "state": "synced", "date": "2026-12-11", "time": "22:50:00"},
        )
        err = wifi_diag.parse_ntp_line("WIFI NTP ERR NOT_CONNECTED")
        self.assertEqual(err, {"ok": False, "reason": "NOT_CONNECTED"})

    def test_parse_remote_status_and_result(self):
        status = wifi_diag.parse_remote_status_line(
            "REMOTE STATUS http=up port=80 mdns=xiao-pomodoro.local "
            "ip=10.123.62.160 handled=8 rejected=2"
        )
        self.assertEqual(
            status,
            {
                "http_up": True,
                "port": 80,
                "mdns": "xiao-pomodoro.local",
                "ip": "10.123.62.160",
                "handled": 8,
                "rejected": 2,
            },
        )
        ok_res = wifi_diag.parse_remote_result_line(
            "REMOTE RESULT http=200 ok=true applied=true reason=message_shown"
        )
        self.assertEqual(
            ok_res,
            {"http": 200, "ok": True, "applied": True, "reason": "message_shown"},
        )
        err_res = wifi_diag.parse_remote_result_line(
            "REMOTE RESULT http=400 ok=false applied=false reason=unknown_action"
        )
        self.assertEqual(
            err_res,
            {"http": 400, "ok": False, "applied": False, "reason": "unknown_action"},
        )

    def test_parse_ble_status_and_device(self):
        status = wifi_diag.parse_ble_status_line(
            "BLE STATUS state=adv name=XIAO-Pomodoro clients=1 adv=on "
            "cmds=3 rej=1 scan_count=4 best_rssi=-48"
        )
        self.assertEqual(
            status,
            {
                "state": "adv",
                "name": "XIAO-Pomodoro",
                "clients": 1,
                "adv": True,
                "cmds": 3,
                "rej": 1,
                "scan_count": 4,
                "best_rssi": -48,
            },
        )
        dev = wifi_diag.parse_ble_dev_line(
            "BLE DEV 1 rssi=-48 addr=aa:bb:cc:dd:ee:ff name=Phone_BLE"
        )
        self.assertEqual(
            dev,
            {
                "rank": 1,
                "rssi_dbm": -48,
                "addr": "aa:bb:cc:dd:ee:ff",
                "name": "Phone_BLE",
            },
        )


if __name__ == "__main__":
    unittest.main()
