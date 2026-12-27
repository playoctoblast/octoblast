// app20/tests/app_tests/test_dpadlook.cpp -- [DPAD-LOOK] the bomb pad's geometry (ui/touch_pad.h, kBomb*): four chunky bombs, one per
// direction, inside the old ring's footprint, never touching, four-fold symmetric; and the lit set = what the router's 8-way rule holds.
// (The drawing itself is ui/overlay/touch_controller.cpp; it uses these same constants and touch_stick_lit. Pictures: docs/v35/DPAD-LOOK.md.)
#include <cmath>

#include "test_main.h"
#include "ui/touch_pad.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {

struct Sz {
  int w, h;
  float dpi;
};
// A phone portrait, B tablet portrait, C phone landscape, D tablet landscape (the four layouts of docs/v35/MUI-2.md), plus a hi-dpi phone
const Sz kSizes[] = {{360, 800, 1.0f}, {800, 1280, 1.0f}, {800, 360, 1.0f}, {1280, 800, 1.0f}, {1080, 2400, 3.0f}, {2400, 1080, 3.0f}};

// do two ellipses (centres, half axes along the axes) overlap? sampled on the boundary of the first against the second's implicit form
bool ellipses_overlap(float ax, float ay, float arx, float ary, float bx, float by, float brx, float bry) {
  for (int i = 0; i < 720; ++i) {
    const float t = 6.2831853f * float(i) / 720.0f;
    const float px = ax + std::cos(t) * arx, py = ay + std::sin(t) * ary;
    const float q = (px - bx) * (px - bx) / (brx * brx) + (py - by) * (py - by) / (bry * bry);
    if (q < 1.0f) return true;
  }
  return false;
}

}  // namespace

TEST(dpadlook_bombs_inside_the_ring_footprint) {
  CHECK(kBombR >= 0.30f && kBombR <= 0.34f);                       // the owner's "larger than the draft": 0.30-0.34 R (the draft had 0.24)
  for (int k = 0; k < 4; ++k) {
    CHECK(touch_bomb_extent(k, false) <= 1.0f);                    // everything drawn idle (halo, rim, outline) is inside the ring's circle
    CHECK(touch_bomb_extent(k, true) <= 1.0f);                     // and pressed (squashed body, pop ticks)
    CHECK(touch_bomb_extent(k, false) >= 0.90f);                   // the bombs use the room (not shrunk)
  }
  // the fuses point at the centre: the tip is nearer the centre than the cap, on the bomb's axis, and clear of the centre mark
  CHECK(kBombFuseTip < kBombCapIn && kBombFuseTip > kBombCentre + 0.02f);
  CHECK(kBombCapIn < kBombC - kBombR + 0.08f);                     // the cap reaches only a little inside the body's inner edge
  // on every layout the whole control (ring radius R) stays in the stick's rectangle, so no layout had to move
  for (const Sz& s : kSizes) {
    const TouchLayout L = touch_layout(mobile_match_geom(s.w, s.h, s.dpi, false), true);
    CHECK(L.any && L.stick.r > 0);
    bool inside = false;
    for (int i = 0; i < L.n_area; ++i) {
      const UiMobileGeomRect& a = L.area[i];
      inside = inside || (L.stick.cx - L.stick.r >= float(a.x) - 0.01f && L.stick.cx + L.stick.r <= float(a.x + a.w) + 0.01f &&
                          L.stick.cy - L.stick.r >= float(a.y) - 0.01f && L.stick.cy + L.stick.r <= float(a.y + a.h) + 0.01f);
    }
    CHECK(inside);
  }
}

TEST(dpadlook_bombs_never_touch) {
  const float c = kBombC, b = kBombR;
  // idle: neighbouring rims are apart (centres c*sqrt2 apart, rims kBombRim * b wide each), with a gap of at least 0.05 R
  const float gap_idle = c * std::sqrt(2.0f) - 2.0f * kBombRim * b;
  CHECK(gap_idle >= 0.05f);
  // pressed: one squashed ellipse (sideways kBombSquashX * b, radial b, nearer the centre) against its idle neighbours and against a
  // second pressed neighbour (a diagonal); an ellipse is sampled on its boundary
  const float cen = c - kBombSquashIn * b, rx = kBombSquashX * b;
  for (int k = 0; k < 4; ++k) {
    float ux, uy;
    touch_bomb_dir(k, &ux, &uy);
    // bomb k pressed: centre cen*u; half axes: sideways (the axis perpendicular to u) rx, along u b
    const float ax = ux * cen, ay = uy * cen, arx = (ux != 0 ? b : rx), ary = (uy != 0 ? b : rx);
    for (int d : {1, 3}) {   // the two neighbours
      float vx, vy;
      touch_bomb_dir((k + d) & 3, &vx, &vy);
      CHECK(!ellipses_overlap(ax, ay, arx, ary, vx * c, vy * c, kBombRim * b, kBombRim * b));   // against an idle rim
      const float bx = vx * cen, by = vy * cen, brx = (vx != 0 ? b : rx), bry = (vy != 0 ? b : rx);
      CHECK(!ellipses_overlap(ax, ay, arx, ary, bx, by, brx, bry));                              // against a pressed neighbour
      // a gap of at least 0.04 R: grow the neighbour by that and test again
      CHECK(!ellipses_overlap(ax, ay, arx, ary, bx, by, brx + 0.04f, bry + 0.04f));
    }
    // none of them reaches the centre mark (which glows to 0.14 R only while pressed, under the bodies)
    CHECK(cen - rx > kBombCentre);
  }
}

TEST(dpadlook_four_fold_symmetry) {
  float x0, y0;
  touch_bomb_dir(0, &x0, &y0);
  CHECK(x0 == 0.0f && y0 == -1.0f);   // up: outward is negative y on the screen
  for (int k = 0; k < 4; ++k) {
    float x, y;
    touch_bomb_dir(k, &x, &y);
    CHECK(std::fabs(x * x + y * y - 1.0f) < 1e-6f);
    // bomb k is bomb 0 turned k quarter turns clockwise on the screen: (x, y) -> (-y, x)
    float nx = x0, ny = y0;
    for (int i = 0; i < k; ++i) { const float t = nx; nx = -ny; ny = t; }
    CHECK(std::fabs(nx - x) < 1e-6f && std::fabs(ny - y) < 1e-6f);
  }
  // the four keys are four different single bits that together are the whole 4-bit d-pad
  uint8_t all = 0;
  for (int k = 0; k < 4; ++k) {
    CHECK(kBombBit[k] != 0 && (kBombBit[k] & (kBombBit[k] - 1)) == 0 && (all & kBombBit[k]) == 0);
    all |= kBombBit[k];
  }
  CHECK(all == (kStickUp | kStickDown | kStickLeft | kStickRight));
  CHECK(kBombBit[0] == kStickUp && kBombBit[1] == kStickRight && kBombBit[2] == kStickDown && kBombBit[3] == kStickLeft);
  // the extents are equal on the three sides the light does not reach (the halo drops 0.21 body radii straight down on the screen)
  CHECK(touch_bomb_extent(1, false) == touch_bomb_extent(3, false) && touch_bomb_extent(1, true) == touch_bomb_extent(3, true));
}

TEST(dpadlook_lit_set_is_what_the_router_holds) {
  for (const Sz& s : kSizes) {
    const TouchLayout L = touch_layout(mobile_match_geom(s.w, s.h, s.dpi, false), true);
    const float R = L.stick.r;
    // what the host's router reports to the UI: the finger's offset clamped to the knob's reach (touch_knob_offset) in ring radii
    auto lit_at = [&](float deg, float rad_in_R, uint8_t prev) {
      const float a = deg * 3.14159265f / 180.0f, dx = std::cos(a) * rad_in_R * R, dy = std::sin(a) * rad_in_R * R;
      float sx, sy;
      touch_knob_offset(L, dx, dy, &sx, &sy);
      const uint8_t drawn = touch_stick_lit(L, true, sx, sy, prev);
      const uint8_t held = touch_stick_dirs(L, dx, dy, prev);   // the router's own answer for the same finger
      CHECK(drawn == held);
      return drawn;
    };
    // neutral: no finger, or a finger at rest in the middle: no bomb lit
    CHECK(touch_stick_lit(L, false, 0.5f, 0, 0) == 0 && touch_stick_lit(L, false, 0.5f, 0, kStickRight) == 0);
    CHECK(touch_stick_lit(L, true, 0, 0, 0) == 0 && touch_stick_lit(L, true, 0.2f, 0.1f, 0) == 0);
    // all 8 directions, at the knob's reach and far outside the ring: the matching bombs, a diagonal = the two neighbours
    const uint8_t want[8] = {kStickRight, kStickRight | kStickDown, kStickDown, kStickLeft | kStickDown,
                             kStickLeft,  kStickLeft | kStickUp,    kStickUp,   kStickRight | kStickUp};
    for (int i = 0; i < 8; ++i) {
      for (const float rad : {0.5f, 0.55f, 1.0f, 1.5f}) {
        const uint8_t m = lit_at(45.0f * float(i), rad, 0);
        CHECK(m == want[i]);
        int bombs = 0;
        for (int k = 0; k < 4; ++k) bombs += (m & kBombBit[k]) ? 1 : 0;
        CHECK(bombs == (i & 1 ? 2 : 1));
      }
    }
    // a thumb that turns slowly through the whole circle: the lit set always equals the router's (hysteresis included), never Up|Down or Left|Right
    uint8_t cur = 0;
    for (int d = 0; d <= 720; ++d) {
      cur = lit_at(float(d) * 0.5f, 0.55f, cur);
      CHECK(!((cur & kStickUp) && (cur & kStickDown)) && !((cur & kStickLeft) && (cur & kStickRight)));
    }
    // back to the middle: neutral (the release radius is 0.33 R: a finger that is still held at 0.40 R keeps its bomb)
    CHECK(lit_at(0.0f, 0.40f, kStickRight) == kStickRight && lit_at(0.0f, 0.30f, kStickRight) == 0);
  }
}
