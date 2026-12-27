// app20/app/sonan_keys.h -- [3.6 D-SAHIP-CEVAP DAR-2, owner 9 Dec 2026] the key that hides and shows the Son An board in a match. Header only.
//
// Until now the board closed only by touch (the narrow board's corner button); in a match every key and every pad button belongs to the game.
// This adds one app key per input type, device-wide, rebindable on Kontroller (P1's pages) like the other app keys:
//   keyboard   Settings::sonan_hide_key, default "H" (an SDL scancode name): in no default DS key map (Up Down Left Right Z X S A Q W Return
//              Backspace), no host key (Tab, F11, Alt+Enter, Ctrl/Cmd+Q), not the push-to-talk key (V), the "Hep açık" key (M) or the "Patlatma
//              skorları" key (K).
//   pad        Settings::sonan_hide_pad, default "rightstick" (R3, the right stick's click) on every platform: in no default pad map (a b x y l r
//              start select only), not the Switch's stylus key (ZR) and not the "Patlatma skorları" button (L3); the PS4's right stick moves the
//              lower-screen cursor but its click is unused.
// The hosts take the press themselves (desktop input_router.cpp -> HostAction::SonanHide, Switch main_switch.cpp, PS4 main_ps4.cpp): it NEVER
// reaches the game as input (the release goes only to ImGui, never to the session), and arrives in the UI as the one-frame
// UiInputInfo::sonan_hide_shortcut. A press that is bound to something else always wins, as for the "Patlatma skorları" shortcut: if the player
// bound the key to a DS key, push-to-talk, the toggle key or K (or the button to a DS button of ANY player's pad, push-to-talk or L3), the
// shortcut is off on this device (the field says "" and the hint disappears). The Kontroller row refuses such a key / button while listening, so
// a player cannot take a game key away by accident.
#pragma once

#include <string>

#include "app/app_api.h"
#include "app/matris_keys.h"

namespace blt2::app {

// the listening targets of the two Kontroller rows (UiListening::target; the key row listens on the keyboard, the pad row on a pad)
inline constexpr const char* kSonanKeyTarget = "SONAN_HIDE_KEY";
inline constexpr const char* kSonanPadTarget = "SONAN_HIDE_PAD";

// The keys / buttons the shortcut may not take: the game's, the host's and the other app shortcuts'.
inline bool sonan_hide_key_taken(const Settings& s, const std::string& key) {
  if (key.empty() || matris_iequals(key, kMatrisKey)) return true;
  for (const char* host : {"Tab", "F11", "Escape"})
    if (matris_iequals(key, host)) return true;
  const KeyBindings& k = s.keybindings;
  for (const std::string* b : {&k.up, &k.down, &k.left, &k.right, &k.a, &k.b, &k.x, &k.y, &k.l, &k.r, &k.start, &k.select, &s.voice_ptt_key,
                               &s.voice_toggle_key})
    if (matris_iequals(*b, key.c_str())) return true;
  return false;
}

inline bool sonan_hide_pad_taken(const Settings& s, const std::string& btn) {
  if (btn.empty() || btn == kMatrisPadButton || btn == "guide" || btn == "back") return true;   // L3, the system key, Select (the Switch's menu chord)
  if (btn == "dpup" || btn == "dpdown" || btn == "dpleft" || btn == "dpright") return true;     // the D-pad moves the bomber
  if (s.voice_ptt_pad == btn) return true;
  for (const PadBindings& p : s.pads.pads)
    for (const std::string* b : {&p.a, &p.b, &p.x, &p.y, &p.l, &p.r, &p.start, &p.select})
      if (*b == btn) return true;
  return false;
}

struct SonanHideShortcut {
  std::string pad;   // the SDL button name that hides / shows the board on this device; empty = off (bound elsewhere)
  std::string key;   // the keyboard key (SDL scancode name); empty = off
};

inline SonanHideShortcut sonan_hide_shortcut(const Settings& s) {
  SonanHideShortcut h;
  if (!sonan_hide_pad_taken(s, s.sonan_hide_pad)) h.pad = s.sonan_hide_pad;
  if (!sonan_hide_key_taken(s, s.sonan_hide_key)) h.key = s.sonan_hide_key;
  return h;
}

}  // namespace blt2::app
