// app20/ui/overlay/touch_controller.cpp -- [MUI-2] the on-screen touch controller, drawn inside the rectangles of ui_match_geom
// (docs/v35/MUI-2.md; geometry and rules in ui/touch_pad.h). Only the stick and the buttons: nothing else lives in those bands.
// The fingers are routed by the HOST (host/desktop/touch_pad_input.*): this code draws, it never hit-tests, and it emits no action.
// The look follows the owner's drawing (MUI-0): dark navy discs with a white ring (the stick since [DPAD-LOOK]: four bombs with arrows), the biggest button yellow with a bomb on it (DS A),
// next to it a hand (stop, DS B), above it the microphone (push-to-talk), and the small round L, R, Y (applause, sad, scream).
// Size and opacity are FIXED against the screen (no setting): every alpha below is a constant.
#include <algorithm>
#include <cmath>
#include <vector>

#include "ui/overlay/overlay.h"
#include "ui/touch_pad.h"

namespace blt2::ui::overlay {

namespace {

constexpr ImU32 kDiscFill = IM_COL32(17, 26, 62, 170);
constexpr ImU32 kDiscFillDown = IM_COL32(60, 80, 170, 215);
constexpr ImU32 kRing = IM_COL32(255, 255, 255, 190);
constexpr ImU32 kRingDown = IM_COL32(255, 213, 79, 255);
constexpr ImU32 kBombFill = IM_COL32(255, 199, 44, 215);
constexpr ImU32 kBombFillDown = IM_COL32(255, 222, 120, 245);
constexpr ImU32 kBombEdge = IM_COL32(183, 121, 31, 255);
constexpr ImU32 kInkDark = IM_COL32(35, 26, 0, 255);

void bomb_icon(const Painter& p, ImVec2 c, float r) {
  p.circle_filled(ImVec2(c.x - 0.06f * r, c.y + 0.10f * r), 0.40f * r, kInkDark);
  p.circle_filled(ImVec2(c.x - 0.18f * r, c.y - 0.02f * r), 0.10f * r, IM_COL32(255, 255, 255, 120));   // shine
  const ImVec2 a(c.x + 0.16f * r, c.y - 0.20f * r), b(c.x + 0.34f * r, c.y - 0.40f * r);
  p.line(a, b, std::max(2.0f, 0.12f * r), kInkDark);
  p.line(ImVec2(b.x, b.y - 0.10f * r), ImVec2(b.x, b.y - 0.26f * r), std::max(1.5f, 0.08f * r), kInkDark);   // the spark
  p.line(ImVec2(b.x + 0.10f * r, b.y), ImVec2(b.x + 0.26f * r, b.y), std::max(1.5f, 0.08f * r), kInkDark);
  p.line(ImVec2(b.x + 0.07f * r, b.y - 0.07f * r), ImVec2(b.x + 0.19f * r, b.y - 0.19f * r), std::max(1.5f, 0.08f * r), kInkDark);
}

void hand_icon(const Painter& p, ImVec2 c, float r, ImU32 col) {
  const float fw = 0.115f * r;
  const float x0 = c.x - 0.30f * r;
  const float hs[4] = {0.36f, 0.46f, 0.42f, 0.32f};
  for (int i = 0; i < 4; ++i) {
    const float fx = x0 + float(i) * (fw + 0.045f * r) + 0.02f * r;
    p.rect_filled(Rect{fx, c.y - 0.08f * r - hs[i] * r, fx + fw, c.y + 0.10f * r}, fw * 0.5f, col);
  }
  p.rect_filled(Rect{x0, c.y - 0.12f * r, c.x + 0.30f * r, c.y + 0.42f * r}, 0.14f * r, col);
  p.line(ImVec2(x0 + 0.01f * r, c.y + 0.12f * r), ImVec2(x0 - 0.20f * r, c.y - 0.08f * r), 0.14f * r, col);   // the thumb
}

void disc_button(const Painter& p, const TouchDisc& d, float S, bool down, bool yellow) {
  const ImVec2 c(d.cx / S, d.cy / S);
  const float r = d.r / S * (down ? 0.94f : 1.0f);
  p.circle_filled(c, r, yellow ? (down ? kBombFillDown : kBombFill) : (down ? kDiscFillDown : kDiscFill));
  p.circle_stroke(c, r, std::max(2.0f, 0.04f * r), yellow ? kBombEdge : (down ? kRingDown : kRing));
}

// ---- [DPAD-LOOK] the bomb pad (design "G: Bombalar", docs/v35/dpad_tasarim/r2_0_*.svg; geometry and numbers in ui/touch_pad.h) ----------
// Colours: theme.h, plus the draft's one extra, the spark orange. Alphas of the idle bomb: the halo 130, the rim 150, the body 225, the cap
// 235 (of 255): the four bodies cover about 38 % of the ring's area, so the game shows through more than it did through the old ring's
// one disc at 170 over the whole area; the arrow, the cap's outline and the shine are opaque so the arrows read over a bright or a dark
// picture (the halo is the dark ground under a bright picture).
constexpr ImU32 kSpark = IM_COL32(255, 138, 42, 255);   // #FF8A2A
constexpr int kAlphaHalo = 130, kAlphaRim = 150, kAlphaBody = 225, kAlphaCap = 235;

ImU32 with_alpha(ImU32 c, int a) { return (c & ~IM_COL32_A_MASK) | (ImU32(a) << IM_COL32_A_SHIFT); }

// Bomb k in its own frame: x sideways, y outward-negative (the draft's "up" bomb), unit = the ring radius; turned k quarter turns
// clockwise on the screen about the pad's centre `o` (design points), R = the ring radius in design points.
struct BombMap {
  ImVec2 o;
  float R = 1;
  int k = 0;
  ImVec2 pt(float lx, float ly) const {
    float x = lx, y = ly;
    for (int i = 0; i < (k & 3); ++i) { const float nx = -y, ny = x; x = nx; y = ny; }
    return ImVec2(o.x + x * R, o.y + y * R);
  }
};

void ellipse_poly(std::vector<ImVec2>& out, const BombMap& m, float lcx, float lcy, float rx, float ry, int n = 28) {
  out.clear();
  for (int i = 0; i < n; ++i) {
    const float a = 6.2831853f * float(i) / float(n);
    out.push_back(m.pt(lcx + std::cos(a) * rx, lcy + std::sin(a) * ry));
  }
}

// a cubic Bezier flattened to a polyline (ui/paint has no curve; the fuse is the only curve)
void bezier_poly(std::vector<ImVec2>& out, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d, int n = 10) {
  out.clear();
  for (int i = 0; i <= n; ++i) {
    const float t = float(i) / float(n), u = 1 - t;
    const float w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
    out.push_back(ImVec2(w0 * a.x + w1 * b.x + w2 * c.x + w3 * d.x, w0 * a.y + w1 * b.y + w2 * c.y + w3 * d.y));
  }
}

// One bomb. Order as in the draft: halo, fuse, rim, body, cap, arrow, shine.
void draw_bomb(const Painter& p, const BombMap& m, bool lit) {
  const float R = m.R, b = kBombR;
  const float cy = -(lit ? kBombC - kBombSquashIn * b : kBombC);   // the body's centre, local y
  const float hx = lit ? kBombSquashX * b : b, hy = b;              // the body's half axes, local (x sideways, y outward)
  const ImVec2 bc = m.pt(0, cy);
  std::vector<ImVec2> pts;
  // halo: a dark ground under the bomb, shifted straight down on the screen (one light from the top left)
  {
    const ImVec2 hc(bc.x, bc.y + kBombHaloDrop * b * R);
    if (lit) {
      const float rxl = (kBombSquashX + 0.085f) * b, ryl = 1.083f * b;
      const bool side = (m.k & 1) != 0;
      // an ellipse about hc with the screen half axes (sideways bombs swap them)
      pts.clear();
      for (int i = 0; i < 28; ++i) {
        const float a = 6.2831853f * float(i) / 28.0f;
        pts.push_back(ImVec2(hc.x + std::cos(a) * (side ? ryl : rxl) * R, hc.y + std::sin(a) * (side ? rxl : ryl) * R));
      }
      p.convex(pts, with_alpha(col::kBg, kAlphaHalo));
    } else {
      p.circle_filled(hc, kBombHalo * b * R, with_alpha(col::kBg, kAlphaHalo));
    }
  }
  // fuse: from the cap's inner end to the tip, bent like the draft (the same turning sense on all four): it points at the centre
  {
    const float y0 = -kBombCapIn, y1 = -kBombFuseTip, len = y1 - y0;
    bezier_poly(pts, m.pt(0, y0), m.pt(0.073f, y0 + 0.27f * len), m.pt(-0.064f, y0 + 0.64f * len), m.pt(0, y1));
    p.polyline(pts, std::max(1.6f, 0.075f * R), col::kBg, false);
    p.polyline(pts, std::max(1.0f, 0.042f * R), lit ? col::kAccentTop : col::kSoft, false);
  }
  // the body
  if (!lit) {
    p.circle_stroke(bc, kBombRim * b * R, std::max(1.2f, 0.03f * R), with_alpha(col::kOutlineBlue, kAlphaRim));
    p.circle_filled(bc, b * R, with_alpha(col::kRow, kAlphaBody));
    p.circle_stroke(bc, b * R, std::max(1.4f, kBombStroke * R), col::kBg);
  } else {
    ellipse_poly(pts, m, 0, cy, hx, hy);
    p.convex(pts, col::kAccent);
    p.polyline(pts, std::max(1.6f, 0.04f * R), col::kOnAccent, true);
    // "pop": three short ticks outside the pressed body (the middle one straight out, the others 40 degrees to each side)
    const float ang[3] = {-0.70f, 0.0f, 0.70f}, d0[3] = {1.30f, 1.22f, 1.30f}, d1[3] = {1.55f, kBombPopFar, 1.55f};
    for (int i = 0; i < 3; ++i) {
      const float s = std::sin(ang[i]), c = std::cos(ang[i]);
      p.line(m.pt(s * d0[i] * b, cy - c * d0[i] * b), m.pt(s * d1[i] * b, cy - c * d1[i] * b), std::max(1.4f, kBombPopW * R), col::kAccentTop);
    }
  }
  // the cap, over the body's inner edge
  {
    const float cw = 0.22f, ch = 0.10f;
    const float lcy = -(kBombCapIn + 0.5f * ch);
    const ImVec2 a = m.pt(-0.5f * cw, lcy - 0.5f * ch), c2 = m.pt(0.5f * cw, lcy + 0.5f * ch);
    const Rect r{std::min(a.x, c2.x), std::min(a.y, c2.y), std::max(a.x, c2.x), std::max(a.y, c2.y)};
    p.rect_filled(r, 0.035f * R, lit ? col::kAccentTop : with_alpha(col::kFaint, kAlphaCap));
    p.rect_stroke_mid(r, 0.035f * R, std::max(1.2f, 0.03f * R), col::kBg);
  }
  // the arrow, pointing outward (the draft's polygon: tip 0.75 b from the body's centre, head base just past it, shaft tail 0.54 b back)
  {
    auto P = [&](float along, float across) { return m.pt(across * b, cy - along * b); };
    const ImU32 fill = lit ? col::kOnAccent : col::kAccent;
    const std::vector<ImVec2> head = {P(0.75f, 0), P(-0.04f, 0.625f), P(-0.04f, -0.625f)};
    const std::vector<ImVec2> shaft = {P(0.20f, 0.25f), P(-0.54f, 0.25f), P(-0.54f, -0.25f), P(0.20f, -0.25f)};   // runs into the head: no seam
    p.convex(head, fill);
    p.convex(shaft, fill);
    p.polyline({P(0.75f, 0), P(-0.04f, 0.625f), P(-0.04f, 0.25f), P(-0.54f, 0.25f), P(-0.54f, -0.25f), P(-0.04f, -0.25f), P(-0.04f, -0.625f)},
               std::max(1.2f, 0.03f * R), col::kOnAccent, true);
  }
  // the shine: always on the top left of the body on the screen, as the halo is always below it
  {
    const bool side = (m.k & 1) != 0;
    const float sxh = (side ? hy : hx) * R, syh = (side ? hx : hy) * R;   // the body's half axes on the screen
    const ImVec2 sc(bc.x - 0.52f * sxh, bc.y - 0.52f * syh);
    pts.clear();
    for (int i = 0; i < 14; ++i) {   // an ellipse 0.29 x 0.16 body radii, turned -45 degrees
      const float a = 6.2831853f * float(i) / 14.0f, ex = std::cos(a) * 0.29f * b * R, ey = std::sin(a) * 0.16f * b * R;
      pts.push_back(ImVec2(sc.x + (ex + ey) * 0.70710678f, sc.y + (ey - ex) * 0.70710678f));
    }
    const ImU32 white = IM_COL32(255, 255, 255, lit ? 230 : 178);
    p.convex(pts, white);
    p.circle_filled(ImVec2(bc.x - 0.15f * sxh, bc.y - 0.73f * syh), 0.083f * b * R, white);
  }
}

// the whole pad: four bombs, the centre mark, and the lit state
void draw_bomb_pad(const Painter& p, ImVec2 o, float R, uint8_t lit) {
  bool any = false;
  for (int k = 0; k < 4; ++k) any = any || (lit & kBombBit[k]);
  // the centre mark where the fuses point; it glows while a direction is held
  if (any) {
    p.circle_filled(o, 0.14f * R, IM_COL32(255, 138, 42, 89));   // 0.35
    p.circle_filled(o, kBombCentre * R, col::kAccentTop);
    p.circle_stroke(o, kBombCentre * R, std::max(1.4f, 0.03f * R), kSpark);
  } else {
    p.circle_filled(o, kBombCentre * R, col::kDash);
    p.circle_stroke(o, kBombCentre * R, std::max(1.4f, 0.03f * R), col::kBg);
  }
  for (int k = 0; k < 4; ++k) {
    const BombMap m{o, R, k};
    const bool on = (lit & kBombBit[k]) != 0;
    draw_bomb(p, m, on);
    // the fuse's end: a spark while this bomb is held, a small dot while it is not
    const ImVec2 tip = m.pt(0, -kBombFuseTip);
    if (on) {
      p.circle_filled(tip, 0.09f * R, IM_COL32(255, 138, 42, 102));   // 0.4
      std::vector<ImVec2> star;
      for (int i = 0; i < 10; ++i) {
        const float a = 6.2831853f * float(i) / 10.0f - 1.5707963f, rr = (i & 1 ? 0.050f : 0.095f) * R;
        star.push_back(ImVec2(tip.x + std::cos(a) * rr, tip.y + std::sin(a) * rr));
      }
      // a star is not convex: a fan of triangles from its centre
      for (int i = 0; i < 10; ++i) p.convex({tip, star[size_t(i)], star[size_t((i + 1) % 10)]}, kSpark);
      p.polyline(star, std::max(1.2f, 0.03f * R), col::kAccentTop, true);
      p.circle_filled(tip, 0.022f * R, IM_COL32_WHITE);
    } else {
      p.circle_filled(tip, 0.025f * R, col::kDash);
    }
  }
}

// [3.7 Q-CUBUK] the floating stick (ruling 460: as the shooters draw theirs, not the bomb pad): a plain translucent dark ring of radius R with a thin
// light rim, four small marks inside the rim, a light round knob. `a` = the whole drawing's opacity: 1 while a finger holds it, kFloatIdle at rest.
constexpr float kFloatIdle = 0.4f, kFloatKnobR = 0.45f;   // the knob's radius, of the ring's
constexpr double kFloatDimS = 0.25, kFloatKnobS = 0.10;   // after the lift: the ring dims, the knob goes back to the middle

void draw_float_ring(const Painter& p, ImVec2 o, float R, float kx, float ky, uint8_t lit, float a) {
  auto col = [&](int r, int g, int b, float alpha) { return IM_COL32(r, g, b, int(255.0f * alpha * a + 0.5f)); };
  p.circle_filled(o, R, col(30, 34, 46, 0.45f));
  p.circle_stroke(o, R, std::max(1.2f, 0.025f * R), col(255, 255, 255, 0.55f));
  auto mark = [&](int k, bool on) {
    float ux = 0, uy = 0;
    touch_bomb_dir(k, &ux, &uy);
    const float tip = on ? 0.95f : 0.90f, base = on ? 0.71f : 0.77f, half = on ? 0.19f : 0.11f;   // of R: a small triangle pointing outward
    p.convex({ImVec2(o.x + ux * tip * R, o.y + uy * tip * R), ImVec2(o.x + (ux * base - uy * half) * R, o.y + (uy * base + ux * half) * R),
              ImVec2(o.x + (ux * base + uy * half) * R, o.y + (uy * base - ux * half) * R)},
             on ? col(255, 199, 44, 1.0f) : col(255, 255, 255, 0.60f));
  };
  for (int k = 0; k < 4; ++k)
    if ((lit & kBombBit[k]) == 0) mark(k, false);
  const ImVec2 c(o.x + kx * R, o.y + ky * R);
  p.circle_filled(c, kFloatKnobR * R, col(226, 231, 240, 0.75f));
  p.circle_stroke(c, kFloatKnobR * R, std::max(1.0f, 0.02f * R), col(255, 255, 255, 0.90f));
  // what is really sent: that piece of the rim and its mark, over the knob, which is on the same side
  for (int k = 0; k < 4; ++k) {
    if ((lit & kBombBit[k]) == 0) continue;
    float ux = 0, uy = 0;
    touch_bomb_dir(k, &ux, &uy);
    std::vector<ImVec2> arc;
    for (int i = -8; i <= 8; ++i) {
      const float an = float(i) * (0.70f / 8.0f), ca = std::cos(an), sa = std::sin(an);
      arc.push_back(ImVec2(o.x + (ux * ca - uy * sa) * R, o.y + (uy * ca + ux * sa) * R));
    }
    p.polyline(arc, std::max(2.5f, 0.07f * R), col(255, 199, 44, 1.0f), false);
    mark(k, true);
  }
}

// [Q-CUBUK] «kaydırma» (a TEST app's trial variant): no ring, only a quiet mark that goes with the finger: a faint disc and, while a direction is sent, one
// small arrow that looks out from under the thumb on that side. `mm` = design points a millimetre.
void draw_drag_mark(const Painter& p, ImVec2 o, float mm, uint8_t dirs) {
  p.circle_filled(o, 4.5f * mm, IM_COL32(255, 255, 255, 46));
  float ux = 0, uy = 0;
  for (int k = 0; k < 4; ++k) {
    if ((dirs & kBombBit[k]) == 0) continue;
    float x = 0, y = 0;
    touch_bomb_dir(k, &x, &y);
    ux += x, uy += y;
  }
  const float l = std::hypot(ux, uy);
  if (l <= 0) return;
  ux /= l, uy /= l;
  auto at = [&](float along, float across) { return ImVec2(o.x + (ux * along - uy * across) * mm, o.y + (uy * along + ux * across) * mm); };
  p.convex({at(11.0f, 0), at(8.2f, 2.2f), at(8.2f, -2.2f)}, IM_COL32(255, 199, 44, 190));
}

// The floating stick of this frame. The router says where the ring is and which directions are sent; only the look after a lift is made here.
void draw_float(Ctx& c, const TouchLayout& L) {
  static bool held = false;
  static double lift_t = -1e9;
  static float kx = 0, ky = 0;   // the knob where the finger left it
  const UiTouchPad& t = c.in.input.touch;
  const double now = c.time();
  if (t.stick) {
    kx = t.sx, ky = t.sy;
  } else if (held) {
    lift_t = now;
  }
  held = t.stick;
  const float S = c.p.S;
  const ImVec2 o = t.pivot ? ImVec2((L.stick.cx + t.px * L.stick.r) / S, (L.stick.cy + t.py * L.stick.r) / S) : ImVec2(L.fhx / S, L.fhy / S);
  if (t.stick ? t.drag : touch_tune().drag) {   // «kaydırma»: nothing at all without a finger
    if (t.stick) {
      const UiMobileGeomRect& r = L.area[0];
      c.p.dl->PushClipRect(ImVec2(float(r.x), float(r.y)), ImVec2(float(r.x + r.w), float(r.y + r.h)), true);
      draw_drag_mark(c.p, o, L.mm / S, t.dirs);
      c.p.dl->PopClipRect();
    }
    return;
  }
  float a = 1, u = 1;
  if (!t.stick) {
    const float dim = std::clamp(float((now - lift_t) / kFloatDimS), 0.0f, 1.0f), back = std::clamp(float((now - lift_t) / kFloatKnobS), 0.0f, 1.0f);
    a = 1.0f + ((t.placed && touch_tune().fade_out ? 0.0f : kFloatIdle) - 1.0f) * dim;
    if (!t.placed) a = kFloatIdle;
    u = t.placed ? (1.0f - back) * (1.0f - back) : 0.0f;
  }
  if (a <= 0.0f) return;
  // near an edge the drawing is cut, never the place: it does not run over the game's picture
  const UiMobileGeomRect& r = L.area[0];
  c.p.dl->PushClipRect(ImVec2(float(r.x), float(r.y)), ImVec2(float(r.x + r.w), float(r.y + r.h)), true);
  draw_float_ring(c.p, o, L.fr / S, kx * u, ky * u, t.stick ? t.dirs : uint8_t(0), a);
  c.p.dl->PopClipRect();
}

}  // namespace

// Whether this frame shows the controller: a mobile platform, a running match that has a local player to drive (not a replay), and
// the mode / pad rule (ui_pad_plays_p1: false = the controller is there).
bool touch_controller_shown(const Ctx& c) {
  return c.in.platform.mobile() && c.in.state == AppState::Match && c.in.match.kind != MatchKind::Replay &&
         !ui_pad_plays_p1(c.in);
}

void draw_touch_controller(Ctx& c, const Layout&) {
  if (!touch_controller_shown(c)) return;
  const UiMobileGeom g = ui_match_geom(c.in);
  const TouchLayout L = touch_layout(g, c.in.voice.available);
  if (!L.any) return;
  const Painter& p = c.p;
  const float S = p.S;
  const UiTouchPad& t = c.in.input.touch;
  {   // [DPAD-LOOK] the stick: four bombs with arrows, their fuses pointing at the centre (no moving part: only the pressed states)
    // The lit bits come from the router's own rule (touch_stick_dirs) on what the router reports (the knob offset sx, sy), with the
    // last frame's answer as the hysteresis, so a bomb is lit exactly when the router holds that d-pad key.
    static uint8_t lit = 0;
    lit = touch_stick_lit(L, t.stick, t.sx, t.sy, lit);
    if (c.in.settings.touch_dpad == 1) {   // [3.7 T-DPAD, Q-CUBUK] the floating stick
      draw_float(c, L);
    } else {
      draw_bomb_pad(p, ImVec2(L.stick.cx / S, L.stick.cy / S), L.stick.r / S, lit);
    }
  }
  auto down = [&](TouchBtn b) { return (t.down & (1u << unsigned(b))) != 0; };
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
    const TouchDisc& d = L.btn[i];
    if (!d.shown) continue;
    const TouchBtn b = TouchBtn(i);
    const bool dn = down(b);
    disc_button(p, d, S, dn, b == TouchBtn::Bomb);
    const ImVec2 cc(d.cx / S, d.cy / S);
    const float r = d.r / S;
    switch (b) {
      case TouchBtn::Bomb: bomb_icon(p, cc, r); break;
      case TouchBtn::Stop: hand_icon(p, cc, r, IM_COL32(255, 255, 255, 235)); break;
      case TouchBtn::Talk: paint_icon(p, cc, Icon::Mic, r * 1.0f, IM_COL32(255, 255, 255, 235)); break;
      case TouchBtn::Y: p.text(cc, Align::CenterCenter, Face::Black, r * 0.95f, col::kText, "Y"); break;
      case TouchBtn::R: p.text(cc, Align::CenterCenter, Face::Black, r * 0.95f, col::kText, "R"); break;
      case TouchBtn::L: p.text(cc, Align::CenterCenter, Face::Black, r * 0.95f, col::kText, "L"); break;
      default: break;
    }
  }
}

}  // namespace blt2::ui::overlay
