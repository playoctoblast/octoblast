// app20/tests/ui_host/real_input.h -- [3.5 SONAN-DAR REV-DAR-A] the REAL host input classes (host/desktop/touch_pad_input.*, input_router.*)
// in front of ui_host's ImGui: with --real-input every SDL event of the window and of the pad script's "rtouch / rclick / rbomb" verbs
// goes through TouchPadInput (a phone: fingers) and InputRouter (a mouse, and the synthetic mouse of a finger) in route mode Match, with
// the narrow Son An board's input shield (ui::sonan_input_shield()) set as the host sets it, and only what those classes pass on reaches
// ImGui. Counted: DS stylus presses that would reach the game's session, and A (bomb) presses of the virtual pad.
#pragma once

#include <SDL.h>

#include "host/desktop/input_router.h"
#include "host/desktop/touch_pad_input.h"
#include "ui/ui_input.h"

namespace blt2::tools {

struct RealInput {
  bool on = false;
  bool mobile = false;            // a phone / tablet platform: fingers go through TouchPadInput
  int stylus = 0;                 // DS stylus presses that reached the session since the last check
  int a_press = 0;                // the virtual pad's A (the bomb button) presses since the last check
  float bomb_x = 0, bomb_y = 0;   // the bomb button's centre (framebuffer pixels), valid with the controller
  bool have_bomb = false;
  host::TouchPadInput touch;
  host::InputRouter router;
  UiRect ds_{};

  // after the frame's `in` is complete (window size, ds_rect): this frame's geometry for the NEXT frame's events
  void geometry(const UiFrameInput& in);
  // before the events: the board's claim of the last draw()
  void shield();
  // one SDL event: true = give it to ImGui
  bool route(const SDL_Event& e, double now_s);
};

}  // namespace blt2::tools
