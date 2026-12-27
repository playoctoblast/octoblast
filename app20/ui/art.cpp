// app20/ui/art.cpp -- painted icons and art (owner: track B), ported from launcher/src/ui.rs (paint_icon, paint_logo,
// spinner) and screens.rs (paint_pad, the crown). No ROM art: everything is drawn from shapes.
#include <cmath>

#include "ui/paint.h"

namespace blt2::ui {

namespace {

constexpr float kPi = 3.14159265f;

std::vector<ImVec2> arc(ImVec2 c, float k, float cx, float cy, float r, float a0, float a1, int n = 16) {
  std::vector<ImVec2> pts;
  for (int i = 0; i <= n; ++i) {
    const float a = (a0 + (a1 - a0) * float(i) / float(n)) * kPi / 180.0f;
    pts.push_back(ImVec2(c.x + (cx + r * std::cos(a)) * k, c.y + (cy + r * std::sin(a)) * k));
  }
  return pts;
}

void star(const Painter& p, ImVec2 c, float r, ImU32 col) {
  for (int i = 0; i < 16; i += 2) {
    const float a0 = float(i) * 22.5f * kPi / 180.0f, a1 = float(i + 1) * 22.5f * kPi / 180.0f, am = float(i - 1) * 22.5f * kPi / 180.0f;
    p.convex({c, ImVec2(c.x + r * 0.42f * std::cos(am), c.y + r * 0.42f * std::sin(am)), ImVec2(c.x + r * std::cos(a0), c.y + r * std::sin(a0)),
              ImVec2(c.x + r * 0.42f * std::cos(a1), c.y + r * 0.42f * std::sin(a1))},
             col);
  }
}

// ── the player avatar ──
// [3.7 V-IKON, rulings 383 / 384] the octopus of the app icon (its body is a bomb) in the player's colour, drawn from shapes.
// It stays inside the space the old figure used (x -0.59..+0.59, y -0.77..+0.53 of `size` around `c`), so no layout moves.

// one arm: a centre line in units of `size` (the right side; the left arm is its mirror image) and the half width at each point
struct ArmPoint { float x, y, hw; };
struct Arm { ArmPoint pt[16]; int n; };

// from the root (under the body) past `bend` to the rim of a curl, then `turn` degrees around the curl's centre while the radius
// shrinks from r0 to r1: the rolled-up tip
Arm make_arm(ImVec2 root, ImVec2 bend, ImVec2 curl, float r0, float r1, float a0, float turn, float hw0, float hw1, int n_stem, int n_curl) {
  Arm a{};
  auto rim = [&](float t) {
    const float ang = (a0 + turn * t) * kPi / 180.0f, r = r0 + (r1 - r0) * t;
    return ImVec2(curl.x + r * std::cos(ang), curl.y + r * std::sin(ang));
  };
  const ImVec2 e = rim(0);
  const int last = n_stem + n_curl;
  for (int i = 0; i <= last; ++i) {
    const float t = float(i) / float(n_stem), u = 1 - t;
    const ImVec2 q = i <= n_stem ? ImVec2(u * u * root.x + 2 * u * t * bend.x + t * t * e.x, u * u * root.y + 2 * u * t * bend.y + t * t * e.y)
                                 : rim(float(i - n_stem) / float(n_curl));
    a.pt[a.n++] = ArmPoint{q.x, q.y, hw0 + (hw1 - hw0) * float(i) / float(last)};
  }
  return a;
}

// the arm as one anti-aliased band, `grow` points wider on every side, with a rounded tip; `under` (0 = none) colours its inner
// edge like the icon's undersides. 4 (6 with `under`) vertices a cross-section; ImGui's own polylines have no width per point.
void arm_band(const Painter& p, ImVec2 c, float size, const Arm& a, float sx, float grow, ImU32 col, ImU32 under = 0) {
  ImDrawList* dl = p.dl;
  const int rows = a.n + 2, cols = under != 0 ? 6 : 4;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const ImU32 edge = under != 0 ? under : col;
  const ImU32 cs[6] = {col & ~IM_COL32_A_MASK, col, under != 0 ? col : edge, under != 0 ? under : edge & ~IM_COL32_A_MASK, edge, edge & ~IM_COL32_A_MASK};
  dl->PrimReserve((rows - 1) * (cols - 1) * 6, rows * cols);
  const unsigned int base = dl->_VtxCurrentIdx;
  ImVec2 dir(1, 0);
  for (int i = 0; i < rows; ++i) {
    const ArmPoint& q = a.pt[std::min(i, a.n - 1)];
    if (i < a.n) {
      const ArmPoint &q0 = a.pt[std::max(i - 1, 0)], &q1 = a.pt[std::min(i + 1, a.n - 1)];
      const float dx = (q1.x - q0.x) * sx, dy = q1.y - q0.y, len = std::max(std::sqrt(dx * dx + dy * dy), 1e-5f);
      dir = ImVec2(dx / len, dy / len);
    }
    float hw = (q.hw * size + grow) * p.S;
    const float fwd = i < a.n ? 0.0f : (i == a.n ? 0.62f : 0.98f) * hw;   // the two rows that round the tip
    if (i >= a.n) hw *= i == a.n ? 0.78f : 0.22f;
    const ImVec2 m = p.px(c.x + q.x * size * sx, c.y + q.y * size);
    const ImVec2 o(m.x + dir.x * fwd, m.y + dir.y * fwd), side(-dir.y * sx, dir.x * sx);
    const float in = hw * 0.12f;
    const float off[6] = {-hw - 0.5f, -hw + 0.5f, under != 0 ? in - 0.5f : hw - 0.5f, under != 0 ? in + 0.5f : hw + 0.5f, hw - 0.5f, hw + 0.5f};
    for (int k = 0; k < cols; ++k) dl->PrimWriteVtx(ImVec2(o.x + side.x * off[k], o.y + side.y * off[k]), uv, cs[k]);
  }
  for (int i = 0; i + 1 < rows; ++i) {
    for (int k = 0; k + 1 < cols; ++k) {
      const unsigned int v = base + unsigned(i * cols + k), n = v + unsigned(cols);
      for (const unsigned int ix : {v, v + 1, n + 1, v, n + 1, n}) dl->PrimWriteIdx(ImDrawIdx(ix));
    }
  }
}

// the right-hand arms of a level of detail (paint_avatar); 0 = thick arms for a few pixels, 3 = the smoothest curves
const Arm* avatar_arms(int lod, int* n) {
  static const Arm kArms[4][3] = {
      {make_arm({0.21f, 0.10f}, {0.40f, 0.27f}, {0.378f, 0.085f}, 0.092f, 0.078f, 40, -90, 0.088f, 0.064f, 2, 2),
       make_arm({0.09f, 0.18f}, {0.08f, 0.41f}, {0.230f, 0.300f}, 0.100f, 0.090f, 110, -90, 0.094f, 0.068f, 2, 2)},
      {make_arm({0.21f, 0.10f}, {0.40f, 0.29f}, {0.410f, 0.080f}, 0.096f, 0.040f, 40, -235, 0.084f, 0.048f, 3, 4),
       make_arm({0.08f, 0.16f}, {0.06f, 0.42f}, {0.238f, 0.316f}, 0.098f, 0.040f, 100, -235, 0.090f, 0.050f, 3, 4)},
      {make_arm({0.23f, 0.05f}, {0.42f, 0.18f}, {0.413f, -0.050f}, 0.083f, 0.034f, 15, -235, 0.070f, 0.042f, 3, 5),
       make_arm({0.17f, 0.11f}, {0.30f, 0.34f}, {0.417f, 0.215f}, 0.083f, 0.034f, 60, -240, 0.072f, 0.042f, 3, 5),
       make_arm({0.07f, 0.15f}, {0.05f, 0.40f}, {0.208f, 0.336f}, 0.087f, 0.034f, 100, -245, 0.077f, 0.044f, 3, 5)},
      {make_arm({0.23f, 0.05f}, {0.42f, 0.18f}, {0.413f, -0.050f}, 0.083f, 0.034f, 15, -235, 0.070f, 0.042f, 6, 8),
       make_arm({0.17f, 0.11f}, {0.30f, 0.34f}, {0.417f, 0.215f}, 0.083f, 0.034f, 60, -240, 0.072f, 0.042f, 6, 8),
       make_arm({0.07f, 0.15f}, {0.05f, 0.40f}, {0.208f, 0.336f}, 0.087f, 0.034f, 100, -245, 0.077f, 0.044f, 6, 8)}};
  *n = lod >= 2 ? 3 : 2;
  return kArms[lod];
}

}  // namespace

void paint_icon(const Painter& p, ImVec2 c, Icon icon, float size, ImU32 col) {
  const float k = size / 24.0f;
  const float sw = std::max(2.2f * k, 1.4f);
  auto v = [&](float x, float y) { return ImVec2(c.x + x * k, c.y + y * k); };
  auto line = [&](std::vector<ImVec2> pts, bool closed = false) { p.polyline(pts, sw, col, closed); };
  switch (icon) {
    case Icon::Gamepad: {
      auto pts = arc(c, k, -5, 1, 6, 90, 270);
      auto r = arc(c, k, 5, 1, 6, -90, 90);
      pts.insert(pts.end(), r.begin(), r.end());
      line(pts, true);
      line({v(-7.5f, 1), v(-2.5f, 1)});
      line({v(-5, -1.5f), v(-5, 3.5f)});
      p.circle_filled(v(4, 0), 1.3f * k, col);
      p.circle_filled(v(7, 2.5f), 1.3f * k, col);
      break;
    }
    case Icon::Wifi:
    case Icon::WifiOff:
      p.circle_filled(v(0, 7), 2.0f * k, col);
      for (float r : {5.0f, 10.0f, 15.0f}) line(arc(c, k, 0, 7, r, -135, -45));
      if (icon == Icon::WifiOff) p.line(v(-10, -9), v(10, 11), sw, col);
      break;
    case Icon::Globe: {
      p.circle_stroke(c, 10 * k, sw, col);
      line({v(-10, 0), v(10, 0)});
      auto e = arc(c, k, 0, 0, 10, -90, 90);
      for (auto& q : e) q.x = c.x + (q.x - c.x) * 0.45f;
      line(e);
      for (auto& q : e) q.x = 2 * c.x - q.x;
      line(e);
      break;
    }
    case Icon::Gear:
      p.circle_stroke(c, 3.2f * k, sw, col);
      p.circle_stroke(c, 7.0f * k, sw, col);
      for (int i = 0; i < 8; ++i) {
        const float a = float(i) * 45.0f * kPi / 180.0f;
        p.line(v(7 * std::cos(a), 7 * std::sin(a)), v(10 * std::cos(a), 10 * std::sin(a)), 3.2f * k, col);
      }
      break;
    case Icon::Plus:
      p.line(v(-8, 0), v(8, 0), 3.4f * k, col);
      p.line(v(0, -8), v(0, 8), 3.4f * k, col);
      break;
    case Icon::Back: line({v(3, -7), v(-4, 0), v(3, 7)}); break;
    case Icon::Chevron: line({v(-3, -7), v(4, 0), v(-3, 7)}); break;
    case Icon::ChevronUp: line({v(-7, 3), v(0, -4), v(7, 3)}); break;
    case Icon::ChevronDown: line({v(-7, -3), v(0, 4), v(7, -3)}); break;
    case Icon::Play: p.convex({v(-6, -9), v(9, 0), v(-6, 9)}, col); break;
    case Icon::Chat: line({v(-9, -7), v(9, -7), v(9, 5), v(-2, 5), v(-7, 9), v(-7, 5), v(-9, 5)}, true); break;
    case Icon::Send:
      line({v(-9, 1), v(9, -8), v(1, 9), v(-1, 2)}, true);
      line({v(-1, 2), v(9, -8)});
      break;
    case Icon::Lock:
      p.rect_stroke_mid(Rect{c.x - 8 * k, c.y - 1 * k, c.x + 8 * k, c.y + 10 * k}, 3 * k, sw, col);
      line(arc(c, k, 0, -3, 5, 180, 360));
      line({v(-5, -3), v(-5, -1)});
      line({v(5, -3), v(5, -1)});
      break;
    case Icon::Shield:
      line({v(0, -10), v(8, -7), v(8, 0), v(0, 10), v(-8, 0), v(-8, -7)}, true);
      line({v(0, -4), v(0, 1)});
      p.circle_filled(v(0, 4.5f), 1.2f * k, col);
      break;
    case Icon::Keyboard:
      p.rect_stroke_mid(Rect{c.x - 10 * k, c.y - 6 * k, c.x + 10 * k, c.y + 6 * k}, 2 * k, 1.8f * k, col);
      for (float x : {-6.0f, -2.0f, 2.0f, 6.0f}) p.circle_filled(v(x, -2), 0.9f * k, col);
      p.line(v(-5, 2.5f), v(5, 2.5f), 1.6f * k, col);
      break;
    case Icon::Close:
      p.line(v(-6, -6), v(6, 6), sw, col);
      p.line(v(6, -6), v(-6, 6), sw, col);
      break;
    case Icon::Check: line({v(-7, 0), v(-2, 5), v(8, -6)}); break;
    case Icon::Clock:
      p.circle_stroke(c, 9 * k, sw, col);
      line({v(0, -5), v(0, 0), v(4, 3)});
      break;
    case Icon::Pencil: line({v(-7, 7), v(-6, 3), v(4, -7), v(7, -4), v(-3, 6)}, true); break;
    case Icon::Retry:
      line(arc(c, k, 0, 0, 8, -60, 250));
      line({v(1, -11), v(4, -7), v(0, -4)});
      break;
    case Icon::External:
      line({v(1, -8), v(8, -8), v(8, -1)});
      line({v(8, -8), v(-1, 1)});
      line({v(4, 3), v(4, 8), v(-8, 8), v(-8, -4), v(-3, -4)});
      break;
    case Icon::Info:
      p.circle_stroke(c, 9 * k, sw * 0.8f, col);
      p.line(v(0, -1), v(0, 5), sw, col);
      p.circle_filled(v(0, -4.5f), 1.3f * k, col);
      break;
    case Icon::Folder: line({v(-10, -6), v(-3, -6), v(-1, -3), v(10, -3), v(10, 8), v(-10, 8)}, true); break;
    case Icon::Copy:
      p.rect_stroke_mid(Rect{c.x - 4 * k, c.y - 4 * k, c.x + 9 * k, c.y + 9 * k}, 2 * k, sw, col);
      line({v(-8, 5), v(-8, -8), v(5, -8)});
      break;
    case Icon::Sound:
    case Icon::SoundOff:
      p.convex({v(-9, -3), v(-4, -3), v(2, -8), v(2, 8), v(-4, 3), v(-9, 3)}, col);
      if (icon == Icon::Sound) {
        line(arc(c, k, 2, 0, 5, -45, 45, 8));
        line(arc(c, k, 2, 0, 9, -45, 45, 8));
      } else {
        p.line(v(5, -4), v(11, 4), sw, col);
        p.line(v(11, -4), v(5, 4), sw, col);
      }
      break;
    case Icon::Fullscreen:
      line({v(-9, -3), v(-9, -9), v(-3, -9)});
      line({v(3, -9), v(9, -9), v(9, -3)});
      line({v(9, 3), v(9, 9), v(3, 9)});
      line({v(-3, 9), v(-9, 9), v(-9, 3)});
      break;
    case Icon::Tag:
      line({v(-9, -9), v(1, -9), v(10, 0), v(1, 9), v(-9, -1)}, true);
      p.circle_filled(v(-4, -4), 1.6f * k, col);
      break;
    case Icon::Exit:
      line({v(1, -9), v(-8, -9), v(-8, 9), v(1, 9)});
      p.line(v(-2, 0), v(10, 0), sw, col);
      line({v(6, -4), v(10, 0), v(6, 4)});
      break;
    case Icon::Gauge:
      line(arc(c, k, 0, 3, 10, 180, 360));
      p.line(v(0, 3), v(5, -4), sw, col);
      p.circle_filled(v(0, 3), 1.8f * k, col);
      break;
    case Icon::Mic:
    case Icon::MicOff: {   // [v3-voice] a capsule microphone on a stand; MicOff adds the slash
      p.rect_filled(Rect{c.x - 4 * k, c.y - 10 * k, c.x + 4 * k, c.y + 3 * k}, 4 * k, col);
      line(arc(c, k, 0, -1, 7.5f, 0, 180, 12));
      p.line(v(0, 6.5f), v(0, 10), sw, col);
      p.line(v(-4, 10), v(4, 10), sw, col);
      if (icon == Icon::MicOff) p.line(v(-9, -9), v(9, 9), sw * 1.2f, col);
      break;
    }
    case Icon::Eye:   // [SEY-9] an eye: the lids' outline and the pupil
      line({v(-10, 0), v(-6, -4.5f), v(0, -7), v(6, -4.5f), v(10, 0), v(6, 4.5f), v(0, 7), v(-6, 4.5f)}, true);
      p.circle_filled(c, 3.2f * k, col);
      break;
    case Icon::Trophy:   // [3.7 W-LIDER] a cup: the bowl, the two handles, the stem and the base
      line({v(-6, -9), v(6, -9), v(6, -3), v(4, 1), v(0, 3), v(-4, 1), v(-6, -3)}, true);
      line({v(-6, -7), v(-9, -7), v(-9, -4), v(-6, -1)});
      line({v(6, -7), v(9, -7), v(9, -4), v(6, -1)});
      line({v(0, 3), v(0, 7)});
      line({v(-5, 9), v(5, 9), v(4, 7), v(-4, 7)}, true);
      break;
  }
}

void paint_avatar(const Painter& p, ImVec2 c, float size, int slot) {
  const float px = size * p.S;   // the details follow the real pixels
  // 0: four thick arms and two eyes; 1: the arms' tips roll up, pale undersides, the laughing mouth; 2: six arms, brows, tongue; 3: smoother curves
  const int lod = px < 34 ? 0 : px < 56 ? 1 : px < 100 ? 2 : 3;
  const bool dark = slot % 8 == 1;   // the black player: light contours, or the figure is lost on the dark cards
  const ImU32 fill = player_col(slot);
  const ImU32 ink = dark ? player_border(slot) : col::kBg;
  const ImU32 pen = dark ? rgb(10, 12, 20) : col::kBg;   // pupils, mouth
  const ImU32 cream = rgb(255, 244, 226);
  const ImU32 shade = dark ? rgb(25, 28, 37) : mix(fill, rgb(34, 14, 84), 0.30f);
  const ImU32 under = dark ? rgb(104, 106, 116) : slot % 8 == 0 ? rgb(255, 211, 170) : mix(fill, cream, 0.62f);
  const float w = std::max(size * (dark ? 0.034f : 0.041f), (dark ? 1.0f : 1.1f) / p.S);   // the contour
  static const int kSeg[4] = {14, 20, 26, 40};
  const int seg = kSeg[lod];   // of the big circles; the small ones take a half or a third
  auto at = [&](float x, float y) { return ImVec2(c.x + x * size, c.y + y * size); };
  auto disc = [&](ImVec2 o, float r, ImU32 col) { p.dl->AddCircleFilled(p.px(o), r * p.S, col, seg); };
  auto oval = [&](ImVec2 o, float rx, float ry, ImU32 col, int n, float rot = 0) { p.dl->AddEllipseFilled(p.px(o), ImVec2(rx * p.S, ry * p.S), col, rot, n); };
  auto poly = [&](std::initializer_list<ImVec2> pts, ImU32 col) {
    ImVec2 q[8];
    int n = 0;
    for (const ImVec2& o : pts) q[n++] = p.px(at(o.x, o.y));
    p.dl->AddConvexPolyFilled(q, n, col);
  };

  int n_arms = 0;
  const Arm* arms = avatar_arms(lod, &n_arms);
  const ImVec2 body = at(0, lod == 0 ? -0.10f : -0.11f);
  const float r = size * (lod == 0 ? 0.375f : 0.36f);

  // the fuse and its spark (two crossed slivers)
  const ImVec2 f0 = p.px(at(0.04f, -0.52f)), f1 = p.px(at(0.06f, -0.67f)), f2 = p.px(at(0.22f, -0.64f));
  const float fw = std::max(size * 0.05f, 1.2f / p.S);
  p.dl->AddBezierQuadratic(f0, f1, f2, ink, (fw + 1.7f * w) * p.S, lod == 0 ? 2 : lod == 3 ? 8 : 4);
  p.dl->AddBezierQuadratic(f0, f1, f2, cream, fw * p.S, lod == 0 ? 2 : lod == 3 ? 8 : 4);
  {
    const float sx = 0.265f, sy = -0.640f, l = 0.125f, s = lod == 0 ? 0.040f : 0.032f;
    const ImU32 gold = rgb(255, 196, 46);
    poly({{sx, sy - l}, {sx + s, sy}, {sx, sy + l}, {sx - s, sy}}, gold);
    poly({{sx - l, sy}, {sx, sy - s}, {sx + l, sy}, {sx, sy + s}}, gold);
  }
  // contours first, colours second: the arms and the body melt into one figure with one outline
  for (int i = 0; i < n_arms; ++i)
    for (float sx : {-1.0f, 1.0f}) arm_band(p, c, size, arms[i], sx, w, ink);
  disc(body, r + w, ink);
  for (int i = 0; i < n_arms; ++i)
    for (float sx : {-1.0f, 1.0f}) arm_band(p, c, size, arms[i], sx, 0, fill, lod > 0 ? under : 0);
  // the bomb's cap, then the body: a shaded ball, its lit side up and to the left
  const Rect cap = Rect::center_size(at(0.040f, -0.490f), size * 0.27f, size * 0.15f);
  const float cr = lod >= 2 ? size * 0.035f : 0;
  p.rect_filled(cap.expand(w), cr > 0 ? cr + w : 0, ink);
  p.rect_filled(cap, cr, shade);
  disc(body, r, lod > 0 ? shade : fill);
  if (lod > 0) {
    disc(ImVec2(body.x - r * 0.07f, body.y - r * 0.08f), r * 0.90f, fill);
    oval(at(-0.195f, -0.335f), size * 0.070f, size * 0.030f, with_alpha(IM_COL32_WHITE, dark ? 0.5f : 0.85f), seg / 3, -0.70f);
  }
  // the eyes look to the side, as the icon's do
  for (float sx : {-1.0f, 1.0f}) {
    const ImVec2 e = at(sx * 0.130f + 0.015f, lod == 0 ? -0.10f : -0.135f);
    const float ex = size * 0.098f, ey = size * (lod == 0 ? 0.135f : 0.125f);
    if (!dark) oval(e, ex + w * 0.7f, ey + w * 0.7f, pen, seg / 2 + 2);
    oval(e, ex, ey, cream, seg / 2 + 2);
    oval(ImVec2(e.x + ex * 0.26f, e.y + ey * 0.06f), ex * 0.58f, ey * 0.62f, pen, seg / 2);
    if (lod > 0) oval(ImVec2(e.x + ex * 0.44f, e.y - ey * 0.22f), ex * 0.20f, ey * 0.20f, cream, seg / 4);
  }
  if (lod == 0) {
    if (px >= 21) p.dl->AddBezierQuadratic(p.px(at(-0.085f, 0.105f)), p.px(at(0.03f, 0.235f)), p.px(at(0.135f, 0.085f)), dark ? cream : pen, std::max(0.05f * px, 1.1f), 3);
    return;
  }
  // the laugh: a dark bowl, the teeth along its upper edge, the tongue at the bottom
  auto bowl = [&](float x0, float y0, float x1, float y1, float deep, int n, ImU32 col) {
    ImVec2 q[16];
    for (int i = 0; i <= n; ++i) {
      const float t = float(i) / float(n), a = t * kPi;
      q[i] = p.px(at(x0 + (x1 - x0) * (0.5f - 0.5f * std::cos(a)), y0 + (y1 - y0) * t + deep * std::sin(a)));
    }
    p.dl->AddConvexPolyFilled(q, n + 1, col);
  };
  const int nb = lod == 1 ? 5 : lod == 2 ? 7 : 13;
  if (dark) bowl(-0.190f, 0.018f, 0.215f, -0.010f, 0.185f, nb, ink);
  bowl(-0.160f, 0.038f, 0.185f, 0.014f, 0.140f, nb, pen);
  if (lod >= 2) oval(at(0.025f, 0.140f), size * 0.060f, size * 0.026f, rgb(255, 128, 96), seg / 3);
  poly({{-0.128f, 0.056f}, {0.155f, 0.036f}, {0.142f, 0.076f}, {0.020f, 0.098f}, {-0.100f, 0.090f}}, cream);
  if (lod >= 2) {   // the brows: one lowered, one raised, as the icon's
    const float bw = std::max(size * 0.032f, 1.1f / p.S);
    p.line(at(-0.235f, -0.285f), at(-0.060f, -0.268f), bw, dark ? ink : pen);
    p.line(at(0.085f, -0.300f), at(0.225f, -0.275f), bw, dark ? ink : pen);
  }
}

// an empty seat's figure: the avatar as a plain contour in `line`, the inside in `fill` (the contour pass and the colour pass of
// paint_avatar), two blank eyes
void paint_avatar_empty(const Painter& p, ImVec2 c, float size, ImU32 line, ImU32 fill) {
  const float w = 2.0f;
  int n_arms = 0;
  const Arm* arms = avatar_arms(0, &n_arms);
  const ImVec2 body(c.x, c.y - 0.10f * size);
  const Rect cap = Rect::center_size(ImVec2(c.x + 0.04f * size, c.y - 0.49f * size), size * 0.25f, size * 0.15f);
  p.dl->AddBezierQuadratic(p.px(c.x + 0.04f * size, c.y - 0.52f * size), p.px(c.x + 0.06f * size, c.y - 0.70f * size),
                           p.px(c.x + 0.24f * size, c.y - 0.68f * size), line, w * p.S, 5);
  for (const bool contour : {true, false}) {
    const float g = contour ? w : 0;
    const ImU32 col = contour ? line : fill;
    for (int i = 0; i < n_arms; ++i)
      for (float sx : {-1.0f, 1.0f}) arm_band(p, c, size, arms[i], sx, g, col);
    p.rect_filled(cap.expand(g), 0, col);
    p.circle_filled(body, size * 0.36f + g, col);
  }
  for (float sx : {-1.0f, 1.0f})
    p.dl->AddEllipseFilled(p.px(c.x + (sx * 0.130f + 0.015f) * size, c.y - 0.12f * size), ImVec2(size * 0.055f * p.S, size * 0.085f * p.S), line);
}

Rect paint_logo(const Painter& p, ImVec2 tl, float h, bool public_brand) {
  const float k = h / 150.0f;
  // the cartoon bomb
  const ImVec2 bc(tl.x + 48 * k, tl.y + 92 * k);
  const float br = 40 * k;
  p.line(ImVec2(bc.x + 18 * k, bc.y - 32 * k), ImVec2(bc.x + 34 * k, bc.y - 50 * k), 6 * k, rgb(91, 70, 40));
  star(p, ImVec2(bc.x + 38 * k, bc.y - 56 * k), 12 * k, rgb(255, 160, 64));
  star(p, ImVec2(bc.x + 38 * k, bc.y - 56 * k), 6 * k, rgb(255, 243, 176));
  p.rect_filled(Rect::center_size(ImVec2(bc.x + 14 * k, bc.y - 32 * k), 18 * k, 12 * k), 3 * k, rgb(43, 47, 58));
  // [w35 LOGO] orange bomb in the BLAST orange of the word mark (owner pick "e", 2026-11-15) with a thin dark outline
  p.circle_filled(bc, br, rgb(186, 44, 22));   // shade: the whole disc is the dark orange ...
  p.circle_filled(ImVec2(bc.x - 4 * k, bc.y - 5 * k), br * 0.88f, rgb(255, 90, 54));   // ... the lit body sits up-left of it
  p.circle_filled(ImVec2(bc.x - 8 * k, bc.y - 9 * k), br * 0.62f, rgb(255, 122, 78));   // soft lit core
  p.circle_stroke(bc, br + 1 * k, 4 * k, rgb(70, 14, 6));   // thin dark outline (the ink ring follows)
  p.circle_stroke(bc, br, 4 * k, col::kInk);
  p.circle_filled(ImVec2(bc.x - 14 * k, bc.y - 14 * k), 9 * k, rgba(255, 255, 255, 200));   // shine
  // word mark (Luckiest Guy, ASCII only)
  const float x = tl.x + 92 * k;
  if (public_brand) {   // [v3 polish 1] the public name (PLAN 8.1 ruling 61 (2)): one line, the 2.x mark's colours
    const Rect o = p.outlined_text(ImVec2(x, tl.y + 26 * k), Face::Logo, 70 * k, "OCTO", col::kAccentTop, col::kInk, 4 * k);
    const Rect b = p.outlined_text(ImVec2(o.x1 + 4 * k, tl.y + 26 * k), Face::Logo, 70 * k, "BLAST", rgb(255, 90, 54),
                                   col::kLogoBlue, 4 * k);
    return Rect{tl.x, tl.y, b.x1, std::max(o.y1, b.y1)};
  }
  const Rect r1 = p.outlined_text(ImVec2(x, tl.y + 2 * k), Face::Logo, 64 * k, "BOMBERMAN", col::kAccentTop, col::kInk, 4 * k);
  const float x2 = x + 86 * k, y2 = r1.y1 + 2 * k;
  const Rect r2 = p.outlined_text(ImVec2(x2, y2), Face::Logo, 36 * k, "LAND TOUCH!", col::kText, col::kLogoBlue, 3 * k);
  const Rect r3 = p.outlined_text(ImVec2(r2.x1 + 12 * k, y2 - 10 * k), Face::Logo, 48 * k, "2", rgb(255, 90, 54), col::kLogoBlue, 3 * k);
  return Rect{tl.x, tl.y, std::max(r1.x1, r3.x1), std::max(r2.y1, r3.y1)};
}

void paint_spinner(const Painter& p, ImVec2 c, float r, double t, ImU32 col) {
  const float a0 = float(std::fmod(t * 300.0, 360.0));
  p.circle_stroke(c, r, r * 0.3f, col::kPanelBorder);
  p.polyline(arc(c, 1.0f, 0, 0, r, a0, a0 + 270.0f, 20), r * 0.3f, col);
}

void paint_crown(const Painter& p, ImVec2 c, ImU32 col) {
  auto v = [&](float x, float y) { return ImVec2(c.x + x, c.y + y); };
  p.convex({v(-11, 7), v(-12, -6), v(-5, 0), v(5, 0), v(12, -6), v(11, 7)}, col);
  p.convex({v(-5, 0), v(0, -9), v(5, 0)}, col);
}

void paint_pad(const Painter& p, const Rect& rect, const char* lit) {
  auto is = [&](const char* n) { return lit != nullptr && std::string_view(lit) == n; };
  const ImVec2 c(rect.cx(), rect.cy() + 8);
  const float w = std::min(rect.w(), 290.0f);
  const float h = w * 0.42f;
  const ImU32 body_c = rgb(38, 49, 105), edge = rgb(120, 136, 210);
  for (int i = 0; i < 2; ++i) {
    const float sx = i == 0 ? -1.0f : 1.0f;
    const char* name = i == 0 ? "L" : "R";
    const Rect sr = Rect::center_size(ImVec2(c.x + sx * w * 0.3f, c.y - h * 0.62f), 64, 20);
    p.rect_filled(sr, 8, is(name) ? col::kChipYellowBg : col::kPanelBorder);
    p.rect_stroke(sr, 8, 2, is(name) ? col::kAccent : edge);
    p.text(sr.center(), Align::CenterCenter, Face::Black, 12, is(name) ? col::kAccent : col::kText, name);
  }
  const float grip_r = h * 0.42f;
  const ImVec2 grips[2] = {ImVec2(c.x - w * 0.33f, c.y + h * 0.22f), ImVec2(c.x + w * 0.33f, c.y + h * 0.22f)};
  for (const ImVec2& g : grips) {
    p.circle_filled(g, grip_r, body_c);
    p.circle_stroke(g, grip_r, 2.5f, edge);
  }
  const Rect body = Rect::center_size(ImVec2(c.x, c.y - h * 0.08f), w * 0.92f, h * 0.86f);
  p.rect_filled(body, h * 0.36f, body_c);
  p.rect_stroke_mid(body, h * 0.36f, 2.5f, edge);
  for (const ImVec2& g : grips) p.circle_filled(g, grip_r - 1.5f, body_c);
  p.rect_filled(body.shrink(1.5f), h * 0.36f, body_c);
  const ImVec2 d(c.x - w * 0.27f, c.y - h * 0.08f);
  p.rect_stroke_mid(Rect::center_size(d, 36, 12), 3, 2, edge);
  p.rect_stroke_mid(Rect::center_size(d, 12, 36), 3, 2, edge);
  p.rect_filled(Rect::center_size(d, 10, 10), 0, body_c);
  const ImVec2 f(c.x + w * 0.27f, c.y - h * 0.08f);
  const struct { float dx, dy; const char* n; } face_buttons[4] = {{0, -17, "X"}, {17, 0, "A"}, {0, 17, "B"}, {-17, 0, "Y"}};
  for (const auto& b : face_buttons) {
    const ImVec2 bc(f.x + b.dx, f.y + b.dy);
    p.circle_filled(bc, 10, is(b.n) ? col::kAccent : rgb(30, 37, 80));
    p.circle_stroke(bc, 10, 2, col::kAccent);
    p.text(bc, Align::CenterCenter, Face::Black, 11, is(b.n) ? col::kOnAccent : col::kAccent, b.n);
  }
  for (int i = 0; i < 2; ++i) {
    const float sx = i == 0 ? -1.0f : 1.0f;
    const char* name = i == 0 ? "SELECT" : "START";
    const Rect sr = Rect::center_size(ImVec2(c.x + sx * 20, c.y - h * 0.22f), 22, 9);
    p.rect_filled(sr, 4.5f, is(name) ? col::kAccent : rgb(30, 37, 80));
    p.rect_stroke_mid(sr, 4.5f, 1.5f, is(name) ? col::kAccent : edge);
  }
  for (float sx : {-1.0f, 1.0f}) {
    const ImVec2 sc(c.x + sx * w * 0.13f, c.y + h * 0.2f);
    p.circle_filled(sc, 13, rgb(30, 37, 80));
    p.circle_stroke(sc, 13, 2, edge);
    p.circle_stroke(sc, 6.5f, 2, edge);
  }
}

// [3.5 PS4-12] hint text with the PlayStation symbols drawn as shapes (no shipped face has them, and no Sony artwork is copied):
// the four face symbols as UTF-8 (○ △ □ ✕) and the chips {L1} {R1} {L2} {R2} {L3} {R3} {OPTIONS} {PAD} (the touch pad's click);
// [3.7 Y-MOBIL] {SHARE} {CREATE} {SELECT} {START} for a DualShock 4 / DualSense / DualShock 3 on a desktop or a phone.
// `draw` false only measures. Returns the run's width in design points.
static float hint_run(const Painter& p, ImVec2 lc, Face f, float size, ImU32 col, std::string_view s, float max_w, bool draw) {
  struct Sym { const char* utf8; int kind; };
  static const Sym syms[4] = {{"\xE2\x97\x8B", 0}, {"\xE2\x96\xB3", 1}, {"\xE2\x96\xA1", 2}, {"\xE2\x9C\x95", 3}};  // ○ △ □ ✕
  static const char* chips[] = {"L1", "R1", "L2", "R2", "L3", "R3", "OPTIONS", "PAD", "SHARE", "CREATE", "SELECT", "START", "VIEW", "BACK"};   // [3.7 Y-MOBIL] + the desktop pads' select / start; [3.7 Q-KOL] + the Xbox pads'
  float x = lc.x;
  const float limit = lc.x + max_w;
  const float cs = size * 0.8f;  // symbol box ([3.5 PS4-12] was 0.62: too small beside 13 pt text)
  size_t i = 0;
  while (i < s.size() && x < limit) {
    size_t next = s.size();
    int kind = -1;     // 0..3 face symbols, 10 + n chip n
    size_t tok_len = 3;
    for (const Sym& sy : syms) {
      const size_t at = s.find(sy.utf8, i);
      if (at != std::string_view::npos && at < next) next = at, kind = sy.kind, tok_len = 3;
    }
    for (int k = 0; k < int(sizeof chips / sizeof chips[0]); ++k) {
      const std::string tok = std::string("{") + chips[k] + "}";
      const size_t at = s.find(tok, i);
      if (at != std::string_view::npos && at < next) next = at, kind = 10 + k, tok_len = tok.size();
    }
    if (next > i) {
      // [3.6 J-CILA-UI] + 0.05: (lc.x + max_w) - lc.x can come out a hair under max_w in floats, and a pill sized to its own hint_width
      // then cut its last letter ("− basılı tut: men…" on the Switch)
      const std::string part = p.fit(s.substr(i, next - i), f, size, limit - x + 0.05f);
      if (draw) x = p.text(ImVec2(x, lc.y), Align::LeftCenter, f, size, col, part).x1;
      else x += p.measure(f, size, part).x;
    }
    if (kind < 0) break;
    const float lw = std::max(1.2f, size * 0.09f);
    if (kind < 4) {
      const ImVec2 c(x + cs * 0.5f + 1, lc.y);
      if (draw) note_symbol(syms[kind].utf8, p.base.x + c.x * p.S, p.base.y + c.y * p.S, cs * p.S);
      if (draw) switch (kind) {
        case 0: p.circle_stroke(c, cs * 0.45f, lw, col); break;
        case 1: p.polyline({ImVec2(c.x, c.y - cs * 0.45f), ImVec2(c.x + cs * 0.5f, c.y + cs * 0.4f), ImVec2(c.x - cs * 0.5f, c.y + cs * 0.4f)}, lw, col, true); break;
        case 2: p.rect_stroke_mid(Rect::center_size(c, cs * 0.8f, cs * 0.8f), 0, lw, col); break;
        default:
          p.line(ImVec2(c.x - cs * 0.4f, c.y - cs * 0.4f), ImVec2(c.x + cs * 0.4f, c.y + cs * 0.4f), lw, col);
          p.line(ImVec2(c.x + cs * 0.4f, c.y - cs * 0.4f), ImVec2(c.x - cs * 0.4f, c.y + cs * 0.4f), lw, col);
      }
      x += cs + 2;
    } else {
      const char* name = chips[kind - 10];
      const float h = size * 1.0f;
      if (std::string_view(name) == "PAD") {   // the touch pad: a wide rounded plate with the click dot low in the middle
        const float w = size * 1.5f;
        if (draw) {
          const Rect r = Rect::center_size(ImVec2(x + w * 0.5f + 1, lc.y), w, h * 0.78f);
          p.rect_stroke_mid(r, h * 0.2f, lw, col);
          p.circle_filled(ImVec2(r.cx(), r.y1 - h * 0.17f), std::max(1.2f, size * 0.07f), col);
        }
        x += w + 3;
      } else {
        const float ts = size * 0.74f;
        const float tw = p.measure(Face::Black, ts, name).x;
        const float w = tw + size * 0.55f;
        if (draw) {
          const Rect r = Rect::center_size(ImVec2(x + w * 0.5f + 1, lc.y), w, h);
          p.rect_stroke_mid(r, h * 0.5f, lw, col);
          p.text(r.center(), Align::CenterCenter, Face::Black, ts, col, name);
        }
        x += w + 3;
      }
    }
    i = next + tok_len;
  }
  return x - lc.x;
}

void paint_hint(const Painter& p, ImVec2 lc, Face f, float size, ImU32 col, std::string_view s, float max_w) {
  hint_run(p, lc, f, size, col, s, max_w, true);
}

float hint_width(const Painter& p, Face f, float size, std::string_view s, float max_w) {
  return hint_run(p, ImVec2(0, 0), f, size, 0, s, max_w, false);
}

void paint_hint_centered(const Painter& p, ImVec2 center, Face f, float size, ImU32 col, std::string_view s, float max_w) {
  const float w = std::min(hint_width(p, f, size, s, max_w), max_w);
  hint_run(p, ImVec2(center.x - w * 0.5f, center.y), f, size, col, s, max_w, true);
}

float hint_block(const Painter& p, ImVec2 pos, std::string_view s, Face f, float size, ImU32 col, float width, float line_h, bool draw) {
  if (line_h <= 0) line_h = line_height(f, size);
  std::vector<std::string> lines;
  std::string line;
  size_t i = 0;
  while (i <= s.size()) {
    size_t e = s.find(' ', i);
    if (e == std::string_view::npos) e = s.size();
    const std::string word(s.substr(i, e - i));
    const std::string cand = line.empty() ? word : line + " " + word;
    if (!line.empty() && hint_width(p, f, size, cand, 1e6f) > width) {
      lines.push_back(line);
      line = word;
    } else {
      line = cand;
    }
    i = e + 1;
  }
  if (!line.empty()) lines.push_back(line);
  if (draw)
    for (size_t k = 0; k < lines.size(); ++k)
      paint_hint(p, ImVec2(pos.x, pos.y + (float(k) + 0.5f) * line_h), f, size, col, lines[k], width);
  return float(lines.size()) * line_h;
}

std::string hint_plain(std::string_view s) {   // the text without the chip markers ("{L2}" -> "L2"), for tests and size checks
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '{') {
      const size_t e = s.find('}', i);
      if (e != std::string_view::npos && e - i <= 9) {
        const std::string_view n = s.substr(i + 1, e - i - 1);
        o += n == "PAD" ? std::string_view("Touch pad") : n;
        i = e;
        continue;
      }
    }
    o += s[i];
  }
  return o;
}

}  // namespace blt2::ui
