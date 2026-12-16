#include "camera_capture.h"

#include <Arduino.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr uint32_t CAM_PROTOCOL_VERSION = 1;
constexpr uint32_t CAM_DEFAULT_WIDTH = 320;
constexpr uint32_t CAM_DEFAULT_HEIGHT = 240;
constexpr uint32_t CAM_MAX_FRAME_BYTES = 262144;  // 256 KiB bounded PSRAM cap (supports UXGA).
constexpr size_t CAM_CHUNK_BYTES = 64;
constexpr size_t CAM_STREAM_CHUNK_BYTES = 120;    // 120 raw bytes -> 160 Base64 chars (< 224 B TX).
constexpr uint32_t CAM_RETENTION_MS = 60000;
constexpr uint32_t CAM_SETTLE_DELAY_MS = 250;
constexpr int CAM_WARMUP_FRAMES = 2;              // Discard initial AEC/AWB settling frames.
constexpr uint32_t CAM_STREAM_MAX_INTERVAL_MS = 2000;
constexpr uint32_t CAM_STREAM_MAX_MS = 180000;       // 3-minute thermal safety cap.
constexpr uint32_t CAM_STREAM_WATCHDOG_MS = 10000;   // Auto-deinit if host stops pinging.
constexpr uint32_t CAM_DISPLAY_WIDTH = 240;
constexpr uint32_t CAM_DISPLAY_HEIGHT = 240;
constexpr size_t CAM_DISPLAY_BYTES = CAM_DISPLAY_WIDTH * CAM_DISPLAY_HEIGHT * 2;
constexpr uint32_t CAM_DISPLAY_LIVE_TIMEOUT_MS = 60000;    // 60s thermal safety cap on screen.
constexpr uint32_t CAM_DISPLAY_FROZEN_TIMEOUT_MS = 60000;  // 60s frozen preview auto-exit.
constexpr uint32_t CAM_WIFI_COOLDOWN_MS = 1500;            // Prevent rapid HTTP spam heating.

// Seeed Studio XIAO ESP32S3 Sense camera pin mapping (verified in v1.7-camera-test).
// Note: PWDN and RESET are not wired to ESP32S3 GPIOs; esp_camera_deinit() stops
// the driver and XCLK, which does not prove sensor rail power-off.
constexpr int CAMERA_PIN_PWDN = -1;
constexpr int CAMERA_PIN_RESET = -1;
constexpr int CAMERA_PIN_XCLK = 10;
constexpr int CAMERA_PIN_SIOD = 40;
constexpr int CAMERA_PIN_SIOC = 39;
constexpr int CAMERA_PIN_D9 = 48;
constexpr int CAMERA_PIN_D8 = 11;
constexpr int CAMERA_PIN_D7 = 12;
constexpr int CAMERA_PIN_D6 = 14;
constexpr int CAMERA_PIN_D5 = 16;
constexpr int CAMERA_PIN_D4 = 18;
constexpr int CAMERA_PIN_D3 = 17;
constexpr int CAMERA_PIN_D2 = 15;
constexpr int CAMERA_PIN_VSYNC = 38;
constexpr int CAMERA_PIN_HREF = 47;
constexpr int CAMERA_PIN_PCLK = 13;

enum class CameraState { Idle, Ready, Streaming, DisplayLive, DisplayFrozen, WifiStreaming };

struct CameraFrame {
  CameraState state = CameraState::Idle;
  uint32_t id = 0;
  uint32_t length = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
  uint32_t capture_ms = 0;
  uint32_t crc = 0;
};

struct CameraTuning {
  int8_t brightness = 0;  // -2..2
  int8_t contrast = 0;    // -2..2
  int8_t saturation = 0;  // -2..2
  int8_t ae_level = 0;    // -2..2
  uint8_t wb_mode = 0;    // 0..4 (Auto/Sunny/Cloudy/Office/Home)
  uint8_t hmirror = 0;    // 0..1
  uint8_t vflip = 0;      // 0..1
};

CameraFrame cam_frame;
CameraTuning cam_tuning;
uint8_t *cam_jpeg = nullptr;
uint32_t cam_last_activity_ms = 0;
bool cam_dump_active = false;
uint32_t cam_dump_offset = 0;

uint32_t cam_stream_started_ms = 0;
uint32_t cam_stream_last_ping_ms = 0;
uint32_t cam_stream_next_frame_ms = 0;
uint32_t cam_stream_interval_ms = 150;
uint32_t cam_stream_seq = 0;
uint32_t cam_stream_offset = 0;
bool cam_stream_hw_ready = false;

uint16_t *cam_display_buf = nullptr;
bool cam_display_hw_ready = false;
bool cam_display_fast_mode = false;
uint32_t cam_display_phase_started_ms = 0;
bool cam_wifi_ever_captured = false;
uint32_t cam_wifi_last_capture_ms = 0;
bool cam_wifi_stream_hw_ready = false;

char cam_command[64];
size_t cam_command_length = 0;
bool cam_discard_command = false;
uint32_t cam_last_rx_ms = 0;
char cam_reply[224];
size_t cam_reply_length = 0;
size_t cam_reply_offset = 0;

uint32_t camCrcUpdate(uint32_t crc, const uint8_t *data, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
  }
  return crc;
}

void camBase64Encode(const uint8_t *src, size_t len, char *dst) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t out = 0;
  for (size_t i = 0; i < len; i += 3) {
    const uint32_t a = src[i];
    const uint32_t b = i + 1 < len ? src[i + 1] : 0;
    const uint32_t c = i + 2 < len ? src[i + 2] : 0;
    const uint32_t triple = (a << 16) | (b << 8) | c;
    dst[out++] = kTable[(triple >> 18) & 0x3f];
    dst[out++] = kTable[(triple >> 12) & 0x3f];
    dst[out++] = (i + 1 < len) ? kTable[(triple >> 6) & 0x3f] : '=';
    dst[out++] = (i + 2 < len) ? kTable[triple & 0x3f] : '=';
  }
  dst[out] = 0;
}

int32_t camReadTempDeciC() {
  const float t = temperatureRead();
  if (!isfinite(t) || t < -60.0f || t > 160.0f) return -9990;
  return static_cast<int32_t>(lroundf(t * 10.0f));
}

void camRespond(const char *format, ...) {
  va_list args;
  va_start(args, format);
  const int length = vsnprintf(cam_reply, sizeof(cam_reply), format, args);
  va_end(args);
  cam_reply_length = length > 0 && static_cast<size_t>(length) < sizeof(cam_reply)
                         ? static_cast<size_t>(length) : 0;
  cam_reply_offset = 0;
}

bool camFlushReply() {
  if (!cam_reply_length) return false;
  const size_t remaining = cam_reply_length - cam_reply_offset;
  if (Serial.availableForWrite() >= static_cast<int>(remaining)) {
    cam_reply_offset += Serial.write(
        reinterpret_cast<const uint8_t *>(cam_reply) + cam_reply_offset, remaining);
    if (cam_reply_offset == cam_reply_length) cam_reply_length = cam_reply_offset = 0;
    return true;
  }
  return false;
}

bool camNumber(const char *text, uint32_t &value) {
  if (!text || !*text) return false;
  uint32_t result = 0;
  for (const char *p = text; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    const uint32_t digit = static_cast<uint32_t>(*p - '0');
    if (result > (UINT32_MAX - digit) / 10) return false;
    result = result * 10 + digit;
  }
  value = result;
  return true;
}

bool camSignedNumber(const char *text, int32_t &value) {
  if (!text || !*text) return false;
  bool negative = false;
  if (*text == '-') {
    negative = true;
    ++text;
  }
  uint32_t mag = 0;
  if (!camNumber(text, mag) || mag > 1000) return false;
  value = negative ? -static_cast<int32_t>(mag) : static_cast<int32_t>(mag);
  return true;
}

void camApplyTuning() {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return;
  if (s->set_brightness) s->set_brightness(s, cam_tuning.brightness);
  if (s->set_contrast) s->set_contrast(s, cam_tuning.contrast);
  if (s->set_saturation) s->set_saturation(s, cam_tuning.saturation);
  if (s->set_ae_level) s->set_ae_level(s, cam_tuning.ae_level);
  if (s->set_wb_mode) s->set_wb_mode(s, cam_tuning.wb_mode);
  if (s->set_hmirror) s->set_hmirror(s, cam_tuning.hmirror);
  if (s->set_vflip) s->set_vflip(s, cam_tuning.vflip);
}

void camTuningReply() {
  camRespond("CAM TUNING %d %d %d %d %u %u %u\n",
             static_cast<int>(cam_tuning.brightness),
             static_cast<int>(cam_tuning.contrast),
             static_cast<int>(cam_tuning.saturation),
             static_cast<int>(cam_tuning.ae_level),
             static_cast<unsigned>(cam_tuning.wb_mode),
             static_cast<unsigned>(cam_tuning.hmirror),
             static_cast<unsigned>(cam_tuning.vflip));
}

bool camParseSize(const char *text, framesize_t &size_out, int &quality_out) {
  if (!text || strcmp(text, "QVGA") == 0) {
    size_out = FRAMESIZE_QVGA;
    quality_out = 12;
    return true;
  }
  if (strcmp(text, "VGA") == 0) {
    size_out = FRAMESIZE_VGA;
    quality_out = 10;
    return true;
  }
  if (strcmp(text, "SVGA") == 0) {
    size_out = FRAMESIZE_SVGA;
    quality_out = 10;
    return true;
  }
  if (strcmp(text, "UXGA") == 0) {
    size_out = FRAMESIZE_UXGA;
    quality_out = 12;
    return true;
  }
  return false;
}

camera_config_t camConfig(framesize_t frame_size = FRAMESIZE_QVGA,
                          int jpeg_quality = 12,
                          int xclk_freq_hz = 10000000,
                          size_t fb_count = 1,
                          camera_grab_mode_t grab_mode = CAMERA_GRAB_WHEN_EMPTY,
                          pixformat_t pixel_format = PIXFORMAT_JPEG) {
  camera_config_t config{};
  // Use LEDC channel/timer 1 so LCD backlight PWM on channel 0 is untouched.
  config.ledc_channel = LEDC_CHANNEL_1;
  config.ledc_timer = LEDC_TIMER_1;
  config.pin_d0 = CAMERA_PIN_D2;
  config.pin_d1 = CAMERA_PIN_D3;
  config.pin_d2 = CAMERA_PIN_D4;
  config.pin_d3 = CAMERA_PIN_D5;
  config.pin_d4 = CAMERA_PIN_D6;
  config.pin_d5 = CAMERA_PIN_D7;
  config.pin_d6 = CAMERA_PIN_D8;
  config.pin_d7 = CAMERA_PIN_D9;
  config.pin_xclk = CAMERA_PIN_XCLK;
  config.pin_pclk = CAMERA_PIN_PCLK;
  config.pin_vsync = CAMERA_PIN_VSYNC;
  config.pin_href = CAMERA_PIN_HREF;
  config.pin_sccb_sda = CAMERA_PIN_SIOD;
  config.pin_sccb_scl = CAMERA_PIN_SIOC;
  config.pin_pwdn = CAMERA_PIN_PWDN;
  config.pin_reset = CAMERA_PIN_RESET;
  config.xclk_freq_hz = xclk_freq_hz;
  config.pixel_format = pixel_format;
  config.frame_size = frame_size;
  config.jpeg_quality = jpeg_quality;
  config.fb_count = fb_count;
  config.grab_mode = grab_mode;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  return config;
}

void camApplyDisplayQuality() {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return;
  if (s->set_bpc) s->set_bpc(s, 1);
  if (s->set_wpc) s->set_wpc(s, 1);
  if (s->set_raw_gma) s->set_raw_gma(s, 1);
  if (s->set_lenc) s->set_lenc(s, 1);
  if (s->set_dcw) s->set_dcw(s, 1);
}

bool camDisplayInitHardware(bool fast_mode) {
  camera_config_t config =
      fast_mode
          ? camConfig(FRAMESIZE_240X240, 12, 20000000, 2, CAMERA_GRAB_LATEST, PIXFORMAT_RGB565)
          : camConfig(FRAMESIZE_240X240, 12, 10000000, 2, CAMERA_GRAB_LATEST, PIXFORMAT_RGB565);
  if (esp_camera_init(&config) != ESP_OK) {
    return false;
  }
  camApplyDisplayQuality();
  camApplyTuning();
  for (int i = 0; i < CAM_WARMUP_FRAMES; ++i) {
    camera_fb_t *warm = esp_camera_fb_get();
    if (warm) esp_camera_fb_return(warm);
  }
  cam_display_hw_ready = true;
  cam_display_fast_mode = fast_mode;
  return true;
}

void camReleaseCapture() {
  uint8_t *old = cam_jpeg;
  cam_jpeg = nullptr;
  cam_frame = CameraFrame{};
  cam_dump_active = false;
  cam_dump_offset = 0;
  cam_stream_offset = 0;
  cam_stream_seq = 0;
  heap_caps_free(old);
  if (cam_stream_hw_ready) {
    esp_camera_deinit();
    cam_stream_hw_ready = false;
  }
}

void camStatusReply(const CameraFrame &f) {
  camRespond("CAM STATE %lu READY %lu %lu %lu %lu %lu %08lx\n",
             static_cast<unsigned long>(f.id),
             static_cast<unsigned long>(f.length),
             static_cast<unsigned long>(f.width),
             static_cast<unsigned long>(f.height),
             static_cast<unsigned long>(f.format),
             static_cast<unsigned long>(f.capture_ms),
             static_cast<unsigned long>(f.crc));
}

const char *camCaptureSingleFrame(uint32_t id, framesize_t frame_size, int jpeg_quality) {
  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) == 0) {
    return "NO_PSRAM";
  }

  const uint32_t started_ms = millis();
  camera_config_t config = camConfig(frame_size, jpeg_quality);
  if (esp_camera_init(&config) != ESP_OK) {
    return "INIT_FAILED";
  }
  camApplyTuning();

  delay(CAM_SETTLE_DELAY_MS);
  // Discard a couple of initial frames so OV2640 AEC/AWB stabilizes.
  for (int i = 0; i < CAM_WARMUP_FRAMES; ++i) {
    camera_fb_t *warm = esp_camera_fb_get();
    if (warm) esp_camera_fb_return(warm);
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    esp_camera_deinit();
    return "CAPTURE_FAILED";
  }

  if (!fb->buf || fb->len < 4 || fb->width == 0 || fb->height == 0 ||
      fb->format != PIXFORMAT_JPEG || fb->buf[0] != 0xff || fb->buf[1] != 0xd8) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    return "BAD_FRAME";
  }

  if (fb->len > CAM_MAX_FRAME_BYTES) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    return "FRAME_TOO_LARGE";
  }

  uint8_t *allocated = static_cast<uint8_t *>(
      heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!allocated) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    return "NO_PSRAM";
  }

  memcpy(allocated, fb->buf, fb->len);
  const uint32_t length = static_cast<uint32_t>(fb->len);
  const uint32_t width = static_cast<uint32_t>(fb->width);
  const uint32_t height = static_cast<uint32_t>(fb->height);
  const uint32_t format = static_cast<uint32_t>(fb->format);

  esp_camera_fb_return(fb);
  esp_camera_deinit();

  const uint32_t elapsed_ms = static_cast<uint32_t>(millis()) - started_ms;
  const uint32_t crc = ~camCrcUpdate(0xffffffffU, allocated, length);

  cam_jpeg = allocated;
  cam_frame.state = CameraState::Ready;
  cam_frame.id = id;
  cam_frame.length = length;
  cam_frame.width = width;
  cam_frame.height = height;
  cam_frame.format = format;
  cam_frame.capture_ms = elapsed_ms;
  cam_frame.crc = crc;
  cam_dump_active = false;
  cam_dump_offset = 0;
  cam_last_activity_ms = millis();
  return nullptr;
}

void camHandleStreamCommand(const char *action, const char *id_text,
                            const char *param_text, const char *mode_text, bool pcm_busy) {
  uint32_t id = 0;
  if (!action || !camNumber(id_text, id) || !id) {
    camRespond("CAM ERROR 0 BAD_COMMAND\n");
    return;
  }

  if (strcmp(action, "START") == 0) {
    uint32_t interval_ms = 150;
    bool fast_mode = false;
    if (param_text) {
      if (!camNumber(param_text, interval_ms) ||
          interval_ms > CAM_STREAM_MAX_INTERVAL_MS) {
        camRespond("CAM ERROR %lu BAD_INTERVAL\n", static_cast<unsigned long>(id));
        return;
      }
    }
    if (mode_text) {
      if (strcmp(mode_text, "FAST") == 0) {
        fast_mode = true;
      } else {
        camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
        return;
      }
    }
    if (cam_frame.state == CameraState::Streaming && cam_frame.id == id) {
      cam_stream_last_ping_ms = millis();
      camRespond("CAM STREAMING %lu %lu %lu %ld\n",
                 static_cast<unsigned long>(id),
                 static_cast<unsigned long>(cam_stream_interval_ms),
                 static_cast<unsigned long>(CAM_STREAM_MAX_MS),
                 static_cast<long>(camReadTempDeciC()));
      return;
    }
    if (cam_frame.state != CameraState::Idle || pcm_busy) {
      camRespond("CAM ERROR %lu BUSY\n", static_cast<unsigned long>(id));
      return;
    }
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) == 0) {
      camRespond("CAM ERROR %lu NO_PSRAM\n", static_cast<unsigned long>(id));
      return;
    }
    camera_config_t config = fast_mode
                                 ? camConfig(FRAMESIZE_QVGA, 18, 20000000, 2, CAMERA_GRAB_LATEST)
                                 : camConfig(FRAMESIZE_QVGA, 18, 10000000, 1, CAMERA_GRAB_WHEN_EMPTY);
    if (esp_camera_init(&config) != ESP_OK) {
      camRespond("CAM ERROR %lu INIT_FAILED\n", static_cast<unsigned long>(id));
      return;
    }
    camApplyTuning();
    const uint32_t now = millis();
    cam_stream_hw_ready = true;
    cam_frame = CameraFrame{};
    cam_frame.state = CameraState::Streaming;
    cam_frame.id = id;
    cam_stream_started_ms = now;
    cam_stream_last_ping_ms = now;
    cam_stream_next_frame_ms = now + CAM_SETTLE_DELAY_MS;
    cam_stream_interval_ms = interval_ms;
    cam_stream_seq = 0;
    cam_stream_offset = 0;
    camRespond("CAM STREAMING %lu %lu %lu %ld\n",
               static_cast<unsigned long>(id),
               static_cast<unsigned long>(cam_stream_interval_ms),
               static_cast<unsigned long>(CAM_STREAM_MAX_MS),
               static_cast<long>(camReadTempDeciC()));
    return;
  }

  if (param_text || mode_text) {
    camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
    return;
  }

  if (strcmp(action, "PING") == 0) {
    if (cam_frame.state != CameraState::Streaming || cam_frame.id != id) {
      camRespond("CAM ERROR %lu NO_STREAM\n", static_cast<unsigned long>(id));
      return;
    }
    const uint32_t now = millis();
    cam_stream_last_ping_ms = now;
    const uint32_t elapsed = now - cam_stream_started_ms;
    const uint32_t remaining = elapsed < CAM_STREAM_MAX_MS ? CAM_STREAM_MAX_MS - elapsed : 0;
    camRespond("CAM PONG %lu %lu %ld\n",
               static_cast<unsigned long>(id),
               static_cast<unsigned long>(remaining),
               static_cast<long>(camReadTempDeciC()));
    return;
  }

  if (strcmp(action, "STOP") == 0) {
    if (cam_frame.state == CameraState::Idle) {
      camRespond("CAM STOPPED %lu IDLE\n", static_cast<unsigned long>(id));
      return;
    }
    if (cam_frame.state != CameraState::Streaming || cam_frame.id != id) {
      camRespond("CAM ERROR %lu NO_STREAM\n", static_cast<unsigned long>(id));
      return;
    }
    camReleaseCapture();
    camRespond("CAM STOPPED %lu HOST\n", static_cast<unsigned long>(id));
    return;
  }

  camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
}

void camStepDump() {
  if (!cam_dump_active || cam_frame.state != CameraState::Ready || !cam_jpeg) {
    cam_dump_active = false;
    return;
  }
  if (Serial.available()) {
    return;
  }
  cam_last_activity_ms = millis();
  if (cam_dump_offset < cam_frame.length) {
    const size_t chunk = cam_frame.length - cam_dump_offset < CAM_STREAM_CHUNK_BYTES
                             ? static_cast<size_t>(cam_frame.length - cam_dump_offset)
                             : CAM_STREAM_CHUNK_BYTES;
    char b64[((CAM_STREAM_CHUNK_BYTES + 2) / 3) * 4 + 1];
    camBase64Encode(cam_jpeg + cam_dump_offset, chunk, b64);
    cam_dump_offset += static_cast<uint32_t>(chunk);
    camRespond("CAM FDATA %lu 0 %s\n", static_cast<unsigned long>(cam_frame.id), b64);
    camFlushReply();
    return;
  }
  cam_dump_active = false;
  cam_dump_offset = 0;
  camRespond("CAM FEND %lu 0\n", static_cast<unsigned long>(cam_frame.id));
  camFlushReply();
}

void camStepStream(uint32_t now) {
  const uint32_t id = cam_frame.id;
  if (now - cam_stream_started_ms >= CAM_STREAM_MAX_MS) {
    camReleaseCapture();
    camRespond("CAM STOPPED %lu MAX_TIME\n", static_cast<unsigned long>(id));
    return;
  }
  if (now - cam_stream_last_ping_ms >= CAM_STREAM_WATCHDOG_MS) {
    camReleaseCapture();
    camRespond("CAM STOPPED %lu WATCHDOG\n", static_cast<unsigned long>(id));
    return;
  }
  // Yield to incoming serial commands (e.g. STOP / PING) before queueing more stream TX.
  if (Serial.available()) {
    return;
  }

  if (cam_jpeg) {
    if (cam_stream_offset < cam_frame.length) {
      const size_t chunk = cam_frame.length - cam_stream_offset < CAM_STREAM_CHUNK_BYTES
                               ? static_cast<size_t>(cam_frame.length - cam_stream_offset)
                               : CAM_STREAM_CHUNK_BYTES;
      char b64[((CAM_STREAM_CHUNK_BYTES + 2) / 3) * 4 + 1];
      camBase64Encode(cam_jpeg + cam_stream_offset, chunk, b64);
      cam_stream_offset += static_cast<uint32_t>(chunk);
      camRespond("CAM FDATA %lu %lu %s\n",
                 static_cast<unsigned long>(id),
                 static_cast<unsigned long>(cam_stream_seq),
                 b64);
      camFlushReply();
      return;
    }
    uint8_t *old = cam_jpeg;
    cam_jpeg = nullptr;
    heap_caps_free(old);
    cam_stream_offset = 0;
    cam_stream_next_frame_ms = now + cam_stream_interval_ms;
    camRespond("CAM FEND %lu %lu\n",
               static_cast<unsigned long>(id),
               static_cast<unsigned long>(cam_stream_seq));
    camFlushReply();
    return;
  }

  if (static_cast<int32_t>(now - cam_stream_next_frame_ms) < 0) {
    return;
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    cam_stream_next_frame_ms = now + cam_stream_interval_ms;
    return;
  }
  if (!fb->buf || fb->len < 4 || fb->len > CAM_MAX_FRAME_BYTES ||
      fb->width == 0 || fb->height == 0 || fb->format != PIXFORMAT_JPEG ||
      fb->buf[0] != 0xff || fb->buf[1] != 0xd8) {
    esp_camera_fb_return(fb);
    cam_stream_next_frame_ms = now + cam_stream_interval_ms;
    return;
  }

  uint8_t *allocated = static_cast<uint8_t *>(
      heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!allocated) {
    esp_camera_fb_return(fb);
    cam_stream_next_frame_ms = now + cam_stream_interval_ms;
    return;
  }

  memcpy(allocated, fb->buf, fb->len);
  cam_frame.length = static_cast<uint32_t>(fb->len);
  cam_frame.width = static_cast<uint32_t>(fb->width);
  cam_frame.height = static_cast<uint32_t>(fb->height);
  cam_frame.format = static_cast<uint32_t>(fb->format);
  esp_camera_fb_return(fb);

  cam_jpeg = allocated;
  cam_stream_offset = 0;
  cam_stream_seq++;
  cam_frame.crc = ~camCrcUpdate(0xffffffffU, cam_jpeg, cam_frame.length);
  camRespond("CAM FRAME %lu %lu %lu %lu %lu %08lx %ld\n",
             static_cast<unsigned long>(id),
             static_cast<unsigned long>(cam_stream_seq),
             static_cast<unsigned long>(cam_frame.length),
             static_cast<unsigned long>(cam_frame.width),
             static_cast<unsigned long>(cam_frame.height),
             static_cast<unsigned long>(cam_frame.crc),
             static_cast<long>(camReadTempDeciC()));
  camFlushReply();
}

void camHandleTuneCommand(const char *action, const char *key, const char *val_text) {
  if (!action) {
    camRespond("CAM ERROR 0 BAD_COMMAND\n");
    return;
  }
  if (strcmp(action, "GET") == 0 && !key && !val_text) {
    camTuningReply();
    return;
  }
  if (strcmp(action, "RESET") == 0 && !key && !val_text) {
    cam_tuning = CameraTuning{};
    if (cam_stream_hw_ready || cam_display_hw_ready) camApplyTuning();
    camTuningReply();
    return;
  }
  if (strcmp(action, "SET") == 0 && key && val_text) {
    int32_t v = 0;
    if (!camSignedNumber(val_text, v)) {
      camRespond("CAM ERROR 0 BAD_VALUE\n");
      return;
    }
    if (strcmp(key, "BRIGHTNESS") == 0 && v >= -2 && v <= 2) {
      cam_tuning.brightness = static_cast<int8_t>(v);
    } else if (strcmp(key, "CONTRAST") == 0 && v >= -2 && v <= 2) {
      cam_tuning.contrast = static_cast<int8_t>(v);
    } else if (strcmp(key, "SATURATION") == 0 && v >= -2 && v <= 2) {
      cam_tuning.saturation = static_cast<int8_t>(v);
    } else if (strcmp(key, "AE") == 0 && v >= -2 && v <= 2) {
      cam_tuning.ae_level = static_cast<int8_t>(v);
    } else if (strcmp(key, "WB") == 0 && v >= 0 && v <= 4) {
      cam_tuning.wb_mode = static_cast<uint8_t>(v);
    } else if (strcmp(key, "HMIRROR") == 0 && v >= 0 && v <= 1) {
      cam_tuning.hmirror = static_cast<uint8_t>(v);
    } else if (strcmp(key, "VFLIP") == 0 && v >= 0 && v <= 1) {
      cam_tuning.vflip = static_cast<uint8_t>(v);
    } else {
      camRespond("CAM ERROR 0 BAD_VALUE\n");
      return;
    }
    if (cam_stream_hw_ready || cam_display_hw_ready) camApplyTuning();
    camTuningReply();
    return;
  }
  camRespond("CAM ERROR 0 BAD_COMMAND\n");
}

void camHandleCommand(bool pcm_busy) {
  char *save = nullptr;
  const char *prefix = strtok_r(cam_command, " ", &save);
  if (!prefix || strcmp(prefix, "CAM") != 0) return;

  const char *verb = strtok_r(nullptr, " ", &save);
  const char *first = strtok_r(nullptr, " ", &save);
  const char *second = strtok_r(nullptr, " ", &save);
  const char *third = strtok_r(nullptr, " ", &save);
  const char *fourth = strtok_r(nullptr, " ", &save);
  const char *extra = strtok_r(nullptr, " ", &save);

  if (verb && strcmp(verb, "INFO") == 0 && !first) {
    camRespond("CAM INFO %lu %lu %lu JPEG %lu %lu %lu\n",
               static_cast<unsigned long>(CAM_PROTOCOL_VERSION),
               static_cast<unsigned long>(CAM_DEFAULT_WIDTH),
               static_cast<unsigned long>(CAM_DEFAULT_HEIGHT),
               static_cast<unsigned long>(CAM_MAX_FRAME_BYTES),
               static_cast<unsigned long>(CAM_CHUNK_BYTES),
               static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return;
  }

  if (verb && strcmp(verb, "STREAM") == 0) {
    if (extra) {
      camRespond("CAM ERROR 0 BAD_COMMAND\n");
      return;
    }
    camHandleStreamCommand(first, second, third, fourth, pcm_busy);
    return;
  }

  if (verb && strcmp(verb, "TUNE") == 0) {
    if (fourth || extra) {
      camRespond("CAM ERROR 0 BAD_COMMAND\n");
      return;
    }
    camHandleTuneCommand(first, second, third);
    return;
  }

  uint32_t id = 0;
  uint32_t value = 0;
  if (!verb || !camNumber(first, id) || !id || third || fourth || extra) {
    camRespond("CAM ERROR 0 BAD_COMMAND\n");
    return;
  }

  if (strcmp(verb, "CAPTURE") == 0) {
    framesize_t frame_size = FRAMESIZE_QVGA;
    int jpeg_quality = 12;
    if (!camParseSize(second, frame_size, jpeg_quality)) {
      camRespond("CAM ERROR %lu BAD_SIZE\n", static_cast<unsigned long>(id));
      return;
    }
    if (cam_frame.state != CameraState::Idle) {
      if (cam_frame.state == CameraState::Ready && cam_frame.id == id) {
        // Retrying a lost CAPTURE reply must not re-initialize the camera.
        cam_last_activity_ms = millis();
        camStatusReply(cam_frame);
      } else {
        camRespond("CAM ERROR %lu BUSY\n", static_cast<unsigned long>(id));
      }
      return;
    }
    if (pcm_busy) {
      camRespond("CAM ERROR %lu BUSY\n", static_cast<unsigned long>(id));
      return;
    }
    const char *error = camCaptureSingleFrame(id, frame_size, jpeg_quality);
    if (error) {
      camRespond("CAM ERROR %lu %s\n", static_cast<unsigned long>(id), error);
      return;
    }
    camStatusReply(cam_frame);
    return;
  }

  if (strcmp(verb, "RELEASE") == 0) {
    if (second) {
      camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
      return;
    }
    if (cam_frame.state == CameraState::Idle) {
      // Idempotent so a host can safely retry a lost acknowledgement.
      camRespond("CAM RELEASED %lu\n", static_cast<unsigned long>(id));
      return;
    }
    if (cam_frame.state != CameraState::Ready || cam_frame.id != id) {
      camRespond("CAM ERROR %lu NO_CAPTURE\n", static_cast<unsigned long>(id));
      return;
    }
    camReleaseCapture();
    camRespond("CAM RELEASED %lu\n", static_cast<unsigned long>(id));
    return;
  }

  if (cam_frame.state != CameraState::Ready || cam_frame.id != id) {
    if ((strcmp(verb, "STATUS") == 0 && !second) ||
        (strcmp(verb, "DUMP") == 0 && !second) ||
        strcmp(verb, "READ") == 0) {
      camRespond("CAM ERROR %lu NO_CAPTURE\n", static_cast<unsigned long>(id));
    } else {
      camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
    }
    return;
  }

  cam_last_activity_ms = millis();
  if (strcmp(verb, "STATUS") == 0 && !second) {
    camStatusReply(cam_frame);
  } else if (strcmp(verb, "DUMP") == 0 && !second) {
    cam_dump_active = true;
    cam_dump_offset = 0;
    camRespond("CAM FRAME %lu 0 %lu %lu %lu %08lx %ld\n",
               static_cast<unsigned long>(cam_frame.id),
               static_cast<unsigned long>(cam_frame.length),
               static_cast<unsigned long>(cam_frame.width),
               static_cast<unsigned long>(cam_frame.height),
               static_cast<unsigned long>(cam_frame.crc),
               static_cast<long>(camReadTempDeciC()));
  } else if (strcmp(verb, "READ") == 0) {
    if (!camNumber(second, value) || value >= cam_frame.length || value % CAM_CHUNK_BYTES != 0) {
      camRespond("CAM ERROR %lu BAD_OFFSET\n", static_cast<unsigned long>(id));
      return;
    }
    const size_t count = cam_frame.length - value < CAM_CHUNK_BYTES
                             ? static_cast<size_t>(cam_frame.length - value)
                             : CAM_CHUNK_BYTES;
    const uint8_t *data = cam_jpeg + value;
    char hex[CAM_CHUNK_BYTES * 2 + 1];
    constexpr char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < count; ++i) {
      hex[2 * i] = digits[data[i] >> 4];
      hex[2 * i + 1] = digits[data[i] & 15];
    }
    hex[2 * count] = 0;
    camRespond("CAM DATA %lu %lu %s %08lx\n",
               static_cast<unsigned long>(id),
               static_cast<unsigned long>(value),
               hex,
               static_cast<unsigned long>(~camCrcUpdate(0xffffffffU, data, count)));
  } else {
    camRespond("CAM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
  }
}
}  // namespace

void camera_capture_poll() {
  const uint32_t now = millis();
  if (cam_frame.state == CameraState::Ready && now - cam_last_activity_ms > CAM_RETENTION_MS) {
    camReleaseCapture();
  }

  if (cam_reply_length) {
    camFlushReply();
    return;
  }

  if (cam_frame.state == CameraState::Ready && cam_dump_active) {
    camStepDump();
    return;
  }

  if (cam_frame.state == CameraState::Streaming) {
    camStepStream(now);
  }
}

bool camera_capture_has_pending_reply() {
  return cam_reply_length != 0;
}

bool camera_capture_is_active() {
  return cam_frame.state != CameraState::Idle;
}

bool camera_capture_handle_command(const char *line, bool pcm_busy) {
  if (!line || strncmp(line, "CAM", 3) != 0 || (line[3] != '\0' && line[3] != ' ')) {
    return false;
  }
  const size_t len = strlen(line);
  if (len >= sizeof(cam_command)) {
    camRespond("CAM ERROR 0 BAD_COMMAND\n");
    return true;
  }
  memcpy(cam_command, line, len + 1);
  camHandleCommand(pcm_busy);
  return true;
}

void camera_capture_reject_command() {
  camRespond("CAM ERROR 0 BAD_COMMAND\n");
}

void camera_capture_service(bool pcm_busy) {
  camera_capture_poll();
  if (cam_reply_length) return;

  const uint32_t now = millis();
  if (cam_command_length && now - cam_last_rx_ms > 1000) {
    cam_command_length = 0;
    cam_discard_command = true;
  }
  for (size_t budget = 0; budget < 32 && Serial.available(); ++budget) {
    const int c = Serial.read();
    cam_last_rx_ms = now;
    if (c == '\n') {
      if (cam_discard_command) camera_capture_reject_command();
      else {
        cam_command[cam_command_length] = 0;
        camHandleCommand(pcm_busy);
      }
      cam_command_length = 0;
      cam_discard_command = false;
      return;
    }
    if (c == '\r') continue;
    if (c < 32 || c > 126 || cam_command_length + 1 >= sizeof(cam_command)) {
      cam_discard_command = true;
    }
    if (!cam_discard_command) cam_command[cam_command_length++] = static_cast<char>(c);
  }
}

const char *camera_display_start(bool pcm_busy, bool fast_mode) {
  if (cam_frame.state != CameraState::Idle || pcm_busy) {
    return "BUSY";
  }
  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < CAM_DISPLAY_BYTES) {
    return "NO_PSRAM";
  }

  uint16_t *allocated = static_cast<uint16_t *>(
      heap_caps_malloc(CAM_DISPLAY_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!allocated) {
    return "NO_PSRAM";
  }

  if (!camDisplayInitHardware(fast_mode)) {
    heap_caps_free(allocated);
    return "INIT_FAILED";
  }

  cam_display_buf = allocated;
  cam_frame = CameraFrame{};
  cam_frame.state = CameraState::DisplayLive;
  cam_display_phase_started_ms = millis();
  return nullptr;
}

void camCopyTransposed240(uint16_t *dst, const uint16_t *src) {
  // Rear Sense OV2640 sensor X/Y axes are swapped relative to the front Round Display
  // (USB-C at 3 o'clock). Transposing restores upright, unmirrored viewfinder framing.
  constexpr uint32_t TILE = 16;
  for (uint32_t ty = 0; ty < CAM_DISPLAY_HEIGHT; ty += TILE) {
    for (uint32_t tx = 0; tx < CAM_DISPLAY_WIDTH; tx += TILE) {
      for (uint32_t y = ty; y < ty + TILE; ++y) {
        const uint32_t dst_row = y * CAM_DISPLAY_WIDTH;
        for (uint32_t x = tx; x < tx + TILE; ++x) {
          dst[dst_row + x] = src[x * CAM_DISPLAY_WIDTH + y];
        }
      }
    }
  }
}

bool camera_display_grab_frame() {
  if (cam_frame.state != CameraState::DisplayLive || !cam_display_hw_ready || !cam_display_buf) {
    return false;
  }
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    return false;
  }
  const bool valid = fb->buf && fb->format == PIXFORMAT_RGB565 &&
                     fb->width == CAM_DISPLAY_WIDTH && fb->height == CAM_DISPLAY_HEIGHT &&
                     fb->len >= CAM_DISPLAY_BYTES;
  if (valid) {
    camCopyTransposed240(cam_display_buf, reinterpret_cast<const uint16_t *>(fb->buf));
  }
  esp_camera_fb_return(fb);
  return valid;
}

bool camera_display_freeze() {
  if (cam_frame.state != CameraState::DisplayLive) {
    return false;
  }
  if (cam_display_hw_ready) {
    esp_camera_deinit();
    cam_display_hw_ready = false;
  }
  cam_frame.state = CameraState::DisplayFrozen;
  cam_display_phase_started_ms = millis();
  return true;
}

const char *camera_display_resume(bool pcm_busy) {
  if (cam_frame.state != CameraState::DisplayFrozen || !cam_display_buf) {
    return "NOT_FROZEN";
  }
  if (pcm_busy) {
    return "BUSY";
  }
  if (!camDisplayInitHardware(cam_display_fast_mode)) {
    camera_display_stop();
    return "INIT_FAILED";
  }
  cam_frame.state = CameraState::DisplayLive;
  cam_display_phase_started_ms = millis();
  return nullptr;
}

const char *camera_display_set_fast(bool fast_mode, bool pcm_busy) {
  if (cam_frame.state != CameraState::DisplayLive || !cam_display_buf) {
    return "NOT_LIVE";
  }
  if (fast_mode == cam_display_fast_mode) {
    return nullptr;
  }
  if (pcm_busy) {
    return "BUSY";
  }
  if (cam_display_hw_ready) {
    esp_camera_deinit();
    cam_display_hw_ready = false;
  }
  if (!camDisplayInitHardware(fast_mode)) {
    camera_display_stop();
    return "INIT_FAILED";
  }
  cam_display_phase_started_ms = millis();
  return nullptr;
}

bool camera_display_is_fast() {
  return cam_display_fast_mode;
}

void camera_display_stop() {
  if (cam_display_hw_ready) {
    esp_camera_deinit();
    cam_display_hw_ready = false;
  }
  cam_display_fast_mode = false;
  if (cam_display_buf) {
    uint16_t *old = cam_display_buf;
    cam_display_buf = nullptr;
    heap_caps_free(old);
  }
  if (cam_frame.state == CameraState::DisplayLive ||
      cam_frame.state == CameraState::DisplayFrozen) {
    cam_frame = CameraFrame{};
  }
}

CameraDisplayState camera_display_state() {
  if (cam_frame.state == CameraState::DisplayLive) return CameraDisplayState::Live;
  if (cam_frame.state == CameraState::DisplayFrozen) return CameraDisplayState::Frozen;
  return CameraDisplayState::Off;
}

bool camera_display_check_timeout(uint32_t now) {
  const int32_t elapsed = static_cast<int32_t>(now - cam_display_phase_started_ms);
  if (elapsed < 0) {
    return false;
  }
  if (cam_frame.state == CameraState::DisplayLive) {
    if (static_cast<uint32_t>(elapsed) >= CAM_DISPLAY_LIVE_TIMEOUT_MS) {
      camera_display_stop();
      return true;
    }
  } else if (cam_frame.state == CameraState::DisplayFrozen) {
    if (static_cast<uint32_t>(elapsed) >= CAM_DISPLAY_FROZEN_TIMEOUT_MS) {
      camera_display_stop();
      return true;
    }
  }
  return false;
}

uint32_t camera_display_remaining_seconds(uint32_t now) {
  uint32_t limit = 0;
  if (cam_frame.state == CameraState::DisplayLive) {
    limit = CAM_DISPLAY_LIVE_TIMEOUT_MS;
  } else if (cam_frame.state == CameraState::DisplayFrozen) {
    limit = CAM_DISPLAY_FROZEN_TIMEOUT_MS;
  } else {
    return 0;
  }
  const int32_t elapsed = static_cast<int32_t>(now - cam_display_phase_started_ms);
  if (elapsed <= 0) return (limit + 999U) / 1000U;
  if (static_cast<uint32_t>(elapsed) >= limit) return 0;
  return (limit - static_cast<uint32_t>(elapsed) + 999U) / 1000U;
}

const uint16_t *camera_display_pixels() {
  return cam_display_buf;
}

int32_t camera_display_temp_deci_c() {
  return camReadTempDeciC();
}

CameraSnapshotResult camera_capture_wifi_snapshot(const char *size_name, bool pcm_busy) {
  CameraSnapshotResult out{};
  if (pcm_busy || cam_frame.state != CameraState::Idle) {
    out.error = "BUSY";
    return out;
  }

  const uint32_t now = millis();
  if (cam_wifi_ever_captured &&
      static_cast<uint32_t>(now - cam_wifi_last_capture_ms) < CAM_WIFI_COOLDOWN_MS) {
    out.error = "COOLDOWN";
    return out;
  }

  framesize_t frame_size = FRAMESIZE_VGA;
  int jpeg_quality = 10;
  const char *effective_size = (size_name && size_name[0] != '\0') ? size_name : "VGA";
  if (!camParseSize(effective_size, frame_size, jpeg_quality)) {
    out.error = "BAD_SIZE";
    return out;
  }

  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) == 0) {
    out.error = "NO_PSRAM";
    return out;
  }

  const uint32_t started_ms = millis();
  camera_config_t config = camConfig(frame_size, jpeg_quality);
  if (esp_camera_init(&config) != ESP_OK) {
    out.error = "CAM_UNAVAILABLE";
    return out;
  }
  camApplyDisplayQuality();
  camApplyTuning();

  delay(CAM_SETTLE_DELAY_MS);
  for (int i = 0; i < CAM_WARMUP_FRAMES; ++i) {
    camera_fb_t *warm = esp_camera_fb_get();
    if (warm) esp_camera_fb_return(warm);
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    esp_camera_deinit();
    out.error = "CAPTURE_ERR";
    return out;
  }

  if (!fb->buf || fb->len < 4 || fb->width == 0 || fb->height == 0 ||
      fb->format != PIXFORMAT_JPEG || fb->buf[0] != 0xff || fb->buf[1] != 0xd8) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    out.error = "BAD_FRAME";
    return out;
  }

  if (fb->len > CAM_MAX_FRAME_BYTES) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    out.error = "FRAME_TOO_LARGE";
    return out;
  }

  uint8_t *copy = static_cast<uint8_t *>(
      heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!copy) {
    esp_camera_fb_return(fb);
    esp_camera_deinit();
    out.error = "OUT_OF_MEMORY";
    return out;
  }

  memcpy(copy, fb->buf, fb->len);
  out.jpeg_bytes = copy;
  out.length = fb->len;
  out.width = fb->width;
  out.height = fb->height;

  esp_camera_fb_return(fb);
  esp_camera_deinit();

  out.capture_ms = millis() - started_ms;
  out.temp_deci_c = camReadTempDeciC();
  cam_wifi_ever_captured = true;
  cam_wifi_last_capture_ms = millis();
  return out;
}

void camera_snapshot_free(CameraSnapshotResult &snap) {
  if (snap.jpeg_bytes != nullptr) {
    heap_caps_free(snap.jpeg_bytes);
    snap.jpeg_bytes = nullptr;
  }
  snap.length = 0;
}

const char *camera_wifi_stream_start(const char *size_name, bool pcm_busy) {
  if (pcm_busy || cam_frame.state != CameraState::Idle) {
    return "BUSY";
  }
  if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) == 0) {
    return "NO_PSRAM";
  }

  framesize_t frame_size = FRAMESIZE_QVGA;
  int jpeg_quality = 14;
  if (size_name && strcmp(size_name, "VGA") == 0) {
    frame_size = FRAMESIZE_VGA;
    jpeg_quality = 14;
  } else if (!size_name || size_name[0] == '\0' || strcmp(size_name, "QVGA") == 0) {
    frame_size = FRAMESIZE_QVGA;
    jpeg_quality = 12;
  } else {
    return "BAD_SIZE";
  }

  camera_config_t config =
      camConfig(frame_size, jpeg_quality, 10000000, 2, CAMERA_GRAB_LATEST, PIXFORMAT_JPEG);
  if (esp_camera_init(&config) != ESP_OK) {
    return "CAM_UNAVAILABLE";
  }
  camApplyDisplayQuality();
  camApplyTuning();

  for (int i = 0; i < CAM_WARMUP_FRAMES; ++i) {
    camera_fb_t *warm = esp_camera_fb_get();
    if (warm) esp_camera_fb_return(warm);
  }

  cam_wifi_stream_hw_ready = true;
  cam_frame.state = CameraState::WifiStreaming;
  return nullptr;
}

bool camera_wifi_stream_grab_copy(uint8_t *dst_buf, size_t dst_cap, size_t &out_len) {
  out_len = 0;
  if (cam_frame.state != CameraState::WifiStreaming || !cam_wifi_stream_hw_ready ||
      dst_buf == nullptr || dst_cap == 0) {
    return false;
  }
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    return false;
  }
  bool ok = false;
  if (fb->buf && fb->len >= 4 && fb->len <= dst_cap &&
      fb->format == PIXFORMAT_JPEG && fb->buf[0] == 0xff && fb->buf[1] == 0xd8) {
    memcpy(dst_buf, fb->buf, fb->len);
    out_len = fb->len;
    ok = true;
  }
  esp_camera_fb_return(fb);
  return ok;
}

void camera_wifi_stream_stop() {
  if (cam_wifi_stream_hw_ready) {
    esp_camera_deinit();
    cam_wifi_stream_hw_ready = false;
  }
  if (cam_frame.state == CameraState::WifiStreaming) {
    cam_frame = CameraFrame{};
  }
  cam_wifi_ever_captured = true;
  cam_wifi_last_capture_ms = millis();
}

bool camera_wifi_stream_is_active() {
  return cam_frame.state == CameraState::WifiStreaming;
}
