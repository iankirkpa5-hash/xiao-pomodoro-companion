#pragma once

#include <Arduino.h>
#include <stdint.h>
#include "app_state.h"

struct WebhookStats {
  bool enabled;
  uint32_t sent_count;
  uint32_t fail_count;
  uint32_t dropped_count;
  uint32_t offline_skip_count;
  int32_t last_http_code;
  uint32_t last_rtt_ms;
  char last_event[24];
  char masked_target[64];
};

// Initialize NVS-backed webhook URL and start the non-blocking background worker.
void webhook_begin();

// Non-blocking enqueue (0 ms wait). Safe to call from main loop; never blocks
// Pomodoro timer, display, touch, or microphone when offline or network is slow.
bool webhook_emit(
    const char *event_name,
    SessionMode current_mode,
    bool is_running,
    uint32_t remaining_sec,
    uint32_t done_count);

// Snapshot stats for diagnostics or UI.
WebhookStats webhook_stats();
// Copy the active webhook URL (empty string if disabled). Thread-safe.
bool webhook_copy_url(char *out, size_t out_size);

// Programmatic NVS webhook configuration (used by both Serial and LAN HTTP API).
bool webhook_set_url(const char *url);
void webhook_clear_url();
bool webhook_send_test();

// Serial command handler for "WEBHOOK ..." commands.
bool webhook_handle_command(const char *line);
void webhook_reject_command();
