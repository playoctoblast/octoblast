// app20/app/matris_keys.h -- [3.5 KUCUK-2, ruling 239] the shortcut that opens "Patlatma skorları" (the kill-matrix card): L3 (the left stick's
// click) on every platform's pad, and one keyboard key. Header only. The hosts use it to decide whether to take the press (the DS keys and the
// voice push-to-talk have priority: a press that is bound to anything is the game's / the voice's, never the shortcut), and the snapshot
// (UiInputInfo::matris_pad / matris_key) tells the UI what to show on the button's hint.
//
// L3 is free in the default pad map on every platform (Switch roles table: leftstick = Role::Free; desktop PadBindings default: a b x y l r start
// select only; PS4: no use; the touch controller of the phones has no stick click). A player CAN bind it to a DS key on the Kontroller board
// (input_config.cpp offers "Sol çubuğa bas") or to the push-to-talk pad button: then the shortcut is off on this device (any player's pad: the
// device's pads are mixed in Parti), and the button's hint falls back to the Tab menu's row.
// The key "K" ("Kim kimi", "kills") is in no default DS key map (Up Down Left Right Z X S A Q W Return Backspace), no host key (Tab, F11, Alt+Enter,
// Ctrl/Cmd+Q) and not the push-to-talk default (V). A player who binds K to a DS key or to push-to-talk turns the key shortcut off.
#pragma once

#include <cctype>
#include <string>

#include "app/app_api.h"

namespace blt2::app {

inline constexpr const char* kMatrisKey = "K";               // the keyboard shortcut (an SDL scancode name)
inline constexpr const char* kMatrisPadButton = "leftstick";  // L3 (SDL GameController name)

struct MatrisShortcut {
  bool pad = true;     // L3 opens the card on this device
  std::string key;     // the key's label ("K"); empty = off (the player bound it)
};

inline bool matris_iequals(const std::string& a, const char* b) {
  size_t i = 0;
  for (; i < a.size() && b[i] != '\0'; ++i)
    if (std::toupper(static_cast<unsigned char>(a[i])) != std::toupper(static_cast<unsigned char>(b[i]))) return false;
  return i == a.size() && b[i] == '\0';
}

inline MatrisShortcut matris_shortcut(const Settings& s) {
  MatrisShortcut m;
  m.key = kMatrisKey;
  for (const PadBindings& p : s.pads.pads)
    for (const std::string* b : {&p.a, &p.b, &p.x, &p.y, &p.l, &p.r, &p.start, &p.select})
      if (*b == kMatrisPadButton) m.pad = false;
  if (s.voice_ptt_pad == kMatrisPadButton) m.pad = false;
  const KeyBindings& k = s.keybindings;
  for (const std::string* b : {&k.up, &k.down, &k.left, &k.right, &k.a, &k.b, &k.x, &k.y, &k.l, &k.r, &k.start, &k.select, &s.voice_ptt_key})
    if (matris_iequals(*b, kMatrisKey)) m.key.clear();
  return m;
}

}  // namespace blt2::app
