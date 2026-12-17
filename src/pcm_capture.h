#pragma once

#include <stddef.h>
#include <stdint.h>

// Called only by the existing I2S reader, with complete, unmodified PCM frames.
void pcm_capture_feed(const int16_t *samples, size_t count, uint32_t now);
void pcm_capture_read_error();
// Main-loop command handling and bounded USB output; never reads I2S.
void pcm_capture_service(bool microphone_ready);
void pcm_capture_poll();
bool pcm_capture_has_pending_reply();
bool pcm_capture_is_active();
bool pcm_capture_handle_command(const char *line, bool microphone_ready);
void pcm_capture_reject_command();

struct WifiAudioResult {
  uint8_t *wav_bytes = nullptr;
  size_t length = 0;
  uint32_t sample_rate = 16000;
  uint32_t duration_ms = 0;
  uint32_t peak_abs = 0;
  uint32_t raw_peak = 0;
  const char *error = nullptr;
};

// Bounded 1-5s 16kHz 16-bit mono WAV capture into PSRAM for LAN HTTP / AI voice.
// Applies DC removal, ~80Hz high-pass filter, and bounded auto-gain so desk speech
// is clear for cloud STT/Gemini. Caller must free with pcm_capture_wifi_free().
WifiAudioResult pcm_capture_wifi_wav(uint32_t seconds, bool microphone_ready, bool camera_busy);
void pcm_capture_wifi_free(WifiAudioResult &res);
