#include "ui.h"

#include <Arduino_GFX_Library.h>
#include <math.h>
#include <string.h>
#include "pomodoro_timer.h"
#include "version.h"

// Round Display for XIAO uses XIAO D8/D10 for SPI and D1/D3 for LCD CS/DC.
// XIAO ESP32S3 mapping: D8=GPIO7, D10=GPIO9, D1=GPIO2, D3=GPIO4, D6=GPIO43.
namespace {
constexpr int LCD_SCLK = 7;
constexpr int LCD_MOSI = 9;
constexpr int LCD_CS = 2;
constexpr int LCD_DC = 4;
constexpr int LCD_BL = 43;
constexpr int BACKLIGHT_CHANNEL = 0;

uint32_t last_rendered_seconds = UINT32_MAX;
int last_progress_angle = -90;
char last_microphone_label[12] = "";
uint8_t last_wifi_home_state = 255;
uint8_t last_wifi_home_bars = 255;

void resetHomeStatusCaches() {
  last_rendered_seconds = UINT32_MAX;
  last_progress_angle = -90;
  last_microphone_label[0] = '\0';
  last_wifi_home_state = 255;
  last_wifi_home_bars = 255;
}

Arduino_DataBus *bus = new Arduino_ESP32SPI(
    LCD_DC,
    LCD_CS,
    LCD_SCLK,
    LCD_MOSI,
    GFX_NOT_DEFINED);

Arduino_GFX *display = new Arduino_GC9A01(
    bus,
    GFX_NOT_DEFINED,
    0,
    true);

uint16_t color565(uint8_t r, uint8_t g, uint8_t b) {
  return display->color565(r, g, b);
}

uint16_t progressColor() {
  return mode == SessionMode::Focus ? color565(38, 150, 178) : color565(74, 172, 104);
}

void formatTime(char *buffer, size_t buffer_size, uint32_t seconds) {
  snprintf(buffer, buffer_size, "%02lu:%02lu", seconds / 60, seconds % 60);
}

void drawProgressArcSegment(int from_angle, int to_angle, uint16_t color) {
  const int center_x = 120;
  const int center_y = 120;
  const int radius = 111;

  for (int angle = from_angle; angle <= to_angle; angle += 2) {
    const float rad = angle * DEG_TO_RAD;
    const int x = center_x + static_cast<int>(cos(rad) * radius);
    const int y = center_y + static_cast<int>(sin(rad) * radius);
    display->fillCircle(x, y, 2, color);
  }
}

void eraseProgressArc() {
  const uint16_t outer = color565(16, 32, 52);
  const int center_x = 120;
  const int center_y = 120;
  const int radius = 111;

  for (int angle = -90; angle <= 270; angle++) {
    const float rad = angle * DEG_TO_RAD;
    const int x = center_x + static_cast<int>(cos(rad) * radius);
    const int y = center_y + static_cast<int>(sin(rad) * radius);
    display->fillCircle(x, y, 4, outer);
  }
}

void drawTimerText() {
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);
  char time_text[6] = {0};
  formatTime(time_text, sizeof(time_text), remaining_seconds);

  display->fillRect(70, 88, 104, 34, face);
  display->setTextColor(ink);
  display->setTextSize(3);
  display->setCursor(84, 92);
  display->print(time_text);

  last_rendered_seconds = remaining_seconds;
}

void redrawProgressTrack() {
  display->drawCircle(120, 120, 111, color565(56, 72, 94));
  display->drawCircle(120, 120, 112, color565(56, 72, 94));
  last_progress_angle = -90;
}

int progressTargetAngle() {
  const uint32_t total_seconds = sessionSeconds();
  float progress = 0.0f;

  if (total_seconds > 0 && remaining_seconds < total_seconds) {
    progress = 1.0f - (static_cast<float>(remaining_seconds) / total_seconds);
  }

  if (progress < 0.0f) {
    progress = 0.0f;
  } else if (progress > 1.0f) {
    progress = 1.0f;
  }

  return static_cast<int>(-90 + progress * 360.0f);
}
}  // namespace

void ui_set_backlight(uint8_t brightness) {
  ledcSetup(BACKLIGHT_CHANNEL, 5000, 8);
  ledcAttachPin(LCD_BL, BACKLIGHT_CHANNEL);
  ledcWrite(BACKLIGHT_CHANNEL, brightness);
}

void ui_apply_brightness(uint32_t brightness_percent) {
  const uint8_t brightness = static_cast<uint8_t>((brightness_percent * 255UL) / 100UL);
  ui_set_backlight(brightness);
}

bool ui_begin() {
  return display->begin(40000000);
}

void ui_draw_status_text() {
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);

  display->fillRect(74, 128, 92, 32, face);
  display->setTextColor(ink);
  display->setTextSize(2);
  display->setCursor(mode == SessionMode::Focus ? 78 : 78, 130);
  display->print(modeLabel());

  display->setTextSize(1);
  display->setCursor(running ? 100 : 98, 152);
  display->print(running ? "RUN" : "PAUSE");
}

void ui_draw_microphone_status(const char *label) {
  if (label == nullptr) {
    label = "Off";
  }

  if (strncmp(last_microphone_label, label, sizeof(last_microphone_label)) == 0) {
    return;
  }

  strncpy(last_microphone_label, label, sizeof(last_microphone_label) - 1);
  last_microphone_label[sizeof(last_microphone_label) - 1] = '\0';

  const uint16_t warm = color565(244, 182, 84);
  const uint16_t ink = color565(35, 38, 42);

  display->fillRect(76, 166, 92, 10, warm);
  display->setTextColor(ink);
  display->setTextSize(1);
  display->setCursor(82, 166);
  display->print("Mic: ");
  display->print(last_microphone_label);
}

void ui_draw_wifi_indicator(const WifiSnapshot &snap) {
  const uint8_t state_val = static_cast<uint8_t>(snap.state);
  const uint8_t bars_val = snap.connected ? snap.signal_bars : 0;
  if (state_val == last_wifi_home_state && bars_val == last_wifi_home_bars) {
    return;
  }

  last_wifi_home_state = state_val;
  last_wifi_home_bars = bars_val;

  const uint16_t warm = color565(244, 182, 84);
  const uint16_t ink = color565(35, 38, 42);
  const uint16_t muted = color565(198, 146, 68);
  const uint16_t ok_color = color565(22, 118, 56);

  display->fillRect(95, 62, 50, 10, warm);

  for (uint8_t i = 0; i < 4; ++i) {
    const int16_t bar_h = static_cast<int16_t>((i + 1) * 2);
    const int16_t bar_x = static_cast<int16_t>(98 + i * 3);
    const int16_t bar_y = static_cast<int16_t>(71 - bar_h);
    const uint16_t bar_color = (snap.connected && i < bars_val) ? ok_color : muted;
    display->fillRect(bar_x, bar_y, 2, bar_h, bar_color);
  }

  display->setTextSize(1);
  display->setTextColor(snap.connected ? ok_color : ink);
  display->setCursor(113, 64);
  if (snap.state == WifiConnState::Connected) {
    display->print("WiFi");
  } else if (snap.state == WifiConnState::Connecting ||
             snap.state == WifiConnState::Reconnecting) {
    display->print("Join");
  } else {
    display->print("Off");
  }
}

void ui_draw_wifi_status_screen(
    const WifiSnapshot &snap,
    bool full_redraw,
    const char *busy_net_label) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t panel = color565(12, 22, 36);
  const uint16_t divider = color565(36, 58, 84);
  const uint16_t white = color565(244, 248, 252);
  const uint16_t subtle = color565(172, 194, 214);
  const uint16_t cyan = color565(82, 212, 232);
  const uint16_t green = color565(74, 212, 118);
  const uint16_t amber = color565(244, 188, 84);
  const uint16_t red = color565(238, 92, 82);
  const uint16_t bar_off = color565(42, 58, 76);

  const uint16_t ring_color =
      snap.connected ? green
                     : (snap.state == WifiConnState::Disabled ? subtle : amber);

  if (full_redraw) {
    display->fillScreen(background);
    display->fillCircle(120, 120, 116, outer);
    display->fillCircle(120, 120, 105, ring_color);
    display->fillCircle(120, 120, 102, panel);

    display->setTextSize(2);
    display->setTextColor(white);
    display->setCursor(90, 28);
    display->print("Wi-Fi");

    display->drawFastHLine(44, 79, 152, divider);
    display->drawFastHLine(44, 112, 152, divider);
    display->drawFastHLine(44, 144, 152, divider);

    display->setTextSize(1);
    display->setTextColor(amber);
    display->setCursor(58, 184);
    display->print("L:Scan   R:NetTest");
    display->setTextColor(subtle);
    display->setCursor(86, 198);
    display->print("Hold: Back");

    resetHomeStatusCaches();
  } else {
    display->drawCircle(120, 120, 104, ring_color);
    display->drawCircle(120, 120, 103, ring_color);
    display->fillRect(58, 52, 128, 25, panel);
    display->fillRect(42, 83, 156, 26, panel);
    display->fillRect(42, 116, 156, 26, panel);
    display->fillRect(42, 148, 156, 28, panel);
  }

  // Signal bars (4 bars, bottom aligned at y=73)
  const uint8_t bars = snap.connected ? snap.signal_bars : 0;
  const uint16_t active_bar_color =
      bars >= 3 ? green : (bars == 2 ? amber : red);
  for (uint8_t i = 0; i < 4; ++i) {
    const int16_t h = static_cast<int16_t>((i + 1) * 4);
    const int16_t x = static_cast<int16_t>(64 + i * 6);
    const int16_t y = static_cast<int16_t>(73 - h);
    display->fillRect(x, y, 4, h, i < bars ? active_bar_color : bar_off);
  }

  // Connection state + RSSI + channel
  char line_buf[36];
  display->setTextSize(1);
  display->setTextColor(snap.connected ? green : amber);
  display->setCursor(94, 54);
  if (snap.connected) {
    snprintf(line_buf, sizeof(line_buf), "OK  %ld dBm", static_cast<long>(snap.rssi_dbm));
  } else if (snap.state == WifiConnState::Connecting) {
    snprintf(line_buf, sizeof(line_buf), "Joining...");
  } else if (snap.state == WifiConnState::Reconnecting) {
    snprintf(line_buf, sizeof(line_buf), "Retry #%lu",
             static_cast<unsigned long>(snap.reconnect_attempts));
  } else {
    snprintf(line_buf, sizeof(line_buf), "Disabled");
  }
  display->print(line_buf);

  display->setTextColor(subtle);
  display->setCursor(94, 66);
  if (snap.connected) {
    snprintf(line_buf, sizeof(line_buf), "Ch:%ld Drop:%lu",
             static_cast<long>(snap.channel),
             static_cast<unsigned long>(snap.disconnect_count));
  } else if (snap.state == WifiConnState::Disabled) {
    snprintf(line_buf, sizeof(line_buf), "No creds");
  } else {
    snprintf(line_buf, sizeof(line_buf), "Drop:%lu",
             static_cast<unsigned long>(snap.disconnect_count));
  }
  display->print(line_buf);

  // IP & Gateway
  display->setTextColor(white);
  display->setCursor(44, 85);
  snprintf(line_buf, sizeof(line_buf), "IP:  %s", snap.ip);
  display->print(line_buf);

  display->setTextColor(subtle);
  display->setCursor(44, 98);
  snprintf(line_buf, sizeof(line_buf), "GW:  %s", snap.gateway);
  display->print(line_buf);

  // NTP Time & Date
  display->setCursor(44, 118);
  if (snap.ntp_synced) {
    display->setTextColor(cyan);
    snprintf(line_buf, sizeof(line_buf), "NTP: %s CST", snap.local_time);
  } else if (snap.ntp_configured) {
    display->setTextColor(amber);
    snprintf(line_buf, sizeof(line_buf), "NTP: Syncing...");
  } else {
    display->setTextColor(subtle);
    snprintf(line_buf, sizeof(line_buf), "NTP: --:--:--");
  }
  display->print(line_buf);

  display->setTextColor(subtle);
  display->setCursor(44, 131);
  if (snap.ntp_synced) {
    snprintf(line_buf, sizeof(line_buf), "Day: %s", snap.local_date);
  } else {
    snprintf(line_buf, sizeof(line_buf), "Sta: %s", snap.last_status ? snap.last_status : "--");
  }
  display->print(line_buf);

  // Antenna scan summary
  display->setCursor(44, 150);
  if (snap.scan_in_progress) {
    display->setTextColor(amber);
    snprintf(line_buf, sizeof(line_buf), "Scan: Scanning...");
  } else if (snap.scan_ap_count >= 0) {
    display->setTextColor(cyan);
    snprintf(line_buf, sizeof(line_buf), "Scan: %ld APs (%lddB)",
             static_cast<long>(snap.scan_ap_count),
             static_cast<long>(snap.scan_best_rssi));
  } else {
    display->setTextColor(subtle);
    snprintf(line_buf, sizeof(line_buf), "Scan: Tap Left");
  }
  display->print(line_buf);

  // Internet / DNS / TCP check summary
  display->setCursor(44, 163);
  if (busy_net_label != nullptr) {
    display->setTextColor(amber);
    snprintf(line_buf, sizeof(line_buf), "Net:  %s", busy_net_label);
  } else if (snap.net_check_state == WifiNetCheckState::Pass) {
    display->setTextColor(green);
    snprintf(line_buf, sizeof(line_buf), "Net:  %s", snap.net_check_detail);
  } else if (snap.net_check_state == WifiNetCheckState::Fail) {
    display->setTextColor(red);
    snprintf(line_buf, sizeof(line_buf), "Net:  %s", snap.net_check_detail);
  } else {
    display->setTextColor(subtle);
    snprintf(line_buf, sizeof(line_buf), "Net:  Tap Right");
  }
  display->print(line_buf);
}

void ui_draw_ble_status_screen(const BleSnapshot &snap, bool full_redraw) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t panel = color565(12, 22, 36);
  const uint16_t divider = color565(36, 58, 84);
  const uint16_t white = color565(244, 248, 252);
  const uint16_t subtle = color565(172, 194, 214);
  const uint16_t blue = color565(82, 168, 248);
  const uint16_t cyan = color565(82, 212, 232);
  const uint16_t green = color565(74, 212, 118);
  const uint16_t amber = color565(244, 188, 84);

  const uint16_t ring_color =
      snap.connected ? green : (snap.advertising ? blue : subtle);

  if (full_redraw) {
    display->fillScreen(background);
    display->fillCircle(120, 120, 116, outer);
    display->fillCircle(120, 120, 105, ring_color);
    display->fillCircle(120, 120, 102, panel);

    display->setTextSize(2);
    display->setTextColor(white);
    display->setCursor(74, 28);
    display->print("BLE 5.0");

    display->drawFastHLine(44, 80, 152, divider);
    display->drawFastHLine(44, 116, 152, divider);
    display->drawFastHLine(44, 148, 152, divider);

    display->setTextSize(1);
    display->setTextColor(amber);
    display->setCursor(54, 184);
    display->print("L:Scan   R:Adv On/Off");
    display->setTextColor(subtle);
    display->setCursor(86, 198);
    display->print("Hold: Back");

    resetHomeStatusCaches();
  } else {
    display->drawCircle(120, 120, 104, ring_color);
    display->drawCircle(120, 120, 103, ring_color);
    display->fillRect(42, 54, 156, 24, panel);
    display->fillRect(42, 84, 156, 29, panel);
    display->fillRect(42, 120, 156, 25, panel);
    display->fillRect(42, 152, 156, 26, panel);
  }

  char line_buf[36];
  display->setTextSize(1);

  // State & device name
  display->setCursor(44, 55);
  display->setTextColor(snap.connected ? green : (snap.advertising ? blue : amber));
  snprintf(line_buf, sizeof(line_buf), "State: %s", ble_state_short_label());
  display->print(line_buf);

  display->setCursor(44, 67);
  display->setTextColor(subtle);
  snprintf(line_buf, sizeof(line_buf), "Name:  %s", BLE_DEVICE_NAME);
  display->print(line_buf);

  // Clients & Commands
  display->setCursor(44, 86);
  display->setTextColor(white);
  snprintf(line_buf, sizeof(line_buf), "Link:  %s (Cnt:%lu)",
           snap.connected ? "Connected" : (snap.advertising ? "Ready" : "Paused"),
           static_cast<unsigned long>(snap.client_count));
  display->print(line_buf);

  display->setCursor(44, 99);
  display->setTextColor(subtle);
  snprintf(line_buf, sizeof(line_buf), "Cmds:  %lu ok / %lu rej",
           static_cast<unsigned long>(snap.cmds_handled),
           static_cast<unsigned long>(snap.cmds_rejected));
  display->print(line_buf);

  // BLE 2.4 GHz scan summary
  display->setCursor(44, 122);
  if (snap.scan_in_progress) {
    display->setTextColor(amber);
    snprintf(line_buf, sizeof(line_buf), "Scan:  Scanning 3s...");
  } else if (snap.scan_dev_count >= 0) {
    display->setTextColor(cyan);
    snprintf(line_buf, sizeof(line_buf), "Scan:  %ld devs (%lddB)",
             static_cast<long>(snap.scan_dev_count),
             static_cast<long>(snap.scan_best_rssi));
  } else {
    display->setTextColor(subtle);
    snprintf(line_buf, sizeof(line_buf), "Scan:  Tap Left");
  }
  display->print(line_buf);

  display->setCursor(44, 134);
  display->setTextColor(subtle);
  snprintf(line_buf, sizeof(line_buf), "Top:   %.16s", snap.scan_best_name);
  display->print(line_buf);

  // Coexistence & last command reason
  const WifiSnapshot &ws = wifi_snapshot();
  display->setCursor(44, 154);
  display->setTextColor(ws.connected ? green : subtle);
  snprintf(line_buf, sizeof(line_buf), "WiFi:  %s (%ld dBm)",
           ws.connected ? "Coex OK" : "Offline",
           static_cast<long>(ws.connected ? ws.rssi_dbm : 0));
  display->print(line_buf);

  display->setCursor(44, 166);
  display->setTextColor(subtle);
  snprintf(line_buf, sizeof(line_buf), "Last:  %.16s", snap.last_cmd_reason);
  display->print(line_buf);
}

void ui_draw_static_pomodoro_home() {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t warm = color565(244, 182, 84);
  const uint16_t face = color565(255, 242, 214);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 92, progressColor());
  display->fillCircle(120, 120, 64, warm);
  display->fillCircle(120, 120, 46, face);

  display->drawCircle(120, 120, 111, color565(56, 72, 94));
  display->drawCircle(120, 120, 112, color565(56, 72, 94));
  resetHomeStatusCaches();

  const int target_angle = progressTargetAngle();
  drawProgressArcSegment(-90, target_angle, color565(228, 244, 250));
  last_progress_angle = target_angle;

  drawTimerText();
  ui_draw_status_text();

  // Bottom touch pill button for 1-tap on-device AI voice ("AI MIC")
  const uint16_t pill_bg = color565(12, 26, 44);
  const uint16_t pill_bd = color565(76, 224, 245);
  const uint16_t pill_dot = color565(242, 92, 84);
  const uint16_t pill_fg = color565(242, 250, 255);
  display->fillRoundRect(76, 184, 88, 22, 11, pill_bg);
  display->drawRoundRect(76, 184, 88, 22, 11, pill_bd);
  display->fillCircle(91, 195, 3, pill_dot);
  display->setTextSize(1);
  display->setTextColor(pill_fg);
  display->setCursor(100, 191);
  display->print("AI MIC");
}

void ui_draw_idle_screen() {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t accent = color565(38, 150, 178);
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 86, accent);
  display->fillCircle(120, 120, 58, face);

  display->setTextColor(ink);
  display->setTextSize(2);
  display->setCursor(92, 82);
  display->print("XIAO");
  display->setCursor(62, 110);
  display->print("Companion");

  display->setTextSize(1);
  display->setCursor(84, 144);
  display->print("Tap to focus");

  const uint16_t pill_bg = color565(12, 26, 44);
  const uint16_t pill_bd = color565(76, 224, 245);
  const uint16_t pill_dot = color565(242, 92, 84);
  const uint16_t pill_fg = color565(242, 250, 255);
  display->fillRoundRect(76, 184, 88, 22, 11, pill_bg);
  display->drawRoundRect(76, 184, 88, 22, 11, pill_bd);
  display->fillCircle(91, 195, 3, pill_dot);
  display->setTextColor(pill_fg);
  display->setCursor(100, 191);
  display->print("AI MIC");

  resetHomeStatusCaches();
}

void ui_draw_session_feedback(SessionMode next_mode, const char *message) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t accent = next_mode == SessionMode::Break ? color565(74, 172, 104) : color565(38, 150, 178);
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 86, accent);
  display->fillCircle(120, 120, 58, face);

  display->setTextColor(ink);
  display->setTextSize(2);
  display->setCursor(next_mode == SessionMode::Break ? 58 : 55, 98);
  display->print(next_mode == SessionMode::Break ? "Break Time" : "Focus Time");

  display->setTextSize(1);
  display->setCursor(next_mode == SessionMode::Break ? 78 : 90, 128);
  display->print(message);

  resetHomeStatusCaches();
}

void ui_draw_remote_message(const char *message) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t accent = color565(38, 150, 178);
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);
  const uint16_t muted = color565(110, 118, 126);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 88, accent);
  display->fillCircle(120, 120, 64, face);

  display->setTextSize(1);
  display->setTextColor(accent);
  display->setCursor(99, 76);
  display->print("Message");

  const char *text = (message != nullptr && message[0] != '\0') ? message : "";
  const size_t len = strlen(text);
  display->setTextColor(ink);

  if (len <= 10) {
    display->setTextSize(2);
    const int16_t x = static_cast<int16_t>(120 - static_cast<int>(len) * 6);
    display->setCursor(x < 60 ? 60 : x, 108);
    display->print(text);
  } else if (len <= 16) {
    display->setTextSize(1);
    const int16_t x = static_cast<int16_t>(120 - static_cast<int>(len) * 3);
    display->setCursor(x < 64 ? 64 : x, 112);
    display->print(text);
  } else {
    size_t split = 16;
    for (size_t i = 16; i > 6; --i) {
      if (text[i] == ' ') {
        split = i;
        break;
      }
    }
    char line1[17] = "";
    char line2[17] = "";
    const size_t l1 = split > 16 ? 16 : split;
    memcpy(line1, text, l1);
    line1[l1] = '\0';

    const char *rest = text + split;
    while (*rest == ' ') {
      ++rest;
    }
    strncpy(line2, rest, 16);
    line2[16] = '\0';

    display->setTextSize(1);
    const int16_t x1 = static_cast<int16_t>(120 - static_cast<int>(strlen(line1)) * 3);
    const int16_t x2 = static_cast<int16_t>(120 - static_cast<int>(strlen(line2)) * 3);
    display->setCursor(x1 < 64 ? 64 : x1, 102);
    display->print(line1);
    display->setCursor(x2 < 64 ? 64 : x2, 118);
    display->print(line2);
  }

  display->setTextSize(1);
  display->setTextColor(muted);
  display->setCursor(78, 148);
  display->print("Tap to dismiss");

  resetHomeStatusCaches();
}

void ui_draw_companion_screen(
    CompanionState state,
    const char *task,
    uint8_t anim_step,
    bool full_redraw) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(14, 26, 44);
  const uint16_t panel = color565(10, 19, 34);
  const uint16_t white = color565(244, 248, 252);
  const uint16_t subtle = color565(142, 168, 196);
  const uint16_t dim = color565(34, 54, 78);

  uint16_t accent = color565(79, 166, 248);  // Thinking: Electric Blue
  const char *title = "THINKING";
  if (state == CompanionState::Working) {
    accent = color565(243, 181, 77);  // Working: Warm Amber
    title = "WORKING";
  } else if (state == CompanionState::Done) {
    accent = color565(69, 184, 110);  // Done: Emerald Green
    title = "DONE!";
  } else if (state == CompanionState::Error) {
    accent = color565(229, 91, 82);  // Error: Coral Red
    title = "ERROR";
  }

  if (full_redraw) {
    display->fillScreen(background);
    display->fillCircle(120, 120, 117, outer);
    display->fillCircle(120, 120, 109, accent);
    display->fillCircle(120, 120, 103, panel);

    // Subtle header badge
    display->setTextSize(1);
    display->setTextColor(subtle);
    display->setCursor(72, 32);
    display->print("XIAO COMPANION");

    // Bold status title
    display->setTextSize(2);
    display->setTextColor(accent);
    const size_t tlen = strlen(title);
    const int16_t tx = static_cast<int16_t>(120 - static_cast<int>(tlen) * 6);
    display->setCursor(tx < 40 ? 40 : tx, 106);
    display->print(title);

    // Wrapped task text (up to 2 lines of 20 ASCII chars)
    const char *raw = (task != nullptr && task[0] != '\0') ? task : "Standing by";
    const size_t len = strlen(raw);
    display->setTextSize(1);
    display->setTextColor(white);
    if (len <= 20) {
      const int16_t x = static_cast<int16_t>(120 - static_cast<int>(len) * 3);
      display->setCursor(x < 42 ? 42 : x, 134);
      display->print(raw);
    } else {
      size_t split = 20;
      for (size_t i = 20; i > 8; --i) {
        if (raw[i] == ' ') {
          split = i;
          break;
        }
      }
      char line1[21] = "";
      char line2[21] = "";
      const size_t l1 = split > 20 ? 20 : split;
      memcpy(line1, raw, l1);
      line1[l1] = '\0';
      const char *rest = raw + split;
      while (*rest == ' ') ++rest;
      strncpy(line2, rest, 20);
      line2[20] = '\0';

      const int16_t x1 = static_cast<int16_t>(120 - static_cast<int>(strlen(line1)) * 3);
      const int16_t x2 = static_cast<int16_t>(120 - static_cast<int>(strlen(line2)) * 3);
      display->setCursor(x1 < 42 ? 42 : x1, 130);
      display->print(line1);
      display->setCursor(x2 < 42 ? 42 : x2, 144);
      display->print(line2);
    }

    display->drawFastHLine(58, 164, 124, dim);
    display->setTextSize(1);
    display->setTextColor(subtle);
    display->setCursor(78, 194);
    display->print("Tap to dismiss");

    resetHomeStatusCaches();
  }

  // Animated expressive face / status glyph area (y=50..96)
  display->fillRect(66, 52, 108, 44, panel);
  if (state == CompanionState::Thinking) {
    // Curious shifting eyes + pulsing 3 dots
    const int16_t shift = (anim_step % 4 == 1) ? -3 : ((anim_step % 4 == 3) ? 3 : 0);
    display->fillCircle(96 + shift, 68, 9, accent);
    display->fillCircle(144 + shift, 68, 9, accent);
    display->fillCircle(98 + shift, 66, 3, white);
    display->fillCircle(146 + shift, 66, 3, white);
    for (uint8_t i = 0; i < 3; ++i) {
      const bool lit = (anim_step % 3) == i;
      display->fillCircle(108 + i * 12, 88, lit ? 4 : 2, lit ? white : dim);
    }
  } else if (state == CompanionState::Working) {
    // Focused visor eyes + sliding progress bar
    display->fillRoundRect(82, 62, 28, 11, 5, accent);
    display->fillRoundRect(130, 62, 28, 11, 5, accent);
    display->fillRoundRect(86, 84, 68, 6, 3, dim);
    const int16_t bar_x = static_cast<int16_t>(86 + (anim_step % 5) * 11);
    display->fillRoundRect(bar_x, 84, 24, 6, 3, accent);
  } else if (state == CompanionState::Done) {
    // Happy smiling eyes (^  ^) + green check accent
    for (int16_t t = 0; t < 3; ++t) {
      display->drawLine(86, 74 + t, 96, 62 + t, accent);
      display->drawLine(96, 62 + t, 106, 74 + t, accent);
      display->drawLine(134, 74 + t, 144, 62 + t, accent);
      display->drawLine(144, 62 + t, 154, 74 + t, accent);
    }
    display->fillCircle(120, 86, 5, accent);
    display->drawFastHLine(112, 86, 16, white);
  } else if (state == CompanionState::Error) {
    // Crisp X  X eyes + pulsing alert dot
    for (int16_t t = -1; t <= 1; ++t) {
      display->drawLine(88 + t, 60, 104 + t, 76, accent);
      display->drawLine(104 + t, 60, 88 + t, 76, accent);
      display->drawLine(136 + t, 60, 152 + t, 76, accent);
      display->drawLine(152 + t, 60, 136 + t, 76, accent);
    }
    if ((anim_step % 2) == 0) {
      display->fillRoundRect(108, 84, 24, 6, 3, accent);
    } else {
      display->fillRoundRect(108, 84, 24, 6, 3, dim);
    }
  }

  // Live mini Pomodoro countdown strip (keeps user aware of Pomodoro state!)
  char mini[28];
  const uint32_t mins = remaining_seconds / 60;
  const uint32_t secs = remaining_seconds % 60;
  snprintf(mini, sizeof(mini), "%s %02lu:%02lu %s",
           modeLabel(),
           static_cast<unsigned long>(mins),
           static_cast<unsigned long>(secs),
           running ? "RUN" : "PAUSE");
  display->fillRect(54, 172, 132, 14, panel);
  display->setTextSize(1);
  display->setTextColor(running ? white : subtle);
  const int16_t mx = static_cast<int16_t>(120 - static_cast<int>(strlen(mini)) * 3);
  display->setCursor(mx < 54 ? 54 : mx, 175);
  display->print(mini);
}

void ui_draw_settings(
    uint32_t focus_minutes,
    uint32_t brightness_percent,
    uint32_t completed_focus_count,
    const char *wifi_label,
    const char *ble_label,
    uint8_t selected_item) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t accent = color565(244, 182, 84);
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 90, accent);
  display->fillCircle(120, 120, 64, face);

  display->setTextColor(ink);
  display->setTextSize(1);
  display->setCursor(92, 48);
  display->print("Settings");

  display->setCursor(62, 64);
  display->print(selected_item == 0 ? "> Focus" : "  Focus");
  display->setCursor(132, 64);
  display->print(focus_minutes);
  display->print(" min");

  display->setCursor(62, 76);
  display->print(selected_item == 1 ? "> Bright" : "  Bright");
  display->setCursor(132, 76);
  display->print(brightness_percent);
  display->print("%");

  display->setCursor(62, 88);
  display->print(selected_item == 2 ? "> Camera" : "  Camera");
  display->setCursor(132, 88);
  display->print("Live");

  display->setCursor(62, 100);
  display->print(selected_item == 3 ? "> Wi-Fi" : "  Wi-Fi");
  display->setCursor(132, 100);
  display->print(wifi_label ? wifi_label : "OFF");

  display->setCursor(62, 112);
  display->print(selected_item == 4 ? "> BLE" : "  BLE");
  display->setCursor(132, 112);
  display->print(ble_label ? ble_label : "OFF");

  display->setCursor(62, 124);
  display->print(selected_item == 5 ? "> Reset" : "  Reset");

  display->setCursor(62, 136);
  display->print(selected_item == 6 ? "> Stats" : "  Stats");
  display->setCursor(132, 136);
  display->print("Done ");
  display->print(completed_focus_count);

  display->setCursor(62, 148);
  display->print(selected_item == 7 ? "> Save" : "  Save");

  display->setTextSize(1);
  display->setCursor(72, 170);
  display->print("Left switch");
  display->setCursor(70, 182);
  display->print("Right action");
  display->setCursor(106, 200);
  display->print(APP_VERSION);

  resetHomeStatusCaches();
}

void ui_render_tick() {
  if (remaining_seconds != last_rendered_seconds) {
    drawTimerText();
  }

  const int target_angle = progressTargetAngle();
  if (target_angle > last_progress_angle) {
    drawProgressArcSegment(last_progress_angle + 1, target_angle, color565(228, 244, 250));
    last_progress_angle = target_angle;
  }
}

void ui_render_reset_without_full_redraw() {
  eraseProgressArc();
  redrawProgressTrack();
  last_rendered_seconds = UINT32_MAX;
  drawTimerText();
  ui_draw_status_text();
}

void ui_draw_camera_strip(const uint16_t *pixels, uint16_t y, uint16_t height) {
  if (!pixels || y >= 240 || height == 0) {
    return;
  }
  if (y + height > 240) {
    height = 240 - y;
  }
  uint16_t *row_ptr = const_cast<uint16_t *>(pixels + static_cast<size_t>(y) * 240U);
  display->draw16bitBeRGBBitmap(0, static_cast<int16_t>(y), row_ptr, 240, static_cast<int16_t>(height));
}

void ui_draw_camera_mode_badge(bool fast_mode, uint16_t fps_x10) {
  const uint16_t bg = color565(12, 18, 28);
  const uint16_t border = fast_mode ? color565(244, 182, 84) : color565(38, 150, 178);
  const uint16_t fg = fast_mode ? color565(255, 224, 140) : color565(216, 244, 252);

  display->fillRoundRect(68, 20, 104, 18, 5, bg);
  display->drawRoundRect(68, 20, 104, 18, 5, border);

  char label[20] = {0};
  if (fps_x10 > 0) {
    snprintf(label, sizeof(label), "%s %u.%ufps",
             fast_mode ? "FAST" : "ECO ",
             static_cast<unsigned>(fps_x10 / 10),
             static_cast<unsigned>(fps_x10 % 10));
  } else {
    snprintf(label, sizeof(label), "%s --.-fps", fast_mode ? "FAST" : "ECO ");
  }

  display->setTextSize(1);
  display->setTextColor(fg);
  display->setCursor(78, 25);
  display->print(label);
}

void ui_draw_camera_overlay(bool frozen, uint32_t remaining_seconds, int32_t temp_deci_c) {
  const uint16_t bg = color565(12, 18, 28);
  const uint16_t border = frozen ? color565(244, 182, 84) : color565(38, 150, 178);
  const uint16_t dot = frozen ? color565(244, 182, 84) : color565(235, 64, 52);
  const uint16_t fg = color565(255, 255, 255);
  const uint16_t hint = color565(200, 215, 228);

  display->fillRoundRect(54, 188, 132, 28, 6, bg);
  display->drawRoundRect(54, 188, 132, 28, 6, border);
  display->fillCircle(64, 196, 3, dot);

  char header[24] = {0};
  if (frozen) {
    snprintf(header, sizeof(header), "SHOT %lus", static_cast<unsigned long>(remaining_seconds));
  } else if (temp_deci_c > -500) {
    snprintf(header, sizeof(header), "LIVE %lus %ldC",
             static_cast<unsigned long>(remaining_seconds),
             static_cast<long>((temp_deci_c + 5) / 10));
  } else {
    snprintf(header, sizeof(header), "LIVE %lus", static_cast<unsigned long>(remaining_seconds));
  }

  display->setTextSize(1);
  display->setTextColor(fg);
  display->setCursor(72, 192);
  display->print(header);

  display->setTextColor(hint);
  display->setCursor(66, 204);
  display->print(frozen ? "Tap:Live Hold:Exit" : "Tap:Shot Hold:Exit");
}

void ui_draw_camera_status(const char *title, const char *detail) {
  const uint16_t background = color565(5, 10, 18);
  const uint16_t outer = color565(16, 32, 52);
  const uint16_t accent = color565(38, 150, 178);
  const uint16_t face = color565(255, 242, 214);
  const uint16_t ink = color565(35, 38, 42);

  display->fillScreen(background);
  display->fillCircle(120, 120, 116, outer);
  display->fillCircle(120, 120, 86, accent);
  display->fillCircle(120, 120, 58, face);

  display->setTextColor(ink);
  display->setTextSize(2);
  display->setCursor(74, 96);
  display->print(title ? title : "Camera");

  display->setTextSize(1);
  display->setCursor(74, 126);
  display->print(detail ? detail : "");

  resetHomeStatusCaches();
}

