#include "ai_voice_client.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include "camera_capture.h"
#include "microphone.h"
#include "pcm_capture.h"
#include "webhook_client.h"
#include "wifi_status.h"

namespace {
constexpr const char *NVS_NS = "xiao_ai";
constexpr size_t MAX_URL_LEN = 160;
constexpr size_t MAX_KEY_LEN = 96;
constexpr size_t MAX_MODEL_LEN = 48;
constexpr uint32_t WORKER_STACK = 10240;

portMUX_TYPE ai_mux = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t worker_task = nullptr;

char cfg_mode[12] = "gateway";
char cfg_url[MAX_URL_LEN + 1] = "";
char cfg_key[MAX_KEY_LEN + 1] = "";
char cfg_model[MAX_MODEL_LEN + 1] = "gemini-3.5-flash-lite";
uint8_t cfg_seconds = 4;

volatile bool trigger_pending = false;
uint8_t trigger_seconds = 4;
AiVoicePhase current_phase = AiVoicePhase::Idle;
bool outcome_ready = false;
AiVoiceOutcome pending_outcome;

uint32_t stat_requests = 0;
uint32_t stat_ok = 0;
int32_t stat_last_http = 0;
char stat_last_reason[32] = "ready";

bool isHttpOrHttps(const char *u) {
  if (!u || !u[0]) return false;
  return strncmp(u, "http://", 7) == 0 || strncmp(u, "https://", 8) == 0;
}

void maskUrl(char *out, size_t out_size, const char *url) {
  if (!out || out_size == 0) return;
  if (!url || !url[0]) {
    snprintf(out, out_size, "auto");
    return;
  }
  const char *scheme = strstr(url, "://");
  if (!scheme) {
    snprintf(out, out_size, "invalid");
    return;
  }
  const char *host = scheme + 3;
  const char *slash = strchr(host, '/');
  size_t len = slash ? static_cast<size_t>(slash - url) : strlen(url);
  if (len >= out_size) len = out_size - 1;
  memcpy(out, url, len);
  out[len] = '\0';
}

// Derive http://<host>:<port>/api/ai/xiao-upload from active webhook URL if cfg_url is empty.
bool resolveGatewayUploadUrl(char *out, size_t out_size) {
  char custom[MAX_URL_LEN + 1] = "";
  taskENTER_CRITICAL(&ai_mux);
  strncpy(custom, cfg_url, sizeof(custom) - 1);
  taskEXIT_CRITICAL(&ai_mux);

  if (isHttpOrHttps(custom)) {
    strncpy(out, custom, out_size - 1);
    out[out_size - 1] = '\0';
    return true;
  }

  char wh_url[152] = "";
  if (!webhook_copy_url(wh_url, sizeof(wh_url)) || !isHttpOrHttps(wh_url)) {
    out[0] = '\0';
    return false;
  }
  const char *scheme = strstr(wh_url, "://");
  if (!scheme) {
    out[0] = '\0';
    return false;
  }
  const char *host_start = scheme + 3;
  const char *path_start = strchr(host_start, '/');
  size_t origin_len = path_start ? static_cast<size_t>(path_start - wh_url) : strlen(wh_url);
  if (origin_len + 24 >= out_size) {
    out[0] = '\0';
    return false;
  }
  memcpy(out, wh_url, origin_len);
  out[origin_len] = '\0';
  strncat(out, "/api/ai/xiao-upload", out_size - strlen(out) - 1);
  return true;
}

// Extract a flat JSON string field value (handles basic \" and \\ escapes).
bool extractJsonStr(const char *json, const char *key, char *out, size_t out_size) {
  if (!json || !key || out_size == 0) return false;
  out[0] = '\0';
  char needle[32];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char *pos = strstr(json, needle);
  if (!pos) return false;
  pos += strlen(needle);
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') ++pos;
  if (*pos != ':') return false;
  ++pos;
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') ++pos;
  if (*pos != '"') return false;
  ++pos;
  size_t idx = 0;
  while (*pos && *pos != '"') {
    char ch = *pos++;
    if (ch == '\\' && *pos) {
      const char esc = *pos++;
      if (esc == '"' || esc == '\\' || esc == '/') ch = esc;
      else if (esc == 'n' || esc == 'r' || esc == 't') ch = ' ';
      else continue;
    }
    if (idx + 1 < out_size) {
      out[idx++] = ch;
    }
  }
  out[idx] = '\0';
  return true;
}

bool extractJsonBoolTrue(const char *json, const char *key) {
  if (!json || !key) return false;
  char needle[32];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char *pos = strstr(json, needle);
  if (!pos) return false;
  pos += strlen(needle);
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') ++pos;
  if (*pos != ':') return false;
  ++pos;
  while (*pos == ' ' || *pos == '\t' || *pos == '\r' || *pos == '\n') ++pos;
  return strncmp(pos, "true", 4) == 0;
}

void sanitizeAscii(char *s, size_t max_len) {
  if (!s) return;
  size_t w = 0;
  for (size_t r = 0; s[r] != '\0' && w < max_len; ++r) {
    const unsigned char c = static_cast<unsigned char>(s[r]);
    if (c >= 32 && c <= 126) {
      s[w++] = static_cast<char>(c);
    }
  }
  s[w] = '\0';
}

size_t base64Encode(const uint8_t *src, size_t len, char *dst) {
  static constexpr char B64[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  size_t i = 0;
  while (i + 2 < len) {
    const uint32_t n = (static_cast<uint32_t>(src[i]) << 16) |
                       (static_cast<uint32_t>(src[i + 1]) << 8) |
                       static_cast<uint32_t>(src[i + 2]);
    dst[o++] = B64[(n >> 18) & 63];
    dst[o++] = B64[(n >> 12) & 63];
    dst[o++] = B64[(n >> 6) & 63];
    dst[o++] = B64[n & 63];
    i += 3;
  }
  if (i < len) {
    const uint32_t n = (static_cast<uint32_t>(src[i]) << 16) |
                       ((i + 1 < len) ? (static_cast<uint32_t>(src[i + 1]) << 8) : 0U);
    dst[o++] = B64[(n >> 18) & 63];
    dst[o++] = B64[(n >> 12) & 63];
    dst[o++] = (i + 1 < len) ? B64[(n >> 6) & 63] : '=';
    dst[o++] = '=';
  }
  dst[o] = '\0';
  return o;
}

// Run Gateway mode: POST raw WAV directly to LAN Gateway /api/ai/xiao-upload.
void executeGatewayMode(const WifiAudioResult &rec, AiVoiceOutcome &out, int32_t &http_code) {
  char url[MAX_URL_LEN + 32] = "";
  if (!resolveGatewayUploadUrl(url, sizeof(url))) {
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "No Gateway URL");
    return;
  }

  HTTPClient http;
  WiFiClient plain_client;
  WiFiClientSecure tls_client;
  const bool is_https = strncmp(url, "https://", 8) == 0;
  bool begun = false;
  if (is_https) {
    tls_client.setInsecure();
    begun = http.begin(tls_client, url);
  } else {
    begun = http.begin(plain_client, url);
  }
  if (!begun) {
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "HTTP begin err");
    return;
  }

  http.setTimeout(18000);
  http.addHeader("Content-Type", "audio/wav");
  char hdr[20];
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.peak_abs));
  http.addHeader("X-Audio-Peak", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.raw_peak));
  http.addHeader("X-Audio-Raw-Peak", hdr);
  snprintf(hdr, sizeof(hdr), "%lu", static_cast<unsigned long>(rec.duration_ms));
  http.addHeader("X-Audio-Duration-Ms", hdr);

  http_code = http.POST(rec.wav_bytes, rec.length);
  String resp = (http_code > 0) ? http.getString() : String("");
  http.end();

  if (http_code != 200) {
    out.ok = false;
    if (http_code <= 0) {
      snprintf(out.reason, sizeof(out.reason), "Gateway Offline");
    } else {
      snprintf(out.reason, sizeof(out.reason), "AI HTTP %ld", static_cast<long>(http_code));
    }
    return;
  }

  const char *body = resp.c_str();
  out.ok = extractJsonBoolTrue(body, "ok");
  extractJsonStr(body, "actions", out.actions, sizeof(out.actions));
  extractJsonStr(body, "message", out.message, sizeof(out.message));
  extractJsonStr(body, "companion", out.companion, sizeof(out.companion));
  extractJsonStr(body, "display", out.display, sizeof(out.display));
  extractJsonStr(body, "reason", out.reason, sizeof(out.reason));
  sanitizeAscii(out.actions, sizeof(out.actions) - 1);
  sanitizeAscii(out.message, sizeof(out.message) - 1);
  sanitizeAscii(out.companion, sizeof(out.companion) - 1);
  sanitizeAscii(out.display, sizeof(out.display) - 1);
  sanitizeAscii(out.reason, sizeof(out.reason) - 1);
  if (out.ok && out.display[0] == '\0') {
    snprintf(out.display, sizeof(out.display), "AI Done!");
  }
  if (!out.ok && out.reason[0] == '\0') {
    snprintf(out.reason, sizeof(out.reason), "AI Rejected");
  }
}

// Run Direct Cloud mode (100% PC-free): base64 WAV in PSRAM -> HTTPS Gemini generateContent.
void executeDirectMode(const WifiAudioResult &rec, AiVoiceOutcome &out, int32_t &http_code) {
  char url[MAX_URL_LEN + 64] = "";
  char api_key[MAX_KEY_LEN + 1] = "";
  char model[MAX_MODEL_LEN + 1] = "";
  taskENTER_CRITICAL(&ai_mux);
  strncpy(url, cfg_url, MAX_URL_LEN);
  strncpy(api_key, cfg_key, MAX_KEY_LEN);
  strncpy(model, cfg_model, MAX_MODEL_LEN);
  taskEXIT_CRITICAL(&ai_mux);

  if (api_key[0] == '\0') {
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "No Direct Key");
    return;
  }
  if (!isHttpOrHttps(url)) {
    snprintf(url, sizeof(url),
             "https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent",
             model[0] ? model : "gemini-3.5-flash-lite");
  }

  static constexpr const char *PREFIX =
      "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":"
      "\"Listen to this XIAO Pomodoro voice command. Reply ONLY JSON: "
      "{\\\"actions\\\":\\\"comma list from START,PAUSE,RESET,SET_FOCUS_25,SET_FOCUS_45,"
      "SET_FOCUS_50,SET_BRIGHTNESS_30,SET_BRIGHTNESS_60,SET_BRIGHTNESS_100,SHOW_MESSAGE or empty\\\","
      "\\\"message\\\":\\\"optional <=32 ASCII text\\\","
      "\\\"display\\\":\\\"short <=24 ASCII summary for round screen\\\"}\"},"
      "{\"inline_data\":{\"mime_type\":\"audio/wav\",\"data\":\"";
  static constexpr const char *SUFFIX =
      "\"}}]}],\"generationConfig\":{\"temperature\":0.2,\"maxOutputTokens\":160,"
      "\"responseMimeType\":\"application/json\"}}";

  const size_t b64_len = ((rec.length + 2U) / 3U) * 4U;
  const size_t prefix_len = strlen(PREFIX);
  const size_t suffix_len = strlen(SUFFIX);
  const size_t total_len = prefix_len + b64_len + suffix_len;

  char *payload = static_cast<char *>(
      heap_caps_malloc(total_len + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!payload) {
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "No PSRAM");
    return;
  }
  memcpy(payload, PREFIX, prefix_len);
  const size_t written_b64 = base64Encode(rec.wav_bytes, rec.length, payload + prefix_len);
  memcpy(payload + prefix_len + written_b64, SUFFIX, suffix_len + 1U);

  HTTPClient http;
  WiFiClient plain_client;
  WiFiClientSecure tls_client;
  const bool is_https = strncmp(url, "https://", 8) == 0;
  bool begun = false;
  if (is_https) {
    tls_client.setInsecure();
    begun = http.begin(tls_client, url);
  } else {
    begun = http.begin(plain_client, url);
  }
  if (!begun) {
    heap_caps_free(payload);
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "HTTPS begin err");
    return;
  }

  http.setTimeout(18000);
  http.addHeader("Content-Type", "application/json");
  if (strstr(url, "googleapis.com") != nullptr) {
    http.addHeader("x-goog-api-key", api_key);
  } else {
    char auth[MAX_KEY_LEN + 12];
    snprintf(auth, sizeof(auth), "Bearer %s", api_key);
    http.addHeader("Authorization", auth);
  }

  http_code = http.POST(reinterpret_cast<uint8_t *>(payload), prefix_len + written_b64 + suffix_len);
  heap_caps_free(payload);
  String resp = (http_code > 0) ? http.getString() : String("");
  http.end();

  if (http_code != 200) {
    out.ok = false;
    if (http_code <= 0) {
      snprintf(out.reason, sizeof(out.reason), "Cloud Unreachable");
    } else {
      snprintf(out.reason, sizeof(out.reason), "Cloud HTTP %ld", static_cast<long>(http_code));
    }
    return;
  }

  // Extract inner JSON string from Gemini candidates[0].content.parts[0].text
  char inner[384] = "";
  if (!extractJsonStr(resp.c_str(), "text", inner, sizeof(inner))) {
    out.ok = false;
    snprintf(out.reason, sizeof(out.reason), "Parse err");
    return;
  }

  extractJsonStr(inner, "actions", out.actions, sizeof(out.actions));
  extractJsonStr(inner, "message", out.message, sizeof(out.message));
  extractJsonStr(inner, "companion", out.companion, sizeof(out.companion));
  extractJsonStr(inner, "display", out.display, sizeof(out.display));
  sanitizeAscii(out.actions, sizeof(out.actions) - 1);
  sanitizeAscii(out.message, sizeof(out.message) - 1);
  sanitizeAscii(out.companion, sizeof(out.companion) - 1);
  sanitizeAscii(out.display, sizeof(out.display) - 1);
  out.ok = true;
  if (out.display[0] == '\0') {
    snprintf(out.display, sizeof(out.display), "Direct AI OK");
  }
  snprintf(out.reason, sizeof(out.reason), "ok");
}

void aiVoiceWorkerTask(void *param) {
  (void)param;
  for (;;) {
    bool run_now = false;
    uint8_t sec = 4;
    char mode_copy[12] = "gateway";

    taskENTER_CRITICAL(&ai_mux);
    if (trigger_pending) {
      trigger_pending = false;
      run_now = true;
      sec = trigger_seconds;
      strncpy(mode_copy, cfg_mode, sizeof(mode_copy) - 1);
      current_phase = AiVoicePhase::Recording;
      stat_requests++;
    }
    taskEXIT_CRITICAL(&ai_mux);

    if (!run_now) {
      vTaskDelay(pdMS_TO_TICKS(30));
      continue;
    }

    const unsigned long t0 = millis();
    AiVoiceOutcome result{};
    int32_t http_code = 0;

    const bool camera_busy =
        camera_capture_is_active() ||
        camera_wifi_stream_is_active() ||
        camera_display_state() != CameraDisplayState::Off;
    const bool mic_ok = microphone_read_level().ok;

    WifiAudioResult rec = pcm_capture_wifi_wav(sec, mic_ok, camera_busy);
    if (rec.error != nullptr || rec.wav_bytes == nullptr || rec.length == 0) {
      result.ok = false;
      snprintf(result.reason, sizeof(result.reason), "Mic %s", rec.error ? rec.error : "err");
      pcm_capture_wifi_free(rec);
    } else {
      result.peak = rec.peak_abs;
      taskENTER_CRITICAL(&ai_mux);
      current_phase = AiVoicePhase::Thinking;
      taskEXIT_CRITICAL(&ai_mux);

      if (strcmp(mode_copy, "direct") == 0) {
        executeDirectMode(rec, result, http_code);
      } else {
        executeGatewayMode(rec, result, http_code);
      }
      pcm_capture_wifi_free(rec);
    }

    result.rtt_ms = millis() - t0;

    taskENTER_CRITICAL(&ai_mux);
    if (result.ok) stat_ok++;
    stat_last_http = http_code;
    strncpy(stat_last_reason, result.reason[0] ? result.reason : (result.ok ? "ok" : "err"),
            sizeof(stat_last_reason) - 1);
    stat_last_reason[sizeof(stat_last_reason) - 1] = '\0';
    pending_outcome = result;
    outcome_ready = true;
    current_phase = AiVoicePhase::Idle;
    taskEXIT_CRITICAL(&ai_mux);

    Serial.printf("AI voice finished mode=%s ok=%s http=%ld actions=%s display=%s rtt=%lums\n",
                  mode_copy,
                  result.ok ? "true" : "false",
                  static_cast<long>(http_code),
                  result.actions[0] ? result.actions : "-",
                  result.display[0] ? result.display : result.reason,
                  static_cast<unsigned long>(result.rtt_ms));
  }
}
}  // namespace

void ai_voice_begin() {
  Preferences prefs;
  if (prefs.begin(NVS_NS, true)) {
    String m = prefs.getString("mode", "gateway");
    String u = prefs.getString("url", "");
    String k = prefs.getString("key", "");
    String mod = prefs.getString("model", "gemini-3.5-flash-lite");
    uint8_t s = prefs.getUChar("sec", 4);
    prefs.end();

    taskENTER_CRITICAL(&ai_mux);
    strncpy(cfg_mode, (m == "direct") ? "direct" : "gateway", sizeof(cfg_mode) - 1);
    strncpy(cfg_url, u.c_str(), MAX_URL_LEN);
    strncpy(cfg_key, k.c_str(), MAX_KEY_LEN);
    if (mod.length() > 0) strncpy(cfg_model, mod.c_str(), MAX_MODEL_LEN);
    cfg_seconds = (s >= 1 && s <= 5) ? s : 4;
    taskEXIT_CRITICAL(&ai_mux);
  }

  if (worker_task == nullptr) {
    xTaskCreatePinnedToCore(
        aiVoiceWorkerTask,
        "ai_voice_wrk",
        WORKER_STACK,
        nullptr,
        tskIDLE_PRIORITY + 1,
        &worker_task,
        0);
  }
  const AiVoiceStatus st = ai_voice_status();
  Serial.printf("AI voice ready mode=%s target=%s sec=%u\n",
                st.mode, st.masked_url, static_cast<unsigned>(st.seconds));
}

bool ai_voice_trigger(uint8_t seconds_override) {
  if (!wifi_snapshot().connected) {
    return false;
  }
  taskENTER_CRITICAL(&ai_mux);
  if (trigger_pending || current_phase != AiVoicePhase::Idle) {
    taskEXIT_CRITICAL(&ai_mux);
    return false;
  }
  trigger_seconds = (seconds_override >= 1 && seconds_override <= 5) ? seconds_override : cfg_seconds;
  outcome_ready = false;
  trigger_pending = true;
  current_phase = AiVoicePhase::Recording;
  taskEXIT_CRITICAL(&ai_mux);
  return true;
}

AiVoicePhase ai_voice_phase() {
  taskENTER_CRITICAL(&ai_mux);
  const AiVoicePhase p = current_phase;
  taskEXIT_CRITICAL(&ai_mux);
  return p;
}

bool ai_voice_is_busy() {
  taskENTER_CRITICAL(&ai_mux);
  const bool b = trigger_pending || current_phase != AiVoicePhase::Idle;
  taskEXIT_CRITICAL(&ai_mux);
  return b;
}

bool ai_voice_take_outcome(AiVoiceOutcome &out) {
  taskENTER_CRITICAL(&ai_mux);
  if (!outcome_ready) {
    taskEXIT_CRITICAL(&ai_mux);
    return false;
  }
  out = pending_outcome;
  outcome_ready = false;
  taskEXIT_CRITICAL(&ai_mux);
  return true;
}

AiVoiceStatus ai_voice_status() {
  AiVoiceStatus st{};
  char raw_url[MAX_URL_LEN + 1] = "";
  taskENTER_CRITICAL(&ai_mux);
  strncpy(st.mode, cfg_mode, sizeof(st.mode) - 1);
  strncpy(st.model, cfg_model, sizeof(st.model) - 1);
  strncpy(raw_url, cfg_url, sizeof(raw_url) - 1);
  st.has_api_key = cfg_key[0] != '\0';
  st.seconds = cfg_seconds;
  st.phase = current_phase;
  st.requests = stat_requests;
  st.ok_count = stat_ok;
  st.last_http = stat_last_http;
  strncpy(st.last_reason, stat_last_reason, sizeof(st.last_reason) - 1);
  taskEXIT_CRITICAL(&ai_mux);

  if (raw_url[0] != '\0') {
    maskUrl(st.masked_url, sizeof(st.masked_url), raw_url);
  } else if (strcmp(st.mode, "gateway") == 0) {
    char derived[MAX_URL_LEN + 32] = "";
    if (resolveGatewayUploadUrl(derived, sizeof(derived))) {
      maskUrl(st.masked_url, sizeof(st.masked_url), derived);
    } else {
      snprintf(st.masked_url, sizeof(st.masked_url), "auto(sync_webhook)");
    }
  } else {
    snprintf(st.masked_url, sizeof(st.masked_url), "gemini-direct");
  }
  return st;
}

bool ai_voice_configure(
    const char *mode,
    const char *url,
    const char *api_key,
    const char *model,
    int seconds) {
  if (mode != nullptr && mode[0] != '\0' &&
      strcmp(mode, "gateway") != 0 && strcmp(mode, "direct") != 0) {
    return false;
  }
  if (url != nullptr && url[0] != '\0' && !isHttpOrHttps(url)) {
    return false;
  }

  taskENTER_CRITICAL(&ai_mux);
  if (mode != nullptr && mode[0] != '\0') {
    strncpy(cfg_mode, mode, sizeof(cfg_mode) - 1);
    cfg_mode[sizeof(cfg_mode) - 1] = '\0';
  }
  if (url != nullptr) {
    strncpy(cfg_url, url, MAX_URL_LEN);
    cfg_url[MAX_URL_LEN] = '\0';
  }
  if (api_key != nullptr) {
    strncpy(cfg_key, api_key, MAX_KEY_LEN);
    cfg_key[MAX_KEY_LEN] = '\0';
  }
  if (model != nullptr && model[0] != '\0') {
    strncpy(cfg_model, model, MAX_MODEL_LEN);
    cfg_model[MAX_MODEL_LEN] = '\0';
  }
  if (seconds >= 1 && seconds <= 5) {
    cfg_seconds = static_cast<uint8_t>(seconds);
  }
  taskEXIT_CRITICAL(&ai_mux);

  Preferences prefs;
  if (prefs.begin(NVS_NS, false)) {
    taskENTER_CRITICAL(&ai_mux);
    prefs.putString("mode", cfg_mode);
    prefs.putString("url", cfg_url);
    prefs.putString("key", cfg_key);
    prefs.putString("model", cfg_model);
    prefs.putUChar("sec", cfg_seconds);
    taskEXIT_CRITICAL(&ai_mux);
    prefs.end();
  }

  const AiVoiceStatus st = ai_voice_status();
  Serial.printf("AI voice config saved mode=%s target=%s key=%s sec=%u\n",
                st.mode, st.masked_url, st.has_api_key ? "set" : "none",
                static_cast<unsigned>(st.seconds));
  return true;
}
