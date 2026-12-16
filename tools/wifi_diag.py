#!/usr/bin/env python3
"""Bounded USB serial Wi-Fi / antenna diagnostic helper for XIAO ESP32S3."""
import argparse
import re
import sys
import time

try:
    import serial
except ImportError:  # pragma: no cover - optional for pure parser unit tests
    serial = None

STATUS_RE = re.compile(
    r"^WIFI STATUS state=(\S+) ip=(\S+) gw=(\S+) rssi=(-?\d+) bars=(\d+) "
    r"ch=(\d+) retries=(\d+) drops=(\d+) ntp=(\S+) time=(\S+) net=(\S+)$"
)
SCAN_DONE_RE = re.compile(r"^WIFI SCAN DONE count=(\d+) best_rssi=(-?\d+)$")
SCAN_AP_RE = re.compile(
    r"^WIFI AP (\d+) rssi=(-?\d+) ch=(\d+) enc=(\S+) ssid=(\S+)$"
)
NETCHECK_OK_RE = re.compile(
    r"^WIFI NETCHECK OK host=(\S+) ip=(\S+) port=(\d+) rtt_ms=(\d+)$"
)
NETCHECK_FAIL_RE = re.compile(
    r"^WIFI NETCHECK FAIL host=(\S+)(?: ip=(\S+))? reason=(\S+) elapsed_ms=(\d+)$"
)
NTP_RE = re.compile(r"^WIFI NTP state=(\S+) date=(\S+) time=(\S+)$")
WEBHOOK_STATUS_RE = re.compile(
    r"^WEBHOOK STATUS enabled=(yes|no) target=(\S+) sent=(\d+) fail=(\d+) "
    r"dropped=(\d+) offline_skip=(\d+) last_code=(-?\d+) last_rtt_ms=(\d+) "
    r"last_event=(\S+)$"
)
WEBHOOK_DELIVERY_RE = re.compile(
    r"^WEBHOOK (SENT|FAIL) event=(\S+) code=(-?\d+) rtt_ms=(\d+)$"
)
REMOTE_STATUS_RE = re.compile(
    r"^REMOTE STATUS http=(up|down) port=(\d+) mdns=(\S+) ip=(\S+) "
    r"handled=(\d+) rejected=(\d+)$"
)
REMOTE_RESULT_RE = re.compile(
    r"^REMOTE RESULT http=(\d+) ok=(true|false) applied=(true|false) reason=(\S+)$"
)
BLE_STATUS_RE = re.compile(
    r"^BLE STATUS state=(\S+) name=(\S+) clients=(\d+) adv=(on|off) "
    r"cmds=(\d+) rej=(\d+) scan_count=(-?\d+) best_rssi=(-?\d+)$"
)
BLE_SCAN_DONE_RE = re.compile(r"^BLE SCAN DONE count=(\d+) best_rssi=(-?\d+)$")
BLE_DEV_RE = re.compile(r"^BLE DEV (\d+) rssi=(-?\d+) addr=(\S+) name=(\S+)$")


def parse_status_line(line):
    match = STATUS_RE.fullmatch(line.strip())
    if not match:
        return None
    (
        state,
        ip,
        gw,
        rssi,
        bars,
        ch,
        retries,
        drops,
        ntp,
        time_str,
        net,
    ) = match.groups()
    return {
        "state": state,
        "ip": ip,
        "gateway": gw,
        "rssi_dbm": int(rssi),
        "signal_bars": int(bars),
        "channel": int(ch),
        "retries": int(retries),
        "drops": int(drops),
        "ntp": ntp,
        "time": time_str,
        "net": net,
    }


def parse_scan_ap_line(line):
    match = SCAN_AP_RE.fullmatch(line.strip())
    if not match:
        return None
    rank, rssi, ch, enc, ssid = match.groups()
    return {
        "rank": int(rank),
        "rssi_dbm": int(rssi),
        "channel": int(ch),
        "enc": enc,
        "ssid": ssid,
    }


def parse_netcheck_line(line):
    text = line.strip()
    ok_match = NETCHECK_OK_RE.fullmatch(text)
    if ok_match:
        host, ip, port, rtt = ok_match.groups()
        return {
            "ok": True,
            "host": host,
            "ip": ip,
            "port": int(port),
            "rtt_ms": int(rtt),
        }
    fail_match = NETCHECK_FAIL_RE.fullmatch(text)
    if fail_match:
        host, ip, reason, elapsed = fail_match.groups()
        return {
            "ok": False,
            "host": host,
            "ip": ip,
            "reason": reason,
            "elapsed_ms": int(elapsed),
        }
    if text.startswith("WIFI NETCHECK ERR "):
        return {"ok": False, "reason": text.split(" ", 3)[-1]}
    return None


def parse_ntp_line(line):
    text = line.strip()
    match = NTP_RE.fullmatch(text)
    if match:
        state, date_str, time_str = match.groups()
        return {"ok": True, "state": state, "date": date_str, "time": time_str}
    if text.startswith("WIFI NTP ERR "):
        return {"ok": False, "reason": text.split(" ", 3)[-1]}
    return None


def parse_webhook_status_line(line):
    match = WEBHOOK_STATUS_RE.fullmatch(line.strip())
    if not match:
        return None
    (
        enabled,
        target,
        sent,
        fail,
        dropped,
        offline_skip,
        last_code,
        last_rtt_ms,
        last_event,
    ) = match.groups()
    return {
        "enabled": enabled == "yes",
        "target": target,
        "sent": int(sent),
        "fail": int(fail),
        "dropped": int(dropped),
        "offline_skip": int(offline_skip),
        "last_code": int(last_code),
        "last_rtt_ms": int(last_rtt_ms),
        "last_event": last_event,
    }


def parse_webhook_delivery_line(line):
    match = WEBHOOK_DELIVERY_RE.fullmatch(line.strip())
    if not match:
        return None
    outcome, event_name, code, rtt_ms = match.groups()
    return {
        "ok": outcome == "SENT",
        "event": event_name,
        "code": int(code),
        "rtt_ms": int(rtt_ms),
    }


def parse_remote_status_line(line):
    match = REMOTE_STATUS_RE.fullmatch(line.strip())
    if not match:
        return None
    http_state, port, mdns, ip, handled, rejected = match.groups()
    return {
        "http_up": http_state == "up",
        "port": int(port),
        "mdns": mdns,
        "ip": ip,
        "handled": int(handled),
        "rejected": int(rejected),
    }


def parse_remote_result_line(line):
    match = REMOTE_RESULT_RE.fullmatch(line.strip())
    if not match:
        return None
    http_code, ok, applied, reason = match.groups()
    return {
        "http": int(http_code),
        "ok": ok == "true",
        "applied": applied == "true",
        "reason": reason,
    }


def parse_ble_status_line(line):
    match = BLE_STATUS_RE.fullmatch(line.strip())
    if not match:
        return None
    state, name, clients, adv, cmds, rej, scan_count, best_rssi = match.groups()
    return {
        "state": state,
        "name": name,
        "clients": int(clients),
        "adv": adv == "on",
        "cmds": int(cmds),
        "rej": int(rej),
        "scan_count": int(scan_count),
        "best_rssi": int(best_rssi),
    }


def parse_ble_dev_line(line):
    match = BLE_DEV_RE.fullmatch(line.strip())
    if not match:
        return None
    rank, rssi, addr, name = match.groups()
    return {
        "rank": int(rank),
        "rssi_dbm": int(rssi),
        "addr": addr,
        "name": name,
    }


def read_lines_until(port, timeout_s, stop_predicate):
    """Read newline-delimited lines from serial until predicate returns True or timeout."""
    buf = b""
    collected = []
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        chunk = port.read(256)
        if not chunk:
            continue
        buf += chunk
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.decode("utf-8", errors="replace").rstrip("\r")
            collected.append(line)
            if stop_predicate(line, collected):
                return collected
    return collected


def send_command(port, cmd):
    port.write((cmd + "\n").encode("ascii"))
    port.flush()


def run_status(port, timeout_s):
    send_command(port, "WIFI STATUS")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_status_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_status_line(line)
        if parsed:
            print(
                f"State: {parsed['state']} | IP: {parsed['ip']} | GW: {parsed['gateway']} | "
                f"RSSI: {parsed['rssi_dbm']} dBm ({parsed['signal_bars']}/4) | Ch: {parsed['channel']} | "
                f"Retries: {parsed['retries']} Drops: {parsed['drops']} | "
                f"NTP: {parsed['ntp']} ({parsed['time']}) | Net: {parsed['net']}"
            )
            return 0
    print("Timed out waiting for WIFI STATUS", file=sys.stderr)
    return 1


def run_ntp(port, timeout_s):
    send_command(port, "WIFI NTP")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_ntp_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_ntp_line(line)
        if parsed:
            if parsed["ok"]:
                print(f"NTP: {parsed['state']} | {parsed['date']} {parsed['time']} CST")
                return 0
            print(f"NTP error: {parsed['reason']}")
            return 1
    print("Timed out waiting for WIFI NTP", file=sys.stderr)
    return 1


def run_netcheck(port, host, timeout_s):
    cmd = f"WIFI NETCHECK {host}" if host else "WIFI NETCHECK"
    send_command(port, cmd)
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_netcheck_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_netcheck_line(line)
        if parsed:
            if parsed["ok"]:
                print(
                    f"NetCheck OK: host={parsed['host']} ip={parsed['ip']} "
                    f"port={parsed['port']} rtt={parsed['rtt_ms']} ms"
                )
                return 0
            print(f"NetCheck FAIL: {parsed}")
            return 1
    print("Timed out waiting for WIFI NETCHECK", file=sys.stderr)
    return 1


def run_scan(port, timeout_s):
    send_command(port, "WIFI SCAN")
    done_seen = [False]
    expected_aps = [0]
    ap_count = [0]

    def done(line, _):
        if line.startswith("WIFI SCAN ERR") or line == "WIFI SCAN BUSY":
            return True
        m = SCAN_DONE_RE.fullmatch(line.strip())
        if m:
            done_seen[0] = True
            expected_aps[0] = min(int(m.group(1)), 8)
            return expected_aps[0] == 0
        if done_seen[0] and parse_scan_ap_line(line):
            ap_count[0] += 1
            return ap_count[0] >= expected_aps[0]
        return False

    lines = read_lines_until(port, timeout_s, done)
    aps = [p for p in (parse_scan_ap_line(l) for l in lines) if p]
    for line in lines:
        if line.startswith("WIFI SCAN DONE") or line.startswith("WIFI SCAN ERR") or line == "WIFI SCAN BUSY":
            print(line)
    for ap in aps:
        print(
            f"  #{ap['rank']:>2}  {ap['rssi_dbm']:>4} dBm  Ch {ap['channel']:>2}  "
            f"{ap['enc']:<6}  {ap['ssid']}"
        )
    return 0 if done_seen[0] else 1


def run_webhook_status(port, timeout_s):
    send_command(port, "WEBHOOK STATUS")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_webhook_status_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_webhook_status_line(line)
        if parsed:
            print(
                f"Webhook: {'enabled' if parsed['enabled'] else 'disabled'} | "
                f"target={parsed['target']} | sent={parsed['sent']} fail={parsed['fail']} "
                f"drop={parsed['dropped']} skip={parsed['offline_skip']} | "
                f"last={parsed['last_event']} code={parsed['last_code']} ({parsed['last_rtt_ms']} ms)"
            )
            return 0
    print("Timed out waiting for WEBHOOK STATUS", file=sys.stderr)
    return 1


def run_webhook_set(port, url, timeout_s):
    send_command(port, f"WEBHOOK SET {url}")
    lines = read_lines_until(
        port,
        timeout_s,
        lambda line, _: line.startswith("WEBHOOK OK SET ") or line.startswith("WEBHOOK ERR "),
    )
    for line in reversed(lines):
        if line.startswith("WEBHOOK "):
            print(line)
            return 0 if line.startswith("WEBHOOK OK ") else 1
    print("Timed out waiting for WEBHOOK SET", file=sys.stderr)
    return 1


def run_webhook_clear(port, timeout_s):
    send_command(port, "WEBHOOK CLEAR")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: line.startswith("WEBHOOK OK CLEARED ")
    )
    for line in reversed(lines):
        if line.startswith("WEBHOOK "):
            print(line)
            return 0
    print("Timed out waiting for WEBHOOK CLEAR", file=sys.stderr)
    return 1


def run_webhook_test(port, timeout_s):
    send_command(port, "WEBHOOK TEST")
    lines = read_lines_until(
        port,
        timeout_s,
        lambda line, _: (
            parse_webhook_delivery_line(line) is not None
            or line.startswith("WEBHOOK ERR ")
            or line.startswith("WEBHOOK SKIP ")
        ),
    )
    for line in reversed(lines):
        delivery = parse_webhook_delivery_line(line)
        if delivery:
            print(
                f"Webhook {'SENT' if delivery['ok'] else 'FAIL'}: "
                f"event={delivery['event']} code={delivery['code']} rtt={delivery['rtt_ms']} ms"
            )
            return 0 if delivery["ok"] else 1
        if line.startswith("WEBHOOK ERR ") or line.startswith("WEBHOOK SKIP "):
            print(line)
            return 1
    print("Timed out waiting for WEBHOOK TEST delivery", file=sys.stderr)
    return 1


def run_remote_status(port, timeout_s):
    send_command(port, "REMOTE STATUS")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_remote_status_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_remote_status_line(line)
        if parsed:
            print(
                f"Remote HTTP: {'up' if parsed['http_up'] else 'down'} "
                f"(http://{parsed['ip']}/ | http://{parsed['mdns']}/) | "
                f"handled={parsed['handled']} rejected={parsed['rejected']}"
            )
            return 0
    print("Timed out waiting for REMOTE STATUS", file=sys.stderr)
    return 1


def run_remote_cmd(port, cmd_args, timeout_s):
    send_command(port, f"REMOTE CMD {cmd_args}")
    lines = read_lines_until(
        port,
        timeout_s,
        lambda line, _: (
            parse_remote_result_line(line) is not None
            or line.startswith("REMOTE ERR ")
        ),
    )
    for line in reversed(lines):
        parsed = parse_remote_result_line(line)
        if parsed:
            print(
                f"Remote Result: HTTP {parsed['http']} ok={parsed['ok']} "
                f"applied={parsed['applied']} reason={parsed['reason']}"
            )
            return 0 if parsed["ok"] else 1
        if line.startswith("REMOTE ERR "):
            print(line)
            return 1
    print("Timed out waiting for REMOTE RESULT", file=sys.stderr)
    return 1


def run_ble_status(port, timeout_s):
    send_command(port, "BLE STATUS")
    lines = read_lines_until(
        port, timeout_s, lambda line, _: parse_ble_status_line(line) is not None
    )
    for line in reversed(lines):
        parsed = parse_ble_status_line(line)
        if parsed:
            print(
                f"BLE: {parsed['state']} | name={parsed['name']} | adv={'on' if parsed['adv'] else 'off'} | "
                f"clients={parsed['clients']} cmds={parsed['cmds']}/{parsed['rej']} | "
                f"last_scan={parsed['scan_count']} ({parsed['best_rssi']} dBm)"
            )
            return 0
    print("Timed out waiting for BLE STATUS", file=sys.stderr)
    return 1


def run_ble_scan(port, timeout_s):
    send_command(port, "BLE SCAN")
    done_seen = [False]
    expected = [0]
    seen_devs = [0]

    def done(line, _):
        if line.startswith("BLE SCAN ERR") or line == "BLE SCAN BUSY":
            return True
        m = BLE_SCAN_DONE_RE.fullmatch(line.strip())
        if m:
            done_seen[0] = True
            expected[0] = min(int(m.group(1)), 8)
            return expected[0] == 0
        if done_seen[0] and parse_ble_dev_line(line):
            seen_devs[0] += 1
            return seen_devs[0] >= expected[0]
        return False

    lines = read_lines_until(port, timeout_s, done)
    devs = [p for p in (parse_ble_dev_line(l) for l in lines) if p]
    for line in lines:
        if line.startswith("BLE SCAN DONE") or line.startswith("BLE SCAN ERR") or line == "BLE SCAN BUSY":
            print(line)
    for dev in devs:
        print(f"  #{dev['rank']:>2}  {dev['rssi_dbm']:>4} dBm  {dev['addr']}  {dev['name']}")
    return 0 if done_seen[0] else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description="XIAO Wi-Fi / antenna serial diagnostic CLI")
    parser.add_argument("--port", default="COM11", help="Serial port (default: COM11)")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument(
        "action",
        choices=[
            "status",
            "scan",
            "ntp",
            "netcheck",
            "reconnect",
            "all",
            "webhook-status",
            "webhook-set",
            "webhook-test",
            "webhook-clear",
            "remote-status",
            "remote-cmd",
            "ble-status",
            "ble-scan",
            "ble-adv-on",
            "ble-adv-off",
        ],
        help="Diagnostic action to run",
    )
    parser.add_argument("--host", default=None, help="Optional host for netcheck")
    parser.add_argument("--url", default=None, help="Target URL for webhook-set")
    parser.add_argument("--cmd", default=None, help="Action + optional text for remote-cmd")
    args = parser.parse_args(argv)

    if serial is None:
        print("pyserial is required (pip install pyserial)", file=sys.stderr)
        return 2

    with serial.Serial(args.port, args.baud, timeout=0.2) as port:
        time.sleep(0.3)
        if args.action == "status":
            return run_status(port, 3.0)
        if args.action == "ntp":
            return run_ntp(port, 3.0)
        if args.action == "netcheck":
            return run_netcheck(port, args.host, 6.0)
        if args.action == "scan":
            return run_scan(port, 8.0)
        if args.action == "webhook-status":
            return run_webhook_status(port, 3.0)
        if args.action == "webhook-set":
            if not args.url:
                print("--url is required for webhook-set", file=sys.stderr)
                return 2
            return run_webhook_set(port, args.url, 3.0)
        if args.action == "webhook-test":
            return run_webhook_test(port, 6.0)
        if args.action == "webhook-clear":
            return run_webhook_clear(port, 3.0)
        if args.action == "remote-status":
            return run_remote_status(port, 3.0)
        if args.action == "remote-cmd":
            if not args.cmd:
                print("--cmd is required for remote-cmd", file=sys.stderr)
                return 2
            return run_remote_cmd(port, args.cmd, 3.0)
        if args.action == "ble-status":
            return run_ble_status(port, 3.0)
        if args.action == "ble-scan":
            return run_ble_scan(port, 8.0)
        if args.action in ("ble-adv-on", "ble-adv-off"):
            cmd = "BLE ADV ON" if args.action == "ble-adv-on" else "BLE ADV OFF"
            send_command(port, cmd)
            lines = read_lines_until(port, 3.0, lambda line, _: line == cmd)
            for line in lines:
                if line.startswith("BLE "):
                    print(line)
            return 0 if cmd in lines else 1
        if args.action == "reconnect":
            send_command(port, "WIFI RECONNECT")
            lines = read_lines_until(
                port,
                3.0,
                lambda line, _: line in ("WIFI RECONNECTING", "WIFI ERR DISABLED"),
            )
            for line in lines:
                if line.startswith("WIFI "):
                    print(line)
            return 0
        # action == "all"
        rc = run_status(port, 3.0)
        run_ntp(port, 3.0)
        run_netcheck(port, args.host, 6.0)
        scan_rc = run_scan(port, 8.0)
        return 0 if (rc == 0 and scan_rc == 0) else 1


if __name__ == "__main__":
    raise SystemExit(main())
