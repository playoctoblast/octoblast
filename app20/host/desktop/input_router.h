// app20/host/desktop/input_router.h -- the input routing table of docs/U3_PLAN.md 2.1, as pure logic (track A).
//
// One SDL event in, one decision out: which of ImGui, the EngineSession and AppMachine::on_raw_input get it, and
// which host action it triggers. No window, renderer or session is touched here, so tests/host_tests.cpp checks the
// whole table with synthetic SDL events.
//
//   mode        keyboard                                   pads                                  mouse / touch
//   Ui          all keys -> ImGui (Tab = focus move,       ImGui nav (backend, first pad);       ImGui
//               Enter/Space, Esc); text input -> ImGui     button presses -> app (party join)
//   Listening   key presses -> app only (rebinding)        presses -> app only                   ImGui
//   Booting     as Ui (the window shows the room, "Açılıyor…"); the game gets nothing but releases
//   Match       Tab -> open the menu, NEVER the game;      game; hold Select/- 0.6 s -> menu     lower DS screen -> game
//               every other key -> the game (DS bits)      [KUCUK-2] L3 -> "Patlatma skorları"   (touch, P1); else ImGui
//               [KUCUK-2] K -> "Patlatma skorları" (the UI decides whether it may open; neither reaches the game, and neither is taken
//               when the player bound it: set_matris())
//               [3.6 D-SAHIP-CEVAP DAR-2] R3 / H (rebindable) -> hide / show the Son An board (the UI decides; the game never sees it; set_sonan_hide())
//   MatchMenu   all -> ImGui; the game gets only releases  ImGui nav (every pad)                 ImGui
//               (also a Match while the leave guard asks, [v22-s1]; Listening while the Tab menu's voice page rebinds
//               push-to-talk, [v3-voice])
//   every mode  F11 and Alt+Enter -> fullscreen toggle; Ctrl/Cmd+Q and the window's close -> quit
//
// Releases (key up, button up) are given to every side that may have seen the press: a release never starts
// anything, and a missed one leaves a key stuck (in ImGui or in the game).
//
// Mouse coordinates: the host scales SDL's window points to framebuffer pixels before route(); route() then hands
// the session a copy in the stacked 256x384 DS canvas (the coordinates wp2 got from SDL_RenderSetLogicalSize).
#pragma once

#include <SDL.h>

#include <map>

#include "ui/ui_input.h"

namespace blt2::host {

enum class RouteMode : uint8_t { Ui, Listening, Booting, Match, MatchMenu };

// The mode for an app state. `listening` = UiControls::listening.active. [v22-s1] `confirm` = a card of the session is
// up over the match (UiLeaveGuard::asking): the match routes like the Tab menu (keys and pads -> ImGui, the game gets
// only releases) until it is answered.
RouteMode route_mode(AppState state, bool listening, bool confirm = false);

enum class HostAction : uint8_t { None, OpenMenu, ToggleFullscreen, Quit, OpenMatrix, SonanHide };   // [KUCUK-2] OpenMatrix: L3 / the key of "Patlatma skorları"; [3.6 DAR-2] SonanHide: R3 / the key that hides and shows the Son An board

struct Route {
  bool to_imgui = false;
  bool to_session = false;      // forward `session_event` (mouse coordinates already in the DS canvas)
  bool to_app_raw = false;      // translate to app::RawInput (key/pad press, pad plug/unplug)
  HostAction action = HostAction::None;
  SDL_Event session_event{};
};

// [3.5 SONAN-DAR REV-DAR-A] rectangles (framebuffer pixels) that belong to the UI even where they lie over the DS picture: the narrow Son An
// board's panel, or its "show" button once put away (ui::sonan_input_shield(), read by the host after each draw). A press inside is
// never the game's stylus (InputRouter) and never a dead finger or a stylus finger (TouchPadInput): it goes to ImGui.
struct InputShield {
  int n = 0;
  int r[2][4] = {};   // x0, y0, x1, y1 (exclusive)
  bool contains(float x, float y) const {
    for (int i = 0; i < n; ++i)
      if (x >= float(r[i][0]) && x < float(r[i][2]) && y >= float(r[i][1]) && y < float(r[i][3])) return true;
    return false;
  }
};

class InputRouter {
 public:
  // The UI's claim on the picture's area for the next events (set once per frame by the host; cleared = none).
  void set_shield(const InputShield& s) { shield_ = s; }
  const InputShield& shield() const { return shield_; }

  // [3.5 KUCUK-2, ruling 239] the "Patlatma skorları" shortcut: L3 on a pad (`pad`) and a key (SDL_SCANCODE_UNKNOWN = off). Set once per frame from
  // app/matris_keys.h; a key or button the player bound to the game or to push-to-talk is never taken here.
  void set_matris(bool pad, SDL_Scancode key) { matris_pad_ = pad, matris_key_ = key; }

  // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show shortcut: a pad button (SDL_CONTROLLER_BUTTON_INVALID = off) and a key (SDL_SCANCODE_UNKNOWN =
  // off), from app/sonan_keys.h (a key or button the player bound to the game, push-to-talk or the other shortcuts is never taken here)
  void set_sonan_hide(SDL_GameControllerButton pad, SDL_Scancode key) { sonan_pad_ = pad, sonan_key_ = key; }

  static constexpr double kMenuChordS = 0.6;   // hold Select/- (PLAN 9.3 proposal, U3_PLAN 2.1)

  // `ds_rect` = where the stacked DS picture is drawn (framebuffer pixels), `now_s` = monotonic seconds.
  Route route(const SDL_Event& e, RouteMode mode, const UiRect& ds_rect, double now_s);

  // Once per frame after the events: the Select-hold chord. Returns the ring progress 0..1 for
  // UiInputInfo::menu_chord_progress; sets *fire once when a pad held Select/- for kMenuChordS in Match.
  float update_chord(RouteMode mode, double now_s, bool* fire);

  // Whether a mouse press is on the game's touch screen (lower half of the DS rect).
  static bool on_touch_screen(int x, int y, const UiRect& ds);
  // Framebuffer pixel -> stacked 256x384 canvas.
  static void to_ds_canvas(int x, int y, const UiRect& ds, int* cx, int* cy);

 private:
  std::map<SDL_JoystickID, double> select_down_;   // pads holding Select/-, since when
  bool chord_fired_ = false;
  InputShield shield_;
  bool matris_pad_ = true;                         // [KUCUK-2]
  SDL_Scancode matris_key_ = SDL_SCANCODE_K;       // [KUCUK-2]
  SDL_GameControllerButton sonan_pad_ = SDL_CONTROLLER_BUTTON_RIGHTSTICK;   // [3.6 DAR-2]
  SDL_Scancode sonan_key_ = SDL_SCANCODE_H;                                 // [3.6 DAR-2]
  bool touching_ = false;                          // a press on the touch screen is being held (game owns the drag)
};

}  // namespace blt2::host
