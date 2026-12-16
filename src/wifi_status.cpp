#include "wifi_status.h"

#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <esp_wifi.h>
#include <string.h>
#include <time.h>
#include "ble_service.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif

namespace {
constexpr unsigned long INITIAL_CONNECT_MS = 15000;
constexpr unsigned long RECONNECT_FIRST_MS = 2000;
constexpr unsigned long RECONNECT_MAX_MS = 30000;
constexpr unsigned long TELEMETRY_REFRESH_MS = 2000;
constexpr unsigned long NTP_REFRESH_MS = 1000;
constexpr uint32_t NETCHECK_TIMEOUT_MS = 2500;
constexpr time_t MIN_VALID_EPOCH = 1700000000L;  // 2023-11-14 UTC
constexpr int MAX_SCAN_PRINT_APS = 8;
constexpr size_t MAX_WIFI_SSID_LEN = 32;
constexpr size_t MAX_WIFI_PASS_LEN = 63;
constexpr const char *WIFI_NVS_NAMESPACE = "xiao_wifi";
constexpr const char *WIFI_NVS_KEY_SSID = "ssid";
constexpr const char *WIFI_NVS_KEY_PASS = "pass";

struct CachedScanAp {
  char ssid[MAX_WIFI_SSID_LEN + 1];
  int32_t rssi;
  int32_t channel;
  bool is_open;
};

// Asia/Shanghai (UTC+8, no DST) with China-accessible + global NTP pools.
constexpr const char *DEFAULT_TZ = "CST-8";
constexpr const char *NTP_SERVER_1 = "ntp.aliyun.com";
constexpr const char *NTP_SERVER_2 = "pool.ntp.org";
constexpr const char *NTP_SERVER_3 = "time.nist.gov";
constexpr const char *DEFAULT_NETCHECK_HOST = "www.baidu.com";
constexpr uint16_t DEFAULT_NETCHECK_PORT = 80;

WifiSnapshot snapshot = {
    WifiConnState::Disabled,
    false,
    "--",
    "--",
    0,
    0,
    0,
    0,
    0,
    "disabled",
    false,
    false,
    "--:--:--",
    "----/--/--",
    false,
    -1,
    -127,
    0,
    "none",
    WifiNetCheckState::Idle,
    0,
    "Not tested",
};

char active_ssid[MAX_WIFI_SSID_LEN + 1] = "";
char active_pass[MAX_WIFI_PASS_LEN + 1] = "";
CachedScanAp cached_scan_aps[MAX_SCAN_PRINT_APS];
int cached_scan_count = 0;

unsigned long next_attempt_ms = 0;
unsigned long last_telemetry_ms = 0;
unsigned long last_ntp_poll_ms = 0;
unsigned long scan_started_ms = 0;
volatile bool scan_event_done = false;
uint32_t attempt_count = 0;

constexpr unsigned long SCAN_TIMEOUT_MS = 10000;

const char *statusName(wl_status_t status) {
  switch (status) {
    case WL_IDLE_STATUS: return "idle";
    case WL_NO_SSID_AVAIL: return "no_ssid";
    case WL_SCAN_COMPLETED: return "scan_done";
    case WL_CONNECTED: return "connected";
    case WL_CONNECT_FAILED: return "connect_failed";
    case WL_CONNECTION_LOST: return "connection_lost";
    case WL_DISCONNECTED: return "disconnected";
    default: return "unknown";
  }
}

const char *stateName(WifiConnState state) {
  switch (state) {
    case WifiConnState::Disabled: return "disabled";
    case WifiConnState::Connecting: return "connecting";
    case WifiConnState::Connected: return "connected";
    case WifiConnState::Reconnecting: return "reconnecting";
    default: return "unknown";
  }
}

const char *authModeName(wifi_auth_mode_t mode) {
  switch (mode) {
    case WIFI_AUTH_OPEN: return "OPEN";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2E";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/3";
    default: return "OTHER";
  }
}

unsigned long backoffMs(uint32_t attempt) {
  const uint32_t shift = attempt > 5 ? 4 : (attempt == 0 ? 0 : attempt - 1);
  const unsigned long delay_ms = RECONNECT_FIRST_MS << shift;
  return delay_ms > RECONNECT_MAX_MS ? RECONNECT_MAX_MS : delay_ms;
}

void formatIp(char *out, size_t out_size, const IPAddress &ip) {
  snprintf(out, out_size, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

void sanitizeSsid(char *out, size_t out_size, const String &ssid) {
  if (out_size == 0) {
    return;
  }
  size_t pos = 0;
  const size_t len = ssid.length();
  for (size_t i = 0; i < len && pos + 1 < out_size; ++i) {
    const unsigned char ch = static_cast<unsigned char>(ssid[i]);
    if (ch >= 33 && ch <= 126 && ch != '"' && ch != '\\') {
      out[pos++] = static_cast<char>(ch);
    } else if (ch == ' ') {
      out[pos++] = '_';
    } else {
      out[pos++] = '?';
    }
  }
  if (pos == 0) {
    snprintf(out, out_size, "<hidden>");
  } else {
    out[pos] = '\0';
  }
}

void copyRawSsid(char *out, size_t out_size, const String &ssid) {
  if (out_size == 0) {
    return;
  }
  size_t pos = 0;
  const size_t len = ssid.length();
  for (size_t i = 0; i < len && pos + 1 < out_size; ++i) {
    const unsigned char ch = static_cast<unsigned char>(ssid[i]);
    if (ch >= 32 && ch != 127 && ch != '"' && ch != '\\') {
      out[pos++] = static_cast<char>(ch);
    }
  }
  out[pos] = '\0';
}

bool isValidWifiString(const char *s, size_t min_len, size_t max_len) {
  if (s == nullptr) {
    return false;
  }
  const size_t len = strlen(s);
  if (len < min_len || len > max_len) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 32 || c == 127) {
      return false;
    }
  }
  return true;
}

void loadCredentialsFromStorage() {
  active_ssid[0] = '\0';
  active_pass[0] = '\0';
  snapshot.cred_source = "none";

  Preferences prefs;
  if (prefs.begin(WIFI_NVS_NAMESPACE, true)) {
    const String saved_ssid = prefs.getString(WIFI_NVS_KEY_SSID, "");
    const String saved_pass = prefs.getString(WIFI_NVS_KEY_PASS, "");
    prefs.end();
    if (saved_ssid.length() > 0 && saved_ssid.length() <= MAX_WIFI_SSID_LEN &&
        saved_pass.length() <= MAX_WIFI_PASS_LEN) {
      strncpy(active_ssid, saved_ssid.c_str(), MAX_WIFI_SSID_LEN);
      active_ssid[MAX_WIFI_SSID_LEN] = '\0';
      strncpy(active_pass, saved_pass.c_str(), MAX_WIFI_PASS_LEN);
      active_pass[MAX_WIFI_PASS_LEN] = '\0';
      snapshot.cred_source = "nvs";
      return;
    }
  }

  if (WIFI_SSID[0] != '\0') {
    strncpy(active_ssid, WIFI_SSID, MAX_WIFI_SSID_LEN);
    active_ssid[MAX_WIFI_SSID_LEN] = '\0';
    strncpy(active_pass, WIFI_PASSWORD, MAX_WIFI_PASS_LEN);
    active_pass[MAX_WIFI_PASS_LEN] = '\0';
    snapshot.cred_source = "header";
  }
}

void clearDisconnectedTelemetry(wl_status_t status);

void startConnectWithActiveCreds() {
  if (active_ssid[0] == '\0') {
    WiFi.disconnect(false, false);
    clearDisconnectedTelemetry(WL_DISCONNECTED);
    snapshot.state = WifiConnState::Disabled;
    snapshot.last_status = "disabled";
    return;
  }

  WiFi.disconnect(false, false);
  clearDisconnectedTelemetry(WL_DISCONNECTED);
  Serial.printf("WiFi connecting (source=%s)\n", snapshot.cred_source);
  WiFi.begin(active_ssid, active_pass);
  snapshot.state = WifiConnState::Connecting;
  snapshot.last_status = "connecting";
  attempt_count = 0;
  snapshot.reconnect_attempts = 0;
  next_attempt_ms = millis() + INITIAL_CONNECT_MS;
}

bool isValidHostArg(const char *host) {
  if (host == nullptr || host[0] == '\0') {
    return false;
  }
  size_t len = 0;
  for (const char *p = host; *p != '\0'; ++p) {
    const char c = *p;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '-';
    if (!ok) {
      return false;
    }
    ++len;
    if (len > 48) {
      return false;
    }
  }
  return len > 0;
}

void refreshConnectedTelemetry() {
  formatIp(snapshot.ip, sizeof(snapshot.ip), WiFi.localIP());
  formatIp(snapshot.gateway, sizeof(snapshot.gateway), WiFi.gatewayIP());
  snapshot.rssi_dbm = static_cast<int32_t>(WiFi.RSSI());
  snapshot.signal_bars = wifi_rssi_to_bars(snapshot.rssi_dbm);
  snapshot.channel = static_cast<int32_t>(WiFi.channel());
  snapshot.last_status = "connected";
}

void clearDisconnectedTelemetry(wl_status_t status) {
  snapshot.connected = false;
  snprintf(snapshot.ip, sizeof(snapshot.ip), "--");
  snprintf(snapshot.gateway, sizeof(snapshot.gateway), "--");
  snapshot.rssi_dbm = 0;
  snapshot.signal_bars = 0;
  snapshot.channel = 0;
  snapshot.last_status = statusName(status);
}

void configureNtpIfNeeded() {
  if (snapshot.ntp_configured) {
    return;
  }
  configTzTime(DEFAULT_TZ, NTP_SERVER_1, NTP_SERVER_2, NTP_SERVER_3);
  snapshot.ntp_configured = true;
  Serial.println("WiFi NTP configured (CST-8)");
}

void pollNtpTime(unsigned long now, bool force = false) {
  if (!force && now - last_ntp_poll_ms < NTP_REFRESH_MS) {
    return;
  }
  last_ntp_poll_ms = now;

  const time_t epoch = time(nullptr);
  if (epoch < MIN_VALID_EPOCH) {
    return;
  }

  struct tm local_tm;
  if (!localtime_r(&epoch, &local_tm)) {
    return;
  }

  const bool newly_synced = !snapshot.ntp_synced;
  snapshot.ntp_synced = true;
  snprintf(snapshot.local_time, sizeof(snapshot.local_time), "%02d:%02d:%02d",
           local_tm.tm_hour, local_tm.tm_min, local_tm.tm_sec);
  snprintf(snapshot.local_date, sizeof(snapshot.local_date), "%04d-%02d-%02d",
           local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday);

  if (newly_synced) {
    Serial.printf("WiFi NTP synced date=%s time=%s\n",
                  snapshot.local_date, snapshot.local_time);
  }
}

void pollAsyncScan(unsigned long now) {
  if (!snapshot.scan_in_progress) {
    return;
  }

  if (!scan_event_done) {
    if (now - scan_started_ms >= SCAN_TIMEOUT_MS) {
      esp_wifi_scan_stop();
      snapshot.scan_in_progress = false;
      snapshot.scan_ap_count = 0;
      snapshot.scan_best_rssi = -127;
      Serial.println("WIFI SCAN ERR code=-2");
      WiFi.scanDelete();
    }
    return;
  }

  scan_event_done = false;
  const int16_t result = WiFi.scanComplete();
  snapshot.scan_in_progress = false;
  if (result < 0) {
    snapshot.scan_ap_count = 0;
    snapshot.scan_best_rssi = -127;
    Serial.printf("WIFI SCAN ERR code=%d\n", static_cast<int>(result));
    WiFi.scanDelete();
    return;
  }

  const int count = static_cast<int>(result);
  snapshot.scan_ap_count = count;
  snapshot.scan_best_rssi = -127;

  // Pick top strongest AP indices without dynamic allocation.
  int top_idx[MAX_SCAN_PRINT_APS];
  int top_count = 0;
  for (int i = 0; i < count; ++i) {
    const int32_t rssi = WiFi.RSSI(i);
    if (rssi > snapshot.scan_best_rssi) {
      snapshot.scan_best_rssi = rssi;
    }

    int insert_pos = top_count;
    while (insert_pos > 0 && rssi > WiFi.RSSI(top_idx[insert_pos - 1])) {
      if (insert_pos < MAX_SCAN_PRINT_APS) {
        top_idx[insert_pos] = top_idx[insert_pos - 1];
      }
      --insert_pos;
    }
    if (insert_pos < MAX_SCAN_PRINT_APS) {
      top_idx[insert_pos] = i;
      if (top_count < MAX_SCAN_PRINT_APS) {
        ++top_count;
      }
    }
  }

  cached_scan_count = 0;
  Serial.printf("WIFI SCAN DONE count=%d best_rssi=%ld\n",
                count,
                static_cast<long>(snapshot.scan_best_rssi));
  for (int rank = 0; rank < top_count; ++rank) {
    const int idx = top_idx[rank];
    const String raw_ssid = WiFi.SSID(idx);
    char clean_ssid[28];
    sanitizeSsid(clean_ssid, sizeof(clean_ssid), raw_ssid);
    const int32_t rssi = static_cast<int32_t>(WiFi.RSSI(idx));
    const int32_t ch = static_cast<int32_t>(WiFi.channel(idx));
    const wifi_auth_mode_t auth = WiFi.encryptionType(idx);

    char raw_copy[MAX_WIFI_SSID_LEN + 1];
    copyRawSsid(raw_copy, sizeof(raw_copy), raw_ssid);
    if (raw_copy[0] != '\0' && cached_scan_count < MAX_SCAN_PRINT_APS) {
      bool dup = false;
      for (int k = 0; k < cached_scan_count; ++k) {
        if (strcmp(cached_scan_aps[k].ssid, raw_copy) == 0) {
          dup = true;
          break;
        }
      }
      if (!dup) {
        CachedScanAp &dst = cached_scan_aps[cached_scan_count++];
        strncpy(dst.ssid, raw_copy, MAX_WIFI_SSID_LEN);
        dst.ssid[MAX_WIFI_SSID_LEN] = '\0';
        dst.rssi = rssi;
        dst.channel = ch;
        dst.is_open = (auth == WIFI_AUTH_OPEN);
      }
    }

    Serial.printf("WIFI AP %d rssi=%ld ch=%ld enc=%s ssid=%s\n",
                  rank + 1,
                  static_cast<long>(rssi),
                  static_cast<long>(ch),
                  authModeName(auth),
                  clean_ssid);
  }
  snapshot.scan_seq++;

  WiFi.scanDelete();
}

void printStatusLine() {
  Serial.printf(
      "WIFI STATUS state=%s ip=%s gw=%s rssi=%ld bars=%u ch=%ld retries=%lu drops=%lu ntp=%s time=%sT%s net=%s\n",
      stateName(snapshot.state),
      snapshot.ip,
      snapshot.gateway,
      static_cast<long>(snapshot.rssi_dbm),
      static_cast<unsigned>(snapshot.signal_bars),
      static_cast<long>(snapshot.channel),
      static_cast<unsigned long>(snapshot.reconnect_attempts),
      static_cast<unsigned long>(snapshot.disconnect_count),
      snapshot.ntp_synced ? "synced" : (snapshot.ntp_configured ? "syncing" : "off"),
      snapshot.local_date,
      snapshot.local_time,
      snapshot.net_check_state == WifiNetCheckState::Pass
          ? "ok"
          : (snapshot.net_check_state == WifiNetCheckState::Fail ? "fail" : "idle"));
}
}  // namespace

uint8_t wifi_rssi_to_bars(int32_t rssi_dbm) {
  if (rssi_dbm >= 0 || rssi_dbm < -90) {
    return 0;
  }
  if (rssi_dbm >= -55) {
    return 4;
  }
  if (rssi_dbm >= -67) {
    return 3;
  }
  if (rssi_dbm >= -75) {
    return 2;
  }
  return 1;
}

void wifi_begin() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);
  WiFi.setAutoReconnect(false);
  WiFi.onEvent(
      [](WiFiEvent_t) {
        scan_event_done = true;
      },
      ARDUINO_EVENT_WIFI_SCAN_DONE);

  loadCredentialsFromStorage();
  if (active_ssid[0] == '\0') {
    Serial.println("WiFi disabled: no credentials");
    snapshot.state = WifiConnState::Disabled;
    snapshot.last_status = "disabled";
    return;
  }

  startConnectWithActiveCreds();
}

void wifi_update(unsigned long now) {
  pollAsyncScan(now);
  pollNtpTime(now);

  if (snapshot.state == WifiConnState::Disabled) {
    return;
  }

  const wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED) {
    if (snapshot.state != WifiConnState::Connected) {
      snapshot.state = WifiConnState::Connected;
      snapshot.connected = true;
      attempt_count = 0;
      refreshConnectedTelemetry();
      last_telemetry_ms = now;
      Serial.printf("WiFi connected IP=%s RSSI=%ld dBm ch=%ld\n",
                    snapshot.ip,
                    static_cast<long>(snapshot.rssi_dbm),
                    static_cast<long>(snapshot.channel));
      configureNtpIfNeeded();
    } else if (now - last_telemetry_ms >= TELEMETRY_REFRESH_MS) {
      last_telemetry_ms = now;
      refreshConnectedTelemetry();
    }
    return;
  }

  if (snapshot.state == WifiConnState::Connected) {
    snapshot.disconnect_count++;
    clearDisconnectedTelemetry(status);
    Serial.printf("WiFi disconnected status=%s\n", statusName(status));
    snapshot.state = WifiConnState::Reconnecting;
    attempt_count = 0;
    next_attempt_ms = now + RECONNECT_FIRST_MS;
    return;
  }

  snapshot.last_status = statusName(status);
  if (snapshot.scan_in_progress || ble_snapshot().scan_in_progress) {
    return;
  }

  if (static_cast<long>(now - next_attempt_ms) < 0) {
    return;
  }

  attempt_count++;
  snapshot.reconnect_attempts++;
  Serial.printf("WiFi reconnect attempt %lu status=%s\n",
                static_cast<unsigned long>(attempt_count), statusName(status));
  WiFi.disconnect();
  WiFi.begin(active_ssid, active_pass);
  snapshot.state = WifiConnState::Reconnecting;
  next_attempt_ms = now + backoffMs(attempt_count);
}

const WifiSnapshot &wifi_snapshot() {
  return snapshot;
}

const char *wifi_state_short_label() {
  switch (snapshot.state) {
    case WifiConnState::Connected: return "OK";
    case WifiConnState::Connecting: return "JOIN";
    case WifiConnState::Reconnecting: return "RETRY";
    case WifiConnState::Disabled:
    default: return "OFF";
  }
}

bool wifi_start_scan() {
  if (snapshot.scan_in_progress) {
    Serial.println("WIFI SCAN BUSY");
    return false;
  }
  WiFi.scanDelete();
  scan_event_done = false;

  wifi_scan_config_t cfg = {};
  cfg.show_hidden = false;
  cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  cfg.scan_time.active.min = 80;
  cfg.scan_time.active.max = 150;
  cfg.home_chan_dwell_time = 30;

  if (!snapshot.connected) {
    // Abort any pending offline STA association so esp_wifi_scan_start won't hit ESP_ERR_WIFI_STATE.
    WiFi.disconnect(false, false);
  }

  esp_err_t err = esp_wifi_scan_start(&cfg, false);
  if (err == ESP_ERR_WIFI_STATE && !snapshot.connected) {
    WiFi.disconnect(false, false);
    err = esp_wifi_scan_start(&cfg, false);
  }
  if (err == ESP_OK) {
    snapshot.scan_in_progress = true;
    scan_started_ms = millis();
    Serial.println("WIFI SCAN STARTED");
    return true;
  }
  Serial.printf("WIFI SCAN ERR code=%d\n", static_cast<int>(err));
  return false;
}

void wifi_yield_radio_if_offline(unsigned long pause_ms) {
  if (snapshot.connected || snapshot.state == WifiConnState::Disabled) {
    return;
  }
  WiFi.disconnect(false, false);
  const unsigned long until_ms = millis() + pause_ms;
  if (static_cast<long>(until_ms - next_attempt_ms) > 0) {
    next_attempt_ms = until_ms;
  }
}

bool wifi_run_netcheck(const char *host) {
  if (!snapshot.connected || WiFi.status() != WL_CONNECTED) {
    snapshot.net_check_state = WifiNetCheckState::Fail;
    snapshot.net_check_rtt_ms = 0;
    snprintf(snapshot.net_check_detail, sizeof(snapshot.net_check_detail), "Offline");
    Serial.println("WIFI NETCHECK ERR NOT_CONNECTED");
    return false;
  }

  const char *target_host = (host != nullptr && host[0] != '\0') ? host : DEFAULT_NETCHECK_HOST;
  if (!isValidHostArg(target_host)) {
    Serial.println("WIFI NETCHECK ERR BAD_HOST");
    return false;
  }

  IPAddress resolved_ip;
  const unsigned long start_ms = millis();
  if (!WiFi.hostByName(target_host, resolved_ip)) {
    snapshot.net_check_state = WifiNetCheckState::Fail;
    snapshot.net_check_rtt_ms = millis() - start_ms;
    snprintf(snapshot.net_check_detail, sizeof(snapshot.net_check_detail), "DNS error");
    Serial.printf("WIFI NETCHECK FAIL host=%s reason=dns elapsed_ms=%lu\n",
                  target_host, static_cast<unsigned long>(snapshot.net_check_rtt_ms));
    return false;
  }

  WiFiClient client;
  const bool tcp_ok = client.connect(resolved_ip, DEFAULT_NETCHECK_PORT, NETCHECK_TIMEOUT_MS);
  const unsigned long elapsed_ms = millis() - start_ms;
  client.stop();

  char ip_text[16];
  formatIp(ip_text, sizeof(ip_text), resolved_ip);

  if (!tcp_ok) {
    snapshot.net_check_state = WifiNetCheckState::Fail;
    snapshot.net_check_rtt_ms = elapsed_ms;
    snprintf(snapshot.net_check_detail, sizeof(snapshot.net_check_detail), "TCP timeout");
    Serial.printf("WIFI NETCHECK FAIL host=%s ip=%s reason=tcp elapsed_ms=%lu\n",
                  target_host, ip_text, static_cast<unsigned long>(elapsed_ms));
    return false;
  }

  snapshot.net_check_state = WifiNetCheckState::Pass;
  snapshot.net_check_rtt_ms = elapsed_ms;
  snprintf(snapshot.net_check_detail, sizeof(snapshot.net_check_detail), "OK %lums",
           static_cast<unsigned long>(elapsed_ms));
  Serial.printf("WIFI NETCHECK OK host=%s ip=%s port=%u rtt_ms=%lu\n",
                target_host, ip_text, static_cast<unsigned>(DEFAULT_NETCHECK_PORT),
                static_cast<unsigned long>(elapsed_ms));
  return true;
}

void wifi_request_ntp_sync() {
  if (!snapshot.connected || WiFi.status() != WL_CONNECTED) {
    Serial.println("WIFI NTP ERR NOT_CONNECTED");
    return;
  }
  configTzTime(DEFAULT_TZ, NTP_SERVER_1, NTP_SERVER_2, NTP_SERVER_3);
  snapshot.ntp_configured = true;
  pollNtpTime(millis(), true);
  Serial.printf("WIFI NTP state=%s date=%s time=%s\n",
                snapshot.ntp_synced ? "synced" : "syncing",
                snapshot.local_date,
                snapshot.local_time);
}

void wifi_request_reconnect() {
  if (snapshot.state == WifiConnState::Disabled || active_ssid[0] == '\0') {
    Serial.println("WIFI ERR DISABLED");
    return;
  }
  WiFi.disconnect();
  WiFi.begin(active_ssid, active_pass);
  clearDisconnectedTelemetry(WL_DISCONNECTED);
  snapshot.state = WifiConnState::Reconnecting;
  attempt_count = 0;
  next_attempt_ms = millis() + INITIAL_CONNECT_MS;
  Serial.println("WIFI RECONNECTING");
}

bool wifi_set_credentials(
    const char *ssid,
    const char *password,
    char *err_out,
    size_t err_size) {
  auto setErr = [&](const char *msg) {
    if (err_out != nullptr && err_size > 0) {
      snprintf(err_out, err_size, "%s", msg);
    }
  };

  if (!isValidWifiString(ssid, 1, MAX_WIFI_SSID_LEN)) {
    setErr("invalid_ssid");
    return false;
  }
  const char *pass_safe = password != nullptr ? password : "";
  const size_t pass_len = strlen(pass_safe);
  if (pass_len > 0 && !isValidWifiString(pass_safe, 8, MAX_WIFI_PASS_LEN)) {
    setErr("invalid_password");
    return false;
  }

  Preferences prefs;
  if (!prefs.begin(WIFI_NVS_NAMESPACE, false)) {
    setErr("nvs_error");
    return false;
  }
  prefs.putString(WIFI_NVS_KEY_SSID, ssid);
  prefs.putString(WIFI_NVS_KEY_PASS, pass_safe);
  prefs.end();

  strncpy(active_ssid, ssid, MAX_WIFI_SSID_LEN);
  active_ssid[MAX_WIFI_SSID_LEN] = '\0';
  strncpy(active_pass, pass_safe, MAX_WIFI_PASS_LEN);
  active_pass[MAX_WIFI_PASS_LEN] = '\0';
  snapshot.cred_source = "nvs";
  Serial.println("WiFi credentials saved to NVS");
  startConnectWithActiveCreds();
  setErr("connecting");
  return true;
}

void wifi_clear_saved_credentials() {
  Preferences prefs;
  if (prefs.begin(WIFI_NVS_NAMESPACE, false)) {
    prefs.remove(WIFI_NVS_KEY_SSID);
    prefs.remove(WIFI_NVS_KEY_PASS);
    prefs.end();
  }
  loadCredentialsFromStorage();
  Serial.printf("WiFi NVS credentials cleared (fallback=%s)\n", snapshot.cred_source);
  startConnectWithActiveCreds();
}

size_t wifi_format_scan_json(char *out, size_t out_size) {
  if (out == nullptr || out_size < 32) {
    return 0;
  }
  size_t pos = static_cast<size_t>(
      snprintf(out, out_size, "{\"t\":\"scan\",\"seq\":%lu,\"aps\":[",
               static_cast<unsigned long>(snapshot.scan_seq)));
  for (int i = 0; i < cached_scan_count; ++i) {
    char item[72];
    const int n = snprintf(
        item,
        sizeof(item),
        "%s{\"s\":\"%s\",\"r\":%ld,\"c\":%ld,\"o\":%s}",
        i > 0 ? "," : "",
        cached_scan_aps[i].ssid,
        static_cast<long>(cached_scan_aps[i].rssi),
        static_cast<long>(cached_scan_aps[i].channel),
        cached_scan_aps[i].is_open ? "true" : "false");
    if (n <= 0 || pos + static_cast<size_t>(n) + 3 >= out_size) {
      break;
    }
    memcpy(out + pos, item, static_cast<size_t>(n));
    pos += static_cast<size_t>(n);
  }
  if (pos + 3 <= out_size) {
    out[pos++] = ']';
    out[pos++] = '}';
    out[pos] = '\0';
  } else {
    out[out_size - 1] = '\0';
  }
  return pos;
}

bool wifi_handle_command(const char *line) {
  if (line == nullptr) {
    return false;
  }
  if (strncmp(line, "WIFI", 4) != 0 || (line[4] != '\0' && line[4] != ' ')) {
    return false;
  }

  if (strcmp(line, "WIFI STATUS") == 0) {
    if (snapshot.connected && WiFi.status() == WL_CONNECTED) {
      refreshConnectedTelemetry();
    }
    printStatusLine();
    return true;
  }
  if (strcmp(line, "WIFI SCAN") == 0) {
    wifi_start_scan();
    return true;
  }
  if (strcmp(line, "WIFI NTP") == 0) {
    wifi_request_ntp_sync();
    return true;
  }
  if (strcmp(line, "WIFI RECONNECT") == 0) {
    wifi_request_reconnect();
    return true;
  }
  if (strcmp(line, "WIFI NETCHECK") == 0) {
    wifi_run_netcheck(nullptr);
    return true;
  }
  if (strncmp(line, "WIFI NETCHECK ", 14) == 0) {
    wifi_run_netcheck(line + 14);
    return true;
  }

  if (strcmp(line, "WIFI CRED STATUS") == 0) {
    Serial.printf("WIFI CRED source=%s ssid_len=%u\n",
                  snapshot.cred_source ? snapshot.cred_source : "none",
                  static_cast<unsigned>(strlen(active_ssid)));
    return true;
  }
  if (strcmp(line, "WIFI CRED CLEAR") == 0) {
    wifi_clear_saved_credentials();
    Serial.printf("WIFI CRED CLEARED source=%s\n",
                  snapshot.cred_source ? snapshot.cred_source : "none");
    return true;
  }

  Serial.println("WIFI ERR BAD_CMD");
  return true;
}

void wifi_reject_command() {
  Serial.println("WIFI ERR BAD_CMD");
}
