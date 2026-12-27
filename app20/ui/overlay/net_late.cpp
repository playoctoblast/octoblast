// app20/ui/overlay/net_late.cpp -- [B15] the late player's own network icon (PLAN 8.1 ruling 103, "Geç kalanı
// bekleme"; docs/v31/w1_B15_design.md 2.3): while a late-fill relay substitutes this station's late records
// (match.net_late, from session/net_late.h) a small yellow Wi-Fi badge sits in the FPS counter's row, left of the
// counter when it is on (top-right of the right panel; the window corner in the narrow layout). Never over the DS
// screens, no text (nothing to translate), read-only.
#include <cmath>
#include <cstdio>
#include <vector>

#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

void draw_net_late(Ctx& c, const Layout& L) {
  const UiMatch& m = c.in.match;
  // [3.7 T-BAHIS-DIK] upright phone: the own slow mark's small icon too, once its card has left the picture (one mark: both say "your link is late")
  const int slow = slow_icon_level(c, L);
  const bool late = m.net_late && m.kind == MatchKind::Room;
  if (!late && slow == 0) return;
  if (slow > 0 && !state().prewarm) BLT2_TEST_TEXT("slowicon:" + std::to_string(slow));
  const Painter& p = c.p;
  // the FPS badge's width (fps.cpp), so the icon goes left of it
  float fps_w = 0;
  if (c.in.settings.fps_counter_on) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f FPS", double(m.fps));
    fps_w = p.measure(Face::Black, 14, b).x + 26 + 8;
  }
  float d = 28;
  Rect r;
  if (L.wide) r = Rect::xywh(L.right.x1 - 12 - fps_w - d, L.right.y0 + 12, d, d);
  else if (c.f.mobile_small()) r = Rect::xywh(c.f.w - 72 - fps_w - d, (c.f.portrait() ? 28.0f : 32.0f) - d / 2, d, d);   // [MUI-1] left of the FPS badge
  else r = Rect::xywh(c.f.w - 8 - fps_w - d, 8, d, d);
  if (c.f.portrait()) r = portrait_strip(c, L).late, d = r.w();   // [3.7 T-BAHIS-DIK] the same place, or beside the buttons a dead player gets
  const ImU32 tone = slow >= 2 ? rgb(255, 138, 61) : col::kYellow;
  const float alpha = L.wide ? 1.0f : 0.85f;
  // a gentle pulse, so it reads as "now" without flashing
  const float pulse = late ? 0.75f + 0.25f * float(std::sin(c.in.timing.time_s * 5.0)) : 1.0f;
  p.rect_filled(r, d * 0.5f, with_alpha(col::kBg, 0.8f * alpha));
  p.rect_stroke(r, d * 0.5f, 1.5f, with_alpha(tone, 0.9f * alpha));
  const ImU32 ic = with_alpha(tone, pulse * alpha);
  const ImVec2 o(r.cx(), r.y0 + d * 0.72f);
  const float q = d / 28.0f;
  p.circle_filled(o, 2.2f * q, ic);
  for (int k = 1; k <= 2; ++k) {
    const float rad = 5.5f * q * float(k);
    std::vector<ImVec2> arc;
    for (int i = 0; i <= 10; ++i) {
      const float a = 3.14159265f * (1.25f + 0.5f * float(i) / 10.0f);
      arc.emplace_back(o.x + rad * std::cos(a), o.y + rad * std::sin(a));
    }
    p.polyline(arc, 2.0f * q, ic);
  }
}

}  // namespace blt2::ui::overlay
