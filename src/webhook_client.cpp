#include "webhook_client.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <string.h>
#include "pomodoro_timer.h"
#include "stats.h"
#include "wifi_status.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#endif

#ifndef WEBHOOK_URL
#define WEBHOOK_URL ""
#endif

namespace {
constexpr size_t MAX_WEBHOOK_URL_LEN = 140;
constexpr UBaseType_t WEBHOOK_QUEUE_DEPTH = 8;
constexpr uint32_t WEBHOOK_WORKER_STACK = 8192;
constexpr uint32_t WEBHOOK_TIMEOUT_MS = 2500;
constexpr const char *NVS_NAMESPACE = "xiao_webhook";
constexpr const char *NVS_KEY_URL = "url";

struct WebhookEvent {
  char event[24];
  char mode[12];
  bool running;
  uint32_t remaining_seconds;
  uint32_t done_count;
  int32_t rssi_dbm;
  bool ntp_synced;
  char iso_time[28];
  uint32_t uptime_ms;
};

portMUX_TYPE webhook_mux = portMUX_INITIALIZER_UNLOCKED;
QueueHandle_t event_queue = nullptr;
char configured_url[MAX_WEBHOOK_URL_LEN + 1] = "";
WebhookStats stats = {
    false,
    0,
    0,
    0,
    0,
    0,
    0,
    "none",
    "none",
};

bool isValidWebhookUrl(const char *url) {
  if (url == nullptr) {
    return false;
  }
  const bool is_http = strncmp(url, "http://", 7) == 0;
  const bool is_https = strncmp(url, "https://", 8) == 0;
  if (!is_http && !is_https) {
    return false;
  }
  const size_t prefix_len = is_https ? 8 : 7;
  const size_t len = strlen(url);
  if (len <= prefix_len || len > MAX_WEBHOOK_URL_LEN) {
    return false;
  }
  if (url[prefix_len] == '/' || url[prefix_len] == '?') {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(url[i]);
    if (c < 33 || c > 126) {
      return false;
    }
  }
  return true;
}

// Mask query strings and deep path segments so tokens/secrets are never logged.
void formatMaskedUrl(char *out, size_t out_size, const char *url) {
  if (out_size == 0) {
    return;
  }
  if (url == nullptr || url[0] == '\0') {
    snprintf(out, out_size, "none");
    return;
  }

  const char *scheme_end = strstr(url, "://");
  if (scheme_end == nullptr) {
    snprintf(out, out_size, "invalid");
    return;
  }

  const char *host_start = scheme_end + 3;
  const char *path_start = strchr(host_start, '/');
  const char *query_start = strchr(host_start, '?');

  const char *cut = nullptr;
  bool masked = false;

  if (path_start != nullptr && (query_start == nullptr || path_start < query_start)) {
    // Allow scheme://host[:port]/first_segment, mask anything deeper or any query.
    const char *second_slash = strchr(path_start + 1, '/');
    if (second_slash != nullptr && (query_start == nullptr || second_slash < query_start)) {
      cut = second_slash + 1;
      masked = true;
    } else if (query_start != nullptr) {
      cut = query_start;
      masked = true;
    }
  } else if (query_start != nullptr) {
    cut = query_start;
    masked = true;
  }

  size_t copy_len = cut != nullptr ? static_cast<size_t>(cut - url) : strlen(url);
  const size_t suffix_len = masked ? 3 : 0;
  if (copy_len + suffix_len + 1 > out_size) {
    copy_len = out_size > (suffix_len + 1) ? (out_size - suffix_len - 1) : 0;
    masked = true;
  }

  memcpy(out, url, copy_len);
  out[copy_len] = '\0';
  if (masked && copy_len + 3 < out_size) {
    memcpy(out + copy_len, "...", 4);
  }
}

void applyUrlLocked(const char *url) {
  if (url != nullptr && isValidWebhookUrl(url)) {
    strncpy(configured_url, url, MAX_WEBHOOK_URL_LEN);
    configured_url[MAX_WEBHOOK_URL_LEN] = '\0';
    stats.enabled = true;
    formatMaskedUrl(stats.masked_target, sizeof(stats.masked_target), configured_url);
  } else {
    configured_url[0] = '\0';
    stats.enabled = false;
    snprintf(stats.masked_target, sizeof(stats.masked_target), "none");
  }
}

void buildJsonPayload(char *out, size_t out_size, const WebhookEvent &ev) {
  if (ev.ntp_synced && ev.iso_time[0] != '\0') {
    snprintf(
        out,
        out_size,
        "{\"device\":\"xiao-pomodoro\",\"event\":\"%s\",\"mode\":\"%s\","
        "\"running\":%s,\"remaining\":%lu,\"done\":%lu,\"rssi\":%ld,"
        "\"uptime_ms\":%lu,\"time\":\"%s\"}",
        ev.event,
        ev.mode,
        ev.running ? "true" : "false",
        static_cast<unsigned long>(ev.remaining_seconds),
        static_cast<unsigned long>(ev.done_count),
        static_cast<long>(ev.rssi_dbm),
        static_cast<unsigned long>(ev.uptime_ms),
        ev.iso_time);
  } else {
    snprintf(
        out,
        out_size,
        "{\"device\":\"xiao-pomodoro\",\"event\":\"%s\",\"mode\":\"%s\","
        "\"running\":%s,\"remaining\":%lu,\"done\":%lu,\"rssi\":%ld,"
        "\"uptime_ms\":%lu,\"time\":null}",
        ev.event,
        ev.mode,
        ev.running ? "true" : "false",
        static_cast<unsigned long>(ev.remaining_seconds),
        static_cast<unsigned long>(ev.done_count),
        static_cast<long>(ev.rssi_dbm),
        static_cast<unsigned long>(ev.uptime_ms));
  }
}

void deliverEvent(const WebhookEvent &ev) {
  char url_copy[MAX_WEBHOOK_URL_LEN + 1];
  taskENTER_CRITICAL(&webhook_mux);
  strncpy(url_copy, configured_url, sizeof(url_copy) - 1);
  url_copy[sizeof(url_copy) - 1] = '\0';
  taskEXIT_CRITICAL(&webhook_mux);

  if (url_copy[0] == '\0') {
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    taskENTER_CRITICAL(&webhook_mux);
    stats.offline_skip_count++;
    strncpy(stats.last_event, ev.event, sizeof(stats.last_event) - 1);
    stats.last_event[sizeof(stats.last_event) - 1] = '\0';
    taskEXIT_CRITICAL(&webhook_mux);
    Serial.printf("WEBHOOK SKIP event=%s reason=offline\n", ev.event);
    return;
  }

  char payload[256];
  buildJsonPayload(payload, sizeof(payload), ev);

  const unsigned long start_ms = millis();
  int http_code = -1;
  HTTPClient http;
  http.setConnectTimeout(WEBHOOK_TIMEOUT_MS);
  http.setTimeout(WEBHOOK_TIMEOUT_MS);
  http.setReuse(false);

  const bool is_https = strncmp(url_copy, "https://", 8) == 0;
  if (is_https) {
    WiFiClientSecure tls_client;
    // Convenience outbound TLS; certificate pinning is not yet enforced.
    tls_client.setInsecure();
    if (http.begin(tls_client, url_copy)) {
      http.addHeader("Content-Type", "application/json");
      http.addHeader("User-Agent", "xiao-pomodoro/v2.1");
      http_code = http.POST(reinterpret_cast<uint8_t *>(payload), strlen(payload));
      http.end();
    }
  } else {
    WiFiClient plain_client;
    if (http.begin(plain_client, url_copy)) {
      http.addHeader("Content-Type", "application/json");
      http.addHeader("User-Agent", "xiao-pomodoro/v2.1");
      http_code = http.POST(reinterpret_cast<uint8_t *>(payload), strlen(payload));
      http.end();
    }
  }
  const unsigned long rtt_ms = millis() - start_ms;

  const bool ok = http_code >= 200 && http_code < 300;
  taskENTER_CRITICAL(&webhook_mux);
  if (ok) {
    stats.sent_count++;
  } else {
    stats.fail_count++;
  }
  stats.last_http_code = http_code;
  stats.last_rtt_ms = rtt_ms;
  strncpy(stats.last_event, ev.event, sizeof(stats.last_event) - 1);
  stats.last_event[sizeof(stats.last_event) - 1] = '\0';
  taskEXIT_CRITICAL(&webhook_mux);

  if (ok) {
    Serial.printf("WEBHOOK SENT event=%s code=%d rtt_ms=%lu\n",
                  ev.event, http_code, static_cast<unsigned long>(rtt_ms));
  } else {
    Serial.printf("WEBHOOK FAIL event=%s code=%d rtt_ms=%lu\n",
                  ev.event, http_code, static_cast<unsigned long>(rtt_ms));
  }
}

void webhookWorkerTask(void *param) {
  (void)param;
  WebhookEvent ev;
  for (;;) {
    if (xQueueReceive(event_queue, &ev, portMAX_DELAY) == pdTRUE) {
      deliverEvent(ev);
    }
  }
}

void printStatus() {
  const WebhookStats s = webhook_stats();
  Serial.printf(
      "WEBHOOK STATUS enabled=%s target=%s sent=%lu fail=%lu dropped=%lu "
      "offline_skip=%lu last_code=%ld last_rtt_ms=%lu last_event=%s\n",
      s.enabled ? "yes" : "no",
      s.masked_target,
      static_cast<unsigned long>(s.sent_count),
      static_cast<unsigned long>(s.fail_count),
      static_cast<unsigned long>(s.dropped_count),
      static_cast<unsigned long>(s.offline_skip_count),
      static_cast<long>(s.last_http_code),
      static_cast<unsigned long>(s.last_rtt_ms),
      s.last_event);
}
}  // namespace

void webhook_begin() {
  String saved_url;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, true)) {
    saved_url = prefs.getString(NVS_KEY_URL, "");
    prefs.end();
  }

  taskENTER_CRITICAL(&webhook_mux);
  if (saved_url.length() > 0 && isValidWebhookUrl(saved_url.c_str())) {
    applyUrlLocked(saved_url.c_str());
  } else if (WEBHOOK_URL[0] != '\0' && isValidWebhookUrl(WEBHOOK_URL)) {
    applyUrlLocked(WEBHOOK_URL);
  } else {
    applyUrlLocked("");
  }
  taskEXIT_CRITICAL(&webhook_mux);

  if (event_queue == nullptr) {
    event_queue = xQueueCreate(WEBHOOK_QUEUE_DEPTH, sizeof(WebhookEvent));
  }
  if (event_queue != nullptr) {
    xTaskCreatePinnedToCore(
        webhookWorkerTask,
        "webhook_tx",
        WEBHOOK_WORKER_STACK,
        nullptr,
        tskIDLE_PRIORITY + 1,
        nullptr,
        0);
  }

  const WebhookStats s = webhook_stats();
  Serial.printf("Webhook ready enabled=%s target=%s\n",
                s.enabled ? "yes" : "no",
                s.masked_target);
}

bool webhook_emit(
    const char *event_name,
    SessionMode current_mode,
    bool is_running,
    uint32_t remaining_sec,
    uint32_t done_count) {
  if (event_name == nullptr || event_name[0] == '\0' || event_queue == nullptr) {
    return false;
  }

  bool is_enabled = false;
  taskENTER_CRITICAL(&webhook_mux);
  is_enabled = stats.enabled;
  taskEXIT_CRITICAL(&webhook_mux);
  if (!is_enabled) {
    return false;
  }

  WebhookEvent ev = {};
  strncpy(ev.event, event_name, sizeof(ev.event) - 1);
  strncpy(ev.mode, current_mode == SessionMode::Focus ? "Focus" : "Break", sizeof(ev.mode) - 1);
  ev.running = is_running;
  ev.remaining_seconds = remaining_sec;
  ev.done_count = done_count;
  ev.uptime_ms = millis();

  const WifiSnapshot &ws = wifi_snapshot();
  ev.rssi_dbm = ws.connected ? ws.rssi_dbm : 0;
  ev.ntp_synced = ws.ntp_synced;
  if (ws.ntp_synced) {
    snprintf(ev.iso_time, sizeof(ev.iso_time), "%sT%s+08:00",
             ws.local_date, ws.local_time);
  }

  if (xQueueSend(event_queue, &ev, 0) != pdTRUE) {
    taskENTER_CRITICAL(&webhook_mux);
    stats.dropped_count++;
    taskEXIT_CRITICAL(&webhook_mux);
    Serial.printf("WEBHOOK DROP event=%s reason=queue_full\n", ev.event);
    return false;
  }
  return true;
}

WebhookStats webhook_stats() {
  WebhookStats copy;
  taskENTER_CRITICAL(&webhook_mux);
  copy = stats;
  taskEXIT_CRITICAL(&webhook_mux);
  return copy;
}

bool webhook_copy_url(char *out, size_t out_size) {
  if (out == nullptr || out_size == 0) {
    return false;
  }
  taskENTER_CRITICAL(&webhook_mux);
  const bool has = configured_url[0] != '\0';
  if (has) {
    strncpy(out, configured_url, out_size - 1);
    out[out_size - 1] = '\0';
  } else {
    out[0] = '\0';
  }
  taskEXIT_CRITICAL(&webhook_mux);
  return has;
}

bool webhook_set_url(const char *url) {
  if (!isValidWebhookUrl(url)) {
    return false;
  }
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    prefs.putString(NVS_KEY_URL, url);
    prefs.end();
  }
  taskENTER_CRITICAL(&webhook_mux);
  applyUrlLocked(url);
  taskEXIT_CRITICAL(&webhook_mux);
  const WebhookStats s = webhook_stats();
  Serial.printf("WEBHOOK OK SET target=%s\n", s.masked_target);
  return true;
}

void webhook_clear_url() {
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    prefs.remove(NVS_KEY_URL);
    prefs.end();
  }
  taskENTER_CRITICAL(&webhook_mux);
  applyUrlLocked(WEBHOOK_URL);
  taskEXIT_CRITICAL(&webhook_mux);
  const WebhookStats s = webhook_stats();
  Serial.printf("WEBHOOK OK CLEARED enabled=%s target=%s\n",
                s.enabled ? "yes" : "no", s.masked_target);
}

bool webhook_send_test() {
  const WebhookStats s = webhook_stats();
  if (!s.enabled) {
    return false;
  }
  const bool queued = webhook_emit(
      "WEBHOOK_TEST",
      mode,
      running,
      remaining_seconds,
      stats_completed_focus_count());
  if (queued) {
    Serial.println("WEBHOOK QUEUED event=WEBHOOK_TEST");
  }
  return queued;
}

bool webhook_handle_command(const char *line) {
  if (line == nullptr) {
    return false;
  }
  if (strncmp(line, "WEBHOOK", 7) != 0 || (line[7] != '\0' && line[7] != ' ')) {
    return false;
  }

  if (strcmp(line, "WEBHOOK STATUS") == 0) {
    printStatus();
    return true;
  }

  if (strncmp(line, "WEBHOOK SET ", 12) == 0) {
    if (!webhook_set_url(line + 12)) {
      Serial.println("WEBHOOK ERR BAD_URL");
    }
    return true;
  }

  if (strcmp(line, "WEBHOOK CLEAR") == 0) {
    webhook_clear_url();
    return true;
  }

  if (strcmp(line, "WEBHOOK TEST") == 0) {
    if (!webhook_send_test()) {
      const WebhookStats s = webhook_stats();
      if (!s.enabled) {
        Serial.println("WEBHOOK ERR DISABLED");
      }
    }
    return true;
  }

  Serial.println("WEBHOOK ERR BAD_CMD");
  return true;
}

void webhook_reject_command() {
  Serial.println("WEBHOOK ERR BAD_CMD");
}
