// app20/ui/pad_hint.h -- [3.5 PS4-12] which input words a screen shows: the PS4 is a pad-only device like the Switch (no keyboard, no
// mouse), but with its own button names: circle confirms, cross goes back (ruling 268), OPTIONS is Start, a held touch-pad click opens the menu,
// the right stick + R2 touch the lower screen. The words are drawn by paint_hint (shapes and chips, no Sony artwork or font).
// ui/ is not an identity input (PLAN 8.1 ruling 37, option R).
#pragma once

#include <string>

#include "ui/ui_input.h"

namespace blt2::ui {

inline bool is_ps4(const UiPlatform& p) { return p.kind == PlatformKind::Ps4; }
// a platform with only a pad in the hand: the Switch and the PS4
inline bool pad_only(const UiPlatform& p) { return p.is_switch || p.kind == PlatformKind::Ps4; }
// the hints name pad buttons: always on a pad-only platform, else once a pad was the last device used
inline bool pad_hints(const UiFrameInput& in) { return pad_only(in.platform) || in.input.last_device == InputDevice::Pad; }
// [3.7 Q-IOS3] a phone or tablet in the hand, no keyboard attached, no pad played last: no key names (an iPad / Android tablet in landscape has the desktop boards)
inline bool touch_hints(const UiFrameInput& in) { return in.platform.mobile() && !in.platform.has_keyboard && !pad_hints(in); }

// the PS4's name for an SDL game-controller button (see ps4/src/ps4_pad.h: OPTIONS = start, the touch-pad click = back), in paint_hint's
// markup; `fallback` for a name the PS4 pad does not have
inline std::string ps4_button_hint(const std::string& sdl, const std::string& fallback = std::string()) {
  if (sdl == "a") return "\xE2\x9C\x95";          // cross
  if (sdl == "b") return "\xE2\x97\x8B";          // circle
  if (sdl == "x") return "\xE2\x96\xA1";          // square
  if (sdl == "y") return "\xE2\x96\xB3";          // triangle
  if (sdl == "leftshoulder") return "{L1}";
  if (sdl == "rightshoulder") return "{R1}";
  if (sdl == "lefttrigger") return "{L2}";
  if (sdl == "righttrigger") return "{R2}";
  if (sdl == "leftstick") return "{L3}";
  if (sdl == "rightstick") return "{R3}";
  if (sdl == "start") return "{OPTIONS}";
  if (sdl == "back") return "{PAD}";                 // the touch-pad click
  return fallback;
}

// [3.7 Y-MOBIL] PS-SIMGE-MASAUSTU (H-407): a PlayStation pad (DualShock 3 / 4, DualSense) played last on a Mac, Windows or Android
// (UiInputInfo::pad_ps from SDL_GameControllerGetType). [3.7 Q-KOL] H-474: circle confirms and cross goes back there too
// (the owner's layout by position, PAD-NIN); a = cross, b = circle, start = OPTIONS (PS3: START), back = SHARE (DualSense: CREATE, PS3: SELECT; the "−" role: held, it opens the menu).
inline bool ps_pad(const UiFrameInput& in) {
  return !is_ps4(in.platform) && in.input.pad_ps != 0 && in.input.last_device == InputDevice::Pad;
}
// the hints draw PlayStation glyphs: the PS4 app, or a PlayStation pad elsewhere
inline bool ps_glyphs(const UiFrameInput& in) { return is_ps4(in.platform) || ps_pad(in); }
// the chip of the pad's "−" button (SDL "back")
inline const char* ps_select_chip(const UiFrameInput& in) {
  if (is_ps4(in.platform)) return "{PAD}";
  return in.input.pad_ps == 3 ? "{SELECT}" : in.input.pad_ps == 5 ? "{CREATE}" : "{SHARE}";
}
// an SDL game-controller button's name in paint_hint's markup for the pad in hand (the PS4's own table on the PS4)
inline std::string ps_pad_button_hint(const UiFrameInput& in, const std::string& sdl, const std::string& fallback = std::string()) {
  if (is_ps4(in.platform)) return ps4_button_hint(sdl, fallback);
  if (sdl == "start") return in.input.pad_ps == 3 ? "{START}" : "{OPTIONS}";
  if (sdl == "back") return ps_select_chip(in);
  if (sdl == "touchpad") return "{PAD}";
  return ps4_button_hint(sdl, fallback);   // the face buttons, L1 / R1, L2 / R2, L3 / R3: the same names
}

// [3.7 Q-KOL] H-474: the name of a face button on the pad in hand, by where it sits: SDL's a = bottom, b = right, x = left, y = top on every pad.
// PlayStation shapes; Nintendo's letters (also the Switch itself): B bottom, A right; Xbox letters for every other pad
inline const char* face_name(const UiFrameInput& in, char sdl) {
  const int i = sdl == 'a' ? 0 : sdl == 'b' ? 1 : sdl == 'x' ? 2 : 3;
  static const char* const ps[4] = {"\xE2\x9C\x95", "\xE2\x97\x8B", "\xE2\x96\xA1", "\xE2\x96\xB3"};
  static const char* const nin[4] = {"B", "A", "Y", "X"};
  static const char* const xbox[4] = {"A", "B", "X", "Y"};
  return ps_glyphs(in) ? ps[i] : in.platform.is_switch || in.input.pad_family == 2 ? nin[i] : xbox[i];
}
// PAD-NIN, ruling 268: the right button confirms and is the game's A (the bomb), the bottom one goes back, on every platform and every pad
inline const char* confirm_name(const UiFrameInput& in) { return face_name(in, 'b'); }
inline const char* back_name(const UiFrameInput& in) { return face_name(in, 'a'); }
// "Press <it>" in Turkish: the letters are read "a" and "be"; a shape takes no ending ("A'ya", "B'ye", "\xE2\x97\x8B tuşuna")
inline std::string confirm_press_tr(const UiFrameInput& in) {
  const std::string n = confirm_name(in);
  return n == "A" ? "A'ya" : n == "B" ? "B'ye" : n + " tuşuna";
}
// no pad in hand and a keyboard that plays: always on a computer, on a phone or tablet once its keyboard was the last thing used
inline bool game_a_by_key(const UiFrameInput& in) {
  return !pad_hints(in) && in.platform.has_keyboard && !in.input.game_a_key.empty() && (!in.platform.mobile() || in.input.last_device == InputDevice::Keyboard);
}
// [3.7 T-CILASON 3] KOL-6: the game's A as player 1 chose it on Kontroller (host/common/p1_pad_map.h: it holds in every match now), by its name on the
// pad in hand: a face button by its letter or shape, another one by its name on Kontroller; only for what the GAME reads, the menus' confirm button is
// confirm_name. On a keyboard its key; for a finger "A", the drawn button's own name
inline std::string game_a_name(const UiFrameInput& in, Lang lang) {
  const UiInputInfo& i = in.input;
  if (pad_hints(in)) {
    const std::string& s = i.game_a_pad;
    if (s.size() == 1 && std::string("abxy").find(s[0]) != std::string::npos) return face_name(in, s[0]);
    if (s == "leftstick" || s == "rightstick") return ps_glyphs(in) ? ps_pad_button_hint(in, s) : s == "leftstick" ? "L3" : "R3";
    if (s == "lefttrigger" || s == "righttrigger") return ps_glyphs(in) ? ps_pad_button_hint(in, s) : s == "lefttrigger" ? "L2" : "R2";
    const std::string label = lang == Lang::En ? i.game_a_pad_label.en : i.game_a_pad_label.tr;
    const std::string n = ps_glyphs(in) ? ps_pad_button_hint(in, s, label) : label;
    return n.empty() ? std::string(confirm_name(in)) : n;
  }
  return game_a_by_key(in) ? i.game_a_key : std::string("A");
}
// "Press <it>" in Turkish. A key of the keyboard is "Z tuşuna" (the ending would follow each letter's reading), also when it is the key A
inline std::string game_a_press_tr(const UiFrameInput& in) {
  const std::string n = game_a_name(in, Lang::Tr);
  if (game_a_by_key(in)) return n + " tuşuna";
  return n == "A" ? "A'ya" : n == "B" ? "B'ye" : n + " tuşuna";
}
// the button that opens the menu while held, in paint_hint's markup. An Xbox pad has no "\xE2\x88\x92"; [3.7 T-CILASON 3] KOL-3: nor has a pad of an unknown
// make (a Backbone), which gets a general name (ruling 468)
inline std::string select_name(const UiFrameInput& in, Lang lang) {
  if (ps_glyphs(in)) return ps_select_chip(in);
  if (in.platform.is_switch || in.input.pad_family == 2) return "\xE2\x88\x92";
  if (in.input.pad_family == 1) return "{VIEW}";
  if (in.input.pad_family == 3) return "{BACK}";
  return lang == Lang::En ? "Menu button" : "Menü tuşu";
}
// "Hold <it>"
inline std::string hold_select(const UiFrameInput& in, Lang lang) {
  const std::string n = select_name(in, lang);
  if (lang == Lang::En) return n == "Menu button" ? "Hold the menu button" : "Hold " + n;
  return (n == "Menü tuşu" ? std::string("Menü tuşunu") : n) + " basılı tut";
}

}  // namespace blt2::ui
