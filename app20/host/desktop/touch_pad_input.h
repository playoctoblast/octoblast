// app20/host/desktop/touch_pad_input.h -- [MUI-2] the touch router of a mobile host: fingers -> the on-screen controller, the DS
// touch screen, or the UI. Pure logic like input_router.h: SDL events in, effects out; no window, no session, no joystick is touched
// here, so tests/host_tests.cpp drives it with synthetic events (docs/v35/MUI-2.md).
//
// Rules (ruling 176 and the brief):
//   * Every finger is routed by its id, decided when it goes down, and keeps that owner until it lifts:
//       - on the controller's stick (a fixed ring, capture 1.5 radii) -> that finger IS the stick, wherever it moves afterwards;
//       - on a button (hit radius >= 24 dp) -> that button is held while the finger is down (a finger never slides to another button);
//       - elsewhere in the controller's rectangles -> a dead finger: nothing, and never the DS picture or the UI;
//       - on the lower half of the DS picture -> the DS touch screen (one finger at a time; the first holds it), in every layout and
//         rotation; the top half of the picture swallows the finger;
//       - anywhere else -> not ours: the synthetic mouse SDL makes of the first finger carries it to ImGui as before.
//   * SDL makes a mouse of the first finger (SDL_TOUCH_MOUSEID). That mouse is swallowed when its press lies in the controller's
//     rectangles or on the picture, so a finger on the controller never also clicks the UI under it. A real mouse is not touched.
//   * The stick feeds the four D-pad buttons of an SDL virtual joystick, the buttons feed A / B / Y / RIGHTSHOULDER / LEFTSHOULDER
//     of the same pad (the existing pad path carries them to the game); push-to-talk is the host's (voice) flag.
//   * Nothing is routed unless the host says the match is live and routes keys to the game (`active`); every held thing is released
//     when that stops, when the layout changes (rotation) or when the app loses focus.
//   * [3.7 T-DPAD, Q-CUBUK] "Yön tuşu: Serbest" (set_floating): the stick is the floating one of ui/touch_pad.h (touch_float_*): a finger down
//     in the movement area (not on a button) opens the ring under it; after the lift the ring stays there until the next touch, or until the
//     layout, the match or the menu changes. A stick direction that changes to another direction (not to none) asks for the same short haptic
//     tick as a button (ruling 358), in both modes.
#pragma once

#include <SDL.h>

#include <atomic>
#include <map>
#include <vector>

#include "app/app_api.h"
#include "host/desktop/input_router.h"
#include "ui/touch_pad.h"
#include "ui/ui_input.h"

namespace blt2::host {

// The soft keyboard's height over the bottom of the window, framebuffer pixels (0 = hidden). Written by the platform layer (Android:
// OctoblastActivity's insets listener through JNI; iOS later), read by the host loop into UiWindow::kb_inset_px every frame.
extern std::atomic<int> g_keyboard_inset_px;

struct TouchEffects {
  struct VButton {
    int sdl_button;   // SDL_GameControllerButton
    bool down;
  };
  std::vector<VButton> buttons;      // the virtual pad's button changes, in order
  std::vector<SDL_Event> session;    // mouse events for the game's touch screen (coordinates already in the stacked 256x384 canvas)
  bool haptic = false;               // a controller button went down, or [T-DPAD] the stick took another direction: one short tick
  int talk = -1;                     // push-to-talk: -1 unchanged, 0 released, 1 held
};

class TouchPadInput {
 public:
  // Once per frame (and again whenever the layout may have changed): the geometry in framebuffer pixels. `controller` = the
  // controller is drawn (a layout with rectangles and the mode says so); `active` = the match routes input to the game.
  // A change of the window, the rectangles or `active` releases everything held (into `fx`).
  void set_frame(const TouchLayout& layout, const UiRect& ds, int fb_w, int fb_h, bool controller, bool active, TouchEffects* fx);

  // [3.5 SONAN-DAR REV-DAR-A] the UI's claim on the picture's area (the narrow Son An board): a finger down inside it (and outside the
  // controller) is not ours (Owner::Other): the synthetic mouse reaches ImGui, never the DS stylus, and it is not a dead finger.
  void set_shield(const InputShield& s) { shield_ = s; }

  // [3.7 T-DPAD] the player's "Yön tuşu" (false = Sabit, the default; true = Serbest). A change releases everything held (into `fx`).
  void set_floating(bool on, TouchEffects* fx);
  bool floating() const { return floating_; }
  // the floating ring's centre as it is drawn, held or at rest (framebuffer pixels), and the centre the directions are measured from
  float pivot_x() const { return placed_ ? fstick_.px : layout_.fhx; }
  float pivot_y() const { return placed_ ? fstick_.py : layout_.fhy; }
  const TouchFloatStick& float_stick() const { return fstick_; }
  bool float_placed() const { return placed_; }
  float knob_x() const { return knob_x_; }   // ring radii (of the mode's ring)
  float knob_y() const { return knob_y_; }

  // One SDL event. Returns true when the event is consumed (the caller must not give it to ImGui or the input router).
  bool handle(const SDL_Event& e, TouchEffects* fx);

  // Everything up: used by set_frame, focus loss, stop.
  void release_all(TouchEffects* fx);

  // What the UI draws (pressed looks, the stick knob).
  UiTouchPad ui_state() const;

  bool stick_held() const { return stick_finger_ != kNone; }
  int fingers() const { return int(fingers_.size()); }
  uint8_t buttons_down_mask() const { return mask_; }
  uint8_t stick_dirs() const { return dirs_; }
  // the last finger event seen (framebuffer pixels): the automation `touch` verb, and the gate's calibration of its injected touches
  struct LastFinger {
    int type = 0;   // SDL_FINGERDOWN / MOTION / UP, 0 = none yet
    float x = 0, y = 0;
    uint64_t count = 0;
  };
  const LastFinger& last_finger() const { return last_; }
  const TouchLayout& layout() const { return layout_; }
  const UiRect& ds() const { return ds_; }
  bool controller_on() const { return controller_; }

  static bool is_touch_mouse(const SDL_Event& e);

 private:
  static constexpr SDL_FingerID kNone = -1;
  enum class Owner : uint8_t { Stick, Button, Ds, Dead, Other };
  struct Finger {
    Owner owner = Owner::Other;
    int btn = -1;
  };
  void finger_down(SDL_FingerID id, float x, float y, Uint32 ms, TouchEffects* fx);   // ms = the event's time ([Q-CUBUK] «kaydırma»)
  void finger_move(SDL_FingerID id, float x, float y, Uint32 ms, TouchEffects* fx);
  void finger_up(SDL_FingerID id, float x, float y, TouchEffects* fx);
  void set_stick(uint8_t dirs, TouchEffects* fx);
  void set_button(int b, bool down, TouchEffects* fx);
  void ds_event(Uint32 type, float x, float y, TouchEffects* fx);
  bool in_picture(float x, float y) const;
  bool ui_card_at(float x, float y) const;
  bool swallow_mouse_press(float x, float y) const;

  TouchLayout layout_;
  UiRect ds_{};
  int fb_w_ = 0, fb_h_ = 0;
  bool controller_ = false;
  bool active_ = false;
  std::map<SDL_FingerID, Finger> fingers_;
  SDL_FingerID stick_finger_ = kNone;
  SDL_FingerID ds_finger_ = kNone;
  float knob_x_ = 0, knob_y_ = 0;
  uint8_t dirs_ = 0;                 // held stick directions (touch_pad.h kStick*)
  uint8_t mask_ = 0;                 // held controller buttons, bit (1 << TouchBtn)
  int btn_count_[size_t(TouchBtn::Count)] = {};
  bool mouse_swallowed_ = false;
  InputShield shield_;
  LastFinger last_;
  bool floating_ = false;            // [T-DPAD] "Yön tuşu: Serbest"
  TouchFloatStick fstick_;           // [T-DPAD] the floating stick's ring (new when a stick finger goes down)
  bool placed_ = false;              // [Q-CUBUK] a finger has put the ring somewhere since the layout, the match or the menu changed
};

// The SDL controller button a TouchBtn feeds (Talk has none: -1, the host's voice flag).
int touch_sdl_button(TouchBtn b);

// [3.7 Q-TABLETKOL] a touch button (its SDL button by label: bomb = SDL A = DS A) as the button that means the same DS key in the pad map `map`
// (P1's map of a match that a pad started: touch took P1 over when that pad left). -1: none (a direction, where only the stick walks).
// (Inline: ui_host builds this file's .cpp without the app layer.)
inline int touch_through_map(const app::PadBindings& map, int sdl_button) {
  const char* ds = nullptr;
  switch (sdl_button) {
    case SDL_CONTROLLER_BUTTON_A: ds = "A"; break;
    case SDL_CONTROLLER_BUTTON_B: ds = "B"; break;
    case SDL_CONTROLLER_BUTTON_X: ds = "X"; break;
    case SDL_CONTROLLER_BUTTON_Y: ds = "Y"; break;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: ds = "L"; break;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: ds = "R"; break;
    default: return map.movement == "lstick" ? -1 : sdl_button;
  }
  return int(SDL_GameControllerGetButtonFromString(map.get(ds).c_str()));
}

}  // namespace blt2::host
