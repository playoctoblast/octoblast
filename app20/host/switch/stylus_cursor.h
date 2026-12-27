// app20/host/switch/stylus_cursor.h -- SW30-CUR: how the docked stylus cursor is drawn (header only, ImGui).
//
// The owner found the 3.0 cursor (a ring with four crosshair ticks) "very ugly". This file keeps that look as style 0
// (the default; nothing changes without a token) and adds three candidates the owner can try docked, picked by an NRO
// name token (like "perf" or "t2d2"): "cur1" a clean arrow, "cur2" a slim ring with a centre dot, "cur3" a stylus pen
// in the app's UI colours. All four read on bright and on dark DS screens (dark outline + soft shadow around a light
// body), stay crisp at TV size (the size follows docked_stylus.h cursor_radius), and have a pressed state (ZR held).
// The hot spot (the DS pixel ZR touches) is always the cursor point `c`: the arrow's tip, the ring's centre, the pen's
// tip. When the cursor shows and how it fades is not decided here (docked_stylus.h cursor_look, unchanged).
//
// The drawing is a pure function of an ImDrawList, so tools/cursor_sheet renders the very same calls to PNG.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>

#include "imgui.h"

namespace blt2::switch_host::stylus_cursor {

enum class Style : int { Classic = 0, Arrow = 1, Ring = 2, Pen = 3 };

// The NRO name tokens: "cur1" / "cur2" / "cur3" (the last one given wins in the order 3, 2, 1); none = Classic.
// Ruling 110 (2026-11-08): the arrow is the default look. The NRO name tokens still pick a
// candidate (cur3 beats cur2 beats cur1), and "curclassic" brings back the 3.0 ring (the way back; it beats them all).
inline Style style_from_tokens(bool cur1, bool cur2, bool cur3, bool classic = false) {
  if (classic) return Style::Classic;
  if (cur3) return Style::Pen;
  if (cur2) return Style::Ring;
  (void)cur1;
  return Style::Arrow;
}

inline const char* style_name(Style s) {
  switch (s) {
    case Style::Arrow: return "cur1 arrow";
    case Style::Ring: return "cur2 ring";
    case Style::Pen: return "cur3 pen";
    default: return "classic";
  }
}

namespace detail {
// The app's UI colours (ui/theme.h col::kAccent, kAccentEdge, kInk); copied so this header stays self-contained.
constexpr int kAccentR = 255, kAccentG = 199, kAccentB = 44;
constexpr int kEdgeR = 183, kEdgeG = 121, kEdgeB = 31;
constexpr int kInkR = 22, kInkG = 15, kInkB = 61;

struct Pal {
  float a;   // the fade alpha 0..1
  ImU32 col(int r, int g, int b, int al) const {
    return IM_COL32(r, g, b, static_cast<int>(static_cast<float>(al) * a + 0.5f));
  }
  ImU32 dark(int al = 235) const { return col(8, 8, 20, al); }
  ImU32 white(int al = 255) const { return col(255, 255, 255, al); }
  ImU32 accent(int al = 255) const { return col(kAccentR, kAccentG, kAccentB, al); }
  ImU32 edge(int al = 255) const { return col(kEdgeR, kEdgeG, kEdgeB, al); }
  ImU32 ink(int al = 255) const { return col(kInkR, kInkG, kInkB, al); }
};

inline ImVec2 add(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }

// A soft drop shadow for a closed outline: the shape shifted down-right, filled, plus two wider faint strokes.
template <typename FillFn>
void shadow(ImDrawList* dl, const ImVec2* pts, int n, ImVec2 off, const Pal& p, FillFn fill) {
  ImVec2 q[8];
  for (int i = 0; i < n; ++i) q[i] = add(pts[i], off);
  dl->AddPolyline(q, n, p.col(0, 0, 0, 16), 9.0f, ImDrawFlags_Closed);
  dl->AddPolyline(q, n, p.col(0, 0, 0, 30), 5.5f, ImDrawFlags_Closed);
  fill(q, p.col(0, 0, 0, 70));
}
}  // namespace detail

// ---- style 0: the 3.0 look, moved here unchanged ------------------------------------------------------------------
inline void draw_classic(ImDrawList* dl, ImVec2 c, float rad, bool pressed, float alpha) {
  const auto al = [&](int v) { return static_cast<int>(static_cast<float>(v) * alpha + 0.5f); };
  const ImU32 dark = IM_COL32(10, 10, 16, al(200));
  const ImU32 light = pressed ? IM_COL32(255, 214, 64, al(255)) : IM_COL32(255, 255, 255, al(255));
  if (pressed) dl->AddCircleFilled(c, rad * 0.55f, light, 24);
  dl->AddCircle(c, rad, dark, 32, 4.0f);
  dl->AddCircle(c, rad, light, 32, 2.0f);
  const ImVec2 dirs[4] = {ImVec2(1.0f, 0.0f), ImVec2(-1.0f, 0.0f), ImVec2(0.0f, 1.0f), ImVec2(0.0f, -1.0f)};
  for (const ImVec2& d : dirs) {   // crosshair ticks outside the ring
    const ImVec2 a0(c.x + d.x * rad * 1.15f, c.y + d.y * rad * 1.15f);
    const ImVec2 a1(c.x + d.x * rad * 1.7f, c.y + d.y * rad * 1.7f);
    dl->AddLine(a0, a1, dark, 4.0f);
    dl->AddLine(a0, a1, light, 2.0f);
  }
  dl->AddCircleFilled(c, 2.5f, dark, 12);   // the hot spot: the DS pixel ZR touches
  dl->AddCircleFilled(c, 1.5f, light, 12);
}

// ---- style 1 (cur1): a clean arrow, the tip is the hot spot -------------------------------------------------------
// White body, thin dark outline, soft shadow. Pressed: the body turns the app's yellow, the arrow sinks a little
// (smaller, shadow closer) and a ring pulses at the tip.
inline void draw_arrow(ImDrawList* dl, ImVec2 c, float rad, bool pressed, float alpha) {
  const detail::Pal p{alpha};
  const float h = rad * (pressed ? 1.75f : 1.9f);   // arrow height
  // the classic pointer outline in units of the height, tip at the origin (y down)
  static const float kU[7][2] = {{0.0f, 0.0f},   {0.0f, 0.86f}, {0.20f, 0.69f}, {0.335f, 1.0f},
                                 {0.47f, 0.94f}, {0.34f, 0.635f}, {0.60f, 0.635f}};
  ImVec2 pts[7];
  for (int i = 0; i < 7; ++i) pts[i] = ImVec2(c.x + kU[i][0] * h, c.y + kU[i][1] * h);
  // concave: fill as five triangles (head: 0-1-2, 0-2-5, 0-5-6; tail: 2-3-4, 2-4-5)
  static const int kT[5][3] = {{0, 1, 2}, {0, 2, 5}, {0, 5, 6}, {2, 3, 4}, {2, 4, 5}};
  const auto fill = [&](const ImVec2* q, ImU32 col) {
    for (const auto& t : kT) dl->AddTriangleFilled(q[t[0]], q[t[1]], q[t[2]], col);
  };
  const float lift = pressed ? 0.6f : 1.0f;
  detail::shadow(dl, pts, 7, ImVec2(h * 0.07f * lift, h * 0.09f * lift), p, fill);
  const float ol = std::max(2.4f, h * 0.075f);   // outline width (centred on the edge; the body covers the inner half)
  dl->AddPolyline(pts, 7, p.dark(), ol * 2.0f, ImDrawFlags_Closed);
  fill(pts, pressed ? p.accent() : p.white());
  // inner contour so the body does not melt into a bright screen: a thin soft line just inside the dark outline
  if (pressed) {
    dl->AddPolyline(pts, 7, p.edge(110), 1.0f, ImDrawFlags_Closed);
    dl->AddCircle(c, rad * 0.62f, p.accent(210), 28, 2.2f);
    dl->AddCircle(c, rad * 0.62f + 1.8f, p.dark(120), 28, 1.2f);
  }
}

// ---- style 2 (cur2): a slim ring with a centre dot, the centre is the hot spot ------------------------------------
// Smaller and calmer than style 0 (no ticks): a white ring with a dark edge on both sides, a soft shadow, a centre dot.
// Pressed: the ring closes in, fills with the app's yellow and the dot turns dark.
inline void draw_ring(ImDrawList* dl, ImVec2 c, float rad, bool pressed, float alpha) {
  const detail::Pal p{alpha};
  const float r = rad * (pressed ? 0.52f : 0.72f);
  const float w = std::max(2.2f, rad * 0.12f);        // white ring width
  const ImVec2 so(rad * 0.07f, rad * 0.1f);           // shadow offset
  const ImVec2 sc = detail::add(c, so);
  dl->AddCircle(sc, r, p.col(0, 0, 0, 14), 40, w + 8.0f);
  dl->AddCircle(sc, r, p.col(0, 0, 0, 30), 40, w + 5.0f);
  dl->AddCircleFilled(detail::add(c, ImVec2(so.x * 0.6f, so.y * 0.6f)), pressed ? r : 0.0f, p.col(0, 0, 0, 40), 40);
  if (pressed) dl->AddCircleFilled(c, r, p.accent(235), 40);
  dl->AddCircle(c, r, p.dark(), 40, w + 3.2f);          // dark edge both sides of the white ring
  dl->AddCircle(c, r, p.white(), 40, w);
  const float d = std::max(2.4f, rad * 0.13f);          // centre dot
  dl->AddCircleFilled(c, d + 1.6f, pressed ? p.white() : p.dark(), 20);
  dl->AddCircleFilled(c, d, pressed ? p.ink() : p.white(), 20);
}

// ---- style 3 (cur3): a stylus pen in the app's colours, the nib is the hot spot -----------------------------------
// The pen leans up-right like a DS stylus held by a right hand: white nib, app-yellow body with its darker edge, ink-
// coloured cap, dark outline, soft shadow. Pressed: the pen dips (shorter), an ink dot and a ring show the touch.
inline void draw_pen(ImDrawList* dl, ImVec2 c, float rad, bool pressed, float alpha) {
  const detail::Pal p{alpha};
  const ImVec2 ax(0.5f, -0.866f);          // along the pen, away from the nib
  const ImVec2 nx(0.866f, 0.5f);           // across the pen
  const float L = rad * (pressed ? 3.0f : 3.3f);
  const float n = rad * 1.1f;              // nib length
  const float hw = rad * 0.27f;            // half width of the body
  const float cap = rad * 0.55f;           // the cap at the back
  const auto at = [&](float a, float b) {
    return ImVec2(c.x + ax.x * a + nx.x * b, c.y + ax.y * a + nx.y * b);
  };
  ImVec2 pts[5] = {at(0, 0), at(n, hw), at(L, hw), at(L, -hw), at(n, -hw)};
  const auto fill = [&](const ImVec2* q, ImU32 col) { dl->AddConvexPolyFilled(q, 5, col); };
  const float lift = pressed ? 0.6f : 1.0f;
  detail::shadow(dl, pts, 5, ImVec2(rad * 0.14f * lift, rad * 0.2f * lift), p, fill);
  const float ol = std::max(1.9f, rad * 0.09f);
  dl->AddPolyline(pts, 5, p.dark(), ol * 2.0f, ImDrawFlags_Closed);
  // body
  dl->AddConvexPolyFilled(pts, 5, p.white());                                   // the nib (and a white base)
  const ImVec2 body[4] = {at(n, hw), at(L, hw), at(L, -hw), at(n, -hw)};
  dl->AddConvexPolyFilled(body, 4, p.accent());
  const ImVec2 shade[4] = {at(n, -hw * 0.15f), at(L, -hw * 0.15f), at(L, -hw), at(n, -hw)};   // the darker lower flank
  dl->AddConvexPolyFilled(shade, 4, p.edge(190));
  const ImVec2 capq[4] = {at(L - cap, hw), at(L, hw), at(L, -hw), at(L - cap, -hw)};
  dl->AddConvexPolyFilled(capq, 4, p.ink());
  dl->AddLine(at(n, hw), at(n, -hw), p.dark(200), 1.6f);                        // nib / body seam
  dl->AddLine(at(L - cap, hw), at(L - cap, -hw), p.dark(160), 1.2f);
  dl->AddLine(at(n + rad * 0.15f, hw * 0.55f), at(L - cap - rad * 0.15f, hw * 0.55f), p.white(150), 1.4f);   // highlight
  if (pressed) {
    dl->AddCircle(c, rad * 0.5f, p.dark(150), 28, 3.6f);
    dl->AddCircle(c, rad * 0.5f, p.accent(), 28, 2.2f);
    dl->AddCircleFilled(c, std::max(2.0f, rad * 0.11f), p.ink(), 14);
  }
}

// Draws the cursor of `style` at c (window pixels) with the radius cursor_radius() gave. alpha 0..1 is the docked fade.
inline void draw(ImDrawList* dl, Style style, ImVec2 c, float rad, bool pressed, float alpha) {
  switch (style) {
    case Style::Arrow: draw_arrow(dl, c, rad, pressed, alpha); break;
    case Style::Ring: draw_ring(dl, c, rad, pressed, alpha); break;
    case Style::Pen: draw_pen(dl, c, rad, pressed, alpha); break;
    default: draw_classic(dl, c, rad, pressed, alpha); break;
  }
}

}  // namespace blt2::switch_host::stylus_cursor
