// app20/host/switch/tests/test_stick_nav.cpp -- [W5-CILAUI] Q-2: the left stick as menu navigation (ui/stick_nav.h): the dead
// zone with hysteresis, one direction at a time, the analog value of that direction.
#include "ui/stick_nav.h"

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

using blt2::ui::StickKeys;
using blt2::ui::StickNav;

bool none(const StickKeys& k) { return !k.left && !k.right && !k.up && !k.down; }

void dead_zone() {
  StickNav s;
  CHECK(none(s.update(0, 0)));
  CHECK(none(s.update(0.2f, 0.1f)));    // a resting Joy-Con
  CHECK(none(s.update(0.5f, 0.0f)));    // below the start threshold (0.55)
  CHECK(s.update(0.6f, 0.0f).right);    // starts
  CHECK(s.update(0.4f, 0.0f).right);    // still on (above the end threshold 0.35)
  CHECK(none(s.update(0.3f, 0.0f)));    // ends
  CHECK(none(s.update(0.5f, 0.0f)));    // and needs the start threshold again
}

void each_direction_and_signs() {
  StickNav s;
  CHECK(s.update(-1.0f, 0.0f).left);
  s.reset();
  CHECK(none(s.update(0.0f, 0.0f)));    // [CILA2-SW] after a reset the stick has to be let go once
  CHECK(s.update(1.0f, 0.0f).right);
  s.reset();
  CHECK(none(s.update(0.0f, 0.0f)));
  CHECK(s.update(0.0f, -1.0f).up);      // SDL's y is negative upward
  s.reset();
  CHECK(none(s.update(0.0f, 0.0f)));
  CHECK(s.update(0.0f, 1.0f).down);
}

// [v3.1 CILA2-SW] REV-CILAUI-2: a stick held while the UI takes the pads back (reset() on every frame without the pads)
void held_through_reset() {
  StickNav s;
  CHECK(s.update(1.0f, 0.0f).right);    // walking the menu
  for (int i = 0; i < 30; ++i) s.reset();   // a match / the inline keyboard / the leave-guard wait: the host resets each frame
  for (int i = 0; i < 60; ++i) CHECK(none(s.update(1.0f, 0.0f)));   // still held when the UI gets the pads: nothing
  CHECK(none(s.update(0.0f, 0.9f)));    // the thumb slides to another direction without letting go: still nothing
  CHECK(none(s.update(0.3f, 0.4f)));    // one axis still at or above kOff (0.35): not a release
  CHECK(none(s.update(0.34f, 0.34f)));  // both axes below kOff: released (nothing starts below kOn either)
  CHECK(s.update(0.0f, 0.9f).down);     // a new push moves the focus again
  CHECK(s.update(0.0f, 0.4f).down);     // and the normal hysteresis holds it above kOff
  CHECK(none(s.update(0.0f, 0.3f)));
}

void reset_while_released() {
  StickNav s;
  s.reset();
  CHECK(none(s.update(0.0f, 0.0f)));    // a stick at rest clears the latch at once
  CHECK(s.update(-0.6f, 0.0f).left);
}

void fresh_object_is_not_latched() {
  StickNav s;                           // the first frame of the app: a push counts at once (as before)
  CHECK(s.update(0.0f, 1.0f).down);
}

void one_direction_at_a_time() {
  StickNav s;
  const StickKeys k = s.update(0.9f, 0.6f);   // right and a little down: only right
  CHECK(k.right && !k.down && !k.up && !k.left);
  const StickKeys k2 = s.update(0.9f, 0.7f);  // the other axis is past the start threshold but not 1.25x larger
  CHECK(k2.right && !k2.down);
  const StickKeys k3 = s.update(0.5f, 0.9f);  // the thumb turned the corner: down now
  CHECK(k3.down && !k3.right);
  const StickKeys k4 = s.update(0.9f, 0.9f);  // a perfect diagonal keeps the current direction
  CHECK(k4.down && !k4.right);
}

void flip_through_the_centre() {
  StickNav s;
  CHECK(s.update(0.9f, 0.0f).right);
  const StickKeys k = s.update(-0.9f, 0.0f);   // straight to the other side in one frame: left, never both
  CHECK(k.left && !k.right);
}

void analog_value() {
  StickNav s;
  const StickKeys a = s.update(0.6f, 0.0f);
  CHECK(a.right && a.a_right > 0.0f && a.a_right < 0.5f);
  const StickKeys b = s.update(1.0f, 0.0f);
  CHECK(b.a_right > 0.99f && b.a_right <= 1.0f);
  CHECK(b.a_left == 0.0f && b.a_up == 0.0f && b.a_down == 0.0f);
}

}  // namespace

int main() {
  dead_zone();
  each_direction_and_signs();
  one_direction_at_a_time();
  flip_through_the_centre();
  analog_value();
  held_through_reset();
  reset_while_released();
  fresh_object_is_not_latched();
  if (g_fail) {
    std::fprintf(stderr, "stick_nav: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("stick_nav: OK\n");
  return 0;
}
