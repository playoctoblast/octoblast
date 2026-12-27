// app20/tests/app_tests/test_dpadsize.cpp -- [DPAD-SIZE] the touch stick is 20 % bigger (radius 1.2 x, drawing and touch area together) and
// sits nearer the middle / the bottom of the screen; nothing else of the controller moved. Layout rules of ui/touch_pad.h, every layout
// (A phone portrait, B tablet portrait, C phone landscape, D tablet landscape) over a grid of window sizes. The numbers and the reasons:
// docs/v35/DPAD-SIZE.md. (The 8-way rule and the bomb drawing keep their own tests: and_fix1_touch_stick_8way, dpadlook_*.)
#include <algorithm>
#include <cmath>
#include <vector>

#include "test_main.h"
#include "ui/touch_pad.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {

struct Sz {
  int w, h;
  float dpi;
};

// every size the controller is meant for: phones and tablets, both orientations, several densities; the smallest portrait phone is
// 320x568 dp (k = 0.85), the smallest landscape one 640x360 (k = 0.8: the floor), the largest tablets 1280x800 and 800x1280 dp and up
std::vector<Sz> sizes() {
  std::vector<Sz> v;
  const int pw[] = {320, 360, 375, 393, 411, 412, 423, 430};
  const int ph[] = {568, 640, 731, 780, 800, 844, 915, 925, 965, 1000};
  for (int w : pw)
    for (int h : ph) {
      v.push_back({w, h, 1.0f});
      v.push_back({h, w, 1.0f});   // the same phone turned
    }
  const Sz extra[] = {{720, 1572, 1.7f}, {1572, 720, 1.7f}, {720, 1640, 1.7f}, {1640, 720, 2.0f}, {1080, 2400, 3.0f}, {2400, 1080, 3.0f},
                      {600, 1024, 1.0f}, {768, 1024, 1.0f}, {800, 1280, 1.0f}, {834, 1194, 1.0f}, {1024, 1366, 1.0f}, {1200, 1920, 1.0f},
                      {1024, 600, 1.0f}, {1024, 768, 1.0f}, {1280, 800, 1.0f}, {1194, 834, 1.0f}, {1366, 1024, 1.0f}, {1920, 1200, 1.0f},
                      {2560, 1600, 2.0f}, {1600, 2560, 2.0f}};
  for (const Sz& s : extra) v.push_back(s);
  // keep the shapes that exist: a phone (short side < 600 dp) is 1.7 to 2.4 times as long as it is wide (a 4:3 phone, or a 3:1 one, has no
  // layout of its own: the old controls do not fit it either), a tablet 1.3 to 1.9
  std::vector<Sz> out;
  for (const Sz& s : v) {
    const float sh = std::min(float(s.w), float(s.h)) / s.dpi, lo = std::max(float(s.w), float(s.h)) / s.dpi, a = lo / sh;
    if (sh < 600.0f ? (a >= 1.7f && a <= 2.4f) : (a >= 1.3f && a <= 1.9f)) out.push_back(s);
  }
  return out;
}

// the OTHER controls' old place (docs/v35/MUI-2.md section 2), written out independently of touch_layout
struct OldBtn {
  float cx, cy, r;
};
std::vector<OldBtn> old_buttons(const UiMobileGeom& g, float k) {   // order of TouchBtn
  const float px = g.px_per_pt, u = k * px;
  std::vector<OldBtn> o(static_cast<size_t>(TouchBtn::Count));
  auto put = [&](TouchBtn b, float cx, float cy, float r, const UiMobileGeomRect& a) {
    TouchDisc d{cx, cy, r, true};
    touch_detail::keep_inside(d, a);
    o[size_t(b)] = {d.cx, d.cy, d.r};
  };
  if (g.portrait) {
    const UiMobileGeomRect& a = g.touch;
    const float W = float(a.w), H = float(a.h), X = float(a.x), Y = float(a.y);
    put(TouchBtn::Bomb, X + 0.85f * W, Y + 0.705f * H, 46.0f * u, a);
    put(TouchBtn::Stop, X + 0.594f * W, Y + 0.761f * H, 31.0f * u, a);
    put(TouchBtn::Talk, X + 0.828f * W, Y + 0.25f * H, 30.0f * u, a);
    put(TouchBtn::L, X + 0.406f * W, Y + 0.18f * H, 23.0f * u, a);
    put(TouchBtn::R, X + 0.539f * W, Y + 0.18f * H, 23.0f * u, a);
    put(TouchBtn::Y, X + 0.672f * W, Y + 0.18f * H, 23.0f * u, a);
  } else {
    const UiMobileGeomRect& r = g.touch_right;
    const float RX = float(r.x + r.w), RY = float(r.y + r.h);
    put(TouchBtn::Bomb, RX - 60.0f * u, RY - 56.0f * u, 46.0f * u, r);
    put(TouchBtn::Stop, RX - 144.0f * u, RY - 46.0f * u, 32.0f * u, r);
    put(TouchBtn::Talk, RX - 60.0f * u, RY - 136.0f * u, 28.0f * u, r);
    put(TouchBtn::Y, RX - 116.0f * u, RY - 136.0f * u, 22.0f * u, r);
    put(TouchBtn::R, RX - 164.0f * u, RY - 136.0f * u, 22.0f * u, r);
    put(TouchBtn::L, RX - 212.0f * u, RY - 136.0f * u, 22.0f * u, r);
  }
  return o;
}

float gap_between(const TouchDisc& a, const TouchDisc& b) { return std::hypot(a.cx - b.cx, a.cy - b.cy) - a.r - b.r; }

}  // namespace

TEST(dpadsize_radius_is_twenty_percent_bigger_in_every_layout) {
  int n = 0;
  for (const Sz& s : sizes()) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    if (!L.any) continue;
    ++n;
    const float old_r_pt = g.portrait ? 53.0f : 60.0f;   // the radius BEFORE, pt at k = 1
    CHECK(std::fabs(L.stick.r - 1.2f * old_r_pt * L.k * L.px) < 0.01f * L.px);
    CHECK(std::fabs(kStickGrow - 1.2f) < 1e-6f);
    // the numbers that follow R are fractions of it: untouched
    CHECK(kStickPressR == 0.45f && kStickReleaseR == 0.33f && kStickAngleHystDeg == 7.0f);
    CHECK(std::fabs(L.knob_r - 0.45f * L.stick.r) < 1e-3f && std::fabs(L.reach - 0.55f * L.stick.r) < 1e-3f);
  }
  CHECK(n > 80);
}

TEST(dpadsize_pad_fits_inside_the_screen_with_a_margin_everywhere) {
  for (const Sz& s : sizes()) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    if (!L.any) continue;
    const float m = kStickEdgePt * L.k * L.px;   // the margin, px
    const float R = L.stick.r;
    if (g.portrait) {
      const UiMobileGeomRect& a = g.touch;
      CHECK(L.stick.cx - R >= float(a.x) + m - 0.5f);                 // left edge of the screen
      CHECK(L.stick.cx + R <= float(a.x + a.w) - m);                  // (right: far away)
      CHECK(L.stick.cy + R <= float(a.y + a.h) - m + 0.5f);           // bottom edge of the screen (the window is the safe area)
      CHECK(L.stick.cy + R >= float(a.y + a.h) - 1.3f * m);           // and not left far above it: it moved DOWN toward the edge
      CHECK(L.stick.cy - R >= float(a.y) + m);                        // under the DS picture (touch starts where the picture ends)
      // nearer the middle or at least not nearer the edge than before: the old centre x was 0.19 W
      CHECK(L.stick.cx >= float(a.x) + 0.19f * float(a.w) - 0.5f);
      // and it moved down: the old centre y was 0.53 H
      CHECK(L.stick.cy >= float(a.y) + 0.53f * float(a.h) - 0.5f);
    } else {
      const UiMobileGeomRect& a = g.touch_left;
      CHECK(L.stick.cx - R >= float(a.x) + 0.4f * float(a.w) - 60.0f * L.k * L.px - 0.5f);   // the left edge is where it was (or farther in)
      CHECK(L.stick.cx - R <= float(a.x) + 0.4f * float(a.w) - 60.0f * L.k * L.px + 0.5f);
      CHECK(L.stick.cx > float(a.x) + 0.4f * float(a.w));                                       // the centre moved toward the picture ...
      CHECK(L.stick.cx + R <= float(a.x + a.w) - m);                                            // ... but the ring never reaches it
      CHECK(L.stick.cy + R <= float(a.y + a.h) - m + 0.5f);                                     // bottom edge margin
      CHECK(L.stick.cy + R >= float(a.y + a.h) - 1.3f * m);
      CHECK(L.stick.cy >= float(a.y + a.h) - 84.0f * L.k * L.px - 0.5f);                        // not higher than before
      CHECK(L.stick.cy - R >= float(a.y) + m);                                                  // under the player-name strip (C) / the panels (D)
      if (g.strip_left.h > 0) CHECK(L.stick.cy - R >= float(g.strip_left.y + g.strip_left.h) + m);
    }
    // inside its rectangle (no clamp happened: the centre is the formula's)
    bool inside = false;
    for (int i = 0; i < L.n_area; ++i) {
      const UiMobileGeomRect& a = L.area[i];
      inside = inside || (L.stick.cx - R >= float(a.x) - 0.01f && L.stick.cx + R <= float(a.x + a.w) + 0.01f && L.stick.cy - R >= float(a.y) - 0.01f &&
                          L.stick.cy + R <= float(a.y + a.h) + 0.01f);
    }
    CHECK(inside);
    // everything DRAWN is inside the window too (extent <= 1 R: dpadlook_bombs_inside_the_ring_footprint)
    CHECK(L.stick.cx - R >= 0 && L.stick.cy - R >= 0 && L.stick.cx + R <= float(s.w) && L.stick.cy + R <= float(s.h));
  }
}

TEST(dpadsize_gaps_to_the_other_controls) {
  for (const Sz& s : sizes()) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    if (!L.any) continue;
    const float k = L.k * L.px;
    // the smallest gap between any two of the OTHER controls (the existing minimum: L to R is 1.9 k pt in portrait): the pad keeps far more
    float ctrl_min = 1e9f;
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i)
      for (size_t j = i + 1; j < size_t(TouchBtn::Count); ++j) ctrl_min = std::min(ctrl_min, gap_between(L.btn[i], L.btn[j]));
    float ring_min = 1e9f, vis_min = 1e9f;   // the ring's circle (R) and the drawn bombs' rims to a control, whichever shown or not (the talk place is reserved)
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      ring_min = std::min(ring_min, gap_between(L.stick, L.btn[i]));
      for (int b = 0; b < 4; ++b) {
        float ux, uy;
        touch_bomb_dir(b, &ux, &uy);
        const TouchDisc rim{L.stick.cx + ux * kBombC * L.stick.r, L.stick.cy + uy * kBombC * L.stick.r, kBombR * kBombRim * L.stick.r, true};
        vis_min = std::min(vis_min, gap_between(rim, L.btn[i]));
      }
    }
    CHECK(ring_min >= ctrl_min);          // never nearer than the controls are to each other
    CHECK(ring_min >= 12.0f * k);         // the ring circle: at least 12 k pt (portrait A: 14.7 at k = 1; before 23)
    CHECK(vis_min >= 30.0f * k);          // the drawn bombs: at least 30 k pt (portrait A: 34.9; before 37.0)
  }
}

TEST(dpadsize_the_other_controls_did_not_move) {
  for (const Sz& s : sizes()) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    if (!L.any) continue;
    if (g.portrait && g.tablet) continue;   // [3.7 Q-CUBUK] ruling 460: an upright tablet's buttons moved together (test_tdpad.cpp qcubuk_tablet_*)
    const std::vector<OldBtn> o = old_buttons(g, L.k);
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      CHECK(std::fabs(L.btn[i].cx - o[i].cx) < 0.02f && std::fabs(L.btn[i].cy - o[i].cy) < 0.02f && std::fabs(L.btn[i].r - o[i].r) < 0.02f);
      CHECK(std::fabs(L.hit_r[i] - std::max(o[i].r + 4.0f * L.k * L.px, 24.0f * L.px)) < 0.02f);
    }
    // the scale k is the same rule as before (a layout that fits the controls fits the same way)
    CHECK(L.k >= 0.7f && L.k <= 1.8f);
  }
}

TEST(dpadsize_grab_radius_and_hits) {
  for (const Sz& s : sizes()) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    if (!L.any) continue;
    const float R = L.stick.r;
    const float old_capture = 1.5f * (g.portrait ? 53.0f : 60.0f) * L.k * L.px;
    CHECK(L.capture_r <= 1.5f * R + 0.01f);
    CHECK(L.capture_r >= 1.2f * R - 0.01f);                  // a fifth of the ring beyond its edge stays grabbable (portrait A: 1.23 R)
    CHECK(L.capture_r >= 0.95f * old_capture);               // the grab area never got smaller than before (portrait A: 98 % of the old one)
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {   // the grab circle never covers another control's drawn disc
      const float free_r = std::hypot(L.btn[i].cx - L.stick.cx, L.btn[i].cy - L.stick.cy) - L.btn[i].r;
      CHECK(L.capture_r <= free_r + 0.01f);
      // a finger on the middle of a control is that control, never the stick
      const TouchTarget t = touch_hit(L, L.btn[i].cx, L.btn[i].cy);
      CHECK(t.kind == TouchHitKind::Button && t.btn == int(i));
    }
    // every point of the drawn ring is the stick (the whole drawing is touchable), at the middle, the 8 directions of the bombs and 0.99 R
    CHECK(touch_hit(L, L.stick.cx, L.stick.cy).kind == TouchHitKind::Stick);
    for (int d = 0; d < 360; d += 15) {
      const float a = float(d) * 3.14159265f / 180.0f;
      CHECK(touch_hit(L, L.stick.cx + std::cos(a) * 0.99f * R, L.stick.cy + std::sin(a) * 0.99f * R).kind == TouchHitKind::Stick);
    }
    // the press distance is 0.45 R of the NEW radius: 1.2 x farther than before, the rule itself unchanged
    const float old_press = 0.45f * (g.portrait ? 53.0f : 60.0f) * L.k * L.px;
    CHECK(std::fabs(0.45f * R / old_press - 1.2f) < 1e-3f);
    CHECK(touch_stick_dirs(L, 0.45f * R, 0, 0) == kStickRight);   // exactly ON the radius presses (kStickEdgeEps: float slack, 1e-4 R)
    CHECK(touch_stick_dirs(L, 0.4498f * R, 0, 0) == 0);          // 2e-4 R short does not
    CHECK(touch_stick_dirs(L, 0.46f * R, 0, 0) == kStickRight);
    CHECK(touch_stick_dirs(L, 0.44f * R, 0, 0) == 0);
    CHECK(touch_stick_dirs(L, 0.34f * R, 0, kStickRight) == kStickRight && touch_stick_dirs(L, 0.32f * R, 0, kStickRight) == 0);
  }
}

TEST(dpadsize_redmi_a5_numbers) {
  // Redmi A5: 6.88 in, 720 x 1572 px at 1.7 (= 272 ppi): 1 dp = 0.159 mm
  const float mm_per_dp = 0.159f;
  {   // portrait (A): k = 1.155, R 61.2 dp (9.7 mm) -> 73.4 dp (11.7 mm)
    const UiMobileGeom g = mobile_match_geom(720, 1572, 1.7f, false);
    const TouchLayout L = touch_layout(g, true);
    const float R_dp = L.stick.r / L.px;
    CHECK(std::fabs(R_dp * mm_per_dp - 11.66f) < 0.1f);
    CHECK(std::fabs(R_dp / 1.2f * mm_per_dp - 9.72f) < 0.1f);
    CHECK(std::fabs(0.45f * R_dp * mm_per_dp - 5.25f) < 0.1f);   // the press distance: 4.4 mm before
    CHECK(std::fabs(L.stick.cx / L.px - 84.9f) < 0.2f && std::fabs((float(g.touch.y + g.touch.h) - L.stick.cy) / L.px - 84.9f) < 0.2f);
  }
  {   // landscape (C)
    const UiMobileGeom g = mobile_match_geom(1572, 720, 1.7f, false);
    const TouchLayout L = touch_layout(g, true);
    const float R_dp = L.stick.r / L.px;
    CHECK(std::fabs(R_dp * mm_per_dp - 13.13f) < 0.1f);          // 10.9 mm before
    CHECK(std::fabs(0.45f * R_dp * mm_per_dp - 5.91f) < 0.1f);   // 4.9 mm before
  }
}
