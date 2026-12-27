// app20/ui/overlay/fps.cpp -- the FPS counter (SPEC 6; user request 2026-10-20 ~13:30): small, never over the DS
// screens: top-right inside the right panel, or a small semi-transparent badge in the window corner in the narrow
// layout. Game FPS (presented DS frames per second); a detail line on demand (hover, or while the Tab menu is open):
// emulator ms per frame and, in rooms, the input delay L. On/off in the Tab menu and Ayarlar. Read-only. Owner: track B.
#include <algorithm>
#include <cstdio>

#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

std::string decimal(const Ctx& c, float v, int digits) {
  char b[32];
  std::snprintf(b, sizeof b, "%.*f", digits, double(v));
  if (c.lang == Lang::Tr) {
    for (char& ch : b) {
      if (ch == '.') ch = ',';
    }
  }
  return b;
}

}  // namespace

void draw_fps(Ctx& c, const Layout& L) {
  if (!c.in.settings.fps_counter_on) return;
  const Painter& p = c.p;
  const UiMatch& m = c.in.match;
  // [3.7 X-ODA H-121] m.fps = the host's count of pictures shown (host/common/pace_meter.h ShownFps); the cap is only a guard
  const float shown = std::min(m.fps, 59.8f);
  const std::string fps = decimal(c, shown, 1) + " FPS";
  const ImU32 fc = shown >= 59.0f ? col::kGreen : shown >= 50.0f ? col::kYellow : col::kRed;
  std::string detail = "emu " + decimal(c, m.emu_ms, 1) + " ms";
  if (m.kind == MatchKind::Room && m.input_delay_L >= 0) detail += "  \xC2\xB7  L " + std::to_string(m.input_delay_L);
  const float fw = p.measure(Face::Black, 14, fps).x;
  const float dw = p.measure(Face::Bold, 12, detail).x;
  const float w = std::max(fw + 26, 0.0f);
  Rect r;
  if (L.wide) r = Rect::xywh(L.right.x1 - 12 - w, L.right.y0 + 12, w, 28);
  else if (c.f.mobile_small()) r = Rect::xywh(c.f.w - 72 - w, c.f.portrait() ? 14.0f : 18.0f, w, 28);   // [MUI-1] left of the menu button, in the strip's row
  else r = Rect::xywh(c.f.w - 8 - w, 8, w, 28);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool hover = r.expand(4).contains(ImVec2(p.to_design_x(mouse.x), p.to_design_y(mouse.y)));
  const bool show_detail = hover || c.in.state == AppState::MatchMenu || state().fps_detail;
  const float alpha = L.wide ? 1.0f : 0.78f;
  p.rect_filled(r, 14, with_alpha(col::kBg, 0.8f * alpha));
  p.rect_stroke(r, 14, 1.5f, with_alpha(col::kPanelBorder, alpha));
  p.circle_filled(ImVec2(r.x0 + 12, r.cy()), 4, with_alpha(fc, alpha));
  p.text(ImVec2(r.x0 + 20, r.cy()), Align::LeftCenter, Face::Black, 14, with_alpha(col::kText, alpha), fps);
  if (show_detail) {
    const Rect d = Rect::xywh(r.x1 - dw - 20, r.y1 + 4, dw + 20, 24);
    p.rect_filled(d, 12, with_alpha(col::kBg, 0.85f));
    p.text(ImVec2(d.x0 + 10, d.cy()), Align::LeftCenter, Face::Bold, 12, col::kSoft, detail);
  }
}

}  // namespace blt2::ui::overlay
