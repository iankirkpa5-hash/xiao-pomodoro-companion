"""v4.0 Natural-Language to Structured Allowlisted Command Adapter.

Translates Chinese / English voice or text phrases into a bounded list of
allowlisted XIAO Pomodoro / Coding Companion commands plus spoken TTS feedback.
Unsafe or unrecognized text is never forwarded to hardware.
"""
import re

from gateway.device_client import sanitize_ascii_message

_FOCUS_MAP = {
    25: "SET_FOCUS_25",
    45: "SET_FOCUS_45",
    50: "SET_FOCUS_50",
}

_BRIGHT_MAP = {
    30: "SET_BRIGHTNESS_30",
    60: "SET_BRIGHTNESS_60",
    100: "SET_BRIGHTNESS_100",
}


def _extract_minutes(low):
    m = re.search(r"\b(25|45|50)\b", low)
    if m:
        return int(m.group(1))
    if any(k in low for k in ("二十五", "25分", "25 min")):
        return 25
    if any(k in low for k in ("四十五", "45分", "45 min")):
        return 45
    if any(k in low for k in ("五十", "50分", "50 min")):
        return 50
    return None


def _extract_brightness(low):
    if any(k in low for k in ("30%", "30 %", "亮度30", "亮度 30", "調暗", "调暗", "變暗", "变暗", "暗一點", "暗一点", "dim", "low bright")):
        return 30
    if any(k in low for k in ("100%", "100 %", "亮度100", "亮度 100", "最亮", "全亮", "調亮", "调亮", "亮一點", "亮一点", "full bright", "max bright")):
        return 100
    if any(k in low for k in ("60%", "60 %", "亮度60", "亮度 60", "正常亮度", "中等亮度", "medium bright", "normal bright")):
        return 60
    return None


def format_status_reply(status_obj):
    """Build spoken zh-Hant & English status summary from live XIAO /api/status."""
    if not isinstance(status_obj, dict):
        return (
            "目前無法讀取 XIAO 設備狀態，請確認連線。",
            "XIAO device status is currently unavailable.",
        )
    mode = str(status_obj.get("mode") or "Focus")
    mode_zh = "專注" if mode.lower() == "focus" else "休息"
    running = bool(status_obj.get("running"))
    state_zh = "進行中" if running else "已暫停"
    state_en = "running" if running else "paused"
    rem = max(0, int(status_obj.get("remaining") or 0))
    mins, secs = divmod(rem, 60)
    done = int(status_obj.get("done") or 0)
    zh = f"目前為{mode_zh}模式（{state_zh}），剩餘 {mins} 分 {secs} 秒，今日已完成 {done} 次專注。"
    en = f"{mode} mode ({state_en}), {mins} minutes {secs} seconds remaining, {done} sessions completed."
    return zh, en


def parse_natural_command(raw_text):
    """Parse natural text into a validated structured intent dict.

    Returns dict with keys:
      ok (bool), intent (str), commands (list of {action, text}),
      companion (None or {state, task}), ui_action (None or str),
      query_status (bool), reply_zh (str), reply_en (str), reason (str)
    """
    text = str(raw_text or "").strip()
    if not text:
        return {
            "ok": False,
            "intent": "empty",
            "commands": [],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": "請先輸入或說出指令。",
            "reply_en": "Please provide a command.",
            "reason": "empty_text",
        }

    low = text.lower()

    # 1. Explicit Round Display message: "顯示 Hello" / "show Take a break"
    msg_match = re.match(r"^(?:顯示|显示|推播|推送|show(?:\s+message)?|say)\s+(.+)$", text, flags=re.IGNORECASE)
    if msg_match:
        clean = sanitize_ascii_message(msg_match.group(1))
        if not clean:
            return {
                "ok": False,
                "intent": "show_message",
                "commands": [],
                "companion": None,
                "ui_action": None,
                "query_status": False,
                "reply_zh": "圓屏訊息目前僅支援英文與 ASCII 字元。",
                "reply_en": "Round display messages support printable ASCII characters only.",
                "reason": "invalid_message",
            }
        return {
            "ok": True,
            "intent": "show_message",
            "commands": [{"action": "SHOW_MESSAGE", "text": clean}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": f"已將訊息「{clean}」推播到圓屏。",
            "reply_en": f"Displayed '{clean}' on XIAO.",
            "reason": "ok",
        }

    # 2. Camera controls (UI actions proxied through Gateway)
    if any(k in low for k in ("停止串流", "關閉相機", "关闭相机", "關閉鏡頭", "关闭镜头", "stop live", "stop camera", "close camera")):
        return {
            "ok": True,
            "intent": "camera_stop",
            "commands": [],
            "companion": None,
            "ui_action": "stop_live",
            "query_status": False,
            "reply_zh": "好的，已停止相機即時串流。",
            "reply_en": "Stopped camera live stream.",
            "reason": "ok",
        }
    if any(k in low for k in ("開啟即時", "开启即时", "即時畫面", "即时画面", "打開相機", "打开相机", "開相機", "开相机", "start live", "open camera", "live view")):
        return {
            "ok": True,
            "intent": "camera_live",
            "commands": [],
            "companion": None,
            "ui_action": "start_live",
            "query_status": False,
            "reply_zh": "好的，正在開啟無線即時畫面。",
            "reply_en": "Starting wireless live camera stream.",
            "reason": "ok",
        }
    if any(k in low for k in ("拍一張", "拍一张", "拍照", "照相", "截圖", "截图", "take a photo", "take photo", "snapshot", "capture")):
        return {
            "ok": True,
            "intent": "camera_photo",
            "commands": [],
            "companion": None,
            "ui_action": "take_photo",
            "query_status": False,
            "reply_zh": "好的，正在為您拍攝無線照片。",
            "reply_en": "Taking a wireless snapshot now.",
            "reason": "ok",
        }

    # 3. Live status query (speaks live device status via TTS)
    if any(k in low for k in ("現在狀態", "现在状态", "狀態", "状态", "還剩多久", "还剩多久", "剩餘時間", "剩余时间", "完成幾次", "完成几次", "status", "how much time", "remaining")):
        return {
            "ok": True,
            "intent": "query_status",
            "commands": [],
            "companion": None,
            "ui_action": None,
            "query_status": True,
            "reply_zh": "",
            "reply_en": "",
            "reason": "ok",
        }

    # 4. Coding Companion states
    comp_rules = [
        ("thinking", ("思考中", "思考", "thinking", "think"), "已切換圓屏為思考中狀態。", "Switched XIAO to Thinking mode."),
        ("working", ("工作中", "執行中", "执行中", "開發中", "开发中", "working", "work"), "已切換圓屏為執行中狀態。", "Switched XIAO to Working mode."),
        ("done", ("任務完成", "任务完成", "完成了", "已完成", "done", "finished"), "太棒了，已將圓屏切為完成笑臉。", "Switched XIAO to Done mode."),
        ("error", ("發生錯誤", "发生错误", "報錯", "报错", "失敗", "失败", "error", "failed"), "已將圓屏切為錯誤警示狀態。", "Switched XIAO to Error alert mode."),
        ("idle", ("待機", "待机", "退出陪伴", "回到番茄", "idle", "dismiss companion"), "已退出陪伴畫面，回到番茄鐘。", "Returned XIAO to Pomodoro home."),
    ]
    for st_key, keywords, zh_rep, en_rep in comp_rules:
        for kw in keywords:
            if kw in low:
                # Extract optional ASCII task after keyword
                idx = low.find(kw)
                rest = text[idx + len(kw):].strip(" ：:，,。")
                ascii_task = sanitize_ascii_message(rest) if st_key != "idle" else ""
                return {
                    "ok": True,
                    "intent": f"companion_{st_key}",
                    "commands": [],
                    "companion": {"state": st_key, "task": ascii_task},
                    "ui_action": None,
                    "query_status": False,
                    "reply_zh": zh_rep,
                    "reply_en": en_rep,
                    "reason": "ok",
                }

    # 5. Clear stats
    if any(k in low for k in ("清除統計", "清除统计", "清除完成", "清空紀錄", "清空记录", "歸零", "归零", "clear stats", "clear done")):
        return {
            "ok": True,
            "intent": "clear_stats",
            "commands": [{"action": "CLEAR_STATS", "text": ""}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": "已清除今日專注完成計數。",
            "reply_en": "Cleared the completed session counter.",
            "reason": "ok",
        }

    # 6. Brightness
    bright = _extract_brightness(low)
    if bright is not None:
        return {
            "ok": True,
            "intent": f"brightness_{bright}",
            "commands": [{"action": _BRIGHT_MAP[bright], "text": ""}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": f"已將圓屏亮度調整為 {bright}%。",
            "reply_en": f"Set screen brightness to {bright} percent.",
            "reason": "ok",
        }

    # 7. Reset timer
    if any(k in low for k in ("重置", "重設", "重设", "重來", "重来", "reset")):
        return {
            "ok": True,
            "intent": "reset",
            "commands": [{"action": "RESET", "text": ""}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": "已重置番茄鐘計時器。",
            "reply_en": "Pomodoro timer has been reset.",
            "reason": "ok",
        }

    # 8. Pause timer
    if any(k in low for k in ("暫停", "暂停", "停一下", "休息一下", "先停", "pause", "stop timer")):
        return {
            "ok": True,
            "intent": "pause",
            "commands": [{"action": "PAUSE", "text": ""}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": "已暫停番茄鐘。",
            "reply_en": "Paused the Pomodoro timer.",
            "reason": "ok",
        }

    # 9. Focus duration + optional Start (supports compound: "開始 45 分鐘專注"!)
    mins = _extract_minutes(low)
    wants_start = any(k in low for k in ("開始", "开始", "啟動", "启动", "繼續", "继续", "專注", "专注", "start", "resume", "focus", "go"))
    if mins is not None:
        cmds = [{"action": _FOCUS_MAP[mins], "text": ""}]
        if any(k in low for k in ("開始", "开始", "啟動", "启动", "start", "go")):
            cmds.append({"action": "START", "text": ""})
            return {
                "ok": True,
                "intent": f"focus_{mins}_start",
                "commands": cmds,
                "companion": None,
                "ui_action": None,
                "query_status": False,
                "reply_zh": f"已設定 {mins} 分鐘並開始專注，加油！",
                "reply_en": f"Set focus to {mins} minutes and started.",
                "reason": "ok",
            }
        return {
            "ok": True,
            "intent": f"focus_{mins}",
            "commands": cmds,
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": f"已將專注時長調整為 {mins} 分鐘。",
            "reply_en": f"Set focus duration to {mins} minutes.",
            "reason": "ok",
        }

    if wants_start:
        return {
            "ok": True,
            "intent": "start",
            "commands": [{"action": "START", "text": ""}],
            "companion": None,
            "ui_action": None,
            "query_status": False,
            "reply_zh": "已開始專注計時。",
            "reply_en": "Started the Pomodoro timer.",
            "reason": "ok",
        }

    return {
        "ok": False,
        "intent": "unknown",
        "commands": [],
        "companion": None,
        "ui_action": None,
        "query_status": False,
        "reply_zh": f"抱歉，目前無法辨識「{text}」。試試「開始 45 分鐘專注」、「調亮螢幕」、「拍一張」或「現在狀態」。",
        "reply_en": f"Sorry, I didn't recognize '{text}'. Try 'start 45 min focus', 'full brightness', 'take photo', or 'status'.",
        "reason": "unrecognized_intent",
    }
