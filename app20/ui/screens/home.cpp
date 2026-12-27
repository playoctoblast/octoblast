// app20/ui/screens/home.cpp -- Ana ekran (canvas Main.dc.html; screens.rs s_home). Owner: track B.
#include "ui/screens/build_label.h"
#include "ui/screens/common.h"
#include "ui/screens/home_view.h"   // [3.6 I-EKRAN]
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

void draw_home(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1] phone / tablet portrait and phone landscape
    draw_home_mobile(c);   // [3.5 SURUM-YAZI] it draws the version label too (bottom right)
    return;
  }
  const Painter& p = c.p;
  const Frame& f = c.f;
  const HomeView v = home_view(c);   // [3.6 I-EKRAN] the content; this board only places it
  const Rect cr = content_rect(c);
  // [3.7 T-CILA1 K-4] a short window: a smaller logo and a tighter question line give the cards their room. [3.7 T-CILA6] ruling 361:
  // the desktop minimum is 960x540 now (was 640x400); a window under 560 points high takes this layout (540 fits with the event line)
  const bool tiny = f.h < 560.0f;
  const float logo_h = tiny ? 84.0f : f.compact ? 120.0f : 160.0f;
  const Rect logo = paint_logo(p, ImVec2(cr.x0 + (f.narrow ? 0.0f : 20.0f), 10), logo_h, c.in.identity.public_brand);
  state().header_free_x0 = logo.x1 + 14;   // [v3-voice2] RV2-P1: the header's free span (top_buttons ends it)
  top_buttons(c, cr, 30, true, true, true);   // task E: with "Çıkış" (U3-Q1); [v22-replay] with "Tekrarlar"
  const bool evt_line = c.in.events.available || c.in.events.pending;   // [3.5 EVT-UI] one line of 64 under the cards (the cards give up the room it needs)
  // [T-CILA3 K-4] a tiny window's event line is the phone's 52 points with an 8-point gap. [3.7 T-CILA6] ruling 361: the question line
  // stays with the event line too (K-4 dropped it for the 640x400 page; at the 960x540 minimum everything fits: cards 148..468, line
  // 476..528)
  const float evt_h = tiny ? 52.0f : 64.0f, evt_gap = tiny ? 8.0f : 18.0f;
  const float qy = tiny ? 118.0f : f.compact ? 178.0f : 215.0f;
  {
    const std::string& q = v.question;
    p.text(ImVec2(cr.cx(), qy + 3), Align::CenterCenter, Face::Display, 30, col::kInk, q);
    p.text(ImVec2(cr.cx(), qy), Align::CenterCenter, Face::Display, 30, col::kText, q);
  }
  const float cards_top = qy + (tiny ? 30.0f : 40.0f);
  const float ch = tiny ? std::clamp(f.h - 12 - cards_top - (evt_line ? evt_gap + evt_h : 0.0f), 200.0f, 375.0f)
                        : std::clamp(f.h - 70 - cards_top - (evt_line ? 80.0f : 0.0f), 250.0f, 375.0f);
  const Rect inner = cr.shrink2(15, 0);
  const float gap = 25;
  // [AND-OS] rulings s24, s49: no Parti Modu card on Android (phones and tablets): LAN and İnternet only. Every other platform
  // keeps the three cards and the exact geometry of before (first = 0).
  const int first = v.cards.empty() ? 0 : v.cards.front().index;
  const float cw = (inner.w() - float(3 - first - 1) * gap) / float(3 - first);
  for (const HomeCard& k : v.cards) {
    const int i = k.index;
    const Rect rect = Rect::xywh(inner.x0 + float(i - first) * (cw + gap), cards_top, cw, ch);
    char id[16];
    std::snprintf(id, sizeof id, "home_card%d", i);
    const Hit h = hit(c, rect, id, true, i == first);
    const float lift = h.hovered ? -4.0f : 0.0f;
    const Rect rc = rect.translate(0, lift);
    p.rect_filled(rc.translate(0, 8 - lift), 22, col::kPanelShadow);
    if (h.hovered) p.glow(rc, 22, with_alpha(k.edge, 0.5f), 28);
    p.rect_filled(rc, 22, col::kPanelSolid);
    const float split = rc.y0 + ch * 0.49f;   // ([T-CILA3 K-4]'s 0.43 for the 640x400 page with the event line: gone with it, T-CILA6)
    p.gradient_rrect(Rect{rc.x0, rc.y0, rc.x1, split}, 22, k.top, k.bottom, ImDrawFlags_RoundCornersTop);
    p.rect_stroke(rc, 22, 3, k.edge);
    // badge; track D: LAN and İnternet say "BIOS gerekli" while the real BIOS is missing or wrong (the screens explain)
    const bool bios_lock = k.bios_lock;
    const std::string& badge = k.badge;
    // [T-CILA3] tiny: a smaller badge in the corner, and the icon disc (with the Parti card's player dots) in the free band between
    // the badge and the card's split, the same size on every card (the disc used to cover the badge, "1–8 kişi" / "8 kişiye kadar")
    const float bfs = tiny ? 12.5f : 14.0f, bh = tiny ? 24.0f : 30.0f, bpad = tiny ? 10.0f : 12.0f;
    const float bw = p.measure(Face::Black, bfs, badge).x + 2 * bpad + (bios_lock ? (tiny ? 18.0f : 22.0f) : 0.0f);
    const Rect br = Rect::xywh(rc.x0 + (tiny ? 14.0f : 24.0f), rc.y0 + (tiny ? 14.0f : 24.0f), bw, bh);
    p.rect_filled(br, bh / 2, bios_lock ? col::kRed : rgba(11, 16, 48, 170));
    if (bios_lock) paint_icon(p, ImVec2(br.x0 + bpad + 9, br.cy()), Icon::Lock, tiny ? 13.0f : 15.0f, col::kText);
    p.text(ImVec2(br.x0 + bpad + (bios_lock ? (tiny ? 18.0f : 22.0f) : 0.0f), br.cy()), Align::LeftCenter, Face::Black, bfs, col::kText, badge);
    // icon disc
    ImVec2 dc(rc.cx(), rc.y0 + (split - rc.y0) * 0.5f + (i == 0 ? -4.0f : 4.0f));
    float dr = std::min((split - rc.y0) * 0.31f, 58.0f);
    float dot_r = 7.0f, dot_dy = 14.0f, dot_step = 22.0f;
    if (tiny) {
      const float band0 = br.y1 + 4.0f, band1 = split - 4.0f;
      dot_r = 5.5f, dot_dy = 10.0f, dot_step = 17.0f;
      dr = std::max(12.0f, std::min(dr, (band1 - band0 - dot_dy - dot_r) * 0.5f));   // room for the Parti dots on every card: one size
      const float group = 2.0f * dr + (i == 0 ? dot_dy + dot_r : 0.0f);   // the disc (and the dots) centred in the band
      dc.y = band0 + (band1 - band0 - group) * 0.5f + dr;
    }
    p.circle_filled(dc, dr, rgba(11, 16, 48, 64));
    p.circle_stroke(dc, dr, 2, rgba(255, 255, 255, 115));
    paint_icon(p, dc, k.icon, dr * 1.05f, col::kText);
    if (i == 0) {
      for (int j = 0; j < 8; ++j) {
        const ImVec2 d(dc.x - 3.5f * dot_step + float(j) * dot_step, dc.y + dr + dot_dy);
        p.circle_filled(d, dot_r, kPlayer[j]);
        p.circle_stroke(d, dot_r, 2, col::kBg);
      }
    }
    // text
    const float tx = rc.x0 + (tiny ? 18.0f : 30.0f);   // [3.7 T-CILA1 K-4] the 640x400 minimum: smaller texts and arrow so the card's content fits
    const float tsz = tiny ? 21.0f : 27.0f, dsz = tiny ? 13.0f : 16.5f, tww = cw - (tiny ? 36.0f : 60.0f);
    const float th = p.text_block(ImVec2(tx, split + (tiny ? 12.0f : 22.0f)), k.title, Face::Display, tsz, col::kText, tww);
    p.text_block(ImVec2(tx, split + (tiny ? 16.0f : 30.0f) + th), k.desc, Face::Bold, dsz, col::kMuted, tww);
    // round arrow
    const ImVec2 ac = tiny ? ImVec2(rc.x1 - 24, rc.y0 + 24) : ImVec2(rc.x1 - 50, rc.y1 - 46);   // (tiny: top right, the descriptions run to the bottom)
    p.circle_filled(ac, tiny ? 15.0f : 23.0f, k.edge);
    paint_icon(p, ac, Icon::Chevron, tiny ? 14.0f : 20.0f, col::kBg);
    if (h.focused) focus_ring(c, rc, 22);
    if (h.clicked) home_open(c, k);
  }
  if (evt_line) events_home_line(c, Rect::xywh(inner.x0, cards_top + ch + evt_gap, inner.w(), evt_h));
  // WP3: a TEST app must never be mistaken for the live one
  if (!v.test_pill.empty()) {
    const std::string& tt = v.test_pill;
    const float w = p.measure(Face::Mono, 13, tt).x;
    const Rect tr = Rect::xywh(cr.cx() - w / 2 - 14, cards_top + ch + 22 + (evt_line ? evt_gap + evt_h - 10.0f : 0.0f), w + 28, 26);
    if (tr.y1 < f.h - 4) {
      p.rect_filled(tr, 13, rgba(11, 16, 48, 200));
      p.text(ImVec2(tr.x0 + 14, tr.cy()), Align::LeftCenter, Face::Mono, 13, col::kYellow, tt);
    }
  }
  draw_build_label(c, cards_top + ch + (evt_line ? evt_gap + evt_h : 0.0f));   // [3.5 SURUM-YAZI] "3.5 (1234)", bottom right (the 70-point bottom margin keeps it clear)
}

}  // namespace blt2::ui::screens
