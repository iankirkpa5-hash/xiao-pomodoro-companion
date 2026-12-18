"""v4.4 Zero-Dependency AI Brain (Google Gemini API + OpenAI/Ollama Compatible).

Translates rich natural-language requests into strictly allowlisted XIAO
Pomodoro / Coding Companion actions, and analyzes OV2640 camera JPEGs via
Gemini multimodal Vision. API keys stay strictly on the local host (env var or
git-ignored SQLite DB) and are never sent to the microcontroller or exposed in
API responses.
"""
import base64
import ipaddress
import json
import os
import re
from urllib.error import HTTPError, URLError
from urllib.parse import urlparse
from urllib.request import ProxyHandler, Request, build_opener

from gateway.device_client import (
    ALLOWED_ACTIONS,
    COMPANION_PREFIX,
    format_companion_payload,
    sanitize_ascii_message,
    validate_command,
)

DEFAULT_GEMINI_MODEL = "gemini-2.5-flash"
DEFAULT_GEMINI_LIVE_MODEL = "models/gemini-2.5-flash-native-audio-latest"
DEFAULT_OPENAI_BASE = "http://127.0.0.1:11434/v1"
DEFAULT_OPENAI_MODEL = "qwen2.5:7b"
VALID_UI_ACTIONS = frozenset({"take_photo", "start_live", "stop_live"})

SYSTEM_PROMPT = """You are the local AI brain for a physical desktop gadget called "XIAO Pomodoro Companion" (Seeed XIAO ESP32S3 + 240x240 Round Display + OV2640 camera).

Return ONLY a valid JSON object matching this exact schema:
{
  "reply_zh": "Concise, warm Traditional Chinese spoken reply (<= 90 chars)",
  "display_en": "Short printable ASCII summary <= 24 chars for the 240x240 round screen (e.g. 'Focus 25m OK', 'Done: 5 today', 'Take a break!')",
  "commands": [{"action": "<ALLOWLISTED_ACTION>", "text": "<optional ASCII <= 32 chars>"}],
  "companion": {"state": "thinking|working|done|error|idle", "task": "<optional ASCII <= 24 chars>"} or null,
  "ui_action": "take_photo" | "start_live" | "stop_live" | null
}

Strict rules:
1. Allowed actions ONLY: START, PAUSE, RESET, SET_FOCUS_25, SET_FOCUS_45, SET_FOCUS_50, SET_BRIGHTNESS_30, SET_BRIGHTNESS_60, SET_BRIGHTNESS_100, CLEAR_STATS, SHOW_MESSAGE.
2. SHOW_MESSAGE "text" and companion "task" MUST be printable ASCII only (English/numbers/symbols, no Chinese characters on the ESP32 bitmap font).
3. You may return 0 commands if the user is just chatting or asking about their focus stats.
4. Never invent unsupported actions. Keep "commands" <= 3 items.
5. Keep "reply_zh" natural for spoken TTS feedback in Traditional Chinese.
"""


def is_local_or_lan_url(url):
    """Return True if URL points to localhost or an RFC1918 LAN IP (should bypass HTTP proxy)."""
    try:
        host = (urlparse(url).hostname or "").strip().lower()
    except Exception:
        return False
    if not host:
        return False
    if host in ("localhost", "127.0.0.1", "::1") or host.endswith(".local"):
        return True
    try:
        ip = ipaddress.ip_address(host)
        return ip.is_private or ip.is_loopback or ip.is_link_local
    except ValueError:
        return False


def build_opener_for_url(url):
    """Bypass system proxy for local/LAN endpoints (e.g. Ollama), keep system proxy for cloud APIs (e.g. Gemini)."""
    if is_local_or_lan_url(url):
        return build_opener(ProxyHandler({}))
    return build_opener()


def resolve_effective_api_key(cfg):
    """Return (api_key, source) checking saved config first, then host environment variables."""
    saved = str((cfg or {}).get("api_key") or "").strip()
    if saved:
        return saved, "saved"
    provider = str((cfg or {}).get("provider") or "gemini").strip().lower()
    if provider == "gemini":
        env_key = (os.environ.get("GEMINI_API_KEY") or os.environ.get("GOOGLE_API_KEY") or "").strip()
        if env_key:
            return env_key, "env"
    elif provider == "openai_compat":
        env_key = (os.environ.get("OPENAI_API_KEY") or "").strip()
        if env_key:
            return env_key, "env"
    return "", "none"


def extract_json_object(text):
    """Extract a JSON object from raw LLM text (tolerating ```json fences)."""
    raw = str(text or "").strip()
    if not raw:
        return None
    fence = re.search(r"```(?:json)?\s*(\{.*?\})\s*```", raw, flags=re.DOTALL | re.IGNORECASE)
    if fence:
        raw = fence.group(1).strip()
    else:
        start = raw.find("{")
        end = raw.rfind("}")
        if start != -1 and end != -1 and end > start:
            raw = raw[start:end + 1]
    try:
        obj = json.loads(raw)
        return obj if isinstance(obj, dict) else None
    except json.JSONDecodeError:
        return None


def sanitize_ai_plan(plan_obj):
    """Enforce strict allowlist validation on every command/companion/ui_action produced by an LLM."""
    if not isinstance(plan_obj, dict):
        return None

    reply_zh = str(plan_obj.get("reply_zh") or "").strip()[:240]
    display_en = sanitize_ascii_message(str(plan_obj.get("display_en") or ""))[:24]
    clean_cmds = []
    rejected_actions = []

    raw_cmds = plan_obj.get("commands")
    if isinstance(raw_cmds, list):
        for item in raw_cmds[:3]:
            if not isinstance(item, dict):
                continue
            action = str(item.get("action") or "").strip().upper()
            text = str(item.get("text") or "")
            if action == "SET_COMPANION":
                # Route companion updates via the dedicated companion field
                continue
            ok, _, clean_text = validate_command(action, text)
            if ok and action in ALLOWED_ACTIONS:
                clean_cmds.append({"action": action, "text": clean_text})
            elif action:
                rejected_actions.append(action)

    clean_comp = None
    raw_comp = plan_obj.get("companion")
    if isinstance(raw_comp, dict) and raw_comp.get("state"):
        st = str(raw_comp.get("state")).strip().lower()
        task = sanitize_ascii_message(str(raw_comp.get("task") or ""))[:24]
        if st in COMPANION_PREFIX and format_companion_payload(st, task) is not None:
            clean_comp = {"state": st, "task": "" if st == "idle" else task}

    ui_action = plan_obj.get("ui_action")
    if not isinstance(ui_action, str) or ui_action not in VALID_UI_ACTIONS:
        ui_action = None

    return {
        "reply_zh": reply_zh or "好的，已為您處理。",
        "display_en": display_en,
        "commands": clean_cmds,
        "companion": clean_comp,
        "ui_action": ui_action,
        "rejected_actions": rejected_actions,
    }


def _http_post_json(url, payload, headers=None, timeout_s=18.0, opener=None):
    raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req_headers = {
        "Content-Type": "application/json",
        "User-Agent": "XIAO-Pomodoro-Gateway/4.8",
    }
    if headers:
        req_headers.update(headers)
    req = Request(url, data=raw, headers=req_headers, method="POST")
    http_opener = opener if opener is not None else build_opener_for_url(url)
    try:
        with http_opener.open(req, timeout=timeout_s) as resp:
            data = json.loads(resp.read().decode("utf-8"))
            return True, resp.status, data, ""
    except HTTPError as he:
        detail = f"http_{he.code}"
        try:
            err_obj = json.loads(he.read().decode("utf-8"))
            msg = (err_obj.get("error") or {}).get("message") if isinstance(err_obj, dict) else None
            if msg:
                detail = f"http_{he.code}: {msg[:140]}"
        except Exception:
            pass
        return False, he.code, None, detail
    except (URLError, TimeoutError, OSError, json.JSONDecodeError) as exc:
        return False, 0, None, f"network_error: {exc}"


class AIBrain:
    """Manages Gemini / OpenAI-compatible AI requests with strict validation."""

    def __init__(self, opener=None):
        self._custom_opener = opener
        self._config = {
            "enabled": False,
            "provider": "gemini",
            "model": DEFAULT_GEMINI_MODEL,
            "base_url": "",
            "api_key": "",
        }
        self._stats = {
            "requests": 0,
            "vision_requests": 0,
            "last_error": "",
            "last_engine": "offline",
        }
        self._history = []  # Rolling multi-turn memory: list of {"role": "user"|"model", "text": str}
        self._max_history_turns = 8

    def reset_history(self):
        self._history.clear()

    def _append_history(self, user_text, model_reply):
        u = str(user_text or "").strip()[:200]
        m = str(model_reply or "").strip()[:240]
        if u:
            self._history.append({"role": "user", "text": u})
        if m:
            self._history.append({"role": "model", "text": m})
        max_items = self._max_history_turns * 2
        if len(self._history) > max_items:
            del self._history[:-max_items]

    def configure(self, cfg):
        merged = dict(self._config)
        for key in ("enabled", "provider", "model", "base_url", "api_key"):
            if key in cfg and cfg[key] is not None:
                merged[key] = cfg[key]
        provider = str(merged.get("provider") or "gemini").strip().lower()
        if provider not in ("gemini", "openai_compat", "offline"):
            provider = "gemini"
        merged["provider"] = provider
        merged["enabled"] = bool(merged.get("enabled")) and provider != "offline"
        merged["model"] = str(merged.get("model") or "").strip() or (
            DEFAULT_GEMINI_MODEL if provider == "gemini" else DEFAULT_OPENAI_MODEL
        )
        merged["base_url"] = str(merged.get("base_url") or "").strip().rstrip("/")
        merged["api_key"] = str(merged.get("api_key") or "").strip()
        self._config = merged
        self._stats["last_error"] = ""

    def is_ready(self):
        if not self._config["enabled"]:
            return False
        provider = self._config["provider"]
        if provider == "gemini":
            key, _ = resolve_effective_api_key(self._config)
            return bool(key)
        if provider == "openai_compat":
            return bool(self._config["base_url"] or DEFAULT_OPENAI_BASE)
        return False

    def status_snapshot(self):
        key, source = resolve_effective_api_key(self._config)
        key_type = "none"
        if key:
            if key.startswith("AQ."):
                key_type = "aistudio_aq"
            elif key.startswith("AIza"):
                key_type = "aistudio_aiza"
            else:
                key_type = "custom"
        return {
            "enabled": self._config["enabled"],
            "ready": self.is_ready(),
            "provider": self._config["provider"],
            "model": self._config["model"],
            "base_url": self._config["base_url"] or (DEFAULT_OPENAI_BASE if self._config["provider"] == "openai_compat" else ""),
            "has_api_key": bool(key),
            "key_source": source,
            "key_type": key_type,
            "requests": self._stats["requests"],
            "vision_requests": self._stats["vision_requests"],
            "history_turns": len(self._history) // 2,
            "live_model": DEFAULT_GEMINI_LIVE_MODEL,
            "last_engine": self._stats["last_engine"],
            "last_error": self._stats["last_error"],
        }

    def _call_gemini_generate(self, parts, system_text=None, json_mode=False, timeout_s=18.0, history=None):
        api_key, _ = resolve_effective_api_key(self._config)
        if not api_key:
            return False, None, "missing_gemini_api_key"
        model = self._config["model"] or DEFAULT_GEMINI_MODEL
        base = self._config["base_url"] or "https://generativelanguage.googleapis.com/v1beta"
        url = f"{base}/models/{model}:generateContent"
        contents = []
        if history:
            for h in history:
                contents.append({"role": h["role"], "parts": [{"text": h["text"]}]})
        contents.append({"role": "user", "parts": parts})
        body = {
            "contents": contents,
            "generationConfig": {"temperature": 0.25},
        }
        if system_text:
            body["systemInstruction"] = {"parts": [{"text": system_text}]}
        if json_mode:
            body["generationConfig"]["responseMimeType"] = "application/json"

        ok, status_code, data, err = _http_post_json(
            url,
            body,
            headers={"x-goog-api-key": api_key},
            timeout_s=timeout_s,
            opener=self._custom_opener,
        )
        # Auto-fallback to sibling free-tier Flash-Lite model on temporary 503 high-demand spikes.
        if not ok and status_code == 503 and not self._config["base_url"]:
            fallback_model = (
                "gemini-3.1-flash-lite" if model != "gemini-3.1-flash-lite" else "gemini-2.5-flash-lite"
            )
            fb_url = f"{base}/models/{fallback_model}:generateContent"
            ok, _, data, err = _http_post_json(
                fb_url,
                body,
                headers={"x-goog-api-key": api_key},
                timeout_s=timeout_s,
                opener=self._custom_opener,
            )
        if not ok:
            return False, None, err

        try:
            candidates = data.get("candidates") or []
            c_parts = (candidates[0].get("content") or {}).get("parts") or []
            text = "".join(str(p.get("text") or "") for p in c_parts).strip()
            if not text:
                return False, None, "empty_gemini_response"
            return True, text, ""
        except (IndexError, AttributeError, TypeError):
            return False, None, "malformed_gemini_response"

    def _call_openai_compat(self, messages, json_mode=False, timeout_s=20.0):
        base = self._config["base_url"] or DEFAULT_OPENAI_BASE
        url = base if base.endswith("/chat/completions") else f"{base}/chat/completions"
        api_key, _ = resolve_effective_api_key(self._config)
        headers = {}
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"
        body = {
            "model": self._config["model"] or DEFAULT_OPENAI_MODEL,
            "messages": messages,
            "temperature": 0.25,
        }
        if json_mode:
            body["response_format"] = {"type": "json_object"}

        ok, _, data, err = _http_post_json(
            url, body, headers=headers, timeout_s=timeout_s, opener=self._custom_opener
        )
        if not ok:
            return False, None, err

        try:
            choices = data.get("choices") or []
            text = str((choices[0].get("message") or {}).get("content") or "").strip()
            if not text:
                return False, None, "empty_llm_response"
            return True, text, ""
        except (IndexError, AttributeError, TypeError):
            return False, None, "malformed_llm_response"

    def interpret_command(self, user_text, device_context):
        """Ask configured AI provider to interpret natural language into a validated plan."""
        if not self.is_ready():
            return False, None, "ai_not_configured"

        ctx_json = json.dumps(device_context or {}, ensure_ascii=False)
        prompt = f"Current XIAO device & 7-day focus context:\n{ctx_json}\n\nUser request:\n{user_text}"
        provider = self._config["provider"]

        if provider == "gemini":
            ok, raw_text, err = self._call_gemini_generate(
                parts=[{"text": prompt}], system_text=SYSTEM_PROMPT, json_mode=True, history=self._history
            )
        elif provider == "openai_compat":
            msgs = [{"role": "system", "content": SYSTEM_PROMPT}]
            for h in self._history:
                msgs.append({"role": "assistant" if h["role"] == "model" else "user", "content": h["text"]})
            msgs.append({"role": "user", "content": prompt})
            ok, raw_text, err = self._call_openai_compat(
                messages=msgs,
                json_mode=True,
            )
        else:
            return False, None, "ai_disabled"

        if not ok:
            self._stats["last_error"] = err
            return False, None, err

        parsed = extract_json_object(raw_text)
        plan = sanitize_ai_plan(parsed)
        if plan is None:
            self._stats["last_error"] = "invalid_ai_json"
            return False, None, "invalid_ai_json"

        self._append_history(user_text, plan.get("reply_zh", ""))
        self._stats["requests"] += 1
        self._stats["last_engine"] = provider
        self._stats["last_error"] = ""
        return True, plan, ""

    def interpret_audio(self, audio_bytes, mime_type="audio/webm", device_context=None):
        """Understand spoken voice audio directly via Gemini or OpenAI-compatible multimodal audio."""
        if not self.is_ready():
            return False, None, "ai_not_configured"
        if not audio_bytes:
            return False, None, "empty_audio"

        ctx_json = json.dumps(device_context or {}, ensure_ascii=False)
        b64 = base64.b64encode(audio_bytes).decode("ascii")
        clean_mime = str(mime_type or "audio/webm").split(";")[0].strip() or "audio/webm"
        provider = self._config["provider"]

        if provider == "gemini":
            ok, raw_text, err = self._call_gemini_generate(
                parts=[
                    {"text": f"Current XIAO device & 7-day focus context:\n{ctx_json}\n\nListen to the user's voice audio and respond with the required JSON schema:"},
                    {"inline_data": {"mime_type": clean_mime, "data": b64}},
                ],
                system_text=SYSTEM_PROMPT,
                json_mode=True,
                timeout_s=24.0,
                history=self._history,
            )
        elif provider == "openai_compat":
            fmt = "wav" if "wav" in clean_mime else ("mp3" if "mpeg" in clean_mime or "mp3" in clean_mime else "wav")
            msgs = [{"role": "system", "content": SYSTEM_PROMPT}]
            for h in self._history:
                msgs.append({"role": "assistant" if h["role"] == "model" else "user", "content": h["text"]})
            msgs.append(
                {
                    "role": "user",
                    "content": [
                        {"type": "text", "text": f"Current XIAO device & 7-day focus context:\n{ctx_json}\n\nListen to the user's voice audio and respond with the required JSON schema:"},
                        {"type": "input_audio", "input_audio": {"data": b64, "format": fmt}},
                    ],
                }
            )
            ok, raw_text, err = self._call_openai_compat(messages=msgs, json_mode=True, timeout_s=24.0)
        else:
            return False, None, "ai_disabled"
        if not ok:
            self._stats["last_error"] = err
            return False, None, err

        parsed = extract_json_object(raw_text)
        plan = sanitize_ai_plan(parsed)
        if plan is None:
            self._stats["last_error"] = "invalid_ai_json"
            return False, None, "invalid_ai_json"

        self._append_history("[語音訊息]", plan.get("reply_zh", ""))
        self._stats["requests"] += 1
        self._stats["last_engine"] = provider
        self._stats["last_error"] = ""
        return True, plan, ""

    def build_live_session(self, device_context=None, live_model=None, voice_name="Aoede"):
        """Build local-only Gemini Live WebSocket URL & BidiGenerateContentSetup payload."""
        api_key, _ = resolve_effective_api_key(self._config)
        if not self.is_ready() or self._config["provider"] != "gemini" or not api_key:
            return False, None, "gemini_api_key_required"
        model_id = str(live_model or DEFAULT_GEMINI_LIVE_MODEL).strip()
        if not model_id.startswith("models/"):
            model_id = "models/" + model_id
        ws_url = (
            "wss://generativelanguage.googleapis.com/ws/"
            "google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent"
            f"?key={api_key}"
        )
        ctx_str = json.dumps(device_context or {}, ensure_ascii=False)
        sys_txt = (
            "你是 XIAO Pomodoro Companion（桌上型番茄鐘與開發夥伴）的即時語音助理。"
            "請用自然親切、簡潔的繁體中文像朋友一樣即時對話。"
            "若使用者想控制番茄鐘、調整螢幕亮度、或切換圓屏陪伴表情，請直接呼叫工具函式。"
            f"\n目前設備狀態：{ctx_str}"
        )
        setup_msg = {
            "setup": {
                "model": model_id,
                "generationConfig": {
                    "responseModalities": ["AUDIO"],
                    "speechConfig": {
                        "voiceConfig": {
                            "prebuiltVoiceConfig": {"voiceName": str(voice_name or "Aoede")}
                        }
                    },
                },
                "systemInstruction": {"parts": [{"text": sys_txt}]},
                "tools": [
                    {
                        "functionDeclarations": [
                            {
                                "name": "control_xiao_device",
                                "description": "Send an allowlisted command to the XIAO Pomodoro desk terminal.",
                                "parameters": {
                                    "type": "OBJECT",
                                    "properties": {
                                        "action": {
                                            "type": "STRING",
                                            "enum": [
                                                "START", "PAUSE", "RESET",
                                                "SET_FOCUS_25", "SET_FOCUS_45", "SET_FOCUS_50",
                                                "SET_BRIGHTNESS_30", "SET_BRIGHTNESS_60", "SET_BRIGHTNESS_100",
                                                "CLEAR_STATS", "SHOW_MESSAGE",
                                            ],
                                        },
                                        "text": {
                                            "type": "STRING",
                                            "description": "ASCII message (<=32 chars) only when action is SHOW_MESSAGE",
                                        },
                                    },
                                    "required": ["action"],
                                },
                            },
                            {
                                "name": "set_xiao_companion",
                                "description": "Switch the XIAO Round Display colored Coding Companion animation.",
                                "parameters": {
                                    "type": "OBJECT",
                                    "properties": {
                                        "state": {
                                            "type": "STRING",
                                            "enum": ["thinking", "working", "done", "error", "idle"],
                                        },
                                        "task": {
                                            "type": "STRING",
                                            "description": "Short ASCII task label (<=24 chars)",
                                        },
                                    },
                                    "required": ["state"],
                                },
                            },
                        ]
                    }
                ],
            }
        }
        return True, {"ws_url": ws_url, "model": model_id, "setup": setup_msg}, ""

    def analyze_image(self, jpeg_bytes, prompt="", device_context=None):
        """Analyze an OV2640 JPEG photo using Gemini or OpenAI-compatible Vision."""
        if not self.is_ready():
            return False, "", "ai_not_configured"
        if not jpeg_bytes:
            return False, "", "empty_image"

        question = str(prompt or "").strip() or "請用簡潔親切的繁體中文描述這張 XIAO 桌面相機拍到的畫面（80 字以內）。"
        b64 = base64.b64encode(jpeg_bytes).decode("ascii")
        provider = self._config["provider"]

        if provider == "gemini":
            ok, answer, err = self._call_gemini_generate(
                parts=[
                    {"text": question},
                    {"inline_data": {"mime_type": "image/jpeg", "data": b64}},
                ],
                system_text="你是 XIAO 桌面夥伴的視覺助理，請用簡潔自然的繁體中文回答，避免冗長。",
                json_mode=False,
                timeout_s=24.0,
            )
        elif provider == "openai_compat":
            ok, answer, err = self._call_openai_compat(
                messages=[
                    {
                        "role": "user",
                        "content": [
                            {"type": "text", "text": question},
                            {"type": "image_url", "image_url": {"url": f"data:image/jpeg;base64,{b64}"}},
                        ],
                    }
                ],
                json_mode=False,
                timeout_s=24.0,
            )
        else:
            return False, "", "ai_disabled"

        if not ok:
            self._stats["last_error"] = err
            return False, "", err

        self._stats["vision_requests"] += 1
        self._stats["last_engine"] = provider
        self._stats["last_error"] = ""
        return True, answer.strip(), ""

    def test_connection(self):
        """Run a minimal connectivity test against the configured AI provider."""
        if not self.is_ready():
            return False, "請先選擇模型並輸入有效的 API Key"
        provider = self._config["provider"]
        if provider == "gemini":
            ok, text, err = self._call_gemini_generate(
                parts=[{"text": "Reply with OK in Traditional Chinese (max 10 chars)."}],
                json_mode=False,
                timeout_s=12.0,
            )
        else:
            ok, text, err = self._call_openai_compat(
                messages=[{"role": "user", "content": "Reply OK"}],
                json_mode=False,
                timeout_s=12.0,
            )
        if not ok:
            self._stats["last_error"] = err
            return False, err
        self._stats["last_engine"] = provider
        self._stats["last_error"] = ""
        return True, text[:60]

    def list_models(self):
        """Fetch live available models from Gemini Developer API or OpenAI-compatible /models."""
        provider = self._config["provider"]
        api_key, _ = resolve_effective_api_key(self._config)
        if provider == "gemini":
            if not api_key:
                return False, [], "請先填入 Gemini API Key（AQ. 或 AIza...）再讀取可用模型"
            base = (self._config["base_url"] or "https://generativelanguage.googleapis.com/v1beta").rstrip("/")
            url = f"{base}/models"
            req = Request(
                url,
                headers={"x-goog-api-key": api_key, "User-Agent": "XIAO-Pomodoro-Gateway/4.8"},
                method="GET",
            )
            http_opener = self._custom_opener if self._custom_opener is not None else build_opener_for_url(url)
            try:
                with http_opener.open(req, timeout=12.0) as resp:
                    data = json.loads(resp.read().decode("utf-8"))
                models = []
                for m in data.get("models") or []:
                    methods = m.get("supportedGenerationMethods") or []
                    name = str(m.get("name") or "")
                    if "generateContent" in methods and name.startswith("models/"):
                        short = name.split("/", 1)[1]
                        if any(k in short for k in ("gemini", "gemma")):
                            models.append(short)
                return True, models, ""
            except HTTPError as he:
                detail = f"HTTP {he.code}"
                try:
                    err_body = json.loads(he.read().decode("utf-8", errors="ignore"))
                    msg = (err_body.get("error") or {}).get("message")
                    if msg:
                        detail = f"HTTP {he.code}: {msg[:140]}"
                except Exception:
                    pass
                if he.code in (400, 401, 403) and not api_key.startswith(("AQ.", "AIza")):
                    detail += "（偵測到非 Gemini 格式金鑰，請將上方供應商切換為對應的 OpenAI 相容 API 並填入 Base URL！）"
                return False, [], detail
            except Exception as exc:
                return False, [], str(exc)

        if provider == "openai_compat":
            base = (self._config["base_url"] or DEFAULT_OPENAI_BASE).rstrip("/")
            if base.endswith("/chat/completions"):
                base = base[: -len("/chat/completions")]
            url = f"{base}/models"
            headers = {"User-Agent": "XIAO-Pomodoro-Gateway/4.8"}
            if api_key:
                headers["Authorization"] = f"Bearer {api_key}"
            req = Request(url, headers=headers, method="GET")
            http_opener = self._custom_opener if self._custom_opener is not None else build_opener_for_url(url)
            try:
                with http_opener.open(req, timeout=12.0) as resp:
                    data = json.loads(resp.read().decode("utf-8"))
                models = [str(m.get("id")) for m in (data.get("data") or []) if isinstance(m, dict) and m.get("id")]
                if not models and isinstance(data.get("models"), list):
                    models = [
                        str(m.get("name") or m.get("id") or "")
                        for m in data["models"]
                        if isinstance(m, dict) and (m.get("name") or m.get("id"))
                    ]
                if not models:
                    return False, [], "此 API 端點未回傳模型列表，請改選「＋手動輸入其他模型 ID」"
                return True, models, ""
            except HTTPError as he:
                detail = f"HTTP {he.code}"
                try:
                    err_body = json.loads(he.read().decode("utf-8", errors="ignore"))
                    msg = (err_body.get("error") or {}).get("message") or err_body.get("message")
                    if msg:
                        detail = f"HTTP {he.code}: {str(msg)[:140]}"
                except Exception:
                    pass
                return False, [], detail
            except Exception as exc:
                return False, [], str(exc)

        return False, [], "offline_mode"
