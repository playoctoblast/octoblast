// app20/ui/screens/mobile.cpp -- [MUI-1] shared pieces of the mobile boards and the Ana ekran, LAN and İnternet lists
// (layouts A phone portrait, C phone landscape, B tablet portrait of docs/v35/MUI-0.md). Owner: MUI-1.
#include "ui/screens/mobile.h"

#include <algorithm>
#include <cstdio>
#include <memory>

#include "imgui_internal.h"
#include "ui/net_activity.h"   // [AND-8] the host's Wi-Fi state
#include "ui/screens/build_label.h"
#include "ui/screens/home_view.h"   // [3.6 I-EKRAN]
#include "ui/screens/room_list.h"   // [3.6 I-EKRAN]
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

Rect mobile_column(const Ctx& c) {
  float m = 16;
  if (c.f.mob == Mob::PhoneL) m = 20;
  if (c.f.mob == Mob::TabletP) m = 32;
  float x0 = m, x1 = c.f.w - m;
  if (c.f.mob == Mob::TabletP && x1 - x0 > 704.0f) {
    x0 = c.f.w * 0.5f - 352.0f;
    x1 = c.f.w * 0.5f + 352.0f;
  }
  return Rect{x0, 0, x1, c.f.h};
}

Hit round_button(Ctx& c, const Rect& r, const char* id, Icon icon, bool default_focus) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, id, true, default_focus);
  const float rad = std::min(r.w(), r.h()) * 0.5f;
  p.rect_filled(r.translate(0, 3), rad, col::kPanelShadow);
  p.rect_filled(r, rad, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
  p.rect_stroke(r, rad, 2, (h.hovered || h.focused) ? col::kHoverBlue : col::kPanelBorder);
  paint_icon(p, r.center(), icon, std::min(r.w(), r.h()) * 0.46f, col::kText);
  if (h.focused) focus_ring(c, r, rad);
  return h;
}

MobileChrome mobile_chrome(Ctx& c, const Title& t, const char* back_id, bool back_default_focus, bool with_back) {
  const Painter& p = c.p;
  const Rect col = mobile_column(c);
  const bool land = c.f.mob == Mob::PhoneL;
  const float top = land ? 6.0f : 10.0f;
  p.rect_filled(c.full(), 0, rgba(8, 11, 32, 128));   // a veil over the painting so the text on it reads (the boards have no panels here)
  MobileChrome out;
  out.header = Rect::xywh(col.x0, top, col.w(), kMinTouch);
  if (with_back) out.back = round_button(c, Rect::xywh(col.x0, top, kMinTouch, kMinTouch), back_id, Icon::Back, back_default_focus).clicked;
  float x = col.x0 + (with_back ? kMinTouch + 12 : 4.0f);
  float tag_w = 0;
  if (t.tag) tag_w = p.measure(Face::Black, 15, t.tag->second).x + 22 + 34;
  float tsize = c.f.mob == Mob::TabletP ? 30.0f : (land ? 24.0f : 26.0f);
  // a long title first shrinks, then gives up the tag
  const Title* tt = &t;
  Title no_tag;
  const float rsv = t.reserve;   // [3.7 Y-MOBIL] TELEFON-ODA-TEKRARLAR: the room's Tekrarlar button always has its place
  if (t.tag && p.measure(Face::Display, tsize, t.title).x > col.x1 - x - tag_w - 10 - rsv) tsize -= 4;
  if (t.tag && p.measure(Face::Display, tsize, t.title).x > col.x1 - x - tag_w - 10 - rsv) {
    no_tag = t;
    no_tag.tag.reset();
    tt = &no_tag;
    tag_w = 0;
  }
  const Title& t2 = *tt;
  (void)t2;
  const std::string title = p.fit(t.title, Face::Display, tsize, col.x1 - x - tag_w - 10 - rsv);
  state().header_free_x0 = x + p.measure(Face::Display, tsize, title).x + 12;   // [v3-voice2] RV2-P1: the header's free span (the open-microphone mark)
  state().header_free_x1 = col.x1 - (tag_w > 0 ? tag_w + 8 : 0.0f);
  p.text(ImVec2(x, top + kMinTouch / 2 + 3), Align::LeftCenter, Face::Display, tsize, col::kInk, title);
  p.text(ImVec2(x, top + kMinTouch / 2), Align::LeftCenter, Face::Display, tsize, col::kText, title);
  if (t2.tag) {
    const Rect g = Rect::xywh(col.x1 - tag_w, top + kMinTouch / 2 - 17, tag_w, 34);
    p.rect_filled(g, 17, rgb(29, 62, 143));
    paint_icon(p, ImVec2(g.x0 + 20, g.cy()), t2.tag->first, 18, col::kText);
    p.text(ImVec2(g.x0 + 34, g.cy()), Align::LeftCenter, Face::Black, 15, col::kText, t2.tag->second);
  }
  const float body_top = top + kMinTouch + (land ? 8.0f : 12.0f);
  out.body = Rect{col.x0, body_top, col.x1, c.f.h - (land ? 8.0f : 12.0f)};
  return out;
}

float mobile_rows_height(const std::vector<MRow>& rows) {
  float h = 0;
  for (const MRow& r : rows) h += r.h + r.gap_after;
  return h;
}

void mobile_rows(Ctx& c, const Rect& r, const char* scroll_id, const std::vector<MRow>& rows, float bottom_pad) {
  const float total = mobile_rows_height(rows) + bottom_pad;
  const bool scrolled = total > r.h() + 1;
  scroll_area(c, r, scroll_id, total, [&](Ctx& cc) {
    float y = r.y0;
    for (const MRow& row : rows) {
      if (row.draw) row.draw(cc, Rect{r.x0, y, r.x1 - (scrolled ? 12.0f : 0.0f), y + row.h});
      y += row.h + row.gap_after;
    }
  });
}

MRow mrow_title(const Ctx& c, const std::string& text) {
  MRow row;
  row.h = 40;
  const std::string t = text;
  row.draw = [t](Ctx& cc, const Rect& r) { cc.p.text(ImVec2(r.x0 + 4, r.y1 - 16), Align::LeftCenter, Face::Display, 22, col::kText, t); };
  (void)c;
  return row;
}

// ─────────────────────────────────────────── Ana ekran ───────────────────────────────────────────

namespace {

// One card. horizontal = the tile on the left (layouts A and B), else the tile on top (layout C).
void home_card(Ctx& c, const Rect& rect, int i, const HomeCard& k, bool horizontal, bool default_focus) {
  const Painter& p = c.p;
  char id[16];
  std::snprintf(id, sizeof id, "home_card%d", i);
  const Hit h = hit(c, rect, id, true, default_focus);
  const float rad = 20;
  const Rect rc = rect.translate(0, h.hovered ? -3.0f : 0.0f);
  p.rect_filled(rc.translate(0, 6), rad, col::kPanelShadow);
  p.rect_filled(rc, rad, col::kPanelSolid);
  const bool tablet = c.f.mob == Mob::TabletP;
  const bool bios_lock = k.bios_lock;
  const std::string& badge = k.badge;
  Rect text_area;
  if (horizontal) {
    const float tile_w = tablet ? 156.0f : 92.0f;
    const Rect tile{rc.x0, rc.y0, rc.x0 + tile_w, rc.y1};
    p.gradient_rrect(tile, rad, k.top, k.bottom, ImDrawFlags_RoundCornersLeft);
    const ImVec2 dc = tile.center();
    const float dr = tablet ? 30.0f : 26.0f;
    p.circle_filled(dc, dr, rgba(11, 16, 48, 64));
    p.circle_stroke(dc, dr, 2, rgba(255, 255, 255, 115));
    paint_icon(p, dc, k.icon, dr * 1.05f, col::kText);
    text_area = Rect{tile.x1 + (tablet ? 28.0f : 14.0f), rc.y0 + 8, rc.x1 - (tablet ? 90.0f : 62.0f), rc.y1 - 8};
  } else {
    const float split = rc.y0 + std::min(rc.h() * 0.34f, 86.0f);
    p.gradient_rrect(Rect{rc.x0, rc.y0, rc.x1, split}, rad, k.top, k.bottom, ImDrawFlags_RoundCornersTop);
    const ImVec2 dc(rc.x0 + 38, (rc.y0 + split) / 2);
    p.circle_filled(dc, 24, rgba(11, 16, 48, 64));
    p.circle_stroke(dc, 24, 2, rgba(255, 255, 255, 115));
    paint_icon(p, dc, k.icon, 25, col::kText);
    text_area = Rect{rc.x0 + 14, split + 8, rc.x1 - 14, rc.y1 - 8};
  }
  p.rect_stroke(rc, rad, 3, k.edge);
  // badge: its own chip on top of the tile (layout C) or above the title (A, B) when the card is tall enough
  const float bsz = 13;
  float title_sz = tablet ? 32.0f : 25.0f;
  float desc_sz = tablet ? 19.0f : 15.0f;
  float desc_lh = desc_sz * 1.3f;
  float y = text_area.y0;
  const bool badge_in_text = horizontal && (bios_lock || rc.h() >= 138.0f);
  if (!horizontal) {
    const float bw = p.measure(Face::Black, bsz, badge).x + 22 + (bios_lock ? 20.0f : 0.0f);
    const Rect br = Rect::xywh(rc.x1 - 12 - bw, rc.y0 + 12, bw, 26);
    p.rect_filled(br, 13, bios_lock ? col::kRed : rgba(11, 16, 48, 170));
    if (bios_lock) paint_icon(p, ImVec2(br.x0 + 17, br.cy()), Icon::Lock, 14, col::kText);
    p.text(ImVec2(br.x0 + 11 + (bios_lock ? 20.0f : 0.0f), br.cy()), Align::LeftCenter, Face::Black, bsz, col::kText, badge);
  }
  const float desc_w = text_area.w();
  const float badge_h = badge_in_text ? 30.0f : 0.0f;
  float desc_h = 0, title_h = 0;
  for (int step = 0;; ++step) {   // [3.7 Q-IOS3] KART-YAZI: a low card (a phone's portrait page with the event line) takes smaller texts, never its edge
    desc_h = p.block_height(k.desc, Face::Bold, desc_sz, desc_w, desc_lh);
    title_h = p.block_height(k.title, Face::Display, title_sz, desc_w);
    if (!horizontal || step == 8 || badge_h + title_h + 4 + desc_h <= text_area.h()) break;
    title_sz -= 0.75f, desc_sz -= 0.25f, desc_lh = desc_sz * 1.25f;
  }
  if (horizontal) y = text_area.cy() - (badge_h + title_h + 4 + desc_h) / 2;
  if (badge_in_text) {
    const float bw = p.measure(Face::Black, bsz, badge).x + 22 + (bios_lock ? 20.0f : 0.0f);
    const Rect br = Rect::xywh(text_area.x0, y, bw, 24);
    p.rect_filled(br, 12, bios_lock ? col::kRed : rgba(46, 60, 126, 200));
    if (bios_lock) paint_icon(p, ImVec2(br.x0 + 16, br.cy()), Icon::Lock, 13, col::kText);
    p.text(ImVec2(br.x0 + 11 + (bios_lock ? 20.0f : 0.0f), br.cy()), Align::LeftCenter, Face::Black, bsz - 0.5f, col::kText, badge);
    y += badge_h;
  }
  const float th = p.text_block(ImVec2(text_area.x0, y), k.title, Face::Display, title_sz, col::kText, desc_w);
  p.text_block(ImVec2(text_area.x0, y + th + 2), k.desc, Face::Bold, desc_sz, col::kMuted, desc_w, false, desc_lh);
  if (horizontal) {
    const ImVec2 ac(rc.x1 - (tablet ? 46.0f : 30.0f), rc.cy());
    const float ar = tablet ? 24.0f : 20.0f;
    p.circle_filled(ac, ar, k.edge);
    paint_icon(p, ac, Icon::Chevron, ar * 0.9f, col::kBg);
  } else {
    const ImVec2 ac(rc.x1 - 30, rc.y1 - 30);
    p.circle_filled(ac, 18, k.edge);
    paint_icon(p, ac, Icon::Chevron, 17, col::kBg);
  }
  if (h.focused) focus_ring(c, rc, rad);
  if (h.clicked) home_open(c, k);
}

// the name pill (opens Ayarlar, as top_buttons' name pill); home_name_width = its width for a name capped at max_w
float home_name_width(const Ctx& c, float max_w) {
  const std::string name = c.p.fit(own_name(c.in), Face::Bold, 17, max_w - 88);
  return c.p.measure(Face::Bold, 17, name).x + 90;
}
Rect home_name_pill(Ctx& c, float x, float y, float width) {
  const Painter& p = c.p;
  const std::string name = p.fit(own_name(c.in), Face::Bold, 17, width - 89);
  const Rect nr = Rect::xywh(x, y, width, kMinTouch);
  const Hit h = hit(c, nr, "top_name");
  p.rect_filled(nr, 24, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
  p.rect_stroke(nr, 24, 2, col::kPanelBorder);
  paint_avatar(p, ImVec2(nr.x0 + 26, nr.cy() + 2), 24, 0);
  p.text(ImVec2(nr.x0 + 46, nr.cy()), Align::LeftCenter, Face::Bold, 17, col::kText, name);
  paint_icon(p, ImVec2(nr.x1 - 22, nr.cy()), Icon::Pencil, 15, col::kMuted);
  if (h.focused) focus_ring(c, nr, 24);
  if (h.clicked) c.emit(nav_action(AppState::Settings));
  return nr;
}

void home_test_pill(Ctx& c, float cx, float y, const std::string& tt) {
  if (tt.empty()) return;
  const Painter& p = c.p;
  const float w = p.measure(Face::Mono, 13, tt).x;
  const Rect tr = Rect::xywh(cx - w / 2 - 14, y, w + 28, 26);
  if (tr.y1 < c.f.h - 2) {
    p.rect_filled(tr, 13, rgba(11, 16, 48, 200));
    p.text(ImVec2(tr.x0 + 14, tr.cy()), Align::LeftCenter, Face::Mono, 13, col::kYellow, tt);
  }
}

// the Tekrarlar row (an entry in a row of its own, full width)
void home_replays_row(Ctx& c, const Rect& r) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, "top_replays");
  p.rect_filled(r, 20, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
  p.rect_stroke(r, 20, 2, col::kPanelBorder);
  paint_icon(p, ImVec2(r.x0 + 28, r.cy()), Icon::Play, 20, col::kText);
  p.text(ImVec2(r.x0 + 54, r.cy()), Align::LeftCenter, Face::Black, 18, col::kText, c.T("Tekrarlar", "Replays"));
  paint_icon(p, ImVec2(r.x1 - 26, r.cy()), Icon::Chevron, 18, col::kMuted);
  if (h.focused) focus_ring(c, r, 20);
  if (h.clicked) c.emit(nav_action(AppState::Replays));
}

}  // namespace

void draw_home_mobile(Ctx& c) {
  const Painter& p = c.p;
  const Frame& f = c.f;
  const Rect col = mobile_column(c);
  const bool land = f.mob == Mob::PhoneL;
  const bool tablet = f.mob == Mob::TabletP;
  const HomeView v = home_view(c);   // [3.6 I-EKRAN] the content (the desktop board's too); this board only places it
  const int n = int(v.cards.size());
  const float gap = land ? 12.0f : (tablet ? 20.0f : 12.0f);
  float cards_top;
  float bottom = f.h - std::max(12.0f, build_label_strip(c));   // [3.5 SURUM-YAZI] the strip of the version label (bottom right) stays free
  const float bottom0 = bottom;
  if (land) {
    // one row: word mark on the left, Tekrarlar / name / gear on the right; the cards side by side under it
    const Rect logo = paint_logo(p, ImVec2(col.x0, 2), 58, c.in.identity.public_brand);
    state().header_free_x0 = logo.x1 + 14;
    const Rect gear = Rect::xywh(col.x1 - kMinTouch, 6, kMinTouch, kMinTouch);
    if (round_button(c, gear, "top_gear", Icon::Gear).clicked) c.emit(nav_action(AppState::Settings));
    const float nw = home_name_width(c, 170);
    const Rect nm = home_name_pill(c, gear.x0 - 10 - nw, 6, nw);
    const float rw = 140;
    const Rect rr = Rect::xywh(nm.x0 - 10 - rw, 6, rw, kMinTouch);
    {
      const Hit h = hit(c, rr, "top_replays");
      p.rect_filled(rr, 24, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
      p.rect_stroke(rr, 24, 2, col::kPanelBorder);
      paint_icon(p, ImVec2(rr.x0 + 24, rr.cy()), Icon::Play, 17, col::kText);
      p.text(ImVec2(rr.x0 + 44, rr.cy()), Align::LeftCenter, Face::Black, 16, col::kText, p.fit(c.T("Tekrarlar", "Replays"), Face::Black, 16, rw - 52));
      if (h.focused) focus_ring(c, rr, 24);
      if (h.clicked) c.emit(nav_action(AppState::Replays));
    }
    state().header_free_x1 = rr.x0 - 14;
    cards_top = 66;
    if (c.in.events.available || c.in.events.pending) {   // [3.5 EVT-UI] the event line under the cards (one row of 52)
      events_home_line(c, Rect::xywh(col.x0, bottom - 52, col.w(), 52));
      bottom -= 52 + 8;
    }
    const float cw = (col.w() - gap * float(n - 1)) / float(n);
    for (int j = 0; j < n; ++j) {
      const Rect rect = Rect::xywh(col.x0 + float(j) * (cw + gap), cards_top, cw, bottom - cards_top);
      home_card(c, rect, v.cards[size_t(j)].index, v.cards[size_t(j)], false, j == 0);
    }
    draw_build_label(c, bottom0);   // [3.5 SURUM-YAZI] "3.5 (1234)", bottom right (the cards and the event line end above its strip)
    return;
  }
  const float logo_h = tablet ? 96.0f : 60.0f;
  const float logo_y = tablet ? 20.0f : 8.0f;
  const Rect logo = paint_logo(p, ImVec2(col.x0, logo_y), logo_h, c.in.identity.public_brand);
  state().header_free_x0 = logo.x1 + 14;
  float y;
  if (tablet) {
    // the name pill and the gear beside the word mark (draft home-T)
    const Rect gear = Rect::xywh(col.x1 - kMinTouch, logo_y + logo_h / 2 - 24, kMinTouch, kMinTouch);
    if (round_button(c, gear, "top_gear", Icon::Gear).clicked) c.emit(nav_action(AppState::Settings));
    const float nw = home_name_width(c, 260);
    home_name_pill(c, gear.x0 - 12 - nw, gear.y0, nw);
    state().header_free_x1 = gear.x0 - 12 - nw - 14;
    y = logo_y + logo_h + 16;
    const std::string& q = v.question;
    p.text(ImVec2(col.cx(), y + 20 + 3), Align::CenterCenter, Face::Display, 34, col::kInk, q);
    p.text(ImVec2(col.cx(), y + 20), Align::CenterCenter, Face::Display, 34, col::kText, q);
    y += 52;
  } else {
    // ruling 176: no heading in portrait; the name pill and the gear in a row under the word mark
    y = logo_y + logo_h + 8;
    const Rect gear = Rect::xywh(col.x1 - kMinTouch, y, kMinTouch, kMinTouch);
    if (round_button(c, gear, "top_gear", Icon::Gear).clicked) c.emit(nav_action(AppState::Settings));
    const float nw = home_name_width(c, col.w() - kMinTouch - 12);
    home_name_pill(c, col.x0, y, nw);
    state().header_free_x1 = col.x1;
    y += kMinTouch + 12;
  }
  const float replays_h = 56;
  const float test_h = c.in.identity.is_test_build ? 34.0f : 0.0f;
  const bool evt_line = c.in.events.available || c.in.events.pending;
  const float evt_h = evt_line ? (tablet ? 72.0f : 64.0f) + 10.0f : 0.0f;   // [3.5 EVT-UI] the event line under Tekrarlar
  const float avail = bottom - y - replays_h - gap - test_h - evt_h - gap * float(n - 1);
  const float ch = std::clamp(avail / float(n), 100.0f, tablet ? (n == 3 ? 230.0f : 280.0f) : (n == 3 ? 150.0f : 180.0f));
  for (int j = 0; j < n; ++j) {
    const Rect rect = Rect::xywh(col.x0, y, col.w(), ch);
    home_card(c, rect, v.cards[size_t(j)].index, v.cards[size_t(j)], true, j == 0);
    y += ch + gap;
  }
  home_replays_row(c, Rect::xywh(col.x0, y, col.w(), replays_h));
  y += replays_h + 10;
  if (evt_line) {   // [3.5 EVT-UI]
    events_home_line(c, Rect::xywh(col.x0, y, col.w(), evt_h - 10.0f));
    y += evt_h;
  }
  home_test_pill(c, col.cx(), y, v.test_pill);
  draw_build_label(c, y + (c.in.identity.is_test_build ? 26.0f : 0.0f));   // [3.5 SURUM-YAZI] "3.5 (1234)", bottom right
}

// ───────────────────────────────────── LAN'da Oyna / İnternetten Oyna ─────────────────────────────────────

namespace {

MRow room_row_m(const Ctx& c, const UiRoomRow& room, int idx, bool join_busy, bool focus, bool internet) {
  MRow row;
  // [3.6 IEKRAN-IZLE] a room that offers both "Yerine geç" and "İzle" stacks the two 48 pt buttons: the row grows (88 -> 116), the text column keeps its width
  const RoomRowView v0 = room_row_view(c, room, join_busy);
  // [3.7 Y-MOBIL] TELEFON-IZLE-LOBI (H-405): "İzle" whenever the desktop row has it (ruling 289: a lobby room keeps its İzle = watch the
  // next game); stacked under Katıl / the blocked word, as under "Yerine geç". Alone only where it replaces "Oyun sürüyor" (a cast room too).
  const bool single0 = v0.blocked != nullptr && (room.in_game || room.cast) && v0.watch;
  const bool both = v0.watch && ((v0.take && !v0.can_join) || !single0);
  row.h = both ? 116.0f : 88.0f;
  row.gap_after = 10;
  const UiRoomRow rm = room;
  row.draw = [rm, idx, join_busy, focus, internet](Ctx& cc, const Rect& r) {
    const Painter& p = cc.p;
    const RoomRowView v = room_row_view(cc, rm, join_busy);   // [3.6 I-EKRAN] the content of the desktop row; this row only places it
    const char* blocked = v.blocked;
    // the one button: "Yerine geç" where the desktop draws it, else "İzle" for a running match, else Katıl / the blocked word
    const bool take = v.take && !v.can_join;
    const bool single_watch = blocked != nullptr && (rm.in_game || rm.cast) && v.watch;   // [3.7 P-LANCAST] a cast room's only button
    const bool both = v.watch && (take || !single_watch);   // [3.6 IEKRAN-IZLE] the two buttons stand one over the other ([3.7 Y-MOBIL] H-405)
    const bool watch = single_watch || both;
    p.rect_filled(r, 18, col::kRow);
    p.rect_stroke(r, 18, 2, col::kPanelBorder);
    // [3.6 J-CILA-UI] a 360-dp phone's row (under 340 points) leaves the round LAN / internet icon out: its 54 points went from the
    // room's name and the host line ("Ayşe'nin od…", "Kuran: Ayşe · tavan 83…"); the screen's title already says which list it is
    const bool slim = r.w() < 340.0f;
    if (!slim) {
      const ImVec2 ic(r.x0 + 36, r.cy() - 8);
      p.circle_filled(ic, 22, rgb(29, 62, 143));
      if (rm.wireless) paint_signal_bars(p, ic, 3, 22, col::kText, col::kText);
      else paint_icon(p, ic, internet ? Icon::Globe : Icon::Wifi, 24, col::kText);
    }
    const float bw = blocked != nullptr ? 112.0f : 92.0f;
    const Rect btn = Rect::xywh(r.x1 - 12 - bw, both ? r.cy() - 52 : r.cy() - 24, bw, kMinTouch);
    const Rect wbtn = both ? Rect::xywh(btn.x0, btn.y1 + 8, bw, kMinTouch) : btn;
    const float tx = r.x0 + (slim ? 16.0f : 70.0f);
    const float tw = std::max(40.0f, btn.x0 - 10 - tx);
    // [3.5 SEC-8] a private room: a lock before "Özel oda" and "Kodla katılınır" instead of the host
    const float lock_w = v.is_private ? 24.0f : 0.0f;
    if (v.is_private) paint_icon(p, ImVec2(tx + 9, r.cy() - 16), Icon::Lock, 19, col::kAccent);
    p.text(ImVec2(tx + lock_w, r.cy() - 16), Align::LeftCenter, Face::Black, 19, col::kText, p.fit(v.title, Face::Black, 19, tw - lock_w));
    char cnt[24];
    std::snprintf(cnt, sizeof cnt, " \xC2\xB7 %d/%d", rm.players, rm.max_players);
    // [3.6 J-CILA-UI] the "n/8" count moved from the host line to the quality line (which has room), and the host line steps down to 12
    // points before it is cut: "Kuran: Ayşe · tavan 83 ms · 3/8" was cut on 360- and 412-dp phones
    float hs = 13.5f;
    while (hs > 12.0f && p.measure(Face::Bold, hs, v.host).x > tw) hs -= 0.5f;
    p.text(ImVec2(tx, r.cy() + 4), Align::LeftCenter, Face::Bold, hs, col::kMuted, p.fit(v.host, Face::Bold, hs, tw));
    if (rm.wireless) {
      float qx = tx;
      if (rm.link_level >= 0) paint_signal_bars(p, ImVec2(tx + 8, r.cy() + 26), rm.link_level, 16, col::kGreen, col::kDash), qx = tx + 22;
      p.text(ImVec2(qx, r.cy() + 26), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, cnt + (qx > tx ? 0 : 4));
    } else {
      const ImU32 qc = rtt_color(rm.rtt_ms);
      const ImVec2 qp(tx + 6, r.cy() + 26);
      p.circle_filled(qp, 5, qc);
      const Rect qr = p.text(ImVec2(tx + 16, qp.y), Align::LeftCenter, Face::Bold, 13.5f, rgb(201, 207, 224), rtt_word(cc, rm.rtt_ms));
      p.text(ImVec2(qr.x1, qp.y), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, p.fit(cnt, Face::Bold, 13.5f, std::max(10.0f, tx + tw - qr.x1)));
    }
    if (take) {   // [BOT-1] [3.6 I-EKRAN] "Yerine geç": the desktop row's button, now from the shared view
      char tid[48];
      std::snprintf(tid, sizeof tid, "take_%d", idx);
      float ts = 19.0f;
      while (ts > 11.0f && p.measure(heavy_face(ts), ts, v.take_label).x > bw - 22) ts -= 0.5f;
      const Hit th = button(cc, btn, tid, v.can_take ? Btn::Yellow : Btn::Nav, std::nullopt, v.take_label, ts, focus && v.can_take, v.can_take);
      if (th.clicked && v.can_take) room_row_take(cc, rm);
      if (!both) return;
    }
    char id[48];
    std::snprintf(id, sizeof id, "join_%d", idx);
    // [SEY-9] a phone that can watch: a watchable room whose match runs shows "İzle" where "Oyun sürüyor" stood (grey while its watch seats are full)
    if (watch) {
      char wid[48];
      std::snprintf(wid, sizeof wid, "watch_%d", idx);
      const bool wcan = v.can_watch;
      // [3.7 Y-MOBIL] the desktop's colours: outline beside a way in (Katıl, Yerine geç), yellow where watching is the way in
      const bool other_in = (take && v.can_take) || (!take && v.can_join);
      const Hit wh = button(cc, wbtn, wid, wcan ? (other_in ? Btn::Outline : Btn::Yellow) : Btn::Nav, std::nullopt, cc.T("İzle", "Watch"), 21,
                            focus && wcan && !other_in, wcan);
      if (wh.clicked && wcan) room_row_watch(cc, rm);
      if (single_watch || take) return;   // [3.7 Y-MOBIL] else Katıl / the blocked word over it
    }
    const bool can = v.can_join;
    float ls = blocked != nullptr ? 15.0f : 21.0f;
    while (blocked != nullptr && ls > 11.0f && p.measure(heavy_face(ls), ls, blocked).x > bw - 22) ls -= 0.5f;
    const Hit h = button(cc, btn, id, can ? Btn::Yellow : Btn::Nav, std::nullopt, blocked != nullptr ? blocked : cc.T("Katıl", "Join"), ls, focus && can,
                         can);   // [DPAD-1] D-14: a blocked row is not a pad stop
    if (h.clicked && can) room_row_join(cc, rm);
  };
  return row;
}

MRow text_row_m(const Ctx& c, const std::string& text, float W, Face f, float size, ImU32 colr, float gap_after, bool center = false) {
  MRow row;
  row.h = c.p.block_height(text, f, size, W, size * 1.32f);
  row.gap_after = gap_after;
  row.draw = [text, f, size, colr, W, center](Ctx& cc, const Rect& r) {
    if (center) cc.p.text_block(ImVec2(r.cx(), r.y0), text, f, size, colr, W, true, size * 1.32f);
    else cc.p.text_block(ImVec2(r.x0, r.y0), text, f, size, colr, W, false, size * 1.32f);
  };
  return row;
}

// the create section: the Oda Kur button, the room name, the delay ceiling ([3.6 I-EKRAN] the rows of room_list.h create_view)
std::vector<MRow> create_rows_m(const Ctx& c, bool internet, float W, const RoomListState& s) {
  std::vector<MRow> rows;
  const CreateView v = create_view(c, internet, s);
  const bool enabled = v.enabled;
  const std::string label = v.label;
  const bool default_focus = s.create_focus;
  const bool tablet = c.f.mob == Mob::TabletP;
  {
    MRow r;
    r.h = tablet ? 68.0f : 60.0f;
    r.gap_after = 10;
    r.draw = [=](Ctx& cc, const Rect& rc) {
      const Hit b = button(cc, rc, internet ? "create_inet" : "create_lan", enabled ? Btn::Yellow : Btn::Off, Icon::Plus, label, tablet ? 30.0f : 26.0f, default_focus && enabled);
      if (b.clicked && enabled) create_room(cc, internet);
    };
    rows.push_back(r);
  }
  if (s.switch_note) {   // the Switch's own line, else what this device can do
    rows.push_back(text_row_m(c, v.note_head != nullptr ? v.note_head : v.note_body, W, Face::Bold, 14.5f, col::kSoft, 4));
  } else if (!s.blocked.empty()) {
    const std::string blocked = s.blocked;
    MRow r;
    r.h = std::max(24.0f, c.p.block_height(blocked, Face::Bold, 14.5f, W - 26, 19));
    r.gap_after = 8;
    r.draw = [blocked, W](Ctx& cc, const Rect& rc) {
      paint_icon(cc.p, ImVec2(rc.x0 + 10, rc.y0 + 10), Icon::Shield, 16, col::kRedText);
      cc.p.text_block(ImVec2(rc.x0 + 26, rc.y0), blocked, Face::Bold, 14.5f, col::kRedText, W - 26, false, 19);
    };
    rows.push_back(r);
  } else if (v.name_row) {
    // the room name: a tappable line, or the field while it is edited
    MRow r;
    r.h = kMinTouch;
    r.gap_after = 6;
    r.draw = [internet](Ctx& cc, const Rect& rc) {
      const Painter& p = cc.p;
      if (state().room_name_edit) {
        const std::string auto_name = cc.in.settings.room_name_is_auto ? cc.in.settings.room_name : std::string();
        const std::string cur = cc.in.settings.room_name_is_auto ? std::string() : cc.in.settings.room_name;
        static bool focused_once = false;
        const FieldResult fr = text_field(cc, rc, "room_name", cur, auto_name.empty() ? cc.T("Oda adı", "Room name") : auto_name, 16, 32, true, !focused_once);
        focused_once = true;
        if (fr.submitted || fr.deactivated) {
          cc.emit(UiActionKind::SetRoomName, 0, -1, fr.text);
          state().room_name_edit = false;
          focused_once = false;
        }
        return;
      }
      const Hit h = hit(cc, rc, internet ? "room_name_inet" : "room_name_lan");
      p.rect_filled(rc, 14, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
      p.rect_stroke(rc, 14, 2, col::kPanelBorder);
      const std::string pre = std::string(cc.T("Oda adı:", "Room name:")) + " ";
      const Rect pr = p.text(ImVec2(rc.x0 + 16, rc.cy()), Align::LeftCenter, Face::Bold, 15, col::kMuted, pre);
      const std::string nm = p.fit(cc.in.settings.room_name.empty() ? std::string(cc.T("Otomatik", "Automatic")) : cc.in.settings.room_name,
                                   Face::Black, 15, rc.x1 - pr.x1 - 52);
      p.text(ImVec2(pr.x1, rc.cy()), Align::LeftCenter, Face::Black, 15, col::kText, nm);
      paint_icon(p, ImVec2(rc.x1 - 26, rc.cy()), Icon::Pencil, 16, col::kMuted);
      if (h.focused) focus_ring(cc, rc, 14);
      if (h.clicked) state().room_name_edit = true;
    };
    rows.push_back(r);
  }
  if (v.priv_row) {   // [3.5 SEC-8] the "Özel oda" toggle
    MRow r;
    r.h = kMinTouch;
    r.gap_after = 6;
    const bool on = v.priv_on;
    r.draw = [internet, on](Ctx& cc, const Rect& rc) { private_toggle(cc, rc, internet, on); };
    rows.push_back(r);
    if (v.priv_note != nullptr) rows.push_back(text_row_m(c, v.priv_note, W, Face::Bold, 13.5f, col::kSoft, 6));
  }
  if (v.lcap_row) {
    MRow r;
    r.h = kMinTouch;
    r.gap_after = 6;
    const int l = c.in.settings.room_lcap_l;
    r.draw = [internet, l](Ctx& cc, const Rect& rc) {
      const Painter& p = cc.p;
      const float sw = 48 * 2 + 64;
      p.text(ImVec2(rc.x0 + 4, rc.cy()), Align::LeftCenter, Face::Bold, 14, col::kMuted, p.fit(cc.T("Gecikme tavanı", "Delay ceiling"), Face::Bold, 14, rc.w() - sw - 8));
      lcap_stepper(cc, Rect::xywh(rc.x1 - sw, rc.y0, sw, kMinTouch), internet ? "inet" : "lan", l, kUiLcapMin, kUiLcapMax, true, 0);
    };
    rows.push_back(r);
    if (!v.lcap_advice.empty()) rows.push_back(text_row_m(c, v.lcap_advice, W, Face::Bold, 13.5f, col::kSoft, 6));
    // [3.6 C-PAY-ODA] the room's "Yetişme payı" for the next room: the label, then the five cells
    rows.push_back(text_row_m(c, room_cush_label(c), W, Face::Bold, 14, col::kMuted, 4));
    MRow cr;
    cr.h = kMinTouch + 10;   // the cells inside the frame keep 48 dp
    cr.gap_after = 6;
    const int cush = c.in.settings.room_cush;
    cr.draw = [internet, cush](Ctx& cc, const Rect& rc) { room_cush_cells(cc, rc, internet ? "inet" : "lan", cush, 0); };
    rows.push_back(cr);
    MRow tr;   // [3.6 TURBO-BOMBA] the room's "Turbo bomba" switch for the next room
    tr.h = kMinTouch;
    tr.gap_after = 6;
    const bool turbo = c.in.settings.room_turbo != 0;
    tr.draw = [internet, turbo](Ctx& cc, const Rect& rc) { turbo_toggle(cc, rc, internet ? "inet" : "lan", turbo, 0); };
    rows.push_back(tr);
  }
  if (v.win_note != nullptr) rows.push_back(text_row_m(c, v.win_note, W, Face::Bold, 14, col::kSoft, 6));
  return rows;
}

MRow tips_card_m(const Ctx& c, const std::vector<std::pair<Icon, std::string>>& tips, float W) {
  const Painter& p = c.p;
  const float tsz = 14.5f;
  float h = 22 + 24 + 8;
  std::vector<float> hs;
  for (const auto& t : tips) {
    const float th = std::max(22.0f, p.block_height(t.second, Face::Bold, tsz, W - 28 - 40, 19));
    hs.push_back(th);
    h += th + 8;
  }
  h += 10;
  MRow row;
  row.h = h;
  row.gap_after = 10;
  const std::string head = list_tips_title(c);
  row.draw = [tips, hs, head, W, tsz](Ctx& cc, const Rect& r) {
    const Painter& p = cc.p;
    p.rect_filled(r, 16, col::kRow);
    p.rect_stroke(r, 16, 2, col::kPanelBorder);
    p.text(ImVec2(r.x0 + 16, r.y0 + 26), Align::LeftCenter, Face::Black, 17, col::kText, p.fit(head, Face::Black, 17, r.w() - 32));
    float y = r.y0 + 54;
    for (size_t k = 0; k < tips.size(); ++k) {
      paint_icon(p, ImVec2(r.x0 + 26, y + 10), tips[k].first, 17, rgb(160, 180, 255));
      p.text_block(ImVec2(r.x0 + 48, y), tips[k].second, Face::Bold, tsz, col::kSoft, W - 28 - 40, false, 19);
      y += hs[k] + 8;
    }
  };
  return row;
}

// the İnternet first-run / edit address form as rows
std::vector<MRow> address_rows_m(const Ctx& c, float W, bool cancel) {
  std::vector<MRow> rows;
  const UiInternet& net = c.in.internet;
  const bool typing_low = c.in.window.kb_inset_px > 1.0f && c.in.window.fb_w > c.in.window.fb_h;   // [3.7 Q-IOS3] landscape with the soft keyboard: the picture and the title make room for «Kaydet»
  if (!typing_low) {
    MRow r;
    r.h = 84;
    r.gap_after = 6;
    r.draw = [](Ctx& cc, const Rect& rc) {
      const ImVec2 lc(rc.cx(), rc.cy());
      cc.p.circle_filled(lc, 36, rgb(38, 30, 92));
      cc.p.circle_stroke(lc, 36, 3, col::kFocusPurple);
      paint_icon(cc.p, lc, Icon::Lock, 30, rgb(212, 190, 255));
    };
    rows.push_back(r);
  }
  if (!typing_low) {
    MRow r;
    r.h = 36;
    r.gap_after = 4;
    const std::string t = c.T("Sunucu adresini gir", "Enter the server address");
    r.draw = [t](Ctx& cc, const Rect& rc) { cc.p.text(rc.center(), Align::CenterCenter, Face::Display, 24, col::kText, cc.p.fit(t, Face::Display, 24, rc.w())); };
    rows.push_back(r);
  }
  rows.push_back(text_row_m(c, c.T("Adresi sunucuyu açan arkadaşından al. Bir kez yaz, Kaydet'e bas; sonra hep o kullanılır. Sunucu değişirse yenisini Ayarlar > Gelişmiş'e yazarsın.",
                                   "Get the address from the friend who runs the server. Type it once and press Save; it is used from then on. If the server changes, type the new one under Settings > Advanced."),
                            W, Face::Bold, 15, col::kSoft, 14, true));
  auto cur_text = std::make_shared<std::string>(c.in.settings.server_address);
  {
    MRow r;
    r.h = 56;
    r.gap_after = 10;
    r.draw = [cur_text](Ctx& cc, const Rect& rc) {
      const FieldResult fr = text_field(cc, rc, "server", cc.in.settings.server_address, cc.T("Arkadaşından aldığın adres", "The address from your friend"), 17, 0, true);
      if (state().field_now.on && state().field_now.pt_y0 == rc.y0) state().field_now.below_pt = 10 + 56;   // [3.7 Q-IOS3] «Kaydet» stays over the keyboard
      *cur_text = fr.text;
      if (fr.submitted) {
        cc.emit(UiActionKind::SaveServerAddress, 0, -1, fr.text);
        if (!fr.text.empty()) state().inet_edit = false;
      }
    };
    rows.push_back(r);
  }
  {
    MRow r;
    r.h = 56;
    r.gap_after = 12;
    r.draw = [cur_text](Ctx& cc, const Rect& rc) {
      if (button(cc, rc, "inet_save_btn", Btn::Yellow, std::nullopt, cc.T("Kaydet", "Save"), 22, true).clicked) {
        const std::string cur = *cur_text;
        cc.emit(UiActionKind::SaveServerAddress, 0, -1, cur);
        if (!cur.empty()) state().inet_edit = false;
      }
    };
    rows.push_back(r);
  }
  if (net.address_rejected) {
    rows.push_back(text_row_m(c, c.T("Bu adres geçersiz. Örnekler: 203.0.113.7, 203.0.113.7:26700, oyun.ornek.net",
                                     "This address is not valid. Examples: 203.0.113.7, 203.0.113.7:26700, game.example.net"), W, Face::Bold, 14.5f, col::kRedText, 10, true));
  } else {
    MRow r;
    r.h = kMinTouch;
    r.gap_after = 6;
    r.draw = [](Ctx& cc, const Rect& rc) {
      const char* link = cc.T("Aynı evdeyseniz LAN'da Oyna", "Same home? Play on LAN");
      const Hit h = hit(cc, rc, "to_lan_link");
      cc.p.text(rc.center(), Align::CenterCenter, Face::Black, 16, h.hovered ? col::kAccentHover : col::kAccent, link);
      if (h.focused) focus_ring(cc, rc, 8);
      if (h.clicked) cc.emit(nav_action(AppState::Lan));
    };
    rows.push_back(r);
  }
  if (cancel) {
    MRow r;
    r.h = kMinTouch;
    r.gap_after = 6;
    r.draw = [](Ctx& cc, const Rect& rc) {
      if (button(cc, Rect::xywh(rc.cx() - 80, rc.y0, 160, kMinTouch), "inet_cancel", Btn::Nav, std::nullopt, cc.T("Vazgeç", "Cancel"), 16).clicked) {
        set_field_text("server", cc.in.settings.server_address);
        state().inet_edit = false;
      }
    };
    rows.push_back(r);
  }
  return rows;
}

}  // namespace

void draw_lan_internet_mobile(Ctx& c, bool internet) {
  const Painter& p = c.p;
  const UiInternet& net = c.in.internet;
  Title t;
  t.back = c.T("Ana menü", "Main menu");
  if (internet) {
    t.title = c.T("İnternetten Oyna", "Play Online");
    t.sub = c.T("Farklı evlerdeki arkadaşlarla. Ağ ayarı gerekmez.", "With friends in other homes. No network settings needed.");
    t.tag = std::make_pair(Icon::Globe, std::string(c.T("İnternet", "Internet")));
  } else {
    t.title = c.T("LAN'da Oyna", "Play on LAN");
    t.sub = c.T("Aynı Wi-Fi'daki odalar kendiliğinden görünür.", "Rooms on the same Wi-Fi show up by themselves.");
    t.tag = std::make_pair(Icon::Wifi, std::string("Wi-Fi"));
  }
  const MobileChrome ch = mobile_chrome(c, t);
  if (ch.back) c.emit(UiActionKind::Back);
  const bool land = c.f.mob == Mob::PhoneL;
  Rect body = ch.body;
  // the sub line under the header (portrait: full width; landscape: the left column)
  const float left_w = land ? std::min(300.0f, body.w() * 0.38f) : body.w();
  const float sub_h = p.block_height(t.sub, Face::Bold, 14.5f, left_w, 19);
  p.text_block(ImVec2(body.x0 + 2, body.y0), t.sub, Face::Bold, 14.5f, col::kSoft, left_w - 4, false, 19);
  const float rows_top = body.y0 + sub_h + 8;
  const float W = (land ? left_w : body.w()) - 12;
  // [3.6 I-EKRAN] the state of the list and the create section: room_list.h, shared with the desktop boards
  const RoomListState ls = room_list_state(c, internet);
  const bool address_form = ls.address_form, connecting = ls.connecting, unreachable = ls.unreachable;
  const bool no_link = ls.no_link, local_problem = ls.local_problem, local_blocked = ls.local_blocked;
  const bool join_busy = ls.join_busy, bios_lock = ls.bios_lock;
  const std::vector<UiRoomRow>* rooms = &ls.rooms;
  std::vector<MRow> left = create_rows_m(c, internet, W, ls);
  std::vector<MRow> right;
  // the problem card (above the list): its own height
  if (c.in.problem && !(no_link && local_problem)) {
    MRow r;
    r.h = problem_card_height(c, W, *c.in.problem);
    r.gap_after = 12;
    r.draw = [W](Ctx& cc, const Rect& rc) { problem_card(cc, ImVec2(rc.x0, rc.y0), W, *cc.in.problem, true); };
    right.push_back(r);
  }
  if (c.in.party_room.active) {
    MRow r;
    r.h = 60;
    r.gap_after = 12;
    r.draw = [W](Ctx& cc, const Rect& rc) { party_room_banner(cc, ImVec2(rc.x0, rc.y0), W); };
    right.push_back(r);
  }
  if (address_form) {
    for (MRow& r : address_rows_m(c, W, net.has_address)) right.push_back(std::move(r));
    if (internet && c.in.servers.available) {   // [3.7 X-MASTER] or pick one from a server list (one row of 48)
      MRow sv;
      sv.h = kMinTouch;
      sv.gap_after = 10;
      sv.draw = [](Ctx& cc, const Rect& rc) {
        if (button(cc, rc, "servers_open", Btn::Nav, Icon::Globe, cc.T("Sunucu listesinden seç", "Pick from a server list"), 17).clicked)
          cc.emit(nav_action(AppState::Servers));
      };
      right.push_back(sv);
    }
  } else {
    // list header: title, count, status
    MRow hd;
    hd.h = 44;
    hd.gap_after = 4;
    const std::string title = list_title(c, internet);
    const size_t count = ls.count;
    const char* status = ls.status;
    hd.draw = [title, count, status](Ctx& cc, const Rect& rc) {
      const Painter& pp = cc.p;
      const Rect tr = pp.text(ImVec2(rc.x0 + 2, rc.cy()), Align::LeftCenter, Face::Display, 24, col::kText, title);
      if (count > 0) pp.text(ImVec2(tr.x1 + 10, rc.cy()), Align::LeftCenter, Face::Display, 24, col::kSoft, std::to_string(count));
      if (status != nullptr) {
        const float gw = pp.measure(Face::Bold, 14.5f, status).x;
        pp.text(ImVec2(rc.x1 - gw, rc.cy()), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, status);
        paint_spinner(pp, ImVec2(rc.x1 - gw - 14, rc.cy()), 7, cc.time(), col::kAccent);
      }
    };
    right.push_back(hd);
    if (internet && c.in.stats.available) {   // [3.7 W-LIDER] "Liderlik" under the list title (one row of 48)
      MRow lb;
      lb.h = 48;
      lb.gap_after = 10;
      lb.draw = [](Ctx& cc, const Rect& rc) { leaders_button(cc, rc, false); };
      right.push_back(lb);
    }
    if (internet && c.in.servers.available) {   // [3.7 X-MASTER] "Sunucular" (one row of 48)
      MRow sv;
      sv.h = kMinTouch;
      sv.gap_after = 10;
      sv.draw = [](Ctx& cc, const Rect& rc) { servers_button(cc, rc, false); };
      right.push_back(sv);
    }
    if (local_blocked) {
      right.push_back(text_row_m(c, c.T("İzin verince odalar burada görünecek.", "Rooms will show up here once access is allowed."), W, Face::Black, 15.5f, col::kSoft, 8, true));
    } else if (unreachable) {
      const int pw = internet ? net.password : 0;   // [3.7 X-MASTER] the server answered: it has a password
      const std::string msg = pw == 3   ? c.T("Çok fazla yanlış şifre denendi. Biraz bekle, sonra şifreyi yeniden gir.", "Too many wrong passwords. Wait a little, then enter the password again.")
                              : pw != 0 ? c.T("Bu sunucuya girmek için şifre gerekiyor. Şifreyi sunucuyu açan arkadaşından al.", "This server needs a password. Get it from the friend who runs the server.")
                                        : c.T("Sunucu değişmiş olabilir. İnternet bağlantını kontrol et ya da arkadaşından yeni adresi iste.",
                                              "The server may have changed. Check your internet connection or ask your friend for the new address.");
      MRow r;
      const float mh = p.block_height(msg, Face::Bold, 15, W - 32, 20);
      const std::string ttl = pw == 2   ? c.T("Şifre yanlış", "Wrong password")
                              : pw == 3 ? c.T("Çok fazla yanlış şifre", "Too many wrong passwords")
                              : pw != 0 ? c.T("Bu sunucu şifreli", "This server has a password")
                                        : c.T("İnternet sunucusuna şu an ulaşılamıyor", "The internet server cannot be reached right now");
      const float th = p.block_height(ttl, Face::Display, 20, W - 32);
      r.h = 14 + th + 10 + mh + 14 + kMinTouch + 12 + kMinTouch + 16;
      r.gap_after = 10;
      if (pw != 0) {   // "Şifreyi gir" over "Adresi değiştir" (LAN'da Oyna stays on the Ana menü)
        r.draw = [msg, mh, W, ttl, th](Ctx& cc, const Rect& rc) {
          const Painter& pp = cc.p;
          pp.rect_filled(rc, 18, col::kErrorBg);
          pp.rect_stroke(rc, 18, 2, col::kErrorBorder);
          pp.text_block(ImVec2(rc.x0 + 16, rc.y0 + 14), ttl, Face::Display, 20, col::kText, W - 32);
          const float ty = rc.y0 + 14 + th + 10;
          pp.text_block(ImVec2(rc.x0 + 16, ty), msg, Face::Bold, 15, col::kText, W - 32, false, 20);
          const float by = ty + mh + 14;
          if (button(cc, Rect::xywh(rc.x0 + 16, by, rc.w() - 32, kMinTouch), "inet_password", Btn::Yellow, Icon::Lock, cc.T("Şifreyi gir", "Enter password"), 18, true).clicked) {
            cc.emit(UiActionKind::ServerPasswordOpen, 0, -1, std::string());
            cc.emit(nav_action(AppState::Servers));
          }
          if (button(cc, Rect::xywh(rc.x0 + 16, by + kMinTouch + 12, rc.w() - 32, kMinTouch), "inet_change", Btn::Nav, std::nullopt, cc.T("Adresi değiştir", "Change address"), 18).clicked) {
            set_field_text("server", cc.in.settings.server_address);
            state().inet_edit = true;
          }
        };
      } else
      r.draw = [msg, mh, W, ttl, th](Ctx& cc, const Rect& rc) {
        const Painter& pp = cc.p;
        pp.rect_filled(rc, 18, col::kErrorBg);
        pp.rect_stroke(rc, 18, 2, col::kErrorBorder);
        pp.text_block(ImVec2(rc.x0 + 16, rc.y0 + 14), ttl, Face::Display, 20, col::kText, W - 32);
        const float ty = rc.y0 + 14 + th + 10;
        pp.text_block(ImVec2(rc.x0 + 16, ty), msg, Face::Bold, 15, col::kText, W - 32, false, 20);
        const float by = ty + mh + 14;
        if (button(cc, Rect::xywh(rc.x0 + 16, by, rc.w() - 32, kMinTouch), "inet_change", Btn::Yellow, std::nullopt, cc.T("Adresi değiştir", "Change address"), 18, true).clicked) {
          set_field_text("server", cc.in.settings.server_address);
          state().inet_edit = true;
        }
        if (button(cc, Rect::xywh(rc.x0 + 16, by + kMinTouch + 12, rc.w() - 32, kMinTouch), "inet_to_lan", Btn::Nav, Icon::Wifi, cc.T("LAN'da Oyna", "Play on LAN"), 18).clicked)
          cc.emit(nav_action(AppState::Lan));
      };
      right.push_back(r);
    } else if (connecting) {
      MRow r;
      r.h = 120;
      r.draw = [](Ctx& cc, const Rect& rc) {
        paint_spinner(cc.p, ImVec2(rc.cx(), rc.y0 + 40), 18, cc.time(), col::kAccent);
        cc.p.text(ImVec2(rc.cx(), rc.y0 + 84), Align::CenterCenter, Face::Black, 18, col::kSoft, cc.T("Bağlanılıyor…", "Connecting…"));
      };
      right.push_back(r);
    } else if (!rooms->empty()) {
      for (size_t i = 0; i < rooms->size(); ++i) right.push_back(room_row_m(c, (*rooms)[i], int(i), join_busy || bios_lock, true, internet));
    } else {
      const ListEmpty e = list_empty(c, ls, internet ? 0.0 : lan_seconds_in_screen(c));   // [3.6 I-EKRAN] room_list.h
      if (e.kind != ListEmpty::Kind::None) {
        const std::string h1 = e.title, h2 = e.body;
        const bool nl = e.kind == ListEmpty::Kind::NoLink;
        MRow r;
        const float h2h = p.block_height(h2, Face::Bold, 14.5f, W - 20, 19);
        r.h = 70 + 28 + 6 + h2h + 6;
        r.gap_after = 10;
        r.draw = [h1, h2, internet, nl, W](Ctx& cc, const Rect& rc) {
          const ImVec2 cc0(rc.cx(), rc.y0 + 34);
          cc.p.circle_filled(cc0, 30, col::kRow);
          cc.p.dashed_rrect(Rect::center_size(cc0, 60, 60), 30, col::kDash, 2);
          if (nl) paint_icon(cc.p, cc0, Icon::WifiOff, 26, col::kFaint);
          else paint_icon(cc.p, cc0, internet ? Icon::Globe : Icon::Wifi, 26, internet ? rgb(181, 123, 255) : col::kHoverBlue);
          cc.p.text(ImVec2(rc.cx(), rc.y0 + 82), Align::CenterCenter, Face::Display, 21, col::kText, cc.p.fit(h1, Face::Display, 21, rc.w()));
          cc.p.text_block(ImVec2(rc.cx(), rc.y0 + 100), h2, Face::Bold, 14.5f, col::kMuted, W - 20, true, 19);
        };
        right.push_back(r);
        if (!e.tips.empty()) right.push_back(tips_card_m(c, e.tips, W));
      }
    }
  }
  if (!land) {
    std::vector<MRow> all = left;
    for (MRow& r : right) all.push_back(std::move(r));
    mobile_rows(c, Rect{body.x0, rows_top, body.x1, body.y1}, internet ? "m_inet" : "m_lan", all);
  } else {
    const float lx1 = body.x0 + left_w;
    mobile_rows(c, Rect{body.x0, rows_top, lx1, body.y1}, internet ? "m_inet_l" : "m_lan_l", left);
    mobile_rows(c, Rect{lx1 + 16, body.y0, body.x1, body.y1}, internet ? "m_inet_r" : "m_lan_r", right);
  }
}

}  // namespace blt2::ui::screens
