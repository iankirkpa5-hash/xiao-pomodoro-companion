#pragma once

#include <Arduino.h>
#include <stdint.h>

enum class WifiConnState : uint8_t {
  Disabled = 0,
  Connecting,
  Connected,
  Reconnecting,
};

enum class WifiNetCheckState : uint8_t {
  Idle = 0,
  Pass,
  Fail,
};

struct WifiSnapshot {
  WifiConnState state;
  bool connected;
  char ip[16];
  char gateway[16];
  int32_t rssi_dbm;
  uint8_t signal_bars;
  int32_t channel;
  uint32_t reconnect_attempts;
  uint32_t disconnect_count;
  const char *last_status;
  bool ntp_configured;
  bool ntp_synced;
  char local_time[16];
  char local_date[16];
  bool scan_in_progress;
  int32_t scan_ap_count;
  int32_t scan_best_rssi;
  uint32_t scan_seq;
  const char *cred_source;
  WifiNetCheckState net_check_state;
  uint32_t net_check_rtt_ms;
  char net_check_detail[32];
};

// Pure helper: convert RSSI dBm into 0..4 visual bars.
uint8_t wifi_rssi_to_bars(int32_t rssi_dbm);

// Non-blocking Wi-Fi station status, reconnect backoff, NTP sync, and async scan.
// Local credentials live in ignored src/wifi_credentials.h and are never printed.
void wifi_begin();
void wifi_update(unsigned long now);

// Read current Wi-Fi / antenna / NTP / net-check snapshot for UI and serial.
const WifiSnapshot &wifi_snapshot();
const char *wifi_state_short_label();

// On-demand diagnostics (safe to call from UI or serial command handler).
bool wifi_start_scan();
bool wifi_run_netcheck(const char *host = nullptr);
void wifi_request_ntp_sync();
void wifi_request_reconnect();
void wifi_yield_radio_if_offline(unsigned long pause_ms);

// Runtime NVS Wi-Fi provisioning (never logs or exposes password).
bool wifi_set_credentials(
    const char *ssid,
    const char *password,
    char *err_out = nullptr,
    size_t err_size = 0);
void wifi_clear_saved_credentials();

// Format most recent 2.4 GHz scan results into compact JSON for BLE provisioning.
size_t wifi_format_scan_json(char *out, size_t out_size);

// Serial command handler for "WIFI ..." commands.
bool wifi_handle_command(const char *line);
void wifi_reject_command();
