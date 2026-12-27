// app20/app/voice_app.cpp -- see voice_app.h.
#include "app/voice_app.h"

#include <algorithm>

namespace blt2::app {

std::string voice_key_label(const std::string& k) { return k.empty() ? std::string("-") : k; }

std::string voice_pad_label(const std::string& b) {
  if (b == "righttrigger") return "RT / ZR";
  if (b == "lefttrigger") return "LT / ZL";
  const auto lab = pad_button_label(b);
  return lab.second.empty() ? lab.first.tr : lab.second;
}

bool voice_key_used_by_game(const KeyBindings& k, const std::string& key) {
  for (const std::string* v : {&k.up, &k.down, &k.left, &k.right, &k.a, &k.b, &k.x, &k.y, &k.l, &k.r, &k.start, &k.select}) {
    if (*v == key) return true;
  }
  // the host's own keys
  return key == "Tab" || key == "F11" || key == "Escape";
}

bool voice_pad_used_by_game(const PadBindings& p, const std::string& b) {
  for (const std::string* v : {&p.a, &p.b, &p.x, &p.y, &p.l, &p.r, &p.start, &p.select}) {
    if (*v == b) return true;
  }
  if (b == "back") return true;   // hold Select/- = the Tab menu chord
  if (p.movement != "lstick" && (b == "dpup" || b == "dpdown" || b == "dpleft" || b == "dpright")) return true;
  return false;
}

bool voice_pad_name_ok(const std::string& b) {
  if (b == "lefttrigger" || b == "righttrigger") return true;
  return std::find(std::begin(kSdlButtons), std::end(kSdlButtons), b) != std::end(kSdlButtons);
}

bool voice_toggle_key_conflict(const Settings& s) {
  return s.voice_toggle_key == s.voice_ptt_key || voice_key_used_by_game(s.keybindings, s.voice_toggle_key);
}

void fill_voice(const Settings& s, bool available, bool in_room, uint8_t muted, const UiListening& l, UiVoice& v,
                std::optional<bool> open_mic_override) {
  v.available = available;
  v.enabled = s.voice_enabled;
  v.volume = std::clamp(s.voice_volume, 0, 200);   // [v3-voice2] up to 200 %
  // [v3-voice2] RV-E3: the "Hep açık" in effect (the pill, the marks); the saved choice is the other value while this
  // run's toggle holds it apart (voice_always_on_saved)
  v.always_on_override = open_mic_override.has_value() && *open_mic_override != s.voice_always_on;
  v.always_on = v.always_on_override ? *open_mic_override : s.voice_always_on;
  v.mic = s.voice_mic;
  v.ptt_key = s.voice_ptt_key;
  v.ptt_pad = s.voice_ptt_pad;
  v.ptt_key_label = voice_key_label(s.voice_ptt_key);
  v.ptt_pad_label = voice_pad_label(s.voice_ptt_pad);
  v.ptt_key_used_by_game = voice_key_used_by_game(s.keybindings, s.voice_ptt_key);
  v.ptt_pad_used_by_game = !s.pads.pads.empty() && voice_pad_used_by_game(s.pads.pads.front(), s.voice_ptt_pad);
  v.binding_key = l.active && l.target == kVoiceKeyTarget;
  v.binding_pad = l.active && l.target == kVoicePadTarget;
  v.in_room = in_room;
  for (int i = 0; i < kMaxPlayers; ++i) v.seats[static_cast<size_t>(i)].muted = (muted >> i) & 1u;
  // [v3-voice2]
  v.mic_gain = std::clamp(s.voice_mic_gain, 0, 200);
  v.echo_cancel = s.voice_echo_cancel;
  v.noise_suppress = s.voice_noise_suppress;
  v.agc = s.voice_agc;
  v.toggle_key = s.voice_toggle_key;
  v.toggle_key_label = voice_key_label(s.voice_toggle_key);
  v.toggle_key_conflict = voice_toggle_key_conflict(s);
  v.binding_toggle = l.active && l.target == kVoiceToggleTarget;
}

}  // namespace blt2::app
