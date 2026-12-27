// app20/host/switch/docked_stylus.cpp -- see docked_stylus.h (KS-ZR).
#include "docked_stylus.h"

#include <algorithm>
#include <cstdlib>

namespace blt2::switch_host::stylus {

int ds_x(const State& s) { return std::clamp(static_cast<int>(s.x), 0, 255); }

int ds_y(const State& s) { return std::clamp(static_cast<int>(s.y), 0, 191); }

Step step(State& s, int rx, int ry, int zr, float dt) {
  bool used = false;
  if (std::abs(rx) > kRightStickDead) {
    s.x = std::clamp(s.x + (static_cast<float>(rx) / 32767.0f) * kSpeedPxPerSec * dt, 0.0f, 255.0f);
    used = true;
  }
  if (std::abs(ry) > kRightStickDead) {
    s.y = std::clamp(s.y + (static_cast<float>(ry) / 32767.0f) * kSpeedPxPerSec * dt, 0.0f, 191.0f);
    used = true;
  }
  const bool zr_down = zr > kTriggerPress;
  if (used || zr_down) {
    s.idle_s = 0.0f;
  } else if (s.idle_s < kIdleNever) {
    s.idle_s = std::min(s.idle_s + std::max(dt, 0.0f), kIdleNever);
  }

  Step out;
  out.ds_x = ds_x(s);
  out.ds_y = ds_y(s);
  if (zr_down && !s.touching) {
    s.touching = true;
    out.ev = TouchEvent::Down;
  } else if (zr_down && s.touching) {
    out.ev = TouchEvent::Move;
  } else if (!zr_down && s.touching) {
    s.touching = false;
    out.ev = TouchEvent::Up;
  }
  return out;
}

Step release(State& s) {
  Step out;
  out.ds_x = ds_x(s);
  out.ds_y = ds_y(s);
  if (s.touching) {
    s.touching = false;
    out.ev = TouchEvent::Up;
  }
  return out;
}

void note_finger(State& s) { s.idle_s = kIdleNever; }

CursorLook cursor_look(const State& s, bool docked) {
  CursorLook c;
  c.pressed = s.touching;
  if (s.touching) {
    c.visible = true;
    c.alpha = 1.0f;
  } else if (docked) {   // [v3 r-host] ruling 85: shown while used, then a short fade
    if (s.idle_s < kDockedShowSec) {
      c.visible = true;
      c.alpha = 1.0f;
    } else if (s.idle_s < kDockedShowSec + kDockedFadeSec) {
      c.alpha = 1.0f - (s.idle_s - kDockedShowSec) / kDockedFadeSec;
      c.visible = c.alpha > 0.0f;
    }
  } else if (s.idle_s < kActiveHoldSec) {
    c.visible = true;
    c.alpha = 1.0f;
  }
  return c;
}

Point cursor_point(const State& s, int rx, int ry, int rw, int rh) {
  Point p;
  p.x = static_cast<float>(rx) + (static_cast<float>(ds_x(s)) + 0.5f) * static_cast<float>(rw) / 256.0f;
  p.y = static_cast<float>(ry) + (static_cast<float>(ds_y(s)) + 0.5f) * static_cast<float>(rh) / 192.0f;
  return p;
}

float cursor_radius(int rw) {
  return std::clamp(static_cast<float>(rw) / 256.0f * 7.0f, 8.0f, 24.0f);
}

}  // namespace blt2::switch_host::stylus
