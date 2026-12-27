// app20/ui/stick_nav.h -- [W5-CILAUI] Q-2: the left stick moves the menu focus like the D-pad (header only, no ImGui state).
//
// ImGui 1.92's gamepad navigation reads the D-pad only; the left stick scrolls windows and nothing else, so on the Switch (and
// for anyone using the stick) the focus never moved with it. A host that feeds pads to ImGui (host/switch/main_switch.cpp
// feed_switch_gamepad_to_imgui; ui_host's "stick" pad step) runs the stick through StickNav and ORs the result into the D-pad
// keys it sends. ImGui then does the rest with its own key repeat (first press, a 0.275 s delay, then a repeat every 50 ms), so
// holding the stick walks the focus along; nothing here keeps time.
//   * dead zone with hysteresis: a direction starts at 0.55 of the throw and ends below 0.35 (a Joy-Con that rests at 0.1 to
//     0.2 never moves anything, a stick that wobbles around one number does not flicker);
//   * one direction at a time: the axis with the larger deflection wins, so a thumb that drifts up while pushing right does
//     not move the focus up; it leaves the current direction only when the other axis is clearly larger (> 1.25x) and past
//     the start threshold;
//   * the LStick analog keys are sent for that one direction only (and the same moment as the D-pad key), so a slider's
//     claim_left_right (widgets.cpp) counts one step, not a D-pad step and a stick step.
// Sliders keep working: the slider claims left and right on its item, Up and Down still leave it.
//   * [v3.1 CILA2-SW] REV-CILAUI-2: reset() (the host calls it on every frame the UI does not own the pads: match play, the
//     inline keyboard, key listening) arms a latch: no direction starts until the stick has once been below kOff on both
//     axes. A stick still held when the UI takes the pads back (a match ends, the inline keyboard closes, the leave-guard
//     card opens on B) moves nothing; the thumb has to let go first.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>

#include "imgui.h"

namespace blt2::ui {

struct StickKeys {
  bool left = false, right = false, up = false, down = false;
  float a_left = 0, a_right = 0, a_up = 0, a_down = 0;   // 0..1 analog value of the one active direction
};

class StickNav {
 public:
  static constexpr float kOn = 0.55f;    // a direction starts beyond this
  static constexpr float kOff = 0.35f;   // and ends below this
  static constexpr float kSwitch = 1.25f;   // the other axis must be this much larger to take over

  // x: -1 left .. +1 right, y: -1 up .. +1 down (SDL's axes divided by 32767)
  StickKeys update(float x, float y) {
    const float ax = std::fabs(x), ay = std::fabs(y);
    if (latched_) {   // [v3.1 CILA2-SW] held through reset(): wait for the release before anything starts
      if (ax >= kOff || ay >= kOff) return StickKeys{};
      latched_ = false;
    }
    if (dir_ != None) {
      const bool horiz = dir_ == Left || dir_ == Right;
      const float along = horiz ? (dir_ == Left ? -x : x) : (dir_ == Up ? -y : y);
      const float other = horiz ? ay : ax;
      if (along < kOff) dir_ = None;                                   // released (or flipped past the centre)
      else if (other > kOn && other > along * kSwitch) dir_ = None;    // the thumb turned the corner: re-pick below
    }
    if (dir_ == None && std::max(ax, ay) >= kOn) {
      dir_ = ax >= ay ? (x < 0 ? Left : Right) : (y < 0 ? Up : Down);
    }
    StickKeys k;
    const float mag = dir_ == Left ? -x : dir_ == Right ? x : dir_ == Up ? -y : dir_ == Down ? y : 0.0f;
    const float a = std::clamp((mag - kOff) / (1.0f - kOff), 0.0f, 1.0f);
    switch (dir_) {
      case Left: k.left = true, k.a_left = a; break;
      case Right: k.right = true, k.a_right = a; break;
      case Up: k.up = true, k.a_up = a; break;
      case Down: k.down = true, k.a_down = a; break;
      case None: break;
    }
    return k;
  }
  // the UI does not own the pads (this frame): forget the direction and wait for a release (latched_)
  void reset() {
    dir_ = None;
    latched_ = true;
  }

 private:
  enum Dir { None, Left, Right, Up, Down } dir_ = None;
  bool latched_ = false;   // [v3.1 CILA2-SW] set by reset(), cleared once both axes are below kOff
};

// The keys a host sends for one pad frame: the D-pad keys are the real D-pad OR the stick's direction, the LStick analog keys
// are the stick's one direction only. (The Switch host and ui_host's "stick" step both call this.)
inline void emit_dpad_and_stick_keys(ImGuiIO& io, const StickKeys& s, bool d_up, bool d_down, bool d_left, bool d_right) {
  io.AddKeyEvent(ImGuiKey_GamepadDpadUp, d_up || s.up);
  io.AddKeyEvent(ImGuiKey_GamepadDpadDown, d_down || s.down);
  io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, d_left || s.left);
  io.AddKeyEvent(ImGuiKey_GamepadDpadRight, d_right || s.right);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, s.left, s.a_left);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, s.right, s.a_right);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, s.up, s.a_up);
  io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, s.down, s.a_down);
}

// [DPAD-STICK] (17 Nov 2026: the left stick navigates too): desktop and Android. The SDL2 backend's own pad update
// (third_party/imgui/backends/imgui_impl_sdl2.cpp ImGui_ImplSDL2_UpdateGamepads) runs the left stick of the connected pads through
// one StickNav and sends emit_dpad_and_stick_keys, exactly what the Switch host does, while stick_nav_enabled() is true. ui::draw
// sets it every frame: on for the menus of the desktop and Android hosts, off while a match is played (Booting, Match: the game owns
// the stick through SDL events; the backend then sends the keys the way it always did) and off for the Switch and the PS4, whose
// hosts feed ImGui themselves. A stick that is still held when the flag turns on again moves nothing until it was let go (reset()).
inline std::atomic<bool>& stick_nav_enabled() {
  static std::atomic<bool> on{false};
  return on;
}
inline StickNav& backend_stick_nav() {
  static StickNav nav;
  return nav;
}

}  // namespace blt2::ui
