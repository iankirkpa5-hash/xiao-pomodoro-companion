"""Proxy-free HTTP client for talking to XIAO Pomodoro over LAN."""
import json
import re
from urllib.error import HTTPError, URLError
from urllib.request import ProxyHandler, Request, build_opener

ALLOWED_ACTIONS = frozenset(
    {
        "START",
        "PAUSE",
        "RESET",
        "SET_FOCUS_25",
        "SET_FOCUS_45",
        "SET_FOCUS_50",
        "SET_BRIGHTNESS_30",
        "SET_BRIGHTNESS_60",
        "SET_BRIGHTNESS_100",
        "CLEAR_STATS",
        "SHOW_MESSAGE",
        "SET_COMPANION",
    }
)

COMPANION_PREFIX = {
    "thinking": "Think",
    "working": "Work",
    "done": "Done",
    "error": "Error",
    "idle": "Idle",
}

MAX_MESSAGE_LEN = 32
MAX_COMPANION_PAYLOAD_LEN = 48


def sanitize_ascii_message(text):
    """Return bounded printable ASCII message (<= 32 chars) suitable for XIAO LCD."""
    if not isinstance(text, str):
        return ""
    cleaned = "".join(ch if 32 <= ord(ch) <= 126 else " " for ch in text)
    cleaned = re.sub(r"\s+", " ", cleaned).strip()
    return cleaned[:MAX_MESSAGE_LEN]


def format_companion_message(state, task=""):
    """Format a coding companion state into a concise <=32 char XIAO LCD banner."""
    key = str(state or "").strip().lower()
    prefix = COMPANION_PREFIX.get(key)
    if prefix is None:
        return None
    clean_task = sanitize_ascii_message(task)
    if not clean_task:
        defaults = {
            "thinking": "AI: Thinking...",
            "working": "AI: Working...",
            "done": "Task Done!",
            "error": "Task Error!",
            "idle": "Ready",
        }
        return defaults[key]
    msg = f"{prefix}: {clean_task}"
    return msg[:MAX_MESSAGE_LEN]


def format_companion_payload(state, task=""):
    """Format SET_COMPANION payload: '<state>' or '<state>|<clean_task>' (<=48 ASCII chars)."""
    key = str(state or "").strip().lower()
    if key not in COMPANION_PREFIX:
        return None
    if key == "idle":
        return "idle"
    clean_task = sanitize_ascii_message(str(task or "").replace("|", " "))
    if not clean_task:
        return key
    max_task = MAX_COMPANION_PAYLOAD_LEN - len(key) - 1
    return f"{key}|{clean_task[:max_task]}"


def validate_command(action, text=None):
    """Validate structured command against strict allowlist before forwarding."""
    if not isinstance(action, str) or action not in ALLOWED_ACTIONS:
        return False, "unknown_action", ""
    if action == "SHOW_MESSAGE":
        clean = sanitize_ascii_message(text or "")
        if not clean:
            return False, "invalid_message", ""
        return True, "", clean
    if action == "SET_COMPANION":
        raw = str(text or "").strip()
        if "|" in raw:
            st, task = raw.split("|", 1)
        else:
            st, task = raw, ""
        payload = format_companion_payload(st, task)
        if payload is None:
            return False, "invalid_companion", ""
        return True, "", payload
    return True, "", ""


class XiaoDeviceClient:
    def __init__(self, timeout_s=3.0):
        self.timeout_s = timeout_s
        # Bypass system/clash HTTP proxies so LAN requests to 192.168.x.x work reliably.
        self._opener = build_opener(ProxyHandler({}))

    def fetch_status(self, host):
        url = f"http://{host}/api/status"
        try:
            with self._opener.open(url, timeout=self.timeout_s) as resp:
                data = json.loads(resp.read().decode("utf-8"))
                return True, data, "ok"
        except (HTTPError, URLError, TimeoutError, OSError, json.JSONDecodeError) as exc:
            return False, None, str(exc)

    def send_command(self, host, action, text=None):
        valid, err_reason, clean_text = validate_command(action, text)
        if not valid:
            return {
                "ok": False,
                "applied": False,
                "http_status": 400,
                "reason": err_reason,
            }

        payload = {"action": action}
        if action in ("SHOW_MESSAGE", "SET_COMPANION"):
            payload["text"] = clean_text
        raw = json.dumps(payload).encode("utf-8")
        req = Request(
            f"http://{host}/api/command",
            data=raw,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        try:
            with self._opener.open(req, timeout=self.timeout_s) as resp:
                body = json.loads(resp.read().decode("utf-8"))
                return {
                    "ok": bool(body.get("ok")),
                    "applied": bool(body.get("applied")),
                    "http_status": resp.status,
                    "reason": str(body.get("reason") or "ok"),
                }
        except HTTPError as he:
            reason = f"http_{he.code}"
            try:
                body = json.loads(he.read().decode("utf-8"))
                reason = str(body.get("reason") or reason)
            except Exception:
                pass
            return {
                "ok": False,
                "applied": False,
                "http_status": he.code,
                "reason": reason,
            }
        except (URLError, TimeoutError, OSError, json.JSONDecodeError) as exc:
            return {
                "ok": False,
                "applied": False,
                "http_status": 502,
                "reason": f"unreachable: {exc}",
            }

    def proxy_request(self, host, method, path, body=None, timeout_s=None, extra_header_names=()):
        """Forward a proxy-free HTTP request to XIAO and return raw status/type/bytes/headers."""
        url = f"http://{host}{path}"
        headers = {}
        data = None
        if body is not None:
            data = body if isinstance(body, (bytes, bytearray)) else json.dumps(body).encode("utf-8")
            headers["Content-Type"] = "application/json"
        req = Request(url, data=data, headers=headers, method=method)
        effective_timeout = timeout_s if timeout_s is not None else self.timeout_s
        try:
            with self._opener.open(req, timeout=effective_timeout) as resp:
                raw = resp.read()
                ctype = resp.headers.get("Content-Type", "application/json; charset=utf-8")
                forwarded = {
                    name: resp.headers.get(name)
                    for name in extra_header_names
                    if resp.headers.get(name) is not None
                }
                return resp.status, ctype, raw, forwarded
        except HTTPError as he:
            raw = he.read()
            ctype = he.headers.get("Content-Type", "application/json; charset=utf-8") if he.headers else "application/json; charset=utf-8"
            return he.code, ctype, raw, {}
        except (URLError, TimeoutError, OSError) as exc:
            err = json.dumps({"ok": False, "reason": f"unreachable: {exc}"}).encode("utf-8")
            return 502, "application/json; charset=utf-8", err, {}

    def open_camera_stream(self, host, size="QVGA", timeout_s=8.0):
        """Open proxy-free MJPEG stream on XIAO Port 81."""
        safe_size = "VGA" if str(size).upper() == "VGA" else "QVGA"
        url = f"http://{host}:81/stream?size={safe_size}"
        return self._opener.open(url, timeout=timeout_s)
