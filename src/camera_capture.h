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
