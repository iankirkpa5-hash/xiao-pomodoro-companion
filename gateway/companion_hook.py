#!/usr/bin/env python3
"""Coding Companion CLI & command wrapper for XIAO Pomodoro v3.0 Gateway.

Examples:
  python gateway/companion_hook.py status thinking "Reviewing API"
  python gateway/companion_hook.py status done "Tests passed"
  python gateway/companion_hook.py cmd START
  python gateway/companion_hook.py run --label "UnitTests" -- python -m unittest
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.request import ProxyHandler, Request, build_opener

DEFAULT_GATEWAY_URL = os.environ.get("XIAO_GATEWAY_URL", "http://127.0.0.1:8800")
VALID_STATES = ("thinking", "working", "done", "error", "idle")


def _build_opener():
    """Always bypass system HTTP proxies for local/LAN gateway calls."""
    return build_opener(ProxyHandler({}))


def post_json(gateway_url, path, payload, timeout_s=3.0):
    url = gateway_url.rstrip("/") + path
    raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = Request(
        url,
        data=raw,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    opener = _build_opener()
    try:
        with opener.open(req, timeout=timeout_s) as resp:
            body = json.loads(resp.read().decode("utf-8"))
            return True, resp.status, body
    except HTTPError as he:
        try:
            body = json.loads(he.read().decode("utf-8"))
        except Exception:
            body = {"ok": False, "reason": f"http_{he.code}"}
        return False, he.code, body
    except (URLError, TimeoutError, OSError, json.JSONDecodeError) as exc:
        return False, 0, {"ok": False, "reason": f"gateway_unreachable: {exc}"}


def send_companion_state(gateway_url, state, task="", device_id=None, push=True, source="companion_cli", timeout_s=3.0):
    payload = {
        "state": state,
        "task": task,
        "push": bool(push),
        "source": source,
    }
    if device_id:
        payload["device_id"] = device_id
    return post_json(gateway_url, "/api/companion/state", payload, timeout_s=timeout_s)


def send_device_command(gateway_url, action, text="", device_id=None, source="companion_cli", timeout_s=3.0):
    payload = {
        "action": action,
        "text": text,
        "source": source,
    }
    if device_id:
        payload["device_id"] = device_id
    return post_json(gateway_url, "/api/command", payload, timeout_s=timeout_s)


def _derive_label(cmd_args, explicit_label=None):
    if explicit_label and explicit_label.strip():
        return explicit_label.strip()
    if not cmd_args:
        return "Task"
    base = Path(cmd_args[0]).stem or cmd_args[0]
    if len(cmd_args) > 1:
        sub = Path(cmd_args[1]).name
        return f"{base} {sub}"[:20]
    return base[:20]


def run_wrapped_command(
    gateway_url,
    cmd_args,
    label=None,
    device_id=None,
    push=True,
    timeout_s=3.0,
    stderr=None,
):
    err_stream = stderr if stderr is not None else sys.stderr
    if not cmd_args:
        print("companion_hook: no command provided to run", file=err_stream)
        return 2

    task_label = _derive_label(cmd_args, label)
    ok, code, res = send_companion_state(
        gateway_url,
        "working",
        task=task_label,
        device_id=device_id,
        push=push,
        source="companion_run",
        timeout_s=timeout_s,
    )
    if not ok:
        print(
            f"[companion_hook] warn: failed to notify working (http={code}, reason={res.get('reason')})",
            file=err_stream,
        )

    started = time.monotonic()
    try:
        completed = subprocess.run(cmd_args, check=False)
        rc = int(completed.returncode)
    except OSError as exc:
        elapsed = max(0, int(round(time.monotonic() - started)))
        send_companion_state(
            gateway_url,
            "error",
            task=f"{task_label} spawn err",
            device_id=device_id,
            push=push,
            source="companion_run",
            timeout_s=timeout_s,
        )
        print(f"[companion_hook] failed to start command ({elapsed}s): {exc}", file=err_stream)
        return 127

    elapsed = max(0, int(round(time.monotonic() - started)))
    if rc == 0:
        final_state = "done"
        final_task = f"{task_label} {elapsed}s"
    else:
        final_state = "error"
        final_task = f"{task_label} rc={rc}"

    ok2, code2, res2 = send_companion_state(
        gateway_url,
        final_state,
        task=final_task,
        device_id=device_id,
        push=push,
        source="companion_run",
        timeout_s=timeout_s,
    )
    if not ok2:
        print(
            f"[companion_hook] warn: failed to notify {final_state} (http={code2}, reason={res2.get('reason')})",
            file=err_stream,
        )
    return rc


def build_parser():
    parser = argparse.ArgumentParser(
        description="Push Coding Companion status or wrap commands for XIAO Pomodoro Gateway"
    )
    parser.add_argument(
        "--gateway",
        default=DEFAULT_GATEWAY_URL,
        help=f"Gateway base URL (default: {DEFAULT_GATEWAY_URL})",
    )
    parser.add_argument("--device", default=None, help="Target device_id (default: gateway default)")
    parser.add_argument("--timeout", type=float, default=3.0, help="HTTP timeout seconds")

    sub = parser.add_subparsers(dest="subcommand", required=True)

    p_status = sub.add_parser("status", help="Set Coding Companion state (thinking/working/done/error/idle)")
    p_status.add_argument("state", choices=VALID_STATES)
    p_status.add_argument("task", nargs="*", help="Optional concise task description")
    p_status.add_argument("--no-push", action="store_true", help="Record in gateway only, skip XIAO LCD push")

    p_cmd = sub.add_parser("cmd", help="Dispatch an allowlisted remote command via gateway")
    p_cmd.add_argument("action", help="Allowlisted action, e.g. START, PAUSE, SHOW_MESSAGE")
    p_cmd.add_argument("text", nargs="*", help="Optional text argument for SHOW_MESSAGE")

    p_run = sub.add_parser("run", help="Wrap a shell command: Working -> Done/Error on XIAO")
    p_run.add_argument("--label", default=None, help="Short label shown on XIAO Round Display")
    p_run.add_argument("--no-push", action="store_true", help="Record in gateway only, skip XIAO LCD push")
    p_run.add_argument("command", nargs=argparse.REMAINDER, help="Command to execute (prefix with --)")

    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.subcommand == "status":
        task_text = " ".join(args.task).strip()
        ok, code, res = send_companion_state(
            args.gateway,
            args.state,
            task=task_text,
            device_id=args.device,
            push=not args.no_push,
            timeout_s=args.timeout,
        )
        print(json.dumps({"ok": ok, "http_status": code, "response": res}, ensure_ascii=False))
        return 0 if ok else 1

    if args.subcommand == "cmd":
        msg_text = " ".join(args.text).strip()
        ok, code, res = send_device_command(
            args.gateway,
            args.action,
            text=msg_text,
            device_id=args.device,
            timeout_s=args.timeout,
        )
        print(json.dumps({"ok": ok, "http_status": code, "response": res}, ensure_ascii=False))
        return 0 if ok else 1

    if args.subcommand == "run":
        cmd_args = list(args.command)
        if cmd_args and cmd_args[0] == "--":
            cmd_args = cmd_args[1:]
        return run_wrapped_command(
            args.gateway,
            cmd_args,
            label=args.label,
            device_id=args.device,
            push=not args.no_push,
            timeout_s=args.timeout,
        )

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
