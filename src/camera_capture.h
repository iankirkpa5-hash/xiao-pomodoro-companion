#pragma once

#include <stddef.h>
#include <stdint.h>

enum class CameraDisplayState { Off, Live, Frozen };

// On-demand single-frame JPEG capture over USB serial.
// Never initializes the camera at boot; always deinitializes immediately after capture.
void camera_capture_poll();
bool camera_capture_has_pending_reply();
bool camera_capture_is_active();
bool camera_capture_handle_command(const char *line, bool pcm_busy);
void camera_capture_reject_command();
void camera_capture_service(bool pcm_busy);

// On-screen 240x240 RGB565 viewfinder for Round Display.
// Never initializes at boot; auto-deinitializes on freeze, exit, or timeout.
const char *camera_display_start(bool pcm_busy, bool fast_mode = false);
bool camera_display_grab_frame();
bool camera_display_freeze();
const char *camera_display_resume(bool pcm_busy);
const char *camera_display_set_fast(bool fast_mode, bool pcm_busy);
bool camera_display_is_fast();
void camera_display_stop();
CameraDisplayState camera_display_state();
bool camera_display_check_timeout(uint32_t now);
uint32_t camera_display_remaining_seconds(uint32_t now);
const uint16_t *camera_display_pixels();
int32_t camera_display_temp_deci_c();

struct CameraSnapshotResult {
  uint8_t *jpeg_bytes = nullptr;
  size_t length = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t capture_ms = 0;
  int32_t temp_deci_c = -9990;
  const char *error = nullptr;
};

// On-demand single-frame JPEG snapshot for LAN HTTP Web Dashboard.
// Enforces cooldown, mutual exclusion with PCM/serial/display camera, and
// immediate esp_camera_deinit() on every exit path. Caller must free with camera_snapshot_free().
CameraSnapshotResult camera_capture_wifi_snapshot(const char *size_name, bool pcm_busy);
void camera_snapshot_free(CameraSnapshotResult &snap);

// Thermal-safe bounded Wi-Fi MJPEG stream hardware session (off at boot;
// caller must always call camera_wifi_stream_stop() on exit/error/timeout).
const char *camera_wifi_stream_start(const char *size_name, bool pcm_busy);
bool camera_wifi_stream_grab_copy(uint8_t *dst_buf, size_t dst_cap, size_t &out_len);
void camera_wifi_stream_stop();
bool camera_wifi_stream_is_active();
