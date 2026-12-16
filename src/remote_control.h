#pragma once

#include <Arduino.h>
#include <stdint.h>

enum class RemoteAction : uint8_t {
  Start = 0,
  Pause,
  Reset,
  SetFocus25,
  SetFocus45,
  SetFocus50,
  SetBrightness30,
  SetBrightness60,
  SetBrightness100,
  ClearStats,
  ShowMessage,
  SetCompanion,
};

struct RemoteCommandResult {
  uint16_t http_status;
  bool ok;
  bool applied;
  const char *reason;
};

struct RemoteDeviceHooks {
  const char *(*ui_screen_name)();
  RemoteCommandResult (*execute_action)(
      RemoteAction action,
      const char *message_text,
      unsigned long now);
  void (*companion_snapshot)(
      char *state_out,
      size_t state_size,
      char *task_out,
      size_t task_size,
      bool *active_out);
};

constexpr size_t REMOTE_MESSAGE_MAX_LEN = 32;
constexpr size_t REMOTE_COMPANION_PAYLOAD_MAX_LEN = 48;

// Initialize remote control hooks (HTTP server & mDNS start lazily once Wi-Fi connects).
void remote_control_begin(const RemoteDeviceHooks &hooks);

// Non-blocking main-loop poll. Pass allow_http=false while camera live view is active.
void remote_control_update(unsigned long now, bool allow_http);

// Shared allowlist command dispatcher (used by HTTP, Serial, and BLE transports).
// Accepts either plain action text ("START", "SHOW_MESSAGE Hello") or action + text.
RemoteCommandResult remote_control_dispatch_text(const char *cmd_line, const char *source);
const char *remote_control_ui_screen_name();

// Serial command handler for "REMOTE ..." diagnostic / loopback commands.
bool remote_control_handle_command(const char *line);
void remote_control_reject_command();
