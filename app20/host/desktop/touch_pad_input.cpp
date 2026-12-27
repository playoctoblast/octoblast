// app20/host/desktop/touch_pad_input.cpp -- see touch_pad_input.h ([MUI-2]).
#include "host/desktop/touch_pad_input.h"

#include <algorithm>

#include "host/desktop/input_router.h"

namespace blt2::host {

std::atomic<int> g_keyboard_inset_px{0};

int touch_sdl_button(TouchBtn b) {
  switch (b) {
    case TouchBtn::Bomb: return SDL_CONTROLLER_BUTTON_A;
    case TouchBtn::Stop: return SDL_CONTROLLER_BUTTON_B;
    case TouchBtn::Y: return SDL_CONTROLLER_BUTTON_Y;
    case TouchBtn::R: return SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    case TouchBtn::L: return SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    default: return -1;
  }
}

bool TouchPadInput::is_touch_mouse(const SDL_Event& e) {
  switch (e.type) {
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: return e.button.which == SDL_TOUCH_MOUSEID;
    case SDL_MOUSEMOTION: return e.motion.which == SDL_TOUCH_MOUSEID;
    default: return false;
  }
}

void TouchPadInput::set_frame(const TouchLayout& layout, const UiRect& ds, int fb_w, int fb_h, bool controller, bool active, TouchEffects* fx) {
  const bool same = active == active_ && controller == controller_ && fb_w == fb_w_ && fb_h == fb_h_ && ds.x == ds_.x && ds.y == ds_.y &&
                    ds.w == ds_.w && ds.h == ds_.h && layout.stick.cx == layout_.stick.cx && layout.stick.cy == layout_.stick.cy &&
                    layout.any == layout_.any && layout.fr == layout_.fr && layout.btn[0].cx == layout_.btn[0].cx;
  if (!same) {
    release_all(fx);   // rotation, a pad that came, the menu opened: nothing stays held across it
    placed_ = false;   // [Q-CUBUK] ... and the floating ring starts at its start place again
  }
  layout_ = layout;
  ds_ = ds;
  fb_w_ = fb_w;
  fb_h_ = fb_h;
  controller_ = controller && layout.any;
  active_ = active;
}

void TouchPadInput::set_floating(bool on, TouchEffects* fx) {
  if (on == floating_) return;
  release_all(fx);   // a stick finger of the old mode does not carry over
  placed_ = false;
  floating_ = on;
}

bool TouchPadInput::in_picture(float x, float y) const {
  return ds_.w > 0 && ds_.h > 0 && x >= float(ds_.x) && x < float(ds_.x + ds_.w) && y >= float(ds_.y) && y < float(ds_.y + ds_.h);
}

// [3.7 T-BAHIS-DIK] a card of the UI over the controller's area (the sideways phone's bet card) takes its own taps, but never one that lands on a button
// or the stick: a Party's tall card reaches over L / R / Y while player 1 may still be alive
bool TouchPadInput::ui_card_at(float x, float y) const {
  return controller_ && touch_in_area(layout_, x, y) && shield_.contains(x, y) &&
         (floating_ ? touch_hit_float(layout_, x, y) : touch_hit(layout_, x, y)).kind == TouchHitKind::None;
}

bool TouchPadInput::swallow_mouse_press(float x, float y) const {
  return !ui_card_at(x, y) && ((controller_ && touch_in_area(layout_, x, y)) || (in_picture(x, y) && !shield_.contains(x, y)));
}

bool TouchPadInput::handle(const SDL_Event& e, TouchEffects* fx) {
  if (e.type == SDL_FINGERDOWN || e.type == SDL_FINGERMOTION || e.type == SDL_FINGERUP) {
    last_.type = int(e.type);
    last_.x = e.tfinger.x * float(fb_w_);
    last_.y = e.tfinger.y * float(fb_h_);
    ++last_.count;
  }
  if (!active_) return false;
  switch (e.type) {
    case SDL_FINGERDOWN: finger_down(e.tfinger.fingerId, e.tfinger.x * float(fb_w_), e.tfinger.y * float(fb_h_), e.tfinger.timestamp, fx); return true;
    case SDL_FINGERMOTION: finger_move(e.tfinger.fingerId, e.tfinger.x * float(fb_w_), e.tfinger.y * float(fb_h_), e.tfinger.timestamp, fx); return true;
    case SDL_FINGERUP: finger_up(e.tfinger.fingerId, e.tfinger.x * float(fb_w_), e.tfinger.y * float(fb_h_), fx); return true;
    case SDL_MOUSEBUTTONDOWN:
      if (!is_touch_mouse(e)) return false;
      mouse_swallowed_ = swallow_mouse_press(float(e.button.x), float(e.button.y));
      return mouse_swallowed_;
    case SDL_MOUSEBUTTONUP: {
      if (!is_touch_mouse(e)) return false;
      const bool was = mouse_swallowed_;
      mouse_swallowed_ = false;
      return was;
    }
    case SDL_MOUSEMOTION:
      return is_touch_mouse(e) && mouse_swallowed_;
    default: return false;
  }
}

void TouchPadInput::finger_down(SDL_FingerID id, float x, float y, Uint32 ms, TouchEffects* fx) {
  if (fingers_.count(id)) finger_up(id, x, y, fx);   // a lost up: start clean
  Finger f;
  if (controller_ && touch_in_area(layout_, x, y) && !ui_card_at(x, y)) {
    const TouchTarget t = floating_ ? touch_hit_float(layout_, x, y) : touch_hit(layout_, x, y);   // [T-DPAD]
    if (t.kind == TouchHitKind::Stick && stick_finger_ == kNone) {
      f.owner = Owner::Stick;
      stick_finger_ = id;
      fingers_[id] = f;
      if (floating_) touch_float_down(layout_, &fstick_, x, y, ms), placed_ = true;   // [T-DPAD, Q-CUBUK] the ring opens under the finger
      finger_move(id, x, y, ms, fx);
      return;
    }
    if (t.kind == TouchHitKind::Button) {
      f.owner = Owner::Button;
      f.btn = t.btn;
      fingers_[id] = f;
      set_button(t.btn, true, fx);
      return;
    }
    f.owner = Owner::Dead;   // in the controller's rectangle but on nothing (or a second stick finger): never the picture or the UI
  } else if (in_picture(x, y) && !shield_.contains(x, y)) {
    if (y >= float(ds_.y) + float(ds_.h) * 0.5f && ds_finger_ == kNone) {
      f.owner = Owner::Ds;
      ds_finger_ = id;
      fingers_[id] = f;
      ds_event(SDL_MOUSEBUTTONDOWN, x, y, fx);
      return;
    }
    f.owner = Owner::Dead;   // the top screen, or a second finger on the touch screen
  } else {
    f.owner = Owner::Other;
  }
  fingers_[id] = f;
}

void TouchPadInput::finger_move(SDL_FingerID id, float x, float y, Uint32 ms, TouchEffects* fx) {
  auto it = fingers_.find(id);
  if (it == fingers_.end()) return;
  if (it->second.owner == Owner::Stick) {
    if (floating_) {   // [T-DPAD, Q-CUBUK]
      const uint8_t d = touch_float_move(layout_, &fstick_, x, y, ms);
      knob_x_ = (x - fstick_.wx) / layout_.fr;
      knob_y_ = (y - fstick_.wy) / layout_.fr;
      set_stick(d, fx);
      return;
    }
    const float dx = x - layout_.stick.cx, dy = y - layout_.stick.cy;
    touch_knob_offset(layout_, dx, dy, &knob_x_, &knob_y_);
    set_stick(touch_stick_dirs(layout_, dx, dy, dirs_), fx);
  } else if (it->second.owner == Owner::Ds) {
    ds_event(SDL_MOUSEMOTION, x, y, fx);
  }
}

void TouchPadInput::finger_up(SDL_FingerID id, float x, float y, TouchEffects* fx) {
  auto it = fingers_.find(id);
  if (it == fingers_.end()) return;
  const Finger f = it->second;
  fingers_.erase(it);
  switch (f.owner) {
    case Owner::Stick:
      stick_finger_ = kNone;
      knob_x_ = knob_y_ = 0;
      set_stick(0, fx);
      break;
    case Owner::Button: set_button(f.btn, false, fx); break;
    case Owner::Ds:
      ds_finger_ = kNone;
      ds_event(SDL_MOUSEBUTTONUP, x, y, fx);
      break;
    default: break;
  }
}

void TouchPadInput::release_all(TouchEffects* fx) {
  std::vector<SDL_FingerID> ids;
  for (const auto& kv : fingers_) ids.push_back(kv.first);
  for (SDL_FingerID id : ids) {
    const Finger f = fingers_[id];
    if (f.owner == Owner::Ds) ds_event(SDL_MOUSEBUTTONUP, float(ds_.x), float(ds_.y + ds_.h / 2), fx);
    fingers_.erase(id);
    if (f.owner == Owner::Button) set_button(f.btn, false, fx);
  }
  stick_finger_ = ds_finger_ = kNone;
  knob_x_ = knob_y_ = 0;
  set_stick(0, fx);
  mouse_swallowed_ = false;
}

void TouchPadInput::set_stick(uint8_t dirs, TouchEffects* fx) {
  static const struct {
    uint8_t bit;
    int button;
  } kMap[] = {{kStickUp, SDL_CONTROLLER_BUTTON_DPAD_UP},
              {kStickDown, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
              {kStickLeft, SDL_CONTROLLER_BUTTON_DPAD_LEFT},
              {kStickRight, SDL_CONTROLLER_BUTTON_DPAD_RIGHT}};
  for (const auto& m : kMap) {
    const bool was = (dirs_ & m.bit) != 0, now = (dirs & m.bit) != 0;
    if (was != now && !(floating_ && now)) fx->buttons.push_back({m.button, now});
  }
  if (floating_)   // [Q-CUBUK] what goes, goes first: never left and right together, not even between two of these
    for (const auto& m : kMap)
      if ((dirs & m.bit) != 0 && (dirs_ & m.bit) == 0) fx->buttons.push_back({m.button, true});
  if (dirs != 0 && dirs != dirs_) fx->haptic = true;   // [T-DPAD] ruling 358: one tick per direction change (none for letting go)
  dirs_ = dirs;
}

void TouchPadInput::set_button(int b, bool down, TouchEffects* fx) {
  if (b < 0 || b >= int(TouchBtn::Count)) return;
  int& n = btn_count_[b];
  if (down) {
    if (n++ > 0) return;   // another finger already holds it
    mask_ = uint8_t(mask_ | (1u << b));
    if (TouchBtn(b) == TouchBtn::Talk) fx->talk = 1;
    else fx->buttons.push_back({touch_sdl_button(TouchBtn(b)), true});
    fx->haptic = true;
  } else {
    if (n == 0 || --n > 0) return;
    mask_ = uint8_t(mask_ & ~(1u << b));
    if (TouchBtn(b) == TouchBtn::Talk) fx->talk = 0;
    else fx->buttons.push_back({touch_sdl_button(TouchBtn(b)), false});
  }
}

void TouchPadInput::ds_event(Uint32 type, float x, float y, TouchEffects* fx) {
  SDL_Event ev{};
  int cx = 0, cy = 0;
  InputRouter::to_ds_canvas(int(x), int(y), ds_, &cx, &cy);
  ev.type = type;
  if (type == SDL_MOUSEMOTION) {
    ev.motion.which = SDL_TOUCH_MOUSEID;
    ev.motion.state = SDL_BUTTON_LMASK;
    ev.motion.x = cx;
    ev.motion.y = cy;
  } else {
    ev.button.which = SDL_TOUCH_MOUSEID;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
    ev.button.clicks = 1;
    ev.button.x = cx;
    ev.button.y = cy;
  }
  fx->session.push_back(ev);
}

UiTouchPad TouchPadInput::ui_state() const {
  UiTouchPad s;
  s.down = mask_;
  s.stick = stick_finger_ != kNone;
  s.sx = knob_x_;
  s.sy = knob_y_;
  s.dirs = dirs_;
  if (floating_ && layout_.any && layout_.stick.r > 0) {   // [T-DPAD, Q-CUBUK] where the floating ring is, held or at rest
    s.pivot = true;
    s.placed = placed_;
    s.drag = s.stick && fstick_.drag;
    s.px = (pivot_x() - layout_.stick.cx) / layout_.stick.r;
    s.py = (pivot_y() - layout_.stick.cy) / layout_.stick.r;
  }
  return s;
}

}  // namespace blt2::host
