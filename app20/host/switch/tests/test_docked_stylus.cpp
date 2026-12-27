// app20/host/switch/tests/test_docked_stylus.cpp -- KS-ZR: the right-stick stylus, the ZR touch and the cursor
// (docked_stylus.h). The events must be the ones the phase-A host code sent; the cursor rules are new.
#include "docked_stylus.h"

#include <cmath>
#include <cstdio>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2::switch_host::stylus;

bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }

constexpr float kFrame = 1.0f / 60.0f;
constexpr int kZrDown = 32767;   // SDL: the Switch's digital ZR as the right trigger axis (righttrigger:b9)

void starts_at_the_centre() {
  State s;
  CHECK(ds_x(s) == 128 && ds_y(s) == 96);
  CHECK(!s.touching);
  const Step st = step(s, 0, 0, 0, kFrame);
  CHECK(st.ev == TouchEvent::None);
  CHECK(st.ds_x == 128 && st.ds_y == 96);
}

void dead_zone_and_speed() {
  State s;
  step(s, kRightStickDead, -kRightStickDead, 0, 1.0f);   // at the dead zone: no motion
  CHECK(near(s.x, 128.0f) && near(s.y, 96.0f));
  step(s, 32767, 0, 0, 0.5f);                            // full right for 0.5 s: 90 DS pixels
  CHECK(near(s.x, 218.0f));
  step(s, 0, -32767, 0, 0.25f);                          // full up for 0.25 s: 45 DS pixels
  CHECK(near(s.y, 51.0f));
  step(s, 32767, 32767, 0, 10.0f);                       // clamped to the lower screen
  CHECK(near(s.x, 255.0f) && near(s.y, 191.0f));
  CHECK(ds_x(s) == 255 && ds_y(s) == 191);
  step(s, -32767, -32767, 0, 10.0f);
  CHECK(near(s.x, 0.0f) && near(s.y, 0.0f));
}

void zr_touch_events() {
  State s;
  Step st = step(s, 0, 0, kTriggerPress, kFrame);   // at the threshold: not pressed
  CHECK(st.ev == TouchEvent::None && !s.touching);
  st = step(s, 0, 0, kZrDown, kFrame);
  CHECK(st.ev == TouchEvent::Down && s.touching && st.ds_x == 128 && st.ds_y == 96);
  st = step(s, 0, 0, kZrDown, kFrame);              // held, no motion: a motion event every frame (as phase A)
  CHECK(st.ev == TouchEvent::Move);
  st = step(s, 32767, 0, kZrDown, 0.1f);            // drag while held
  CHECK(st.ev == TouchEvent::Move && st.ds_x == 146);
  st = step(s, 0, 0, 0, kFrame);
  CHECK(st.ev == TouchEvent::Up && !s.touching && st.ds_x == 146 && st.ds_y == 96);
  st = step(s, 0, 0, 0, kFrame);
  CHECK(st.ev == TouchEvent::None);
}

void release_when_the_match_loses_input() {
  State s;
  step(s, 0, 0, kZrDown, kFrame);
  Step st = release(s);
  CHECK(st.ev == TouchEvent::Up && !s.touching && st.ds_x == 128 && st.ds_y == 96);
  st = release(s);                                  // nothing held: nothing sent
  CHECK(st.ev == TouchEvent::None);
  st = step(s, 0, 0, kZrDown, kFrame);              // ZR still held when the match takes the input back: a new touch
  CHECK(st.ev == TouchEvent::Down);
}

void cursor_rules() {
  State s;
  CursorLook c = cursor_look(s, true);              // [v3 r-host] ruling 85: docked, never used: hidden
  CHECK(!c.visible && !c.pressed);
  c = cursor_look(s, false);                        // handheld, never used: hidden (the touch screen is there)
  CHECK(!c.visible);

  step(s, 32767, 0, 0, kFrame);                     // the stick moved: in use
  CHECK(cursor_look(s, false).visible && near(cursor_look(s, false).alpha, 1.0f));
  CHECK(cursor_look(s, true).visible && near(cursor_look(s, true).alpha, 1.0f));
  for (int i = 0; i < 119; ++i) step(s, 0, 0, 0, kFrame);   // ~1.98 s idle
  CHECK(cursor_look(s, false).visible);
  for (int i = 0; i < 3; ++i) step(s, 0, 0, 0, kFrame);     // past kActiveHoldSec: handheld hides (unchanged)
  CHECK(!cursor_look(s, false).visible);
  c = cursor_look(s, true);                         // docked: still fully there until kDockedShowSec
  CHECK(c.visible && near(c.alpha, 1.0f));

  step(s, 0, 0, kZrDown, kFrame);                   // pressed
  c = cursor_look(s, false);
  CHECK(c.visible && c.pressed && near(c.alpha, 1.0f));
  for (int i = 0; i < 600; ++i) step(s, 0, 0, kZrDown, kFrame);   // held long: still shown as pressed
  CHECK(cursor_look(s, false).pressed && cursor_look(s, false).visible);
  CHECK(cursor_look(s, true).pressed && cursor_look(s, true).visible && near(cursor_look(s, true).alpha, 1.0f));
  step(s, 0, 0, 0, kFrame);

  note_finger(s);                                   // a finger touched (handheld): the cursor hides at once
  CHECK(!cursor_look(s, false).visible);
  CHECK(!cursor_look(s, true).visible);             // (docked there is no finger; a used-up idle time hides it too)
}

// [v3 r-host] ruling 85: docked, the cursor fades ~3 s after the last use and is back at once on the next one
void docked_fade() {
  CHECK(near(kDockedShowSec, 3.0f) && near(kDockedFadeSec, 0.3f));
  State s;
  step(s, 0, 0, kZrDown, kFrame);                   // a ZR touch ...
  step(s, 0, 0, 0, kFrame);                         // ... released: idle from here
  CHECK(near(s.idle_s, kFrame));
  step(s, 0, 0, 0, 2.9f);                           // 2.9 s idle: full
  CursorLook c = cursor_look(s, true);
  CHECK(c.visible && near(c.alpha, 1.0f) && !c.pressed);
  s.idle_s = kDockedShowSec + 0.15f;                // half way through the fade
  c = cursor_look(s, true);
  CHECK(c.visible && near(c.alpha, 0.5f));
  s.idle_s = kDockedShowSec + 0.075f;               // a quarter: alpha 0.75
  CHECK(near(cursor_look(s, true).alpha, 0.75f));
  float last = 1.0f;                                 // the fade only goes down, frame by frame
  s.idle_s = kDockedShowSec;
  for (int i = 0; i < 20; ++i) {
    step(s, 0, 0, 0, kFrame);
    const float a = cursor_look(s, true).visible ? cursor_look(s, true).alpha : 0.0f;
    CHECK(a <= last + 1e-6f && a >= 0.0f);
    last = a;
  }
  CHECK(!cursor_look(s, true).visible);             // 3.3 s and later: hidden
  s.idle_s = kDockedShowSec + kDockedFadeSec;       // exactly at the end: hidden
  CHECK(!cursor_look(s, true).visible);
  for (int i = 0; i < 600; ++i) step(s, 0, 0, 0, kFrame);
  CHECK(!cursor_look(s, true).visible);             // and it stays hidden
  CHECK(!cursor_look(s, false).visible);            // (handheld as before)

  step(s, 0, -32767, 0, kFrame);                    // the next stick motion: back at full alpha at once
  c = cursor_look(s, true);
  CHECK(c.visible && near(c.alpha, 1.0f));
  s.idle_s = kDockedShowSec + 0.2f;                 // fading again ...
  CHECK(cursor_look(s, true).alpha < 0.5f);
  step(s, 0, 0, kZrDown, kFrame);                   // ... a ZR press: full at once, drawn pressed
  c = cursor_look(s, true);
  CHECK(c.visible && c.pressed && near(c.alpha, 1.0f));
  const Step st = step(s, 0, 0, 0, kFrame);         // the fade never changes the touch events
  CHECK(st.ev == TouchEvent::Up);
  step(s, kRightStickDead, kRightStickDead, 0, 5.0f);   // inside the dead zone is not a use
  CHECK(!cursor_look(s, true).visible);
}

void cursor_geometry() {
  State s;                                          // (128, 96)
  // the lower DS screen drawn 480x360 at (400, 360): 1.875 window px per DS px
  Point p = cursor_point(s, 400, 360, 480, 360);
  CHECK(near(p.x, 400.0f + 128.5f * 1.875f));
  CHECK(near(p.y, 360.0f + 96.5f * 1.875f));
  s.x = 0.0f;
  s.y = 0.0f;
  p = cursor_point(s, 400, 360, 480, 360);
  CHECK(near(p.x, 400.0f + 0.5f * 1.875f) && near(p.y, 360.0f + 0.5f * 1.875f));
  s.x = 255.9f;
  s.y = 191.9f;
  p = cursor_point(s, 400, 360, 480, 360);          // inside the rect at the far corner
  CHECK(p.x < 880.0f && p.y < 720.0f);
  CHECK(near(cursor_radius(480), 13.125f));          // 7 DS px at 1.875
  CHECK(near(cursor_radius(100), 8.0f));             // small screens: at least 8 px
  CHECK(near(cursor_radius(2000), 24.0f));           // huge: at most 24 px
}

}  // namespace

int main() {
  starts_at_the_centre();
  dead_zone_and_speed();
  zr_touch_events();
  release_when_the_match_loses_input();
  cursor_rules();
  docked_fade();
  cursor_geometry();
  if (g_fail) {
    std::fprintf(stderr, "docked_stylus: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("docked_stylus: OK\n");
  return 0;
}
