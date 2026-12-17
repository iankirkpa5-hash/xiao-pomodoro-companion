#include <Arduino.h>
#include "ai_voice_client.h"
#include "app_state.h"
#include "ble_service.h"
#include "camera_capture.h"
#include "config.h"
#include "input.h"
#include "microphone.h"
#include "pcm_capture.h"
#include "pomodoro_timer.h"
#include "prompts.h"
#include "remote_control.h"
#include "serial_commands.h"
#include "stats.h"
#include "ui.h"
#include "webhook_client.h"
#include "wifi_status.h"

constexpr uint32_t SESSION_FEEDBACK_MS = 2000;
constexpr uint32_t REMOTE_MESSAGE_DISPLAY_MS = 5000;
constexpr uint32_t COMPANION_ACTIVE_TIMEOUT_MS = 180000;
constexpr uint32_t COMPANION_DONE_DISPLAY_MS = 12000;
constexpr uint32_t COMPANION_ERROR_DISPLAY_MS = 30000;
constexpr uint32_t COMPANION_ANIM_INTERVAL_MS = 450;
constexpr uint32_t IDLE_SCREEN_DELAY_MS = 60000;
constexpr uint32_t POST_SETTINGS_IDLE_BLOCK_MS = 5000;
constexpr uint16_t CAMERA_STRIP_HEIGHT = 80;
constexpr uint32_t CAMERA_ERROR_DISPLAY_MS = 2500;
constexpr uint8_t CAMERA_MODE_TAP_MAX_Y = 64;
constexpr uint16_t AI_MIC_TAP_MIN_Y = 174;
constexpr uint16_t AI_MIC_TAP_MIN_X = 52;
constexpr uint16_t AI_MIC_TAP_MAX_X = 188;
constexpr uint32_t WIFI_VIEW_REFRESH_MS = 1000;
constexpr uint32_t BLE_VIEW_REFRESH_MS = 1000;

bool session_feedback_active = false;
unsigned long session_feedback_until_ms = 0;
bool remote_message_active = false;
unsigned long remote_message_until_ms = 0;
bool companion_active = false;
CompanionState companion_state = CompanionState::Idle;
char companion_task[33] = "";
unsigned long companion_until_ms = 0;
unsigned long companion_anim_ms = 0;
uint8_t companion_anim_step = 0;
uint32_t companion_last_sec = UINT32_MAX;
AiVoicePhase last_ai_voice_phase = AiVoicePhase::Idle;
bool settings_active = false;
bool wifi_view_active = false;
unsigned long wifi_view_last_refresh_ms = 0;
bool wifi_view_last_scanning = false;
bool ble_view_active = false;
unsigned long ble_view_last_refresh_ms = 0;
bool ble_view_last_scanning = false;
bool camera_view_active = false;
bool camera_error_active = false;
unsigned long camera_error_until_ms = 0;
uint16_t camera_render_y = 240;
uint32_t camera_last_overlay_sec = UINT32_MAX;
unsigned long camera_fps_window_ms = 0;
uint16_t camera_fps_frames = 0;
uint16_t camera_fps_x10 = 0;
bool idle_screen_active = false;
// Keep the Break screen visible after Focus completion until the operator acts.
bool break_awaiting_ack = false;
unsigned long paused_since_ms = 0;
unsigned long idle_block_until_ms = 0;
uint8_t focus_option_index = 0;
uint8_t brightness_option_index = 0;
uint8_t settings_selected_item = 0;
bool settings_snapshot_valid = false;
SessionMode settings_entry_mode = SessionMode::Focus;
bool settings_entry_running = false;
uint32_t settings_entry_session_seconds = 0;
uint32_t settings_entry_remaining_seconds = 0;

void saveSettingsAndExit(unsigned long now);
void enterCameraView(unsigned long now);
void enterWifiView(unsigned long now);
void enterBleView(unsigned long now);

constexpr uint32_t FOCUS_OPTIONS[] = {25, 45, 50};
constexpr uint8_t FOCUS_OPTION_COUNT = sizeof(FOCUS_OPTIONS) / sizeof(FOCUS_OPTIONS[0]);
constexpr uint32_t BRIGHTNESS_OPTIONS[] = {30, 60, 100};
constexpr uint8_t BRIGHTNESS_OPTION_COUNT = sizeof(BRIGHTNESS_OPTIONS) / sizeof(BRIGHTNESS_OPTIONS[0]);
constexpr uint8_t SETTINGS_ITEM_COUNT = 8;

uint8_t focusOptionIndexFor(uint32_t focus_minutes) {
  for (uint8_t i = 0; i < FOCUS_OPTION_COUNT; i++) {
    if (FOCUS_OPTIONS[i] == focus_minutes) {
      return i;
    }
  }

  return 0;
}

uint8_t brightnessOptionIndexFor(uint32_t brightness_percent) {
  for (uint8_t i = 0; i < BRIGHTNESS_OPTION_COUNT; i++) {
    if (BRIGHTNESS_OPTIONS[i] == brightness_percent) {
      return i;
    }
  }

  return 0;
}

void drawSettings() {
  ui_draw_settings(
      FOCUS_OPTIONS[focus_option_index],
      BRIGHTNESS_OPTIONS[brightness_option_index],
      stats_completed_focus_count(),
      wifi_state_short_label(),
      ble_state_short_label(),
      settings_selected_item);
}

void resetCurrentSession() {
  const unsigned long now = millis();
  setRunning(false);
  resetTimerForCurrentSession(now);
  paused_since_ms = now;
  ui_render_reset_without_full_redraw();
  Serial.println("Session reset");
}

void enterSettings() {
  settings_active = true;
  idle_screen_active = false;
  settings_entry_mode = mode;
  settings_entry_running = running;
  settings_entry_session_seconds = sessionSeconds();
  settings_entry_remaining_seconds = remaining_seconds;
  settings_snapshot_valid = true;
  setRunning(false);
  focus_option_index = focusOptionIndexFor(config_get().focus_minutes);
  brightness_option_index = brightnessOptionIndexFor(config_get().brightness_percent);
  settings_selected_item = 0;
  drawSettings();
  Serial.println("Settings");
}

void changeSelectedSetting(unsigned long now) {
  if (settings_selected_item == 0) {
    focus_option_index = (focus_option_index + 1) % FOCUS_OPTION_COUNT;
    Serial.printf("Settings focus=%lu min\n", FOCUS_OPTIONS[focus_option_index]);
  } else if (settings_selected_item == 1) {
    brightness_option_index = (brightness_option_index + 1) % BRIGHTNESS_OPTION_COUNT;
    ui_apply_brightness(BRIGHTNESS_OPTIONS[brightness_option_index]);
    Serial.printf("Settings brightness=%lu%%\n", BRIGHTNESS_OPTIONS[brightness_option_index]);
  } else if (settings_selected_item == 2) {
    enterCameraView(now);
    return;
  } else if (settings_selected_item == 3) {
    enterWifiView(now);
    return;
  } else if (settings_selected_item == 4) {
    enterBleView(now);
    return;
  } else if (settings_selected_item == 5) {
    mode = SessionMode::Focus;
    setRunning(false);
    resetTimerForCurrentSession(now);
    settings_snapshot_valid = false;
    settings_active = false;
    idle_screen_active = false;
    session_feedback_active = false;
    paused_since_ms = now;
    idle_block_until_ms = now + POST_SETTINGS_IDLE_BLOCK_MS;
    ui_draw_static_pomodoro_home();
    Serial.println("Settings reset");
    return;
  } else if (settings_selected_item == 6) {
    stats_clear_completed_focus();
    webhook_emit("STATS_CLEARED", mode, running, remaining_seconds, 0);
    Serial.println("Settings stats cleared");
  } else if (settings_selected_item == 7) {
    saveSettingsAndExit(now);
    Serial.println("Settings save item");
    return;
  } else {
    return;
  }

  drawSettings();
}

void switchSettingsItem() {
  settings_selected_item = (settings_selected_item + 1) % SETTINGS_ITEM_COUNT;
  drawSettings();
  Serial.printf("Settings item=%u\n", settings_selected_item);
}

void saveSettingsAndExit(unsigned long now) {
  const uint32_t saved_focus_seconds = FOCUS_OPTIONS[focus_option_index] * 60UL;
  const uint32_t saved_break_seconds = config_get().break_minutes * 60UL;
  config_save(
      FOCUS_OPTIONS[focus_option_index],
      config_get().break_minutes,
      BRIGHTNESS_OPTIONS[brightness_option_index]);
  ui_apply_brightness(config_get().brightness_percent);
  if (settings_snapshot_valid) {
    mode = settings_entry_mode;
    const uint32_t elapsed_seconds =
        settings_entry_session_seconds > settings_entry_remaining_seconds
            ? settings_entry_session_seconds - settings_entry_remaining_seconds
            : 0;

    if (mode == SessionMode::Focus) {
      setCurrentSessionSeconds(saved_focus_seconds);

      if (saved_focus_seconds >= settings_entry_session_seconds ||
          settings_entry_remaining_seconds > saved_focus_seconds) {
        // Preserve elapsed Focus time when extending, or when the old
        // remaining time is still longer than the newly saved Focus length.
        remaining_seconds =
            saved_focus_seconds > elapsed_seconds ? saved_focus_seconds - elapsed_seconds : 0;
      } else {
        // If the current remaining time already fits inside the newly saved
        // shorter Focus length, keep the user's current countdown position.
        remaining_seconds = settings_entry_remaining_seconds;
      }
    } else {
      setCurrentSessionSeconds(saved_break_seconds);
      remaining_seconds = settings_entry_remaining_seconds;
    }

    setRunning(settings_entry_running && remaining_seconds > 0);
    restartCountdownAt(now);
  } else {
    setRunning(false);
    resetTimerForCurrentSession(now);
  }
  settings_snapshot_valid = false;
  settings_active = false;
  idle_screen_active = false;
  session_feedback_active = false;
  paused_since_ms = now;
  idle_block_until_ms = now + POST_SETTINGS_IDLE_BLOCK_MS;
  ui_draw_static_pomodoro_home();
  Serial.printf(
      "Settings saved: focus=%lu min brightness=%lu%%\n",
      config_get().focus_minutes,
      config_get().brightness_percent);
}

void restorePomodoroFromSnapshot(unsigned long now) {
  ui_apply_brightness(config_get().brightness_percent);
  if (settings_snapshot_valid) {
    mode = settings_entry_mode;
    setCurrentSessionSeconds(settings_entry_session_seconds);
    remaining_seconds = settings_entry_remaining_seconds;
    setRunning(settings_entry_running && remaining_seconds > 0);
    restartCountdownAt(now);
    settings_snapshot_valid = false;
  }
  settings_active = false;
  idle_screen_active = false;
  session_feedback_active = false;
  paused_since_ms = now;
  idle_block_until_ms = now + POST_SETTINGS_IDLE_BLOCK_MS;
  ui_draw_static_pomodoro_home();
}

void resetCameraFpsCounter(unsigned long now) {
  camera_fps_window_ms = now;
  camera_fps_frames = 0;
  camera_fps_x10 = 0;
}

void enterWifiView(unsigned long now) {
  settings_active = false;
  idle_screen_active = false;
  wifi_view_active = true;
  wifi_view_last_refresh_ms = now;
  wifi_view_last_scanning = wifi_snapshot().scan_in_progress;
  ui_draw_wifi_status_screen(wifi_snapshot(), true);
  Serial.println("WiFi view entered");
}

void exitWifiView(unsigned long now, const char *reason) {
  wifi_view_active = false;
  restorePomodoroFromSnapshot(now);
  Serial.printf("WiFi view exit: %s\n", reason);
}

void updateWifiView(unsigned long now) {
  if (!wifi_view_active) {
    return;
  }
  const WifiSnapshot &snap = wifi_snapshot();
  const bool scan_finished = wifi_view_last_scanning && !snap.scan_in_progress;
  wifi_view_last_scanning = snap.scan_in_progress;
  if (scan_finished || now - wifi_view_last_refresh_ms >= WIFI_VIEW_REFRESH_MS) {
    wifi_view_last_refresh_ms = now;
    ui_draw_wifi_status_screen(snap, false);
  }
}

void enterBleView(unsigned long now) {
  settings_active = false;
  idle_screen_active = false;
  ble_view_active = true;
  ble_view_last_refresh_ms = now;
  ble_view_last_scanning = ble_snapshot().scan_in_progress;
  ui_draw_ble_status_screen(ble_snapshot(), true);
  Serial.println("BLE view entered");
}

void exitBleView(unsigned long now, const char *reason) {
  ble_view_active = false;
  restorePomodoroFromSnapshot(now);
  Serial.printf("BLE view exit: %s\n", reason);
}

void updateBleView(unsigned long now) {
  if (!ble_view_active) {
    return;
  }
  const BleSnapshot &snap = ble_snapshot();
  const bool scan_finished = ble_view_last_scanning && !snap.scan_in_progress;
  ble_view_last_scanning = snap.scan_in_progress;
  if (scan_finished || now - ble_view_last_refresh_ms >= BLE_VIEW_REFRESH_MS) {
    ble_view_last_refresh_ms = now;
    ui_draw_ble_status_screen(snap, false);
  }
}

void enterCameraView(unsigned long now) {
  (void)now;
  ui_draw_camera_status("Camera", "Starting...");
  const char *err = camera_display_start(pcm_capture_is_active(), false);
  const unsigned long after_init = millis();
  settings_active = false;
  idle_screen_active = false;
  if (err != nullptr) {
    camera_view_active = false;
    camera_error_active = true;
    camera_error_until_ms = after_init + CAMERA_ERROR_DISPLAY_MS;
    ui_draw_camera_status("Cam Err", err);
    Serial.printf("Camera view failed: %s\n", err);
    return;
  }

  camera_view_active = true;
  camera_error_active = false;
  camera_render_y = 240;
  camera_last_overlay_sec = UINT32_MAX;
  resetCameraFpsCounter(after_init);
  Serial.println("Camera view live (ECO)");
}

void exitCameraView(unsigned long now, const char *reason) {
  camera_display_stop();
  camera_view_active = false;
  camera_error_active = false;
  camera_render_y = 240;
  camera_last_overlay_sec = UINT32_MAX;
  restorePomodoroFromSnapshot(now);
  Serial.printf("Camera view exit: %s\n", reason);
}

void updateCameraView(unsigned long now) {
  if (camera_error_active) {
    if (static_cast<long>(now - camera_error_until_ms) >= 0) {
      camera_error_active = false;
      restorePomodoroFromSnapshot(now);
    }
    return;
  }

  if (!camera_view_active) {
    return;
  }

  if (camera_display_check_timeout(now)) {
    exitCameraView(now, "timeout");
    return;
  }

  const CameraDisplayState state = camera_display_state();
  if (state == CameraDisplayState::Off) {
    exitCameraView(now, "stopped");
    return;
  }

  if (state == CameraDisplayState::Live) {
    if (camera_render_y >= 240) {
      if (!camera_display_grab_frame()) {
        return;
      }
      camera_render_y = 0;
    }

    ui_draw_camera_strip(camera_display_pixels(), camera_render_y, CAMERA_STRIP_HEIGHT);
    camera_render_y += CAMERA_STRIP_HEIGHT;
    if (camera_render_y == CAMERA_STRIP_HEIGHT) {
      ui_draw_camera_mode_badge(camera_display_is_fast(), camera_fps_x10);
    }
    if (camera_render_y >= 240) {
      camera_fps_frames++;
      const unsigned long frame_now = millis();
      const unsigned long elapsed = frame_now - camera_fps_window_ms;
      if (elapsed >= 500) {
        camera_fps_x10 = static_cast<uint16_t>((static_cast<uint32_t>(camera_fps_frames) * 10000UL) / elapsed);
        camera_fps_frames = 0;
        camera_fps_window_ms = frame_now;
      }
      const uint32_t rem = camera_display_remaining_seconds(frame_now);
      camera_last_overlay_sec = rem;
      ui_draw_camera_overlay(false, rem, camera_display_temp_deci_c());
    }
    return;
  }

  // Frozen state: finish any in-flight strips so the frozen photo is complete, then tick HUD.
  if (camera_render_y < 240) {
    ui_draw_camera_strip(camera_display_pixels(), camera_render_y, CAMERA_STRIP_HEIGHT);
    camera_render_y += CAMERA_STRIP_HEIGHT;
    if (camera_render_y >= 240) {
      const uint32_t rem = camera_display_remaining_seconds(now);
      camera_last_overlay_sec = rem;
      ui_draw_camera_overlay(true, rem, 0);
    }
    return;
  }

  const uint32_t rem = camera_display_remaining_seconds(now);
  if (rem != camera_last_overlay_sec) {
    camera_last_overlay_sec = rem;
    ui_draw_camera_overlay(true, rem, 0);
  }
}

void beginSessionFeedback(unsigned long now) {
  session_feedback_active = true;
  session_feedback_until_ms = now + SESSION_FEEDBACK_MS;
  const char *message = mode == SessionMode::Break ? prompts_next() : "Deep Work";
  ui_draw_session_feedback(mode, message);
}

void finishSessionFeedbackIfReady(unsigned long now) {
  if (!session_feedback_active) {
    return;
  }

  if (static_cast<long>(now - session_feedback_until_ms) >= 0) {
    session_feedback_active = false;
    paused_since_ms = now;
    ui_draw_static_pomodoro_home();
  }
}

void finishRemoteMessageIfReady(unsigned long now) {
  if (!remote_message_active) {
    return;
  }

  if (static_cast<long>(now - remote_message_until_ms) >= 0) {
    remote_message_active = false;
    paused_since_ms = now;
    ui_draw_static_pomodoro_home();
  }
}

const char *companionStateName(CompanionState st) {
  switch (st) {
    case CompanionState::Thinking: return "thinking";
    case CompanionState::Working: return "working";
    case CompanionState::Done: return "done";
    case CompanionState::Error: return "error";
    default: return "idle";
  }
}

void currentCompanionSnapshot(
    char *state_out,
    size_t state_size,
    char *task_out,
    size_t task_size,
    bool *active_out) {
  if (state_out && state_size > 0) {
    snprintf(state_out, state_size, "%s", companionStateName(companion_state));
  }
  if (task_out && task_size > 0) {
    snprintf(task_out, task_size, "%s", companion_task);
  }
  if (active_out) {
    *active_out = companion_active;
  }
}

void updateCompanionView(unsigned long now) {
  if (!companion_active) {
    return;
  }
  if (static_cast<long>(now - companion_until_ms) >= 0) {
    companion_active = false;
    companion_state = CompanionState::Idle;
    paused_since_ms = now;
    ui_draw_static_pomodoro_home();
    return;
  }
  const bool sec_changed = (remaining_seconds != companion_last_sec);
  const bool anim_due = (now - companion_anim_ms >= COMPANION_ANIM_INTERVAL_MS);
  if (anim_due || sec_changed) {
    if (anim_due) {
      companion_anim_ms = now;
      companion_anim_step++;
    }
    companion_last_sec = remaining_seconds;
    ui_draw_companion_screen(companion_state, companion_task, companion_anim_step, false);
  }
}

void showAiVoiceBanner(CompanionState st, const char *text, uint32_t duration_ms, unsigned long now) {
  idle_screen_active = false;
  remote_message_active = false;
  companion_active = true;
  companion_state = st;
  strncpy(companion_task, text ? text : "", sizeof(companion_task) - 1);
  companion_task[sizeof(companion_task) - 1] = '\0';
  companion_until_ms = now + duration_ms;
  companion_anim_ms = now;
  companion_anim_step = 0;
  companion_last_sec = remaining_seconds;
  paused_since_ms = now;
  ui_draw_companion_screen(companion_state, companion_task, 0, true);
}

void startOnDeviceAiVoice(unsigned long now) {
  if (!wifi_snapshot().connected) {
    showAiVoiceBanner(CompanionState::Error, "Wi-Fi Offline", 3500, now);
    Serial.println("AI voice tap rejected: wifi_offline");
    return;
  }
  const AiVoiceStatus st = ai_voice_status();
  if (!ai_voice_trigger(0)) {
    Serial.println("AI voice tap ignored: busy");
    return;
  }
  last_ai_voice_phase = AiVoicePhase::Recording;
  char label[32];
  snprintf(label, sizeof(label), "Listening %us...", static_cast<unsigned>(st.seconds));
  showAiVoiceBanner(CompanionState::Thinking, label, 25000, now);
  Serial.printf("AI voice triggered from touch (sec=%u mode=%s)\n",
                static_cast<unsigned>(st.seconds), st.mode);
}

void updateAiVoice(unsigned long now) {
  const AiVoicePhase phase = ai_voice_phase();
  if (phase != last_ai_voice_phase) {
    last_ai_voice_phase = phase;
    if (phase == AiVoicePhase::Recording) {
      const AiVoiceStatus st = ai_voice_status();
      char label[32];
      snprintf(label, sizeof(label), "Listening %us...", static_cast<unsigned>(st.seconds));
      showAiVoiceBanner(CompanionState::Thinking, label, 25000, now);
    } else if (phase == AiVoicePhase::Thinking) {
      showAiVoiceBanner(CompanionState::Working, "AI Thinking...", 25000, now);
    }
  }

  AiVoiceOutcome out;
  if (!ai_voice_take_outcome(out)) {
    return;
  }
  last_ai_voice_phase = AiVoicePhase::Idle;

  if (!out.ok) {
    showAiVoiceBanner(CompanionState::Error,
                      out.reason[0] ? out.reason : "AI Failed",
                      4000,
                      now);
    return;
  }

  bool screen_claimed = false;
  if (out.actions[0] != '\0') {
    char buf[sizeof(out.actions)];
    strncpy(buf, out.actions, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *save = nullptr;
    uint8_t executed = 0;
    for (char *tok = strtok_r(buf, ",", &save); tok != nullptr && executed < 4;
         tok = strtok_r(nullptr, ",", &save)) {
      while (*tok == ' ') ++tok;
      if (*tok == '\0') continue;
      if (strcmp(tok, "SHOW_MESSAGE") == 0 && out.message[0] != '\0') {
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "SHOW_MESSAGE %s", out.message);
        const RemoteCommandResult r = remote_control_dispatch_text(cmd, "xiao_ai");
        if (r.ok) screen_claimed = true;
      } else {
        const RemoteCommandResult r = remote_control_dispatch_text(tok, "xiao_ai");
        if (r.ok && (strcmp(tok, "START") == 0 || strcmp(tok, "RESET") == 0)) {
          screen_claimed = true;
        }
      }
      executed++;
    }
  }

  if (out.companion[0] != '\0' && strcmp(out.companion, "idle") != 0) {
    char cmd[68];
    snprintf(cmd, sizeof(cmd), "SET_COMPANION %s", out.companion);
    const RemoteCommandResult r = remote_control_dispatch_text(cmd, "xiao_ai");
    if (r.ok) screen_claimed = true;
  }

  if (!screen_claimed) {
    showAiVoiceBanner(CompanionState::Done,
                      out.display[0] ? out.display : "AI Replied!",
                      6000,
                      now);
  }
}

const char *currentUiScreenName() {
  if (camera_view_active || camera_error_active) return "camera";
  if (wifi_view_active) return "wifi";
  if (ble_view_active) return "ble";
  if (settings_active) return "settings";
  if (session_feedback_active) return "feedback";
  if (companion_active) return "companion";
  if (remote_message_active) return "message";
  if (idle_screen_active) return "idle";
  return "home";
}

void applyFocusMinutesFromRemote(uint32_t new_focus_minutes, unsigned long now) {
  const PomodoroConfig &cfg = config_get();
  const uint32_t old_session_seconds = sessionSeconds();
  const uint32_t old_remaining_seconds = remaining_seconds;
  const uint32_t new_focus_seconds = new_focus_minutes * 60UL;

  config_save(new_focus_minutes, cfg.break_minutes, cfg.brightness_percent);
  if (mode == SessionMode::Focus) {
    const uint32_t elapsed_seconds =
        old_session_seconds > old_remaining_seconds
            ? old_session_seconds - old_remaining_seconds
            : 0;
    setCurrentSessionSeconds(new_focus_seconds);
    if (new_focus_seconds >= old_session_seconds ||
        old_remaining_seconds > new_focus_seconds) {
      remaining_seconds =
          new_focus_seconds > elapsed_seconds ? new_focus_seconds - elapsed_seconds : 0;
    } else {
      remaining_seconds = old_remaining_seconds;
    }
    if (remaining_seconds == 0) {
      setRunning(false);
    }
    restartCountdownAt(now);
  }
  idle_screen_active = false;
  if (!remote_message_active && !companion_active) {
    ui_draw_static_pomodoro_home();
  }
}

RemoteCommandResult executeRemoteAction(
    RemoteAction action,
    const char *message_text,
    unsigned long now) {
  // Local state machine has final authority: never interrupt active local menus/views.
  if (settings_active || camera_view_active || camera_error_active ||
      wifi_view_active || ble_view_active || session_feedback_active) {
    return {409, false, false, "device_busy"};
  }

  switch (action) {
    case RemoteAction::Start: {
      if (running) {
        return {200, true, false, "already_running"};
      }
      idle_screen_active = false;
      break_awaiting_ack = false;
      remote_message_active = false;
      companion_active = false;
      setRunning(true);
      restartCountdownAt(now);
      ui_draw_static_pomodoro_home();
      webhook_emit(
          mode == SessionMode::Focus ? "FOCUS_STARTED" : "BREAK_STARTED",
          mode,
          running,
          remaining_seconds,
          stats_completed_focus_count());
      return {200, true, true, "started"};
    }
    case RemoteAction::Pause: {
      if (!running) {
        return {200, true, false, "already_paused"};
      }
      setRunning(false);
      paused_since_ms = now;
      if (!remote_message_active && !companion_active && !idle_screen_active) {
        ui_draw_status_text();
      }
      webhook_emit(
          mode == SessionMode::Focus ? "FOCUS_PAUSED" : "BREAK_PAUSED",
          mode,
          running,
          remaining_seconds,
          stats_completed_focus_count());
      return {200, true, true, "paused"};
    }
    case RemoteAction::Reset: {
      idle_screen_active = false;
      break_awaiting_ack = false;
      remote_message_active = false;
      companion_active = false;
      mode = SessionMode::Focus;
      setRunning(false);
      resetTimerForCurrentSession(now);
      paused_since_ms = now;
      ui_draw_static_pomodoro_home();
      return {200, true, true, "reset"};
    }
    case RemoteAction::SetFocus25:
      applyFocusMinutesFromRemote(25, now);
      return {200, true, true, "focus_25"};
    case RemoteAction::SetFocus45:
      applyFocusMinutesFromRemote(45, now);
      return {200, true, true, "focus_45"};
    case RemoteAction::SetFocus50:
      applyFocusMinutesFromRemote(50, now);
      return {200, true, true, "focus_50"};
    case RemoteAction::SetBrightness30:
    case RemoteAction::SetBrightness60:
    case RemoteAction::SetBrightness100: {
      const uint32_t pct = action == RemoteAction::SetBrightness30
                               ? 30
                               : (action == RemoteAction::SetBrightness60 ? 60 : 100);
      const PomodoroConfig &cfg = config_get();
      config_save(cfg.focus_minutes, cfg.break_minutes, pct);
      ui_apply_brightness(pct);
      return {200, true, true, "brightness_updated"};
    }
    case RemoteAction::ClearStats:
      stats_clear_completed_focus();
      webhook_emit("STATS_CLEARED", mode, running, remaining_seconds, 0);
      return {200, true, true, "stats_cleared"};
    case RemoteAction::ShowMessage:
      idle_screen_active = false;
      companion_active = false;
      remote_message_active = true;
      remote_message_until_ms = now + REMOTE_MESSAGE_DISPLAY_MS;
      paused_since_ms = now;
      ui_draw_remote_message(message_text);
      return {200, true, true, "message_shown"};
    case RemoteAction::SetCompanion: {
      // Payload format: "<state>" or "<state>|<task>"
      const char *raw = message_text ? message_text : "";
      const char *sep = strchr(raw, '|');
      char st_buf[16] = "";
      const char *task_src = "";
      if (sep != nullptr) {
        size_t slen = static_cast<size_t>(sep - raw);
        if (slen >= sizeof(st_buf)) slen = sizeof(st_buf) - 1;
        memcpy(st_buf, raw, slen);
        st_buf[slen] = '\0';
        task_src = sep + 1;
      } else {
        strncpy(st_buf, raw, sizeof(st_buf) - 1);
      }

      CompanionState next_state = CompanionState::Idle;
      uint32_t duration_ms = COMPANION_ACTIVE_TIMEOUT_MS;
      if (strcmp(st_buf, "idle") == 0) {
        companion_state = CompanionState::Idle;
        companion_task[0] = '\0';
        const bool was_active = companion_active;
        companion_active = false;
        if (was_active) {
          paused_since_ms = now;
          ui_draw_static_pomodoro_home();
        }
        return {200, true, true, "companion_idle"};
      } else if (strcmp(st_buf, "thinking") == 0) {
        next_state = CompanionState::Thinking;
        duration_ms = COMPANION_ACTIVE_TIMEOUT_MS;
      } else if (strcmp(st_buf, "working") == 0) {
        next_state = CompanionState::Working;
        duration_ms = COMPANION_ACTIVE_TIMEOUT_MS;
      } else if (strcmp(st_buf, "done") == 0) {
        next_state = CompanionState::Done;
        duration_ms = COMPANION_DONE_DISPLAY_MS;
      } else if (strcmp(st_buf, "error") == 0) {
        next_state = CompanionState::Error;
        duration_ms = COMPANION_ERROR_DISPLAY_MS;
      } else {
        return {400, false, false, "invalid_companion_state"};
      }

      idle_screen_active = false;
      remote_message_active = false;
      companion_active = true;
      companion_state = next_state;
      strncpy(companion_task, task_src, sizeof(companion_task) - 1);
      companion_task[sizeof(companion_task) - 1] = '\0';
      companion_until_ms = now + duration_ms;
      companion_anim_ms = now;
      companion_anim_step = 0;
      companion_last_sec = remaining_seconds;
      paused_since_ms = now;
      ui_draw_companion_screen(companion_state, companion_task, 0, true);
      return {200, true, true, "companion_updated"};
    }
    default:
      return {400, false, false, "unknown_action"};
  }
}

void switchSession(unsigned long now) {
  toggleSessionMode();
  setRunning(false);
  break_awaiting_ack = mode == SessionMode::Break;
  resetTimerForCurrentSession(now);
  paused_since_ms = now;
  beginSessionFeedback(now);
  Serial.printf("Switched to %s\n", modeLabel());
  if (break_awaiting_ack) {
    Serial.println("Break awaiting ack");
  }
}

void updateIdleScreen(unsigned long now) {
  if (settings_active || session_feedback_active || remote_message_active || companion_active ||
      wifi_view_active || ble_view_active || camera_view_active || camera_error_active || running) {
    paused_since_ms = now;
    return;
  }

  if (static_cast<long>(now - idle_block_until_ms) < 0) {
    paused_since_ms = now;
    return;
  }

  if (break_awaiting_ack) {
    // Keep the completed Focus's Break screen visible until the operator acts.
    paused_since_ms = now;
    return;
  }

  if (idle_screen_active) {
    return;
  }

  if (now - paused_since_ms >= IDLE_SCREEN_DELAY_MS) {
    idle_screen_active = true;
    ui_draw_idle_screen();
    Serial.println("Idle screen");
  }
}

void wakeFromIdleToFocus(unsigned long now) {
  idle_screen_active = false;
  if (mode != SessionMode::Focus) {
    mode = SessionMode::Focus;
    resetTimerForCurrentSession(now);
  }
  setRunning(true);
  restartCountdownAt(now);
  ui_draw_static_pomodoro_home();
  webhook_emit("FOCUS_STARTED", mode, running, remaining_seconds, stats_completed_focus_count());
  Serial.println("Idle wake to focus");
}

void updateCountdown(unsigned long now) {
  const bool changed = advanceTimer(now);

  if (changed && !remote_message_active && !companion_active) {
    ui_render_tick();
  }

  if (isTimerComplete()) {
    remote_message_active = false;
    companion_active = false;
    Serial.println("Session complete");
    const bool completed_focus = mode == SessionMode::Focus;
    uint32_t completed_count = stats_completed_focus_count();
    if (completed_focus) {
      completed_count = stats_increment_completed_focus();
      Serial.printf("Completed focus sessions=%lu\n", completed_count);
    }
    switchSession(now);
    if (completed_focus) {
      webhook_emit("FOCUS_COMPLETED", mode, running, remaining_seconds, completed_count);
      webhook_emit("DONE_CHANGED", mode, running, remaining_seconds, completed_count);
    } else {
      webhook_emit("BREAK_COMPLETED", mode, running, remaining_seconds, completed_count);
    }
  }
}

void handleInput(unsigned long now) {
  if (session_feedback_active) {
    return;
  }

  const InputEvent event = input_update(now);
  const TouchPoint touch = input_last_touch();
  if (event != InputEvent::None && break_awaiting_ack) {
    break_awaiting_ack = false;
    Serial.println("Break acknowledged");
  }
  if (camera_error_active) {
    if (event != InputEvent::None) {
      camera_error_active = false;
      restorePomodoroFromSnapshot(now);
    }
    return;
  }
  if (companion_active) {
    if (ai_voice_is_busy()) {
      return;
    }
    if (event != InputEvent::None) {
      companion_active = false;
      companion_state = CompanionState::Idle;
      paused_since_ms = now;
      ui_draw_static_pomodoro_home();
      Serial.println("Companion screen dismissed");
    }
    return;
  }
  if (remote_message_active) {
    if (event != InputEvent::None) {
      remote_message_active = false;
      paused_since_ms = now;
      ui_draw_static_pomodoro_home();
      Serial.println("Remote message dismissed");
    }
    return;
  }
  if (wifi_view_active) {
    if (event == InputEvent::LongPress) {
      exitWifiView(now, "long_press");
      return;
    }
    if (event == InputEvent::ShortPress) {
      if (touch.x < 120) {
        wifi_start_scan();
        wifi_view_last_scanning = wifi_snapshot().scan_in_progress;
        wifi_view_last_refresh_ms = now;
        ui_draw_wifi_status_screen(wifi_snapshot(), false);
        Serial.printf("WiFi view scan tap: x=%u y=%u\n", touch.x, touch.y);
      } else {
        ui_draw_wifi_status_screen(wifi_snapshot(), false, "Checking...");
        wifi_run_netcheck(nullptr);
        wifi_request_ntp_sync();
        wifi_view_last_refresh_ms = millis();
        ui_draw_wifi_status_screen(wifi_snapshot(), false);
        Serial.printf("WiFi view netcheck tap: x=%u y=%u\n", touch.x, touch.y);
      }
    }
    return;
  }
  if (ble_view_active) {
    if (event == InputEvent::LongPress) {
      exitBleView(now, "long_press");
      return;
    }
    if (event == InputEvent::ShortPress) {
      if (touch.x < 120) {
        ble_start_scan(3);
        ble_view_last_scanning = ble_snapshot().scan_in_progress;
        ble_view_last_refresh_ms = now;
        ui_draw_ble_status_screen(ble_snapshot(), false);
        Serial.printf("BLE view scan tap: x=%u y=%u\n", touch.x, touch.y);
      } else {
        ble_set_advertising(!ble_snapshot().advertising);
        ble_view_last_refresh_ms = millis();
        ui_draw_ble_status_screen(ble_snapshot(), false);
        Serial.printf("BLE view adv tap: x=%u y=%u\n", touch.x, touch.y);
      }
    }
    return;
  }
  if (camera_view_active) {
    if (event == InputEvent::LongPress) {
      exitCameraView(now, "long_press");
      return;
    }
    if (event == InputEvent::ShortPress) {
      if (camera_display_state() == CameraDisplayState::Live) {
        if (touch.y < CAMERA_MODE_TAP_MAX_Y) {
          const bool next_fast = !camera_display_is_fast();
          const char *err = camera_display_set_fast(next_fast, pcm_capture_is_active());
          const unsigned long after_switch = millis();
          if (err != nullptr) {
            camera_view_active = false;
            camera_error_active = true;
            camera_error_until_ms = after_switch + CAMERA_ERROR_DISPLAY_MS;
            ui_draw_camera_status("Cam Err", err);
            Serial.printf("Camera mode switch failed: %s\n", err);
          } else {
            camera_render_y = 240;
            camera_last_overlay_sec = UINT32_MAX;
            resetCameraFpsCounter(after_switch);
            ui_draw_camera_mode_badge(camera_display_is_fast(), 0);
            Serial.printf("Camera view mode: %s (x=%u y=%u)\n",
                          camera_display_is_fast() ? "FAST" : "ECO",
                          touch.x,
                          touch.y);
          }
          return;
        }
        if (camera_display_freeze()) {
          camera_last_overlay_sec = UINT32_MAX;
          if (camera_render_y >= 240) {
            const uint32_t rem = camera_display_remaining_seconds(now);
            camera_last_overlay_sec = rem;
            ui_draw_camera_overlay(true, rem, 0);
          }
          Serial.printf("Camera view frozen: x=%u y=%u\n", touch.x, touch.y);
        }
      } else if (camera_display_state() == CameraDisplayState::Frozen) {
        const char *err = camera_display_resume(pcm_capture_is_active());
        const unsigned long after_resume = millis();
        if (err != nullptr) {
          camera_view_active = false;
          camera_error_active = true;
          camera_error_until_ms = after_resume + CAMERA_ERROR_DISPLAY_MS;
          ui_draw_camera_status("Cam Err", err);
          Serial.printf("Camera view resume failed: %s\n", err);
        } else {
          camera_render_y = 240;
          camera_last_overlay_sec = UINT32_MAX;
          resetCameraFpsCounter(after_resume);
          Serial.printf("Camera view resumed (%s): x=%u y=%u\n",
                        camera_display_is_fast() ? "FAST" : "ECO",
                        touch.x,
                        touch.y);
        }
      }
    }
    return;
  }
  if (settings_active) {
    if (event == InputEvent::LongPress) {
      Serial.printf("Settings long press ignored: x=%u y=%u\n", touch.x, touch.y);
    }

    if (event == InputEvent::ShortPress) {
      if (touch.x < 120) {
        switchSettingsItem();
      } else {
        changeSelectedSetting(now);
      }
      Serial.printf("Settings tap: x=%u y=%u\n", touch.x, touch.y);
    }

    return;
  }

  if (event == InputEvent::LongPress) {
    idle_screen_active = false;
    enterSettings();
    Serial.printf("Long press settings: x=%u y=%u\n", touch.x, touch.y);
  }

  if (event == InputEvent::ShortPress) {
    if (touch.y >= AI_MIC_TAP_MIN_Y && touch.x >= AI_MIC_TAP_MIN_X && touch.x <= AI_MIC_TAP_MAX_X) {
      startOnDeviceAiVoice(now);
      return;
    }
    if (idle_screen_active) {
      wakeFromIdleToFocus(now);
      Serial.printf("Idle tap: x=%u y=%u\n", touch.x, touch.y);
      return;
    }

    toggleRunning();
    restartCountdownAt(now);
    ui_draw_status_text();
    if (!running) {
      paused_since_ms = now;
    }
    const char *toggle_event =
        mode == SessionMode::Focus
            ? (running ? "FOCUS_STARTED" : "FOCUS_PAUSED")
            : (running ? "BREAK_STARTED" : "BREAK_PAUSED");
    webhook_emit(toggle_event, mode, running, remaining_seconds, stats_completed_focus_count());

    Serial.printf("Touch: x=%u y=%u, running=%s\n", touch.x, touch.y, running ? "true" : "false");
  }
}

void printStatusEverySecond(unsigned long now) {
  static unsigned long last_print_ms = 0;

  if (now - last_print_ms >= 1000) {
    last_print_ms = now;
    Serial.printf("Pomodoro: %s %lus running=%s\n", modeLabel(), remaining_seconds, running ? "true" : "false");
  }
}

void setup() {
  Serial.begin(115200);

  // Give the USB CDC serial port a moment to enumerate on boot.
  delay(1500);

  Serial.println();
  Serial.println("XIAO ESP32S3 Round Display Arduino_GFX test");

  randomSeed(esp_random());
  config_begin();
  stats_begin();
  timer_begin(millis());
  ui_apply_brightness(config_get().brightness_percent);
  microphone_begin();
  input_begin();
  input_scan_i2c();

  if (!ui_begin()) {
    Serial.println("Display init failed");
    return;
  }

  ui_draw_static_pomodoro_home();
  paused_since_ms = millis();

  Serial.println("Display initialized");
  wifi_begin();
  webhook_begin();
  ai_voice_begin();
  remote_control_begin({currentUiScreenName, executeRemoteAction, currentCompanionSnapshot});
  ble_service_begin();
}

void loop() {
  const unsigned long now = millis();

  finishSessionFeedbackIfReady(now);
  finishRemoteMessageIfReady(now);
  updateAiVoice(now);
  updateCompanionView(now);
  handleInput(now);
  updateCameraView(millis());
  updateWifiView(now);
  updateBleView(now);
  if (!session_feedback_active && !settings_active && !wifi_view_active &&
      !ble_view_active && !camera_view_active && !camera_error_active) {
    updateCountdown(now);
  }
  updateIdleScreen(now);
  microphone_update(now);
  if (!settings_active && !session_feedback_active && !remote_message_active && !companion_active &&
      !idle_screen_active && !wifi_view_active && !ble_view_active &&
      !camera_view_active && !camera_error_active) {
    ui_draw_microphone_status(microphone_level_label());
    ui_draw_wifi_indicator(wifi_snapshot());
  }
  if (!settings_active && !wifi_view_active && !ble_view_active &&
      !camera_view_active && !camera_error_active) {
    printStatusEverySecond(now);
  }
  microphone_print_level(now);
  serial_commands_service(microphone_read_level().ok);
  wifi_update(millis());
  remote_control_update(millis(), !camera_view_active);
  ble_service_update(millis());
}
