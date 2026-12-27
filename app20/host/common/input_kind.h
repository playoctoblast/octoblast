// app20/host/common/input_kind.h -- [3.7 Y-MOBIL] two small, SDL-free decisions of the desktop host (Mac, Windows, Linux, Android), checked
// ROM-free in tests/app_tests/test_y_mobil.cpp:
//   * PS-SIMGE-MASAUSTU (H-407): which button glyphs the hints use for the pad that was pressed last. SDL_GameControllerGetType's PS3 / PS4 /
//     PS5 kinds become UiInputInfo::pad_ps 3 / 4 / 5 (ui/pad_hint.h draws ✕ ○ □ △, L1, OPTIONS, SHARE ... for them); everything else 0.
//   * ANDROID-FIZIKSEL-KLAVYE (H-408): a key press from a hardware keyboard (Bluetooth, USB, a Chromebook's own) on a phone or a tablet. SDL
//     scancodes are the USB HID usage ids (SDL_scancode.h): 4..99 = the letters, the digits, Enter, Esc, Backspace, Tab, Space, the punctuation,
//     F1..F12, Insert..the arrows and the keypad; 224..231 = the modifiers. The system back key (AC_BACK, 270), the volume keys (128, 129) and
//     the media keys lie outside, so a phone with no keyboard never counts as one.
//   * [3.7 Y-CILA] Y-MOB-1: in a match only a press the UI or the host acts on picks the glyphs (pad_press_drives_ui); Y-MOB-2 / Y-MOB-3: on
//     Android the Java side reports whether a real (not virtual), alphabetic, non-gamepad keyboard is attached now (g_hw_keyboard_state,
//     OctoblastActivity.nativeHardwareKeyboard), so the keyboard page follows plugging and unplugging, and a floating on-screen keyboard or a
//     pad that sends arrow keys never counts (hardware_keyboard_present).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>

namespace blt2::host {

// `sdl_type`: the int value of SDL_GameControllerType (SDL 2.0.14+: 3 = PS3, 4 = PS4, 7 = PS5)
inline uint8_t pad_ps_of_sdl_type(int sdl_type) {
  switch (sdl_type) {
    case 3: return 3;
    case 4: return 4;
    case 7: return 5;
    default: return 0;
  }
}

// [3.7 Q-KOL] H-474: which pad is in the hand, for the words on the screen (ui/pad_hint.h). `ps`: UiInputInfo::pad_ps; `family`:
// UiInputInfo::pad_family (0 = the letters of an Xbox pad, whose menu button is not known by name; 1 = an Xbox One / Series pad; 2 = a Nintendo pad:
// A right, B bottom; 3 = an Xbox 360 pad).
// SDL 2.32 knows a Backbone One PlayStation Edition (vendor 0x358a) on iOS only (type PS5); on the other systems its name tells it.
struct PadWords {
  uint8_t ps = 0, family = 0;
};
inline PadWords pad_words(int sdl_type, int vendor, const std::string& name) {
  PadWords w;
  w.ps = pad_ps_of_sdl_type(sdl_type);
  if (w.ps == 0 && vendor == 0x358a && name.find("PlayStation") != std::string::npos) w.ps = 5;
  if (w.ps == 0) w.family = sdl_type == 2 ? 1 : sdl_type == 5 || sdl_type == 13 ? 2 : sdl_type == 1 ? 3 : 0;   // 5 Switch Pro, 13 a pair of Joy-Cons
  return w;
}

// [3.7 Q-KOL] H-474: SDL 2.32's MFi driver (iOS) maps Apple's "Button A" of a Switch Pro or a Joy-Con pair to SDL's `a`, whatever
// SDL_GAMECONTROLLER_USE_BUTTON_LABELS says. Apple names the buttons of these two by their LETTER (SDL 2.32's own list of older mappings says so
// for them, and SDL 3.2 turned its driver round), so `a` would be the right button and not the bottom one. This gives the mapping by position,
// as every other platform has it; nothing for any other pad or driver, or when it already is by position. The driver numbers a pad's buttons in the
// alphabetical order of their names ("Button A" before "Button B"), so by letter means a's number is below b's: called twice it changes nothing.
// `mapping`: SDL_GameControllerMapping's text; `guid14`: byte 14 of the GUID ('m' = the MFi driver).
inline std::optional<std::string> mfi_nintendo_by_position(const std::string& mapping, int vendor, int product, uint8_t guid14) {
  if (guid14 != 'm' || vendor != 0x057e || (product != 0x2009 && product != 0x2008)) return std::nullopt;   // SDL's ids: Switch Pro, Joy-Con pair
  auto at = [&](const char* key) {   // where the button number of ",key:bN" starts
    const std::string k = std::string(",") + key + ":b";
    const size_t p = mapping.find(k);
    return p == std::string::npos ? std::string::npos : p + k.size();
  };
  const size_t pos[4] = {at("a"), at("b"), at("x"), at("y")};
  int num[4];
  for (int i = 0; i < 4; ++i) {
    if (pos[i] == std::string::npos) return std::nullopt;
    num[i] = std::atoi(mapping.c_str() + pos[i]);
  }
  if (num[0] > num[1]) return std::nullopt;
  std::string out;
  size_t from = 0;
  for (size_t i = 0; i < mapping.size();) {
    int k = -1;
    for (int j = 0; j < 4; ++j)
      if (pos[j] == i) k = j;
    if (k < 0) {
      ++i;
      continue;
    }
    out += mapping.substr(from, i - from) + std::to_string(num[k ^ 1]);   // a <-> b, x <-> y
    while (i < mapping.size() && mapping[i] >= '0' && mapping[i] <= '9') ++i;
    from = i;
  }
  return out + mapping.substr(from);
}

// `scancode`: SDL_Scancode of an SDL_KEYDOWN; `soft_keyboard_up`: the on-screen keyboard is showing (its own keys also send key events)
inline bool hardware_keyboard_key(int scancode, bool soft_keyboard_up) {
  if (soft_keyboard_up) return false;
  return (scancode >= 4 && scancode <= 99) || (scancode >= 224 && scancode <= 231);
}

// [3.7 Y-CILA] Y-MOB-1: does this pad press pick the hints' glyphs? Outside a match every press drives the UI. In a match the game's
// buttons go to the session and drive a player, not the UI: with an Xbox pad and a DualShock in one Party match, P2's play must not
// flip the hints P1 reads. There only a press the host acts on picks them: the select hold that opens the menu (`is_select`, also sent
// to the game), L3's matrix and the Son An key (`to_game` false).
inline bool pad_press_drives_ui(bool in_match, bool to_game, bool is_select) { return !in_match || !to_game || is_select; }

// [3.7 Y-CILA] Y-MOB-2 / Y-MOB-3: a hardware keyboard attached now, as Android's Java side reports it (android_keyboard.cpp): -1 = no report
// yet (and every other platform), 0 = none, 1 = one is attached. Written by the Java thread, read by the host loop.
inline std::atomic<int> g_hw_keyboard_state{-1};

// the keyboard page shows when the Java side says a keyboard is attached; without its report, Y-MOBIL's first-key latch decides
inline bool hardware_keyboard_present(int java_state, bool key_latch) { return java_state >= 0 ? java_state > 0 : key_latch; }

// [3.7 Q-IOS3] the platform's own short tick for the touch buttons (iOS: ios/app/src/ios_input.mm; the host's SDL haptics know Android only),
// and whether this device can vibrate at all (an iPad cannot: «Dokununca titreşsin» is not offered there)
inline std::atomic<void (*)()> g_touch_tick{nullptr};
inline std::atomic<bool> g_no_vibrator{false};
// a match (or a replay) is on the screen: iOS dims the home indicator and asks for a second swipe at the edges meanwhile (ios/app/src/ios_screen.mm)
inline std::atomic<bool> g_match_on_screen{false};
// [3.7 Q-KOL] TEST channel of the iOS app only (ios/app/src/ios_fake_pads.mm): the debug port's `gcpad` verb, a controller as the GameController
// framework hands it to SDL's own driver (the `vpad` verb's pads are SDL's and never pass that driver). Null everywhere else
inline std::atomic<std::string (*)(const std::string& line)> g_gcpad_command{nullptr};

}  // namespace blt2::host
