#include "serial_commands.h"

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "camera_capture.h"
#include "pcm_capture.h"
#if defined(ESP32) || defined(XIAO_ENABLE_WIFI_SERIAL)
#include "ble_service.h"
#include "remote_control.h"
#include "webhook_client.h"
#include "wifi_status.h"
#endif

namespace {
char sc_line[160];
size_t sc_line_length = 0;
bool sc_discard = false;
bool sc_prefix_is_cam = false;
bool sc_prefix_is_wifi = false;
bool sc_prefix_is_webhook = false;
bool sc_prefix_is_remote = false;
bool sc_prefix_is_ble = false;
uint32_t sc_last_rx_ms = 0;

bool startsWithCam(const char *buffer, size_t length) {
  return length >= 3 && strncmp(buffer, "CAM", 3) == 0 &&
         (length == 3 || buffer[3] == ' ');
}

bool startsWithWifi(const char *buffer, size_t length) {
  return length >= 4 && strncmp(buffer, "WIFI", 4) == 0 &&
         (length == 4 || buffer[4] == ' ');
}

bool startsWithWebhook(const char *buffer, size_t length) {
  return length >= 7 && strncmp(buffer, "WEBHOOK", 7) == 0 &&
         (length == 7 || buffer[7] == ' ');
}

bool startsWithRemote(const char *buffer, size_t length) {
  return length >= 6 && strncmp(buffer, "REMOTE", 6) == 0 &&
         (length == 6 || buffer[6] == ' ');
}

bool startsWithBle(const char *buffer, size_t length) {
  return length >= 3 && strncmp(buffer, "BLE", 3) == 0 &&
         (length == 3 || buffer[3] == ' ');
}
}  // namespace

void serial_commands_service(bool microphone_ready) {
  pcm_capture_poll();
  camera_capture_poll();
  if (pcm_capture_has_pending_reply() || camera_capture_has_pending_reply()) {
    return;
  }

  const uint32_t now = millis();
  if (sc_line_length && now - sc_last_rx_ms > 1000) {
    sc_prefix_is_cam = startsWithCam(sc_line, sc_line_length);
    sc_prefix_is_wifi = startsWithWifi(sc_line, sc_line_length);
    sc_prefix_is_webhook = startsWithWebhook(sc_line, sc_line_length);
    sc_prefix_is_remote = startsWithRemote(sc_line, sc_line_length);
    sc_prefix_is_ble = startsWithBle(sc_line, sc_line_length);
    sc_line_length = 0;
    sc_discard = true;
  }

  for (size_t budget = 0; budget < 32 && Serial.available(); ++budget) {
    const int c = Serial.read();
    sc_last_rx_ms = now;
    if (c == '\n') {
      if (sc_discard) {
        if (sc_prefix_is_cam) {
          camera_capture_reject_command();
#if defined(ESP32) || defined(XIAO_ENABLE_WIFI_SERIAL)
        } else if (sc_prefix_is_wifi) {
          wifi_reject_command();
        } else if (sc_prefix_is_webhook) {
          webhook_reject_command();
        } else if (sc_prefix_is_remote) {
          remote_control_reject_command();
        } else if (sc_prefix_is_ble) {
          ble_reject_command();
#endif
        } else {
          pcm_capture_reject_command();
        }
      } else {
        sc_line[sc_line_length] = 0;
        if (!pcm_capture_handle_command(sc_line, microphone_ready) &&
            !camera_capture_handle_command(sc_line, pcm_capture_is_active())) {
#if defined(ESP32) || defined(XIAO_ENABLE_WIFI_SERIAL)
          if (!wifi_handle_command(sc_line) && !webhook_handle_command(sc_line) &&
              !remote_control_handle_command(sc_line)) {
            ble_handle_command(sc_line);
          }
#endif
        }
      }
      sc_line_length = 0;
      sc_discard = false;
      sc_prefix_is_cam = false;
      sc_prefix_is_wifi = false;
      sc_prefix_is_webhook = false;
      sc_prefix_is_remote = false;
      sc_prefix_is_ble = false;
      return;
    }
    if (c == '\r') continue;
    if (c < 32 || c > 126 || sc_line_length + 1 >= sizeof(sc_line)) {
      if (!sc_discard) {
        sc_prefix_is_cam = startsWithCam(sc_line, sc_line_length);
        sc_prefix_is_wifi = startsWithWifi(sc_line, sc_line_length);
        sc_prefix_is_webhook = startsWithWebhook(sc_line, sc_line_length);
        sc_prefix_is_remote = startsWithRemote(sc_line, sc_line_length);
        sc_prefix_is_ble = startsWithBle(sc_line, sc_line_length);
      }
      sc_discard = true;
    }
    if (!sc_discard) sc_line[sc_line_length++] = static_cast<char>(c);
  }
}
