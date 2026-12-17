#include "pcm_capture.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr uint32_t SAMPLE_RATE = 16000;
constexpr uint32_t MAX_MS = 5000;
constexpr uint32_t RETENTION_MS = 60000;
constexpr size_t CHUNK_BYTES = 64;
enum class State { Idle, Recording, Ready, Failed };

struct Recording {
  State state = State::Idle;
  uint32_t id = 0, target = 0, count = 0;
  uint32_t requested_ms = 0, first_ms = 0, last_ms = 0, max_gap_ms = 0;
  uint32_t errors = 0, crc = 0xffffffffU;
};
portMUX_TYPE pcm_mux = portMUX_INITIALIZER_UNLOCKED;
Recording recording;
int16_t *pcm = nullptr;
bool writer_active = false;
uint32_t last_activity_ms = 0;
char command[64];
size_t command_length = 0;
bool discard_command = false;
uint32_t last_rx_ms = 0;
char reply[224];
size_t reply_length = 0, reply_offset = 0;

uint32_t crcUpdate(uint32_t crc, const uint8_t *data, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
  }
  return crc;
}

void respond(const char *format, ...) {
  va_list args;
  va_start(args, format);
  const int length = vsnprintf(reply, sizeof(reply), format, args);
  va_end(args);
  reply_length = length > 0 && static_cast<size_t>(length) < sizeof(reply)
                     ? static_cast<size_t>(length) : 0;
  reply_offset = 0;
}

Recording snapshot() {
  portENTER_CRITICAL(&pcm_mux);
  const Recording result = recording;
  portEXIT_CRITICAL(&pcm_mux);
  return result;
}

bool releaseRecording() {
  portENTER_CRITICAL(&pcm_mux);
  if (writer_active) {
    portEXIT_CRITICAL(&pcm_mux);
    return false;
  }
  int16_t *old = pcm;
  pcm = nullptr;
  recording = Recording{};
  portEXIT_CRITICAL(&pcm_mux);
  heap_caps_free(old);
  return true;
}

void statusReply(const Recording &r) {
  const char *state = r.state == State::Recording ? "RECORDING" :
                      r.state == State::Ready ? "READY" : "FAILED";
  respond("PCM STATE %lu %s %lu %lu %lu %lu %lu %lu %lu %08lx\n",
          static_cast<unsigned long>(r.id), state,
          static_cast<unsigned long>(r.count), static_cast<unsigned long>(r.target),
          static_cast<unsigned long>(SAMPLE_RATE), static_cast<unsigned long>(r.first_ms),
          static_cast<unsigned long>(r.last_ms), static_cast<unsigned long>(r.max_gap_ms),
          static_cast<unsigned long>(r.errors), static_cast<unsigned long>(~r.crc));
}

bool number(const char *text, uint32_t &value) {
  if (!text || !*text) return false;
  uint32_t result = 0;
  for (const char *p = text; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    const uint32_t digit = *p - '0';
    if (result > (UINT32_MAX - digit) / 10) return false;
    result = result * 10 + digit;
  }
  value = result;
  return true;
}

void handleCommand(bool microphone_ready) {
  char *save = nullptr;
  const char *prefix = strtok_r(command, " ", &save);
  if (!prefix || strcmp(prefix, "PCM")) return;
  const char *verb = strtok_r(nullptr, " ", &save);
  const char *first = strtok_r(nullptr, " ", &save);
  const char *second = strtok_r(nullptr, " ", &save);
  const char *extra = strtok_r(nullptr, " ", &save);
  if (verb && !strcmp(verb, "INFO") && !first) {
    respond("PCM INFO 1 16000 1 16 5000 64 %lu\n",
            static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return;
  }
  uint32_t id = 0, value = 0;
  if (!verb || !number(first, id) || !id || extra) {
    respond("PCM ERROR 0 BAD_COMMAND\n");
    return;
  }
  Recording r = snapshot();
  if (!strcmp(verb, "START")) {
    if (!number(second, value) || value < 100 || value > MAX_MS || value % 10) {
      respond("PCM ERROR %lu BAD_DURATION\n", static_cast<unsigned long>(id));
      return;
    }
    if (r.state != State::Idle) {
      if (r.id == id && r.target == SAMPLE_RATE * value / 1000) {
        last_activity_ms = millis();
        statusReply(r);  // Retrying a lost START reply must not restart recording.
      } else {
        respond("PCM ERROR %lu BUSY\n", static_cast<unsigned long>(id));
      }
      return;
    }
    if (!microphone_ready) {
      respond("PCM ERROR %lu NO_MIC\n", static_cast<unsigned long>(id));
      return;
    }
    const uint32_t target = SAMPLE_RATE * value / 1000;
    int16_t *allocated = static_cast<int16_t *>(
        heap_caps_malloc(target * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!allocated) {
      respond("PCM ERROR %lu NO_PSRAM\n", static_cast<unsigned long>(id));
      return;
    }
    r = Recording{};
    r.id = id;
    r.target = target;
    r.requested_ms = millis();
    r.state = State::Recording;
    portENTER_CRITICAL(&pcm_mux);
    pcm = allocated;
    recording = r;
    portEXIT_CRITICAL(&pcm_mux);
    last_activity_ms = r.requested_ms;
    statusReply(r);
    return;
  }
  if (r.state == State::Idle || r.id != id) {
    // Release is idempotent so a host can retry a lost acknowledgement.
    if (!strcmp(verb, "RELEASE") && !second && r.state == State::Idle) {
      respond("PCM RELEASED %lu\n", static_cast<unsigned long>(id));
    } else {
      respond("PCM ERROR %lu NO_RECORDING\n", static_cast<unsigned long>(id));
    }
    return;
  }
  last_activity_ms = millis();
  if (!strcmp(verb, "STATUS") && !second) {
    statusReply(r);
  } else if (!strcmp(verb, "RELEASE") && !second) {
    if (releaseRecording()) respond("PCM RELEASED %lu\n", static_cast<unsigned long>(id));
    else respond("PCM ERROR %lu BUSY\n", static_cast<unsigned long>(id));
  } else if (!strcmp(verb, "READ")) {
    if (r.state != State::Ready) {
      respond("PCM ERROR %lu NOT_READY\n", static_cast<unsigned long>(id));
      return;
    }
    const uint32_t total = r.count * sizeof(int16_t);
    if (!number(second, value) || value >= total || value % CHUNK_BYTES) {
      respond("PCM ERROR %lu BAD_OFFSET\n", static_cast<unsigned long>(id));
      return;
    }
    // READY data is immutable. Only this main-loop handler releases its buffer.
    const size_t count = total - value < CHUNK_BYTES ? total - value : CHUNK_BYTES;
    const uint8_t *data = reinterpret_cast<const uint8_t *>(pcm) + value;
    char hex[CHUNK_BYTES * 2 + 1];
    constexpr char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < count; ++i) {
      hex[2 * i] = digits[data[i] >> 4];
      hex[2 * i + 1] = digits[data[i] & 15];
    }
    hex[2 * count] = 0;
    respond("PCM DATA %lu %lu %s %08lx\n", static_cast<unsigned long>(id),
            static_cast<unsigned long>(value), hex,
            static_cast<unsigned long>(~crcUpdate(0xffffffffU, data, count)));
  } else {
    respond("PCM ERROR %lu BAD_COMMAND\n", static_cast<unsigned long>(id));
  }
}
}  // namespace

void pcm_capture_feed(const int16_t *samples, size_t count, uint32_t now) {
  portENTER_CRITICAL(&pcm_mux);
  if (recording.state != State::Recording || !count) {
    portEXIT_CRITICAL(&pcm_mux);
    return;
  }
  const uint32_t offset = recording.count;
  const size_t remaining = recording.target - offset;
  if (count > remaining) count = remaining;
  int16_t *destination = pcm + offset;
  const uint32_t previous_crc = recording.crc;
  writer_active = true;
  portEXIT_CRITICAL(&pcm_mux);

  // PSRAM copying and CRC run outside the critical section. Release waits for
  // writer_active to clear, so neither timeout nor a command frees this buffer.
  memcpy(destination, samples, count * sizeof(int16_t));
  const uint32_t crc = crcUpdate(previous_crc,
      reinterpret_cast<const uint8_t *>(samples), count * sizeof(int16_t));

  portENTER_CRITICAL(&pcm_mux);
  if (!offset) recording.first_ms = now;
  else if (now - recording.last_ms > recording.max_gap_ms) {
    recording.max_gap_ms = now - recording.last_ms;
  }
  recording.last_ms = now;
  recording.count += count;
  recording.crc = crc;
  if (recording.state == State::Recording && recording.count == recording.target) {
    recording.state = State::Ready;
  }
  writer_active = false;
  portEXIT_CRITICAL(&pcm_mux);
}

void pcm_capture_read_error() {
  portENTER_CRITICAL(&pcm_mux);
  if (recording.state == State::Recording) {
    recording.errors++;
    recording.state = State::Failed;
  }
  portEXIT_CRITICAL(&pcm_mux);
}

void pcm_capture_poll() {
  const uint32_t now = millis();
  portENTER_CRITICAL(&pcm_mux);
  if (recording.state == State::Recording &&
      now - recording.requested_ms > recording.target * 1000 / SAMPLE_RATE + 2000) {
    recording.state = State::Failed;
  }
  const bool occupied = recording.state != State::Idle;
  portEXIT_CRITICAL(&pcm_mux);
  if (occupied && now - last_activity_ms > RETENTION_MS) releaseRecording();

  if (reply_length) {
    const size_t remaining = reply_length - reply_offset;
    if (Serial.availableForWrite() >= static_cast<int>(remaining)) {
      reply_offset += Serial.write(reinterpret_cast<const uint8_t *>(reply) + reply_offset, remaining);
      if (reply_offset == reply_length) reply_length = reply_offset = 0;
    }
  }
}

bool pcm_capture_has_pending_reply() {
  return reply_length != 0;
}

bool pcm_capture_is_active() {
  portENTER_CRITICAL(&pcm_mux);
  const bool occupied = recording.state != State::Idle;
  portEXIT_CRITICAL(&pcm_mux);
  return occupied;
}

bool pcm_capture_handle_command(const char *line, bool microphone_ready) {
  if (!line || strncmp(line, "PCM", 3) != 0 || (line[3] != '\0' && line[3] != ' ')) {
    return false;
  }
  const size_t len = strlen(line);
  if (len >= sizeof(command)) {
    respond("PCM ERROR 0 BAD_COMMAND\n");
    return true;
  }
  memcpy(command, line, len + 1);
  handleCommand(microphone_ready);
  return true;
}

void pcm_capture_reject_command() {
  respond("PCM ERROR 0 BAD_COMMAND\n");
}

void pcm_capture_service(bool microphone_ready) {
  pcm_capture_poll();
  if (reply_length) return;

  const uint32_t now = millis();
  if (command_length && now - last_rx_ms > 1000) {
    command_length = 0;
    discard_command = true;
  }
  for (size_t budget = 0; budget < 32 && Serial.available(); ++budget) {
    const int c = Serial.read();
    last_rx_ms = now;
    if (c == '\n') {
      if (discard_command) pcm_capture_reject_command();
      else {
        command[command_length] = 0;
        handleCommand(microphone_ready);
      }
      command_length = 0;
      discard_command = false;
      return;
    }
    if (c == '\r') continue;
    if (c < 32 || c > 126 || command_length + 1 >= sizeof(command)) {
      discard_command = true;
    }
    if (!discard_command) command[command_length++] = static_cast<char>(c);
  }
}

namespace {
void writeLe16(uint8_t *dst, uint16_t v) {
  dst[0] = static_cast<uint8_t>(v & 0xffU);
  dst[1] = static_cast<uint8_t>((v >> 8) & 0xffU);
}

void writeLe32(uint8_t *dst, uint32_t v) {
  dst[0] = static_cast<uint8_t>(v & 0xffU);
  dst[1] = static_cast<uint8_t>((v >> 8) & 0xffU);
  dst[2] = static_cast<uint8_t>((v >> 16) & 0xffU);
  dst[3] = static_cast<uint8_t>((v >> 24) & 0xffU);
}

void writeWavHeader(uint8_t *hdr, uint32_t sample_rate, uint32_t num_samples) {
  const uint32_t data_bytes = num_samples * sizeof(int16_t);
  const uint32_t riff_size = 36U + data_bytes;
  memcpy(hdr + 0, "RIFF", 4);
  writeLe32(hdr + 4, riff_size);
  memcpy(hdr + 8, "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  writeLe32(hdr + 16, 16U);              // PCM fmt chunk size
  writeLe16(hdr + 20, 1U);               // AudioFormat = PCM
  writeLe16(hdr + 22, 1U);               // Mono
  writeLe32(hdr + 24, sample_rate);      // SampleRate
  writeLe32(hdr + 28, sample_rate * 2U); // ByteRate (16-bit mono)
  writeLe16(hdr + 32, 2U);               // BlockAlign
  writeLe16(hdr + 34, 16U);              // BitsPerSample
  memcpy(hdr + 36, "data", 4);
  writeLe32(hdr + 40, data_bytes);
}
}  // namespace

WifiAudioResult pcm_capture_wifi_wav(uint32_t seconds, bool microphone_ready, bool camera_busy) {
  WifiAudioResult out;
  out.sample_rate = SAMPLE_RATE;

  if (seconds < 1U || seconds > 5U) {
    out.error = "BAD_DURATION";
    return out;
  }
  if (!microphone_ready) {
    out.error = "NO_MIC";
    return out;
  }
  if (camera_busy) {
    out.error = "BUSY";
    return out;
  }

  const uint32_t target = SAMPLE_RATE * seconds;
  const size_t total_bytes = 44U + static_cast<size_t>(target) * sizeof(int16_t);
  uint8_t *wav_buf = static_cast<uint8_t *>(
      heap_caps_malloc(total_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!wav_buf) {
    out.error = "NO_PSRAM";
    return out;
  }

  const uint32_t start_ms = millis();
  portENTER_CRITICAL(&pcm_mux);
  if (recording.state != State::Idle || writer_active) {
    portEXIT_CRITICAL(&pcm_mux);
    heap_caps_free(wav_buf);
    out.error = "BUSY";
    return out;
  }
  Recording r{};
  r.id = 0;  // Reserved for Wi-Fi WAV capture (USB serial uses id >= 1).
  r.target = target;
  r.requested_ms = start_ms;
  r.state = State::Recording;
  pcm = reinterpret_cast<int16_t *>(wav_buf + 44U);
  recording = r;
  portEXIT_CRITICAL(&pcm_mux);
  last_activity_ms = start_ms;

  const uint32_t timeout_ms = seconds * 1000U + 2500U;
  bool timed_out = false;
  for (;;) {
    const Recording cur = snapshot();
    if (cur.state == State::Ready || cur.state == State::Failed) {
      break;
    }
    if (millis() - start_ms > timeout_ms) {
      timed_out = true;
      portENTER_CRITICAL(&pcm_mux);
      if (recording.state == State::Recording) {
        recording.state = State::Failed;
      }
      portEXIT_CRITICAL(&pcm_mux);
      break;
    }
    delay(5);
  }

  // Wait for any in-flight I2S frame memcpy to finish before detaching wav_buf.
  Recording final_rec{};
  for (;;) {
    portENTER_CRITICAL(&pcm_mux);
    if (!writer_active) {
      final_rec = recording;
      pcm = nullptr;
      recording = Recording{};
      portEXIT_CRITICAL(&pcm_mux);
      break;
    }
    portEXIT_CRITICAL(&pcm_mux);
    delay(1);
  }

  if (timed_out || final_rec.state != State::Ready || final_rec.count < SAMPLE_RATE / 2U) {
    heap_caps_free(wav_buf);
    out.error = timed_out ? "TIMEOUT" : "CAPTURE_ERR";
    return out;
  }

  // In-place DC removal + ~80 Hz 1st-order high-pass filter + bounded auto-gain
  // so XIAO's side-mounted PDM mic sounds clear to Gemini from desk distance.
  int16_t *samples = reinterpret_cast<int16_t *>(wav_buf + 44U);
  const uint32_t n = final_rec.count;
  int64_t sum = 0;
  for (uint32_t i = 0; i < n; ++i) {
    sum += samples[i];
  }
  const float dc_mean = static_cast<float>(sum) / static_cast<float>(n);

  constexpr float HP_ALPHA = 0.969f;  // ~80 Hz cutoff at 16 kHz.
  float prev_x = 0.0f;
  float prev_y = 0.0f;
  uint32_t raw_peak = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const float x = static_cast<float>(samples[i]) - dc_mean;
    const float y = HP_ALPHA * (prev_y + x - prev_x);
    prev_x = x;
    prev_y = y;
    float clamped = y;
    if (clamped > 32767.0f) clamped = 32767.0f;
    else if (clamped < -32767.0f) clamped = -32767.0f;
    const int16_t s = static_cast<int16_t>(clamped);
    samples[i] = s;
    const uint32_t mag = static_cast<uint32_t>(s < 0 ? -s : s);
    if (mag > raw_peak) raw_peak = mag;
  }

  float gain = 1.0f;
  if (raw_peak > 40U) {
    gain = 22000.0f / static_cast<float>(raw_peak);
    if (gain < 1.0f) gain = 1.0f;
    if (gain > 16.0f) gain = 16.0f;
  }

  uint32_t peak_abs = raw_peak;
  if (gain > 1.01f) {
    peak_abs = 0;
    for (uint32_t i = 0; i < n; ++i) {
      float scaled = static_cast<float>(samples[i]) * gain;
      if (scaled > 32767.0f) scaled = 32767.0f;
      else if (scaled < -32767.0f) scaled = -32767.0f;
      const int16_t s = static_cast<int16_t>(scaled);
      samples[i] = s;
      const uint32_t mag = static_cast<uint32_t>(s < 0 ? -s : s);
      if (mag > peak_abs) peak_abs = mag;
    }
  }

  writeWavHeader(wav_buf, SAMPLE_RATE, n);
  out.wav_bytes = wav_buf;
  out.length = 44U + static_cast<size_t>(n) * sizeof(int16_t);
  out.duration_ms = (n * 1000U) / SAMPLE_RATE;
  out.peak_abs = peak_abs;
  out.raw_peak = raw_peak;
  out.error = nullptr;
  return out;
}

void pcm_capture_wifi_free(WifiAudioResult &res) {
  if (res.wav_bytes != nullptr) {
    heap_caps_free(res.wav_bytes);
    res.wav_bytes = nullptr;
  }
  res.length = 0;
}
