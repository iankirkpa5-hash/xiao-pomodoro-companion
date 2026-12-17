#!/usr/bin/env python3
"""v4.5 AI Coding Agent Hook Bridge (Claude Code / Codex / Shell -> XIAO Round Display).

Reads optional JSON hook payloads from stdin (e.g. Claude Code hook events) or
explicit CLI flags and pushes colorful Coding Companion states to XIAO via the
local Gateway. Always exits 0 so hooks never block or break your AI agent even
when the Gateway is offline.

Examples:
  echo '{"hook_event_name":"PreToolUse","tool_name":"Bash"}' | python gateway/agent_hooks.py
  python gateway/agent_hooks.py --event Stop
  python gateway/agent_hooks.py --print-claude-config
"""
import argparse
import json
import os
from pathlib import Path
import sys
import threading

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from gateway.companion_hook import DEFAULT_GATEWAY_URL, send_companion_state
from gateway.device_client import sanitize_ascii_message

EVENT_MAP = {
    # Claude Code hook_event_name values
    "userpromptsubmit": ("thinking", "AI Prompt"),
    "pretooluse": ("working", "Running Tool"),
    "posttooluse": ("working", "Analyzing"),
    "posttoolusefailure": ("error", "Tool Error"),
    "stop": ("done", "AI Ready!"),
    "subagentstop": ("done", "Subagent OK"),
    "notification": ("thinking", "Needs Input"),
    # Direct state aliases
    "thinking": ("thinking", "Thinking"),
    "working": ("working", "Working"),
    "done": ("done", "Done!"),
    "error": ("error", "Error"),
    "idle": ("idle", ""),
}


def map_hook_payload(payload, explicit_event=None, explicit_task=None):
    """Map an agent hook dict + optional overrides into (state, task) or (None, '')."""
    data = payload if isinstance(payload, dict) else {}
    raw_event = (
        explicit_event
        or data.get("hook_event_name")
        or data.get("event")
        or data.get("state")
        or ""
    )
    key = str(raw_event).strip().lower()
    mapped = EVENT_MAP.get(key)
    if mapped is None:
        return None, ""

    state, default_task = mapped
    if state == "idle":
        return "idle", ""

    if explicit_task and str(explicit_task).strip():
        clean = sanitize_ascii_message(str(explicit_task))
        return state, clean or default_task

    # Enrich task label from tool_name / message / prompt when ASCII is available
    tool_name = sanitize_ascii_message(str(data.get("tool_name") or ""))
    if tool_name:
        if state == "error":
            return state, f"{tool_name[:18]} err"
        return state, tool_name[:22]

    msg = sanitize_ascii_message(str(data.get("message") or data.get("title") or ""))
    if msg:
        return state, msg[:22]

    return state, default_task


def build_claude_settings_snippet(python_exe=None, script_path=None):
    py = str(python_exe or sys.executable)
    script = str(script_path or Path(__file__).resolve())
    cmd = f'"{py}" "{script}"'

    def _entry(event_arg=None):
        full_cmd = f"{cmd} --event {event_arg}" if event_arg else cmd
        return [{"hooks": [{"type": "command", "command": full_cmd}]}]

    return {
        "hooks": {
            "UserPromptSubmit": _entry("UserPromptSubmit"),
            "PreToolUse": [{"matcher": "*", "hooks": [{"type": "command", "command": f"{cmd} --event PreToolUse"}]}],
            "PostToolUseFailure": [
                {"matcher": "*", "hooks": [{"type": "command", "command": f"{cmd} --event PostToolUseFailure"}]}
            ],
            "Stop": _entry("Stop"),
            "Notification": _entry("Notification"),
        }
    }


def _read_stdin_json_if_piped(stdin_stream, timeout_s=0.35):
    """Read JSON from stdin with a hard timeout so non-TTY runners can never hang."""
    if stdin_stream is None:
        return {}
    try:
        if stdin_stream.isatty():
            return {}
    except Exception:
        return {}

    result = {}

    def _reader():
        try:
            raw = stdin_stream.read().strip()
            if raw:
                obj = json.loads(raw)
                if isinstance(obj, dict):
                    result["data"] = obj
        except Exception:
            pass

    t = threading.Thread(target=_reader, daemon=True)
    t.start()
    t.join(timeout=timeout_s)
    return result.get("data", {})


def main(argv=None, stdin_stream=None):
    parser = argparse.ArgumentParser(description="AI Coding Agent Hook -> XIAO Pomodoro Companion")
    parser.add_argument("--gateway", default=DEFAULT_GATEWAY_URL, help="Gateway URL")
    parser.add_argument("--event", default=None, help="Hook event name or state override")
    parser.add_argument("--task", default=None, help="Optional ASCII task label override")
    parser.add_argument("--from-stdin", action="store_true", help="Also parse JSON metadata from stdin")
    parser.add_argument("--timeout", type=float, default=1.5, help="Fast HTTP timeout (seconds)")
    parser.add_argument("--print-claude-config", action="store_true", help="Print Claude Code settings.json hooks snippet")
    args = parser.parse_args(argv)

    if args.print_claude_config:
        print(json.dumps(build_claude_settings_snippet(), indent=2, ensure_ascii=False))
        return 0

    stream = sys.stdin if stdin_stream is None else stdin_stream
    # Skip stdin wait completely when both --event and --task are explicit and --from-stdin is off.
    if args.event and args.task and not args.from_stdin:
        payload = {}
    else:
        payload = _read_stdin_json_if_piped(stream)
    state, task = map_hook_payload(payload, explicit_event=args.event, explicit_task=args.task)
    if state is None:
        return 0

    # Never fail/block the parent coding agent if Gateway is offline
    try:
        send_companion_state(
            args.gateway,
            state,
            task=task,
            push=True,
            source="agent_hook",
            timeout_s=args.timeout,
        )
    except Exception:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
