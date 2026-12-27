// app20/tests/ui_host/real_input.cpp -- see real_input.h ([3.5 SONAN-DAR REV-DAR-A]).
#include "real_input.h"

#include <cstdlib>

#include "ui/ui.h"

namespace blt2::tools {

void RealInput::geometry(const UiFrameInput& in) {
  host::TouchEffects fx;
  ds_ = in.match.ds_rect;
  if (!mobile) {   // the desktop host: no touch router (touch_frame returns early), the mouse goes through InputRouter only
    touch.set_frame(TouchLayout{}, UiRect{}, 0, 0, false, false, &fx);
    have_bomb = false;
    return;
  }
  const UiMobileGeom g = ui_match_geom(in);
  const TouchLayout lay = touch_layout(g, false);
  const bool controller = !ui_pad_plays_p1(in);
  touch.set_frame(lay, in.match.ds_rect, in.window.fb_w, in.window.fb_h, controller, true, &fx);
  have_bomb = controller && lay.any;
  if (have_bomb) {
    const TouchDisc& b = lay.btn[size_t(TouchBtn::Bomb)];
    bomb_x = b.cx;
    bomb_y = b.cy;
  }
}

void RealInput::shield() {
  // negative control (the state before REV-DAR-A): BLT2_UIHOST_NOSHIELD=1 hands the routers no shield; the script must then FAIL
  const ui::SonanInputShield ss = std::getenv("BLT2_UIHOST_NOSHIELD") != nullptr ? ui::SonanInputShield{} : ui::sonan_input_shield();
  host::InputShield sh;
  sh.n = ss.n;
  for (int i = 0; i < 2; ++i)
    for (int k = 0; k < 4; ++k) sh.r[i][k] = ss.r[i][k];
  router.set_shield(sh);
  touch.set_shield(sh);
}

bool RealInput::route(const SDL_Event& e, double now_s) {
  if (!on) return true;
  host::TouchEffects fx;
  const bool consumed = touch.handle(e, &fx);
  for (const SDL_Event& s : fx.session)
    if (s.type == SDL_MOUSEBUTTONDOWN) ++stylus;
  for (const host::TouchEffects::VButton& b : fx.buttons)
    if (b.down && b.sdl_button == SDL_CONTROLLER_BUTTON_A) ++a_press;
  if (consumed) return false;
  const host::Route r = router.route(e, host::RouteMode::Match, ds_, now_s);
  if (r.to_session && r.session_event.type == SDL_MOUSEBUTTONDOWN) ++stylus;
  return r.to_imgui;
}

}  // namespace blt2::tools
