// app20/host/switch/docked_stylus.h -- KS-ZR (v3 Switch polish, docs/V3_SWITCH_POLISH.md §2): the right-stick stylus with
// ZR as the touch key on the lower DS screen, and the cursor that shows where ZR touches.
//
// Console finding KS-ZR (RC2, 1 Nov): docked, "ZR does not act as touch, it feels like Right + A". The stylus already
// worked: the right stick moved an invisible point (it started at the centre of the lower screen) and ZR touched the
// game there, so the game reacted to a touch the player could not see. ZR itself never becomes a DS key: SDL presents
// the Switch's digital ZR as the right trigger axis (devkitPro SDL2 mapping "righttrigger:b9", 0 or 32767), the room /
// single-player input path reads only buttons and the left stick, and party mode reads the triggers only when a player's
// input config maps them. The fix is the visible cursor; ZR stays the touch key (owner: the docked touch key is ZR).
//
// Portable (no libnx, no SDL, no ImGui): the host tests run it (tests/test_docked_stylus.cpp). main_switch.cpp feeds it
// the pad's axes once per frame while the match owns the input and draws the cursor with ImGui.
#pragma once

#include <cstdint>

namespace blt2::switch_host::stylus {

constexpr int kRightStickDead = 6000;       // |axis| at or below this: no motion (the value the host used since phase A)
constexpr int kTriggerPress = 16000;        // ZR counts as held above this (the digital ZR reads 0 or 32767)
constexpr float kSpeedPxPerSec = 180.0f;    // DS pixels per second at full deflection (phase A value)
constexpr float kActiveHoldSec = 2.0f;      // handheld: the cursor counts as "in use" this long after the last motion or ZR
// [v3 r-host] PLAN 8.1 ruling 85: docked, the cursor shows only while it is used. It stays fully visible this long after
// the last right-stick motion or ZR touch, then fades out over kDockedFadeSec, and is back at once on the next use.
constexpr float kDockedShowSec = 3.0f;
constexpr float kDockedFadeSec = 0.3f;
constexpr float kIdleNever = 1.0e9f;        // idle_s before the stylus was used, or after a finger touched

enum class TouchEvent : uint8_t { None, Down, Move, Up };

struct State {
  float x = 128.0f;        // lower DS screen pixels, 0..255; starts at the centre (as before)
  float y = 96.0f;         // 0..191
  bool touching = false;   // ZR is held: the game sees a touch at (x, y)
  float idle_s = kIdleNever;   // seconds since the right stick moved or ZR was down
};

// One touch for the game. ds_y is 0..191 on the lower screen; the host adds 192 (the session's two-screen coordinates).
struct Step {
  TouchEvent ev = TouchEvent::None;
  int ds_x = 0;
  int ds_y = 0;
};

int ds_x(const State& s);   // the integer DS pixel the cursor stands on (clamped)
int ds_y(const State& s);

// One frame: right stick (rx, ry) and the right trigger (zr) as SDL reads them, dt in seconds. Moves the point, then
// returns the touch the game gets: Down on the press, Move every frame while held, Up on the release (unchanged from the
// phase-A host code it replaces).
Step step(State& s, int rx, int ry, int zr, float dt);

// The match stopped owning the input (Tab menu, leave card, a replay bar): an Up when a ZR touch is held.
Step release(State& s);

// A finger touched the screen (handheld): the stylus is not what the player uses now; the cursor hides.
void note_finger(State& s);

struct CursorLook {
  bool visible = false;
  float alpha = 0.0f;
  bool pressed = false;   // ZR held: drawn filled
};

// Docked ([v3 r-host] ruling 85): visible while ZR is held and up to kDockedShowSec after the last motion or touch, then
// fading out over kDockedFadeSec (alpha 1 -> 0), hidden after that and before the first use; the next motion or ZR press
// shows it at full alpha at once. Handheld (unchanged): only while the stylus is in use (kActiveHoldSec), no fade.
CursorLook cursor_look(const State& s, bool docked);

struct Point {
  float x = 0.0f;
  float y = 0.0f;
};

// The cursor's centre in window pixels for the lower DS screen drawn at (rx, ry, rw, rh): the centre of the DS pixel the
// touch lands on.
Point cursor_point(const State& s, int rx, int ry, int rw, int rh);

// The cursor's radius in window pixels: about 7 DS pixels, at least 8 and at most 24 window pixels.
float cursor_radius(int rw);

}  // namespace blt2::switch_host::stylus
