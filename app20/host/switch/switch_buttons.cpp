// app20/host/switch/switch_buttons.cpp -- see switch_buttons.h (v3 Switch polish).
#include "switch_buttons.h"

namespace blt2::switch_host::buttons {
namespace {

struct Label {
  const char* sdl;
  const char* nintendo;
};

// devkitPro SDL2 "Switch Controller" mapping (a:b1 b:b0 x:b3 y:b2 ...): SDL's positional names to the printed labels
constexpr Label kLabels[] = {
    {"a", "B"},          {"b", "A"},           {"x", "Y"},           {"y", "X"},
    {"back", "\xE2\x88\x92"},   // − (U+2212)
    {"start", "+"},      {"guide", "HOME"},    {"leftstick", "L3"},  {"rightstick", "R3"},
    {"leftshoulder", "L"}, {"rightshoulder", "R"}, {"lefttrigger", "ZL"}, {"righttrigger", "ZR"},
    {"dpup", "\xE2\x86\x91"},     {"dpdown", "\xE2\x86\x93"},   // ↑ ↓
    {"dpleft", "\xE2\x86\x90"},   {"dpright", "\xE2\x86\x92"},  // ← →
};

bool known(const std::string& n) {
  for (const Label& l : kLabels) {
    if (n == l.sdl) return true;
  }
  return false;
}

bool is_dpad(const std::string& n) { return n == "dpup" || n == "dpdown" || n == "dpleft" || n == "dpright"; }

}  // namespace

Role role_of(const std::string& n, const GameMap& p1) {
  if (n == kStylusTouchButton) return Role::Stylus;
  if (n == kTabMenuButton) return Role::TabMenu;
  if (n == "guide") return Role::System;
  for (const std::string& k : p1.keys) {
    if (!k.empty() && k == n) return Role::Game;
  }
  // the D-pad moves unless the map says "lstick" (sdl_io_switch.cpp: move_mode 2 skips the D-pad bits)
  if (is_dpad(n) && p1.movement != "lstick") return Role::Game;
  return Role::Free;
}

const char* role_name(Role r) {
  switch (r) {
    case Role::Free: return "free";
    case Role::Game: return "game";
    case Role::TabMenu: return "tab-menu";
    case Role::Stylus: return "stylus";
    case Role::System: return "system";
  }
  return "?";
}

const char* switch_label(const std::string& n) {
  for (const Label& l : kLabels) {
    if (n == l.sdl) return l.nintendo;
  }
  return "?";
}

std::string voice_ptt_for_switch(const std::string& setting, const GameMap& p1) {
  if (known(setting) && role_of(setting, p1) == Role::Free) return setting;
  if (role_of(kVoicePttDefault, p1) == Role::Free) return kVoicePttDefault;
  return std::string();
}

}  // namespace blt2::switch_host::buttons
