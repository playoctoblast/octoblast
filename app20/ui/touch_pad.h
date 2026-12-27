// app20/ui/touch_pad.h -- [MUI-2] the on-screen touch controller: its geometry, the hit test and the stick rule, as pure functions.
//
// One definition for the UI (it draws the controller inside the rectangles of ui_match_geom) and for the host (its touch router
// decides which button a finger is on). No SDL, no ImGui: the unit tests reach it directly. Units: framebuffer pixels; "pt" = design
// point = dp on a phone window (UiMobileGeom::px_per_pt).
//
// The approved drawing (docs/v35/MUI-0.md, the owner's picture): the left analog stick on the left; bottom right the biggest button is
// the bomb (DS A), next to it on its left the stop button (DS B), above the bomb the push-to-talk button, and the three small voice
// buttons L, R, Y (DS L, R, Y: the game's applause / sad / scream sounds) in a row above the stop button. Size and place are FIXED
// relative to the screen (no sliders, ruling s25): every number below is a design number scaled by one factor k that follows the
// rectangle the controller lives in, never by the finger.
//
//   Portrait (phone A, tablet B): the rectangle is `touch` (full width, the bottom 150..300 pt). Design size 360 x 176 pt; k =
//     min(w / 360, h / 176) clamped 0.7..1.8; the x of a centre is a fraction of the width, the y a fraction of the height:
//       stick ring (x max(0.19 w, 73.6 k), y h - 73.6 k) r 63.6 k ([DPAD-SIZE]; it was (0.19 w, 0.53 h) r 53 k) | bomb (0.85 w, 0.705 h) r 46 k | stop (0.594 w, 0.761 h) r 31 k
//       talk (0.828 w, 0.25 h) r 30 k | L (0.406 w) R (0.539 w) Y (0.672 w) at 0.18 h, r 23 k
//   Landscape (phone C, tablet D): the two bands `touch_left` / `touch_right`; k = min(wL/280, wR/280, hR/164) clamped 0.8..1.8.
//     Left band: stick ring centre x = 0.4 w_L + 12 k, y = h_L - 82 k, r 72 k ([DPAD-SIZE]; it was 0.4 w_L, h_L - 84 k, r 60 k).
//     Right band, from its bottom right corner (w, h): bomb (w - 60 k, h - 56 k) r 46 k; stop (w - 144 k, h - 46 k) r 32 k;
//       talk (w - 60 k, h - 136 k) r 28 k; Y (w - 116 k), R (w - 164 k), L (w - 212 k) at h - 136 k, r 22 k.
//     The highest element of the right band is 164 k pt over its bottom: at 800x360 (band 296 pt, k = 1) that is y = 132 pt in the
//     band, 196 pt in the window: under the notice cards that stack from y = 64 pt in the right band (MUI1B-K3).
//   [DPAD-SIZE] (17 Nov: 20 % larger, nearer to the middle and the bottom of the screen) the stick's radius is
//   kStickGrow = 1.2 times the design radius above (portrait 63.6 k, landscape 72 k) and its place moved inward and down: the numbers in
//   touch_layout. Everything that is a fraction of the radius (bombs, press 0.45 R, release 0.33 R, capture) grows with it; the other buttons
//   are exactly where they were.
//   [DPAD-LOOK] (17 Nov, owner choice "G: Bombalar") the stick is DRAWN as four bombs, not a ring and a knob (numbers at kBomb* below).
//   The stick is a FIXED ring (not floating): a finger that goes down within 1.5 ring radii of its centre is the stick until it lifts.
//   [3.7 T-DPAD, Q-CUBUK] ... unless the player chose "Yön tuşu: Serbest" (the floating stick, touch_float_* below; the default stays fixed).
//   [3.7 Q-CUBUK] an upright TABLET's buttons (kTabletGap below): the same sizes and the same bomb, the others one clear gap apart beside it.
//   Hit radius of a button = max(its radius + 4 k pt, 24 dp): the 48 dp rule.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "ui/ui_input.h"

namespace blt2 {

struct TouchDisc {
  float cx = 0, cy = 0, r = 0;
  bool shown = false;
};

// a half plane nx * x + ny * y <= c
struct TouchHalf {
  float nx = 0, ny = 0, c = 0;
};

struct TouchLayout {
  bool any = false;              // a controller is drawn (the geometry has touch rectangles)
  TouchDisc stick;               // the fixed ring
  float knob_r = 0;              // the knob's radius
  float reach = 0;               // knob travel limit = 0.55 ring radii (px)
  float capture_r = 0;           // a finger that starts within this distance of the ring's centre is the stick (1.5 R, less where it would cover a button)
  TouchDisc btn[size_t(TouchBtn::Count)];
  float hit_r[size_t(TouchBtn::Count)] = {};
  float k = 1;                   // the design scale used
  UiMobileGeomRect area[2];      // the rectangles it lives in (portrait: touch twice's first only; landscape: left, right)
  int n_area = 0;
  float px = 1;                  // pixels per design point
  // [3.7 Q-CUBUK] the floating stick
  float fr = 1;                  // its ring's radius (px)
  float mm = 6.3f;               // pixels per real millimetre
  UiMobileGeomRect fzone;        // the movement area: a finger that goes down here, on no button, is the stick
  float fhx = 0, fhy = 0;        // where the ring rests before the first touch
  static constexpr int kHalves = 4 + int(TouchBtn::Count);
  TouchHalf fkeep[kHalves];      // where the ring's centre may be dragged to: the whole ring in the area, beside every button
};

// [3.7 Q-CUBUK] An upright tablet's buttons (25 Dec: the bomb and the pause button were too far apart): the bomb stays exactly where it was and every
// button keeps its size; only the distances change. They were fractions of the width (41 mm from bomb to stop on an 11 inch iPad, 19 mm of glass between
// them); now each button is one clear gap from its neighbours (touch_detail::tablet_buttons): the gap of TouchTune, 6 mm, on a tablet whose buttons are
// smaller than that iPad's in proportion (kTabletGap design units), less where the band is too narrow for it.
constexpr float kTabletGap = 22.0f;

// [DPAD-SIZE] the stick's design radius (pt at k = 1) is the old one times this; the clear space to the window's bottom edge and, in
// portrait, to its left edge, in pt at k = 1 (the immersive window's own edge: the Java side keeps the cutout and the corners out of it).
constexpr float kStickGrow = 1.2f;
constexpr float kStickPortraitR = 53.0f * kStickGrow;    // 63.6 (was 53)
constexpr float kStickLandscapeR = 60.0f * kStickGrow;   // 72 (was 60)
constexpr float kStickEdgePt = 10.0f;                    // ring to the bottom / left edge of the window, of k

namespace touch_detail {
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
// keeps a disc fully inside its rectangle
inline void keep_inside(TouchDisc& d, const UiMobileGeomRect& a) {
  if (a.w <= 0 || a.h <= 0) return;
  const float r = d.r;
  d.cx = clampf(d.cx, float(a.x) + r, std::max(float(a.x) + r, float(a.x + a.w) - r));
  d.cy = clampf(d.cy, float(a.y) + r, std::max(float(a.y) + r, float(a.y + a.h) - r));
}
// [3.7 Q-CUBUK] the point pushed out of every half plane it breaks, one after another, a fixed number of rounds: inside all of them where that is
// possible. Every step is the projection on a convex set, so two points never end farther apart than they were (the ring never outruns the finger).
inline void push_inside(const TouchHalf* h, int n, float* x, float* y) {
  for (int round = 0; round < 24; ++round) {
    bool moved = false;
    for (int i = n - 1; i >= 0; --i) {   // the area's own four sides last
      const float over = h[i].nx * *x + h[i].ny * *y - h[i].c;
      if (over <= 0) continue;
      *x -= over * h[i].nx;
      *y -= over * h[i].ny;
      moved = true;
    }
    if (!moved) return;
  }
}
// [3.7 Q-CUBUK] an upright tablet's buttons in the band `a`; `u` = pixels a design unit, `mm` = pixels a millimetre. The bomb where it always was, the
// stop on its left, the talk button over it as high as the band allows (so to the right), then Y, R, L in one row to the left, as the approved drawing has
// them. Neighbours are one gap apart. Too narrow a band: the gap shrinks first (to 1 mm), the sizes only after that (the live knobs `buttons`, `gap`; no
// real tablet's built-in layout gets there: test_tdpad.cpp). Returns the size factor that was used.
inline float tablet_buttons(const UiMobileGeomRect& a, float u, float mm, TouchDisc* out) {
  const float X = float(a.x), Y = float(a.y), W = float(a.w), H = float(a.h), edge = 1.2f * mm;
  constexpr int n = int(TouchBtn::Count);
  float s = touch_tune().buttons, gap = std::min(touch_tune().gap * mm, kTabletGap / 6.0f * touch_tune().gap * u);
  for (int round = 0; round < 120; ++round) {
    const float rb = 46.0f * u * s, rs = 31.0f * u * s, rt = 30.0f * u * s, r = 23.0f * u * s;
    const float bx = std::min(X + 0.85f * W, X + W - rb - edge), by = std::min(Y + 0.705f * H, Y + H - rb - 0.8f * mm);
    const float sy = std::min(by + 0.056f * H, Y + H - rs - 0.8f * mm), ds = rb + rs + gap;
    const float dt = rb + rt + gap, ty = std::max(Y + rt + edge, by - dt), tx = bx + std::sqrt(std::max(0.0f, dt * dt - (by - ty) * (by - ty)));
    // Y: one gap from the bomb and from the talk button, on their left
    const float db = rb + r + gap, dk = rt + r + gap, d = std::hypot(tx - bx, ty - by), m = (db * db - dk * dk + d * d) / (2 * d);
    const float q = std::sqrt(std::max(0.0f, db * db - m * m)), ex = (tx - bx) / d, ey = (ty - by) / d;
    const float yx = bx + ex * m + ey * q, yy = by + ey * m - ex * q, step = 2 * r + gap;
    auto put = [&](TouchBtn b, float cx, float cy, float rr) { out[size_t(b)] = TouchDisc{cx, cy, rr, true}; };
    put(TouchBtn::Bomb, bx, by, rb);
    put(TouchBtn::Stop, bx - std::sqrt(ds * ds - (sy - by) * (sy - by)), sy, rs);
    put(TouchBtn::Talk, tx, ty, rt);
    put(TouchBtn::Y, yx, yy, r);
    put(TouchBtn::R, yx - step, yy, r);
    put(TouchBtn::L, yx - 2 * step, yy, r);
    bool fits = true;
    for (int i = 0; i < n; ++i) {
      const TouchDisc& p = out[i];
      fits = fits && p.cx - p.r >= X && p.cx + p.r <= X + W - 0.8f * mm && p.cy - p.r >= Y + 0.5f * mm && p.cy + p.r <= Y + H;
      for (int j = i + 1; j < n; ++j) fits = fits && std::hypot(p.cx - out[j].cx, p.cy - out[j].cy) >= p.r + out[j].r + gap - 0.05f * mm;
    }
    if (fits) break;
    if (gap > mm) gap = std::max(mm, gap - 0.2f * mm);
    else s *= 0.97f;
  }
  return s;
}
// the floating stick's numbers of a layout whose stick and buttons are placed
inline void float_layout(TouchLayout& L) {
  const TouchTune& t = touch_tune();
  const UiMobileGeomRect& a = L.area[0];
  L.fzone = a;
  if (L.n_area < 2) L.fzone.w = a.w / 2;   // upright: the band's left half; sideways: the left band
  const float x0 = float(L.fzone.x), y0 = float(L.fzone.y), x1 = x0 + float(L.fzone.w), y1 = y0 + float(L.fzone.h);
  L.fr = std::min(t.r_mm * L.mm, 0.45f * std::min(x1 - x0, y1 - y0));   // a ring that fits the area at all
  const float R = L.fr;
  const float right = L.n_area < 2 ? x1 : x1 - R;   // upright: only the buttons are beside it there (below); sideways: the picture
  L.fkeep[0] = TouchHalf{-1, 0, -(x0 + R)};
  L.fkeep[1] = TouchHalf{1, 0, right};
  L.fkeep[2] = TouchHalf{0, -1, -(y0 + R)};
  L.fkeep[3] = TouchHalf{0, 1, y1 - R};
  L.fhx = L.stick.cx, L.fhy = L.stick.cy;
  for (int i = 0; i < int(TouchBtn::Count); ++i) {   // beside button i, seen from the start place (the talk button's place counts when it is not drawn too)
    const TouchDisc& b = L.btn[i];
    const float dx = b.cx - L.stick.cx, dy = b.cy - L.stick.cy, d = std::max(std::hypot(dx, dy), 1e-3f);
    TouchHalf& h = L.fkeep[4 + i];
    h.nx = dx / d, h.ny = dy / d;
    h.c = h.nx * b.cx + h.ny * b.cy - b.r - R - L.px;
  }
  push_inside(L.fkeep, TouchLayout::kHalves, &L.fhx, &L.fhy);
}
}  // namespace touch_detail

// `talk` = the push-to-talk button is drawn (voice available on this device); the space stays reserved either way, so a build
// that gets voice later does not move the other buttons.
inline TouchLayout touch_layout(const UiMobileGeom& g, bool talk) {
  using namespace touch_detail;
  TouchLayout L;
  const float px = g.px_per_pt > 0 ? g.px_per_pt : 1.0f;
  L.px = px;
  L.mm = g.px_per_mm;
  auto set = [&](TouchBtn b, float cx, float cy, float r, float k, const UiMobileGeomRect& a) {
    TouchDisc& d = L.btn[size_t(b)];
    d.cx = cx;
    d.cy = cy;
    d.r = r;
    d.shown = b != TouchBtn::Talk || talk;
    keep_inside(d, a);
    L.hit_r[size_t(b)] = std::max(r + 4.0f * k * px, 24.0f * px);
  };
  if (g.portrait) {
    const UiMobileGeomRect& a = g.touch;
    if (a.w <= 0 || a.h <= 0) return L;
    L.any = true;
    L.area[0] = a;
    L.n_area = 1;
    const float wpt = float(a.w) / px, hpt = float(a.h) / px;
    const float k = clampf(std::min(wpt / 360.0f, hpt / 176.0f), 0.7f, 1.8f);
    L.k = k;
    const float W = float(a.w), H = float(a.h), X = float(a.x), Y = float(a.y), u = k * px;
    // [DPAD-SIZE] 1.2 x the radius, anchored on the bottom edge (kStickEdgePt over it: it was 29.7 pt at k = 1) and as far from the left edge as
    // the old one was or kStickEdgePt, whichever leaves it nearer the middle (360 wide: centre x 68.4 -> 73.6, y 93.3 -> 102.4)
    L.stick = TouchDisc{X + std::max(0.19f * W, (kStickPortraitR + kStickEdgePt) * u), Y + H - (kStickPortraitR + kStickEdgePt) * u,
                        kStickPortraitR * u, true};
    keep_inside(L.stick, a);
    if (g.tablet) {   // [3.7 Q-CUBUK] beside each other
      TouchDisc d[size_t(TouchBtn::Count)];
      const float s = tablet_buttons(a, u, L.mm, d);
      for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) set(TouchBtn(i), d[i].cx, d[i].cy, d[i].r, k * s, a);
    } else {
    set(TouchBtn::Bomb, X + 0.85f * W, Y + 0.705f * H, 46.0f * u, k, a);
    set(TouchBtn::Stop, X + 0.594f * W, Y + 0.761f * H, 31.0f * u, k, a);
    set(TouchBtn::Talk, X + 0.828f * W, Y + 0.25f * H, 30.0f * u, k, a);
    set(TouchBtn::L, X + 0.406f * W, Y + 0.18f * H, 23.0f * u, k, a);
    set(TouchBtn::R, X + 0.539f * W, Y + 0.18f * H, 23.0f * u, k, a);
    set(TouchBtn::Y, X + 0.672f * W, Y + 0.18f * H, 23.0f * u, k, a);
    }
  } else {
    const UiMobileGeomRect& l = g.touch_left;
    const UiMobileGeomRect& r = g.touch_right;
    if (l.w <= 0 || r.w <= 0) return L;
    L.any = true;
    L.area[0] = l;
    L.area[1] = r;
    L.n_area = 2;
    const float wl = float(l.w) / px, wr = float(r.w) / px, hr = float(r.h) / px;
    const float k = clampf(std::min(std::min(wl / 280.0f, wr / 280.0f), hr / 164.0f), 0.8f, 1.8f);
    L.k = k;
    const float u = k * px;
    // [DPAD-SIZE] 1.2 x the radius: the left edge of the ring stays where it was (it grows inward, toward the picture, 12 k), the bottom
    // edge is kStickEdgePt over the window's edge (it was 24 k): centre x 0.4 w + 12 k, y h - 82 k
    L.stick = TouchDisc{float(l.x) + 0.4f * float(l.w) + (kStickLandscapeR - 60.0f) * u,
                        float(l.y + l.h) - (kStickLandscapeR + kStickEdgePt) * u, kStickLandscapeR * u, true};
    keep_inside(L.stick, l);
    const float RX = float(r.x + r.w), RY = float(r.y + r.h);
    set(TouchBtn::Bomb, RX - 60.0f * u, RY - 56.0f * u, 46.0f * u, k, r);
    set(TouchBtn::Stop, RX - 144.0f * u, RY - 46.0f * u, 32.0f * u, k, r);
    set(TouchBtn::Talk, RX - 60.0f * u, RY - 136.0f * u, 28.0f * u, k, r);
    set(TouchBtn::Y, RX - 116.0f * u, RY - 136.0f * u, 22.0f * u, k, r);
    set(TouchBtn::R, RX - 164.0f * u, RY - 136.0f * u, 22.0f * u, k, r);
    set(TouchBtn::L, RX - 212.0f * u, RY - 136.0f * u, 22.0f * u, k, r);
  }
  L.knob_r = 0.45f * L.stick.r;
  L.reach = 0.55f * L.stick.r;
  L.capture_r = 1.5f * L.stick.r;
  // [DPAD-SIZE] the grab radius never covers another control's drawn disc (the bigger ring in portrait reaches the L button's side), but
  // stays at least 1.1 ring radii: where the 1.5 R circle is free (everywhere but portrait A) it is the old rule, 1.5 R
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
    const float free_r = std::hypot(L.btn[i].cx - L.stick.cx, L.btn[i].cy - L.stick.cy) - L.btn[i].r;
    L.capture_r = std::min(L.capture_r, std::max(free_r, 1.1f * L.stick.r));
  }
  float_layout(L);
  return L;
}

enum class TouchHitKind : uint8_t { None, Stick, Button };
struct TouchTarget {
  TouchHitKind kind = TouchHitKind::None;
  int btn = -1;
};

// What is under a finger that goes down at (x, y). The stick wins inside its capture circle (nothing else is near it); among
// buttons the one whose centre is nearest in units of its own hit radius wins (the 48 dp slop zones may overlap).
inline TouchTarget touch_hit(const TouchLayout& L, float x, float y) {
  TouchTarget t;
  if (!L.any) return t;
  const float sd = std::hypot(x - L.stick.cx, y - L.stick.cy);
  if (sd <= L.capture_r) {
    t.kind = TouchHitKind::Stick;
    return t;
  }
  float best = 1e9f;
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
    if (!L.btn[i].shown) continue;
    const float d = std::hypot(x - L.btn[i].cx, y - L.btn[i].cy) / L.hit_r[i];
    if (d <= 1.0f && d < best) {
      best = d;
      t.kind = TouchHitKind::Button;
      t.btn = int(i);
    }
  }
  return t;
}

// Whether (x, y) is inside the controller's rectangles at all (a finger there is never also the DS picture's or the UI's).
inline bool touch_in_area(const TouchLayout& L, float x, float y) {
  for (int i = 0; i < L.n_area; ++i) {
    const UiMobileGeomRect& a = L.area[i];
    if (x >= float(a.x) && x < float(a.x + a.w) && y >= float(a.y) && y < float(a.y + a.h)) return true;
  }
  return false;
}

// The stick rule ([AND-FIX1], 17 Nov: the touch stick was far too sensitive; it becomes a digital input
// with 8 directions): the stick LOOKS analog (the knob follows the finger,
// touch_knob_offset) but its OUTPUT is a digital 8-way pad: N, NE, E, SE, S, SW, W, NW in equal 45 degree sectors (the sector of E is
// -22.5..+22.5 degrees, and so on) plus neutral. The finger's offset is measured on the finger, not on the clamped knob.
//   [DPAD-SIZE: R is now 1.2 x that: 63.6 / 72 dp times k, so every distance below grows 20 %; the fractions are the same. Redmi A5 at k = 1.15: R = 11.6 mm, press 5.2 mm.]
//   Radius (units of the ring's radius R; the ring WAS 53 dp (portrait) / 60 dp (landscape) in radius times the layout scale k, so on the Redmi
//   A5 (6.88 in, 720x1572 px = 272 ppi, 1 dp = 0.159 mm) R = 61 dp = 9.7 mm at k = 1.15, measured on the phone; 8.4 mm at k = 1): press at 0.45 R
//   (27 dp, 4.4 mm), release at 0.33 R (20 dp, 3.2 mm). Before: press 0.22 R (13 dp, 2.1 mm), release 0.14 R (8 dp, 1.3 mm): a thumb at rest on the
//   glass, whose pad rolls by 2 to 3 mm, was already a direction. A tremor of the resting thumb (up to ~1.5 mm = 9.5 dp = 0.16 R) now makes
//   nothing (tested at 0.18 R); the knob (travel 0.55 R) is ~80 % out when a direction lights. The 0.12 R gap between press and release keeps a
//   finger that hovers at the edge from flickering.
//   Angle: a direction that is held keeps its sector until the finger is more than 7 degrees past the border into the next one
//   (the held sector is 59 degrees wide, a new one is entered 7 degrees late), so a finger resting on a border does not flip; with
//   nothing held the nearest sector wins. A 1 mm wiggle at the press radius (4.4 mm) is 13 degrees: a border resting finger would
//   flip on every wiggle without that band; with it the wiggle has to exceed 7 degrees past the border.
//   The DS d-pad has no diagonal key: a diagonal is two d-pad keys (Up|Right, ...), as the router sends them.
enum : uint8_t { kStickUp = 1, kStickDown = 2, kStickLeft = 4, kStickRight = 8 };
constexpr float kStickPressR = 0.45f;     // of the ring radius
constexpr float kStickReleaseR = 0.33f;
constexpr float kStickAngleHystDeg = 7.0f;
constexpr float kStickEdgeEps = 1e-4f;    // of the ring radius: float rounding slack on the two radii above (see touch_stick_dirs)

// sector index: 0 E, 1 SE, 2 S, 3 SW, 4 W, 5 NW, 6 N, 7 NE (clockwise on the screen: y grows downwards); -1 = not a legal 8-way state
inline int touch_stick_sector_of_bits(uint8_t b) {
  const bool u = b & kStickUp, d = b & kStickDown, l = b & kStickLeft, r = b & kStickRight;
  if ((u && d) || (l && r)) return -1;
  if (r) return d ? 1 : u ? 7 : 0;
  if (l) return d ? 3 : u ? 5 : 4;
  return d ? 2 : u ? 6 : -1;
}
inline uint8_t touch_stick_bits_of_sector(int s) {
  static const uint8_t kBits[8] = {kStickRight,
                                   uint8_t(kStickRight | kStickDown),
                                   kStickDown,
                                   uint8_t(kStickLeft | kStickDown),
                                   kStickLeft,
                                   uint8_t(kStickLeft | kStickUp),
                                   kStickUp,
                                   uint8_t(kStickRight | kStickUp)};
  return kBits[s & 7];
}
inline uint8_t touch_stick_dirs(const TouchLayout& L, float dx, float dy, uint8_t prev) {
  const float R = L.stick.r > 0 ? L.stick.r : 1.0f;
  const float mag = std::hypot(dx, dy) / R;
  const int held = touch_stick_sector_of_bits(prev);
  // [DPAD-SIZE] kStickEdgeEps: a finger exactly ON the press (or release) radius counts as reaching it; the sum cx + 0.45 R - cx of a bigger
  // radius can come out one float ulp short of 0.45 R (host_tests touch_router_fingers puts a finger there), and 1e-4 R is 0.007 dp
  if (mag < (held >= 0 ? kStickReleaseR : kStickPressR) - kStickEdgeEps) return 0;
  float deg = std::atan2(dy, dx) * (180.0f / 3.14159265358979f);   // -180..180, 0 = east, +90 = south
  if (deg < 0) deg += 360.0f;
  int s = int(std::floor((deg + 22.5f) / 45.0f)) & 7;   // the nearest sector
  if (held >= 0 && s != held) {
    float off = deg - 45.0f * float(held);   // the finger's angle from the held sector's centre, -180..180
    while (off > 180.0f) off -= 360.0f;
    while (off < -180.0f) off += 360.0f;
    if (std::fabs(off) <= 22.5f + kStickAngleHystDeg) s = held;
  }
  return touch_stick_bits_of_sector(s);
}

// The knob's drawn offset (in ring radii, |v| <= 0.55) for a finger at (dx, dy) from the centre.
inline void touch_knob_offset(const TouchLayout& L, float dx, float dy, float* sx, float* sy) {
  const float d = std::hypot(dx, dy);
  const float s = d > L.reach && d > 0 ? L.reach / d : 1.0f;
  const float r = L.stick.r > 0 ? L.stick.r : 1.0f;
  *sx = dx * s / r;
  *sy = dy * s / r;
}

// ---- [3.7 T-DPAD, Q-CUBUK] the floating stick: Kontroller > Dokunmatik tuşlar > "Yön tuşu: Serbest" (rulings 358, 359, 460; docs/v37/Q-CUBUK.md) ----
// The owner (25 Dec, ruling 460): as the shooters have it. The default stays the fixed pad above (ruling 359).
//   * Touch: a finger that goes down in the movement area (TouchLayout::fzone) and not on a button (buttons win, the same nearest-centre rule as
//     touch_hit) opens a ring whose centre is exactly under it. Nothing is pressed yet. It is the stick until it lifts, wherever it goes.
//   * Inside the ring (R = 8 real millimetres) the ring does not move at all: only the knob and the direction do. A turn is the knob crossing the ring.
//   * Past the rim the ring is dragged by the overshoot only: centre = finger - R * unit(centre -> finger). So no event moves it farther than the
//     finger moved, and a change of direction by itself moves it by nothing.
//   * The drawn ring stays whole and beside the buttons while there is room (TouchLayout::fkeep). Where it is stopped, the finger and the knob go on
//     without it: `wx, wy`, the centre the directions are measured from, is dragged on, so a turn there takes no longer than anywhere else. A ring that
//     OPENED nearer to an edge or a button stays there (its centre is the finger's place: anything else would be a direction nobody asked for).
//   * Direction (8 ways, owner 17 Nov): taken at 0.25 R (2 mm), let go inside 0.17 R (1.4 mm); a main direction is 60 degrees wide, a diagonal 30; the
//     held one is kept up to 5 degrees past its border.
//   * Lift: neutral at once; the ring stays where it is and dims (ui/overlay/touch_controller.cpp). The next touch opens a new one under the finger.
//
// [3.7 Q-CUBUK] The second variant for the owner's trial, «kaydırma» (`touch tune mode=drag`, a TEST app only): what counts is how the finger MOVES, as on the
// right half of the shooters' screen; there is no centre and no ring.
//   * Touch: anywhere in the same movement area; nothing is pressed.
//   * Start: 2 mm of movement (TouchTune::start_mm) take its direction, which is held while the finger is down, still or going on.
//   * Turn: the movement since the mark counts. While the finger goes on in the held direction (its sector and the 5 degrees of hold) the mark goes with it, so
//     the way back starts at the turning point, wherever that is; 3.2 mm (turn_mm) in any other direction turn at once, a reversal too, and put the mark there.
//   * Tremor: a thumb that rolls 1.5 mm to every side never gets 2 mm from its landing, nor 3.2 mm from its mark. Slow drift: while a direction is held the
//     mark creeps after the finger with kDragForgetMmS, so what moves no faster than that never adds up to a turn (quick turns go at
//     about 200 mm a second). Before the start it does not creep: there 2 mm from the landing count, however slowly, as on the ring.
//   * Lift, and whatever ends a touch: neutral at once, as above.
constexpr float kDragForgetMmS = 6.0f;
constexpr float kFloatMainHalfDeg = 30.0f;   // half the width of a main direction; a diagonal has the 30 degrees between two of them
constexpr float kFloatHoldDeg = 5.0f;

struct TouchFloatStick {
  float wx = 0, wy = 0;   // the working centre: the knob and the direction are the finger's offset from it (framebuffer pixels)
  float px = 0, py = 0;   // the ring's centre as it is drawn: the working one, kept inside
  uint8_t dirs = 0;       // the held directions (kStick*)
  TouchHalf keep[TouchLayout::kHalves];   // the layout's fkeep, opened as far as this touch needs it
  bool drag = false;      // «kaydırma»: this touch follows the movement rule (wx, wy and px, py are then the finger itself)
  float mx = 0, my = 0;   // ... the mark the movement is measured from
  uint32_t ms = 0;        // ... the time of the last event
};

// Whether a finger going down at (x, y) is in the movement area (buttons are tested first by touch_hit_float).
inline bool touch_float_zone(const TouchLayout& L, float x, float y) {
  const UiMobileGeomRect& a = L.fzone;
  return L.any && x >= float(a.x) && x < float(a.x + a.w) && y >= float(a.y) && y < float(a.y + a.h);
}

// touch_hit for the floating mode: a button (as touch_hit) first, else the movement area is the stick, else nothing.
inline TouchTarget touch_hit_float(const TouchLayout& L, float x, float y) {
  TouchTarget t;
  if (!L.any) return t;
  float best = 1e9f;
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
    if (!L.btn[i].shown) continue;
    const float d = std::hypot(x - L.btn[i].cx, y - L.btn[i].cy) / L.hit_r[i];
    if (d <= 1.0f && d < best) {
      best = d;
      t.kind = TouchHitKind::Button;
      t.btn = int(i);
    }
  }
  if (t.kind == TouchHitKind::None && touch_float_zone(L, x, y)) t.kind = TouchHitKind::Stick;
  return t;
}

// The directions for a finger at (dx, dy) from the centre, in radii of the floating ring; `prev` = the held ones.
inline uint8_t touch_float_dirs(float dx, float dy, uint8_t prev) {
  const TouchTune& t = touch_tune();
  const int held = touch_stick_sector_of_bits(prev);
  if (std::hypot(dx, dy) < (held >= 0 ? t.release : t.dead) - kStickEdgeEps) return 0;
  float deg = std::atan2(dy, dx) * (180.0f / 3.14159265358979f);   // 0 = east, 90 = south, 0..360
  if (deg < 0) deg += 360.0f;
  auto off = [&](int s) {   // the angle from the middle of sector s, 0..180
    const float a = std::fabs(deg - 45.0f * float(s));
    return a > 180.0f ? 360.0f - a : a;
  };
  if (held >= 0 && off(held) <= ((held & 1) ? 45.0f - kFloatMainHalfDeg : kFloatMainHalfDeg) + kFloatHoldDeg) return prev;
  for (int s = 0; s < 8; s += 2)
    if (off(s) <= kFloatMainHalfDeg) return touch_stick_bits_of_sector(s);
  int best = 1;
  for (int s = 3; s < 8; s += 2)
    if (off(s) < off(best)) best = s;
  return touch_stick_bits_of_sector(best);
}

// «kaydırma»: the finger moved to (x, y) at `ms`.
inline uint8_t touch_drag_move(const TouchLayout& L, TouchFloatStick* s, float x, float y, uint32_t ms) {
  const TouchTune& t = touch_tune();
  const float gx = s->px - s->mx, gy = s->py - s->my, g = std::hypot(gx, gy), dt = float(std::max(int32_t(ms - s->ms), int32_t(0))) * 0.001f;
  if (s->dirs != 0 && g > 0) {   // while the finger was where the last event left it, the mark crept there
    const float f = std::min(1.0f, kDragForgetMmS * L.mm * dt / g);
    s->mx += gx * f, s->my += gy * f;
  }
  s->ms = ms;
  s->px = s->wx = x, s->py = s->wy = y;
  const float vx = x - s->mx, vy = y - s->my, v = std::hypot(vx, vy);
  if (v <= 0) return s->dirs;
  const uint8_t way = touch_float_dirs(vx / v, vy / v, s->dirs);
  if ((s->dirs != 0 && way == s->dirs) || v >= (s->dirs != 0 ? t.turn_mm : t.start_mm) * L.mm - 1e-3f) s->dirs = way, s->mx = x, s->my = y;
  return s->dirs;
}

// A finger went down on the floating stick at (x, y): the ring opens under it, nothing held. `ms` = the event's time (only «kaydırma» asks).
inline void touch_float_down(const TouchLayout& L, TouchFloatStick* s, float x, float y, uint32_t ms = 0) {
  *s = TouchFloatStick{};
  s->drag = touch_tune().drag;
  s->mx = x, s->my = y, s->ms = ms;
  s->wx = s->px = x;
  s->wy = s->py = y;
  for (int i = 0; i < TouchLayout::kHalves; ++i) {
    s->keep[i] = L.fkeep[i];
    s->keep[i].c = std::max(s->keep[i].c, s->keep[i].nx * x + s->keep[i].ny * y);
  }
}

// The finger moved to (x, y): the new held directions (also kept in s->dirs).
inline uint8_t touch_float_move(const TouchLayout& L, TouchFloatStick* s, float x, float y, uint32_t ms = 0) {
  if (s->drag) return touch_drag_move(L, s, x, y, ms);
  const float R = L.fr > 0 ? L.fr : 1.0f;
  const float dx = x - s->wx, dy = y - s->wy, d = std::hypot(dx, dy);
  if (d > R) {
    s->wx = x - dx / d * R, s->wy = y - dy / d * R;
    s->px = s->wx, s->py = s->wy;
    touch_detail::push_inside(s->keep, TouchLayout::kHalves, &s->px, &s->py);
  }
  s->dirs = touch_float_dirs((x - s->wx) / R, (y - s->wy) / R, s->dirs);
  return s->dirs;
}

// ---- [DPAD-LOOK] the bomb pad: how the stick is DRAWN (docs/v35/DPAD-LOOK.md) --------------------------------------------------------
// The owner's words (17 Nov, "G: Bombalar"): not an analog ring but four small bombs, one per direction, an arrow on each, the fuses
// look at the centre. Drawing only: the touch area, the 8-way rule above and the router are unchanged. Everything is a fraction of the
// stick's ring radius R (so the whole control lives inside the ring's footprint; [DPAD-SIZE] R itself grew 20 %, nothing else moved) and four-fold symmetric:
// bomb k (0 up, 1 right, 2 down, 3 left) is bomb 0 turned k quarter turns clockwise.
constexpr float kBombC = 0.55f;           // distance of a bomb's centre from the pad's centre
constexpr float kBombR = 0.31f;           // the body's radius (the draft had 0.24: bigger so an arrow reads under a thumb)
constexpr float kBombRim = 1.125f;        // the blue rim's radius, of the body's
constexpr float kBombHalo = 1.18f;        // the dark halo behind it (its centre is 0.21 body radii lower: one light from the top left)
constexpr float kBombHaloDrop = 0.21f;
constexpr float kBombSquashX = 1.18f;     // pressed: the body becomes an ellipse, this wide (sideways, of the body radius) ...
constexpr float kBombSquashIn = 0.083f;   // ... and sits this much nearer the centre
constexpr float kBombPopFar = 1.40f;      // the outermost end of a "pop" tick, from the pressed body's centre, of the body radius
constexpr float kBombCapIn = 0.19f;       // the cap's inner end, from the pad's centre (the fuse starts there)
constexpr float kBombFuseTip = 0.10f;     // where a fuse ends: it points at the centre
constexpr float kBombCentre = 0.05f;      // the centre mark
constexpr float kBombStroke = 0.03f;      // the ink outline of a body, of R
constexpr float kBombPopW = 0.04f;        // the width of a pop tick, of R
// bit of UiTouchPad / touch_stick_dirs for bomb k
constexpr uint8_t kBombBit[4] = {kStickUp, kStickRight, kStickDown, kStickLeft};

// bomb k's body centre as an offset from the pad's centre, in units of R
inline void touch_bomb_dir(int k, float* ux, float* uy) {   // the unit vector from the pad's centre to bomb k (y grows downwards)
  static const float kX[4] = {0, 1, 0, -1}, kY[4] = {-1, 0, 1, 0};
  *ux = kX[k & 3];
  *uy = kY[k & 3];
}
// The farthest point of anything drawn for bomb k from the pad's centre, in units of R, pressed (the pop ticks, the squashed body, its
// halo) or not (the halo, the rim and the body's stroke). The halo drops straight down on the screen, so the down bomb reaches farthest.
// The footprint test pins this <= 1.
inline float touch_bomb_extent(int k, bool pressed) {
  const float drop = (k & 3) == 2 ? kBombHaloDrop : ((k & 3) == 0 ? -kBombHaloDrop : 0.0f);   // along the outward axis, of the body radius
  if (!pressed) return kBombC + kBombR * std::max(kBombHalo + drop, kBombRim) + 0.5f * kBombStroke;
  const float cen = kBombC - kBombSquashIn * kBombR;   // the pressed body's centre
  const float halo_ry = 1.083f;                        // the halo ellipse, radial half axis (of the body radius)
  return std::max(cen + kBombR * (halo_ry + drop), cen + kBombPopFar * kBombR) + 0.5f * kBombPopW;
}

// The bits that are LIT for this frame. The UI is given what the router measured (the finger's offset on the ring, as the knob's
// offset: clamped to 0.55 R, but the clamp keeps the angle and stays above the press radius 0.45 R, so the same rule gives the same
// answer); `prev` = what this function returned for the last frame (the hysteresis), 0 when no finger is on the stick.
inline uint8_t touch_stick_lit(const TouchLayout& L, bool finger, float sx, float sy, uint8_t prev) {
  if (!finger) return 0;
  const float R = L.stick.r > 0 ? L.stick.r : 1.0f;
  return touch_stick_dirs(L, sx * R, sy * R, prev);
}

}  // namespace blt2
