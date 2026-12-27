// app20/host/switch/switch_buttons.h -- v3 Switch polish (docs/V3_SWITCH_POLISH.md §3): what each Switch button does in
// this host, and the Switch's voice push-to-talk default.
//
// Owner instruction (RC2 console session, KS-ZR): ZR is the docked touch key, and the voice mode that may come to the
// Switch later must not use ZR. Voice is desktop only today (PLAN 8.1 ruling 54: host/switch links no voice and the UI
// shows none), and its shared default pad button is the right trigger (app/app_api.h voice_ptt_pad = "righttrigger",
// "RT / ZR"; an identity input, so this branch does not touch it). This file gives the Switch its own default, ZL, and the
// rule a Switch voice host applies to the stored setting: never ZR, never a button the game, the Tab menu or the stylus
// already uses. The default is one constant (kVoicePttDefault): the owner can change it.
//
// Button names are SDL GameController names as devkitPro's SDL2 maps the Switch ("Switch Controller": a = B (south),
// b = A (east), x = Y (west), y = X (north), leftshoulder = L, rightshoulder = R, lefttrigger = ZL, righttrigger = ZR,
// back = −, start = +, leftstick / rightstick = the stick clicks, dpad*). HOME and Capture never reach the app.
//
// Portable (no libnx, no SDL): the host tests run it (tests/test_switch_buttons.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace blt2::switch_host::buttons {

constexpr const char* kStylusTouchButton = "righttrigger";   // ZR: the docked touch key (docked_stylus.h)
constexpr const char* kTabMenuButton = "back";               // −: held 0.6 s opens the Tab menu (Ana ekran: the quit card)
constexpr const char* kVoicePttDefault = "lefttrigger";      // ZL: the Switch push-to-talk default (owner may change it)

enum class Role : uint8_t {
  Free,      // nothing in this host uses it
  Game,      // a DS key in P1's map (Kontroller), or the D-pad as movement
  TabMenu,   // − (the Tab menu / quit chord; also DS Select in the default map)
  Stylus,    // ZR, the touch key of the right-stick stylus
  System,    // guide: never delivered to the app
};

// P1's DS map as SDL button names (app::PadBindings: a, b, x, y, l, r, start, select) and its movement setting
// ("dpad" | "lstick" | "both"). game_map_of() fills it from any struct with those members.
struct GameMap {
  std::array<std::string, 8> keys{{"b", "a", "y", "x", "leftshoulder", "rightshoulder", "start", "back"}};
  std::string movement = "both";
};

template <class Bindings>
GameMap game_map_of(const Bindings& p) {
  GameMap g;
  g.keys = {{p.a, p.b, p.x, p.y, p.l, p.r, p.start, p.select}};
  g.movement = p.movement;
  return g;
}

Role role_of(const std::string& sdl_name, const GameMap& p1);
const char* role_name(Role r);

// The Nintendo label of an SDL button name on the Switch: "ZL", "ZR", "A", "−", ...; "?" when unknown.
const char* switch_label(const std::string& sdl_name);

// The push-to-talk pad button a Switch voice host uses for this setting: the setting itself when it is a known button
// that nothing else uses; otherwise kVoicePttDefault when that is free; otherwise "" (no pad push-to-talk: the player
// rebinds it, or uses "Hep açık").
std::string voice_ptt_for_switch(const std::string& setting, const GameMap& p1);

}  // namespace blt2::switch_host::buttons
