#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

enum class AiVoicePhase : uint8_t {
  Idle = 0,
  Recording,
  Thinking,
};

struct AiVoiceOutcome {
  bool ok = false;
  char actions[96] = "";     // Comma-separated allowlisted actions, e.g. "SET_BRIGHTNESS_30,START"
  char message[36] = "";     // Optional SHOW_MESSAGE ASCII text (max 32 chars)
  char companion[52] = "";   // Optional SET_COMPANION payload "state|task"
  char display[36] = "";     // Short ASCII summary for Round Display (max 32 chars)
  char reason[32] = "";      // Error or status label
  uint32_t peak = 0;
  uint32_t rtt_ms = 0;
};

struct AiVoiceStatus {
  char mode[12] = "gateway";      // "gateway" or "direct"
  char model[48] = "gemini-3.5-flash-lite";
  char masked_url[72] = "auto";
  bool has_api_key = false;
  uint8_t seconds = 4;
  AiVoicePhase phase = AiVoicePhase::Idle;
  uint32_t requests = 0;
  uint32_t ok_count = 0;
  int32_t last_http = 0;
  char last_reason[32] = "ready";
};

// Load NVS settings ("xiao_ai") and spawn the non-blocking FreeRTOS voice worker.
void ai_voice_begin();

// Start an on-device voice capture + AI round-trip (non-blocking; returns false if busy/offline).
bool ai_voice_trigger(uint8_t seconds_override = 0);

// Current phase for live Round Display animation.
AiVoicePhase ai_voice_phase();
bool ai_voice_is_busy();

// Consume a completed outcome (returns true once when worker finishes).
bool ai_voice_take_outcome(AiVoiceOutcome &out);

// Safe public status snapshot (never exposes API keys).
AiVoiceStatus ai_voice_status();

// Configure dual-mode settings in NVS. Pass nullptr to keep existing value; pass "" to clear.
bool ai_voice_configure(
    const char *mode,
    const char *url,
    const char *api_key,
    const char *model,
    int seconds);
