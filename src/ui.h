#pragma once

#include <Arduino.h>
#include "app_state.h"
#include "ble_service.h"
#include "wifi_status.h"

enum class CompanionState : uint8_t {
  Idle = 0,
  Thinking,
  Working,
  Done,
  Error,
};

bool ui_begin();
void ui_set_backlight(uint8_t brightness);
void ui_apply_brightness(uint32_t brightness_percent);
void ui_draw_static_pomodoro_home();
void ui_draw_idle_screen();
void ui_draw_session_feedback(SessionMode next_mode, const char *message);
void ui_draw_remote_message(const char *message);
void ui_draw_companion_screen(
    CompanionState state,
    const char *task,
    uint8_t anim_step,
    bool full_redraw);
void ui_draw_settings(
    uint32_t focus_minutes,
    uint32_t brightness_percent,
    uint32_t completed_focus_count,
    const char *wifi_label,
    const char *ble_label,
    uint8_t selected_item);
void ui_draw_status_text();
void ui_draw_microphone_status(const char *label);
void ui_draw_wifi_indicator(const WifiSnapshot &snap);
void ui_draw_wifi_status_screen(const WifiSnapshot &snap, bool full_redraw, const char *busy_net_label = nullptr);
void ui_draw_ble_status_screen(const BleSnapshot &snap, bool full_redraw);
void ui_render_tick();
void ui_render_reset_without_full_redraw();
void ui_draw_camera_strip(const uint16_t *pixels, uint16_t y, uint16_t height);
void ui_draw_camera_mode_badge(bool fast_mode, uint16_t fps_x10);
void ui_draw_camera_overlay(bool frozen, uint32_t remaining_seconds, int32_t temp_deci_c);
void ui_draw_camera_status(const char *title, const char *detail);
