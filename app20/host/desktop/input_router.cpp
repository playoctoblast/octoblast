// app20/host/desktop/input_router.cpp -- see input_router.h (track A).
#include "host/desktop/input_router.h"

#include <algorithm>

namespace blt2::host {

RouteMode route_mode(AppState state, bool listening, bool confirm) {
  switch (state) {
    case AppState::Match: return confirm ? RouteMode::MatchMenu : RouteMode::Match;
    case AppState::MatchMenu: return listening ? RouteMode::Listening : RouteMode::MatchMenu;   // [v3-voice] the Tab menu's
                                                                                                   // push-to-talk rebinding
    case AppState::Booting: return RouteMode::Booting;
    default: return listening ? RouteMode::Listening : RouteMode::Ui;
  }
}

bool InputRouter::on_touch_screen(int x, int y, const UiRect& ds) {
  return ds.w > 0 && ds.h > 0 && x >= ds.x && x < ds.x + ds.w && y >= ds.y + ds.h / 2 && y < ds.y + ds.h;
}

void InputRouter::to_ds_canvas(int x, int y, const UiRect& ds, int* cx, int* cy) {
  const int w = std::max(1, ds.w), h = std::max(1, ds.h);
  *cx = std::clamp((x - ds.x) * 256 / w, 0, 255);
  *cy = std::clamp((y - ds.y) * 384 / h, 0, 383);
}

namespace {

bool global_key(const SDL_KeyboardEvent& k, HostAction* a) {
  const SDL_Keycode sym = k.keysym.sym;
  const Uint16 mod = k.keysym.mod;
  if (k.keysym.scancode == SDL_SCANCODE_F11) {
    *a = HostAction::ToggleFullscreen;
    return true;
  }
  const SDL_Scancode sc = k.keysym.scancode;
  if ((sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) && (mod & KMOD_ALT)) {
    *a = HostAction::ToggleFullscreen;
    return true;
  }
  // Q by its key (AZERTY's Q is elsewhere); by position only when the layout gave no keycode
  if ((sym == SDLK_q || (sym == SDLK_UNKNOWN && sc == SDL_SCANCODE_Q)) && (mod & (KMOD_CTRL | KMOD_GUI))) {
    *a = HostAction::Quit;
    return true;
  }
  return false;
}

}  // namespace

Route InputRouter::route(const SDL_Event& e, RouteMode mode, const UiRect& ds, double now_s) {
  Route r;
  r.session_event = e;
  const bool match = mode == RouteMode::Match;
  const bool session_live = match || mode == RouteMode::MatchMenu || mode == RouteMode::Booting;
  switch (e.type) {
    case SDL_QUIT:
      r.action = HostAction::Quit;
      break;
    case SDL_WINDOWEVENT:
      r.to_imgui = true;
      if (e.window.event == SDL_WINDOWEVENT_CLOSE) r.action = HostAction::Quit;
      if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST || e.window.event == SDL_WINDOWEVENT_LEAVE) {
        // the game must not keep a held touch when the pointer leaves (wp2 poll_events)
        if (touching_ && session_live) {
          r.to_session = true;
          r.session_event = SDL_Event{};
          r.session_event.type = SDL_MOUSEBUTTONUP;
          r.session_event.button.button = SDL_BUTTON_LEFT;
          r.session_event.button.state = SDL_RELEASED;
          touching_ = false;
        }
      }
      break;
    case SDL_KEYDOWN: {
      HostAction a = HostAction::None;
      if (global_key(e.key, &a)) {
        if (!e.key.repeat) r.action = a;
        break;   // host keys never reach ImGui or the game
      }
      switch (mode) {
        case RouteMode::Ui:
        case RouteMode::Booting:
        case RouteMode::MatchMenu: r.to_imgui = true; break;
        case RouteMode::Listening: r.to_app_raw = !e.key.repeat; break;
        case RouteMode::Match:
          if (e.key.keysym.scancode == SDL_SCANCODE_TAB) {
            if (!e.key.repeat) r.action = HostAction::OpenMenu;   // Tab never reaches the game
          } else if (matris_key_ != SDL_SCANCODE_UNKNOWN && e.key.keysym.scancode == matris_key_) {
            if (!e.key.repeat) r.action = HostAction::OpenMatrix;   // [KUCUK-2] a free key: the UI decides; the game never sees it
          } else if (sonan_key_ != SDL_SCANCODE_UNKNOWN && e.key.keysym.scancode == sonan_key_) {
            if (!e.key.repeat) r.action = HostAction::SonanHide;   // [3.6 DAR-2] the Son An board's key: the UI decides; the game never sees it
          } else {
            r.to_session = true;
          }
          break;
      }
      break;
    }
    case SDL_KEYUP: {
      // releases go everywhere, except the host's own keys: Tab (the menu) and F11 never reach the game at all
      const SDL_Scancode sc = e.key.keysym.scancode;
      r.to_imgui = true;
      r.to_session = session_live && sc != SDL_SCANCODE_TAB && sc != SDL_SCANCODE_F11 &&
                     !(match && matris_key_ != SDL_SCANCODE_UNKNOWN && sc == matris_key_) &&   // [KUCUK-2]
                     !(match && sonan_key_ != SDL_SCANCODE_UNKNOWN && sc == sonan_key_);     // [3.6 DAR-2]
      break;
    }
    case SDL_TEXTINPUT:
    case SDL_TEXTEDITING:
      r.to_imgui = mode == RouteMode::Ui || mode == RouteMode::Booting || mode == RouteMode::MatchMenu;
      break;
    case SDL_MOUSEMOTION:
      r.to_imgui = true;   // hover over the panels
      if (match && touching_) {
        r.to_session = true;
        to_ds_canvas(e.motion.x, e.motion.y, ds, &r.session_event.motion.x, &r.session_event.motion.y);
      }
      break;
    case SDL_MOUSEBUTTONDOWN:
      if (match && e.button.button == SDL_BUTTON_LEFT && on_touch_screen(e.button.x, e.button.y, ds) &&
          !shield_.contains(float(e.button.x), float(e.button.y))) {   // [REV-DAR-A] the narrow Son An board is the UI's
        r.to_session = true;   // the game's touch screen; the UI never sees this press
        touching_ = true;
        to_ds_canvas(e.button.x, e.button.y, ds, &r.session_event.button.x, &r.session_event.button.y);
      } else {
        r.to_imgui = true;
      }
      break;
    case SDL_MOUSEBUTTONUP:
      r.to_imgui = true;
      if (session_live && e.button.button == SDL_BUTTON_LEFT && touching_) {
        r.to_session = true;
        touching_ = false;
        to_ds_canvas(e.button.x, e.button.y, ds, &r.session_event.button.x, &r.session_event.button.y);
      }
      break;
    case SDL_MOUSEWHEEL:
      r.to_imgui = true;
      break;
    case SDL_CONTROLLERDEVICEADDED:
    case SDL_CONTROLLERDEVICEREMOVED:
    case SDL_CONTROLLERDEVICEREMAPPED:
      // everybody keeps a pad list: ImGui's backend (navigation), the session (party.cpp), the app (Parti, Kontroller)
      r.to_imgui = true;
      r.to_session = session_live;
      r.to_app_raw = e.type != SDL_CONTROLLERDEVICEREMAPPED;
      if (e.type == SDL_CONTROLLERDEVICEREMOVED) select_down_.erase(e.cdevice.which);
      break;
    case SDL_CONTROLLERBUTTONDOWN:
      if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) select_down_.emplace(e.cbutton.which, now_s);
      switch (mode) {
        case RouteMode::Ui: r.to_app_raw = true; break;          // ImGui reads the pad itself (backend polling)
        case RouteMode::Listening: r.to_app_raw = true; break;   // ImGui's pad navigation is off while listening
        case RouteMode::Booting: break;
        case RouteMode::Match:
          if (matris_pad_ && e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK) r.action = HostAction::OpenMatrix;   // [KUCUK-2] L3: never the game's
          else if (sonan_pad_ != SDL_CONTROLLER_BUTTON_INVALID && e.cbutton.button == sonan_pad_) r.action = HostAction::SonanHide;   // [3.6 DAR-2] never the game's
          else r.to_session = true;
          break;
        case RouteMode::MatchMenu: break;                        // menu navigation through the backend
      }
      break;
    case SDL_CONTROLLERBUTTONUP:
      if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) select_down_.erase(e.cbutton.which);
      r.to_session = session_live;
      break;
    case SDL_CONTROLLERAXISMOTION:
      r.to_session = match;   // the left stick as D-pad lives in the session
      break;
    default:
      break;
  }
  return r;
}

float InputRouter::update_chord(RouteMode mode, double now_s, bool* fire) {
  *fire = false;
  if (mode != RouteMode::Match) {
    // a hold that started outside the match (or opened the menu) never counts: a fresh press is needed
    select_down_.clear();
    chord_fired_ = false;
    return 0.0f;
  }
  double held = 0;
  for (const auto& [id, since] : select_down_) held = std::max(held, now_s - since);
  if (select_down_.empty()) chord_fired_ = false;
  if (held >= kMenuChordS && !chord_fired_) {
    chord_fired_ = true;
    *fire = true;
    return 0.0f;
  }
  return chord_fired_ ? 0.0f : float(std::min(1.0, held / kMenuChordS));
}

}  // namespace blt2::host
