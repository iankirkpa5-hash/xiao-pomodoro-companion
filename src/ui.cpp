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
  last_progress_angle = -90;
  last_rendered_seconds = UINT32_MAX;
  last_microphone_label[0] = '\0';

  const int target_angle = progressTargetAngle();
  drawProgressArcSegment(-90, target_angle, color565(228, 244, 250));
  last_progress_angle = target_angle;

  drawTimerText();
  ui_draw_status_text();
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

  last_rendered_seconds = UINT32_MAX;
  last_progress_angle = -90;
  last_microphone_label[0] = '\0';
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

  last_rendered_seconds = UINT32_MAX;
  last_progress_angle = -90;
  last_microphone_label[0] = '\0';
}

void ui_draw_settings(
    uint32_t focus_minutes,
    uint32_t brightness_percent,
    uint32_t completed_focus_count,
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
  display->setCursor(92, 58);
  display->print("Settings");

  display->setCursor(62, 74);
  display->print(selected_item == 0 ? "> Focus" : "  Focus");
  display->setCursor(132, 74);
  display->print(focus_minutes);
  display->print(" min");

  display->setCursor(62, 90);
  display->print(selected_item == 1 ? "> Bright" : "  Bright");
  display->setCursor(132, 90);
  display->print(brightness_percent);
  display->print("%");

  display->setCursor(62, 106);
  display->print(selected_item == 2 ? "> Camera" : "  Camera");
  display->setCursor(132, 106);
  display->print("Live");

  display->setCursor(62, 122);
  display->print(selected_item == 3 ? "> Reset" : "  Reset");

  display->setCursor(62, 138);
  display->print(selected_item == 4 ? "> Stats" : "  Stats");
  display->setCursor(132, 138);
  display->print("Done ");
  display->print(completed_focus_count);

  display->setCursor(62, 154);
  display->print(selected_item == 5 ? "> Save" : "  Save");

  display->setTextSize(1);
  display->setCursor(72, 176);
  display->print("Left switch");
  display->setCursor(70, 188);
  display->print("Right action");
  display->setCursor(106, 204);
  display->print(APP_VERSION);

  last_rendered_seconds = UINT32_MAX;
  last_progress_angle = -90;
  last_microphone_label[0] = '\0';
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

  last_rendered_seconds = UINT32_MAX;
  last_progress_angle = -90;
  last_microphone_label[0] = '\0';
}

