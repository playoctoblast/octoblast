// app20/app/voice_app.h -- the app/ side of voice chat (V3-VOICE, docs/V3_VOICE.md): settings -> UiVoice, the
// push-to-talk binding labels and conflict checks. The engine itself lives in voice/ and is driven by the host.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "app/app_api.h"

namespace blt2::app {

// UiListening targets of the push-to-talk binding (the Kontroller rebinding machinery, reused)
constexpr const char* kVoiceKeyTarget = "VOICE_PTT_KEY";
constexpr const char* kVoicePadTarget = "VOICE_PTT_PAD";
constexpr const char* kVoiceToggleTarget = "VOICE_TOGGLE_KEY";   // [v3-voice2] the "Hep açık" toggle key

std::string voice_key_label(const std::string& scancode_name);   // "V", "Space"
std::string voice_pad_label(const std::string& button);          // "RT / ZR", "LT / ZL", "Xbox RB / PS R1"
bool voice_key_used_by_game(const KeyBindings& k, const std::string& key);
bool voice_pad_used_by_game(const PadBindings& p, const std::string& button);
bool voice_pad_name_ok(const std::string& button);               // an SDL button name or a trigger
// [v3-voice2] the toggle key clashes with P1's keyboard map, a host key or the push-to-talk key
bool voice_toggle_key_conflict(const Settings& s);

// The app/ part of UiVoice (the host adds the live part). [v3-voice2] RV-E3: open_mic_override is this run's toggle
// (AppMachine): UiVoice::always_on is the "Hep açık" in effect, always_on_override says it is not the saved choice.
void fill_voice(const Settings& s, bool available, bool in_room, uint8_t muted, const UiListening& listening, UiVoice& out,
                std::optional<bool> open_mic_override = std::nullopt);

}  // namespace blt2::app
