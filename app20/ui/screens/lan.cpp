// app20/ui/screens/lan.cpp -- LAN'da Oyna + the empty state after 10 s (canvas LAN.dc.html, LANBos.dc.html;
// screens.rs s_lan). On the Switch "Oda kur" is greyed out with a short note (PLAN 8.1 ruling 37). Owner: track B.
// [v3.1 LDN-7] platform.can_wireless (the Switch, host/switch/ldn/ldn_ui.h): the "Wi-Fi | Lokal oyun (yalnız Switch)" selector
// above the create panel; on Lokal oyun (code name Kablosuz) the list holds the LDN rooms (badge + signal bars), "Lokal Oyun
// Odası Kur" and the note that only nearby Switches connect. Without the flag (the desktops) nothing here changes.
// [v3.1 LDN-7T] the shown texts are the owner's final ones (PLAN 8.1 ruling 139, docs/v31/w1_LDN7T.md).
#include <cstdio>

#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/room_list.h"   // [3.6 I-EKRAN]
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

// [v3.1 LDN-7] the selector at (x, y), `w` wide; returns the height it takes with the gap below (and the note on Kablosuz).
// Emits Navigate(Lan, index 0 = Wi-Fi, 1 = Kablosuz), which the Switch host takes.
float mode_selector(Ctx& c, float x, float y, float w, const UiLan& lan) {
  const Painter& p = c.p;
  const float h = 62;
  const Rect r = Rect::xywh(x, y, w, h);
  p.rect_filled(r, 16, col::kField);
  p.rect_stroke(r, 16, 2, col::kPanelBorder);
  const Rect inner = r.shrink(5);
  const float cw = inner.w() / 2;
  const bool enabled = !lan.create_busy && !lan.join_busy;   // the host ignores it while a room is being made or joined
  struct Seg {
    const char* id;
    const char* label;
    const char* sub;
    bool wireless;
  };
  const Seg segs[2] = {{"lan_wifi", c.T("Wi-Fi", "Wi-Fi"), c.T("Tüm platformlar", "All platforms"), false},
                       {"lan_wireless", c.T("Lokal oyun", "Local play"), c.T("(yalnız Switch)", "(Switch only)"), true}};
  for (int i = 0; i < 2; ++i) {
    const Rect cell = Rect::xywh(inner.x0 + cw * float(i), inner.y0, cw, inner.h());
    const Hit hh = hit(c, cell, segs[i].id, enabled);
    const bool sel = lan.wireless == segs[i].wireless;
    if (sel) p.rect_filled(cell, 12, enabled ? col::kAccent : fade(col::kAccent, 0.55f));
    else if (hh.hovered) p.rect_filled(cell, 12, col::kRowHover);
    const ImU32 fg = sel ? col::kOnAccent : (enabled ? col::kText : col::kMuted);
    const ImU32 sub = sel ? with_alpha(col::kOnAccent, 0.75f) : col::kSoft;
    const ImVec2 ic(cell.x0 + 22, cell.cy());
    if (segs[i].wireless) paint_signal_bars(p, ic, 3, 20, fg, fg);
    else paint_icon(p, ic, Icon::Wifi, 22, fg);
    const float tx = cell.x0 + 42, tw = cell.w() - 48;
    p.text(ImVec2(tx, cell.cy() - 9), Align::LeftCenter, Face::Black, 17, fg, p.fit(segs[i].label, Face::Black, 17, tw));
    p.text(ImVec2(tx, cell.cy() + 12), Align::LeftCenter, Face::Bold, 12.5f, sub, p.fit(segs[i].sub, Face::Bold, 12.5f, tw));
    if (hh.focused) focus_ring(c, cell, 12);
    if (hh.clicked && !sel) c.emit(UiActionKind::Navigate, static_cast<int>(AppState::Lan), segs[i].wireless ? 1 : 0);
  }
  float used = h + 12;
  if (lan.wireless) {   // the note in a small box (it sits on the background picture)
    const char* note = c.T("Yalnızca yakınınızdaki Switch konsollarına bağlanır.",
                           "Connects only to nearby Switch consoles.");
    const float th = p.block_height(note, Face::Bold, 14.5f, w - 50);
    const Rect nb = Rect::xywh(x, y + used, w, th + 16);
    p.rect_filled(nb, 12, col::kPanel);
    p.rect_stroke(nb, 12, 2, col::kPanelBorder);
    paint_icon(p, ImVec2(nb.x0 + 20, nb.y0 + 18), Icon::Info, 16, col::kSoft);
    p.text_block(ImVec2(nb.x0 + 36, nb.y0 + 8), note, Face::Bold, 14.5f, col::kText, w - 50);
    used += nb.h() + 12;
  }
  return used;
}

}  // namespace

void draw_lan(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_lan_internet_mobile(c, false);
    return;
  }
  const Painter& p = c.p;
  const UiLan& lan = c.in.lan;
  Title t;
  t.back = c.T("Ana menü", "Main menu");
  t.icon = TitleIcon{Icon::Wifi, rgb(79, 163, 255), rgb(39, 71, 216)};
  t.title = c.T("LAN'da Oyna", "Play on LAN");
  t.sub = c.in.platform.can_wireless && lan.wireless   // [v3.1 LDN-7]
              ? c.T("Yakındaki Switch'lerin lokal oyun odaları kendiliğinden görünür.", "Local play rooms of nearby Switches show up by themselves.")
              : c.T("Aynı Wi-Fi'daki odalar kendiliğinden görünür.", "Rooms on the same Wi-Fi show up by themselves.");
  const Chrome ch = chrome(c, t, true, true);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float lw = c.f.narrow ? 300.0f : 360.0f;
  const Rect right{body.x0 + lw + 20, body.y0, body.x1, body.y1 - 8};
  panel(c, right);
  const Rect inner = right.shrink2(20, 18);
  const RoomListState s = room_list_state(c, false);   // [3.6 I-EKRAN] the content (room_list.h); this board only places it
  const char* title = list_title(c, false);
  const Rect tr = p.text(ImVec2(inner.x0, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kText, title);
  if (s.count > 0) p.text(ImVec2(tr.x1 + 10, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kSoft, std::to_string(s.count));
  const char* status = s.status;
  const float list_top = inner.y0 + 54;
  const float nh = inline_problem(c, ImVec2(inner.x0, list_top), inner.w());
  if (status != nullptr && nh == 0) {
    const float gw = p.measure(Face::Bold, 15, status).x;
    const float gx = inner.x1 - gw;
    p.text(ImVec2(gx, inner.y0 + 20), Align::LeftCenter, Face::Bold, 15, col::kSoft, status);
    paint_spinner(p, ImVec2(gx - 16, inner.y0 + 20), 7, c.time(), col::kAccent);
  }
  const bool wireless = s.wireless;
  Rect left = body;
  if (c.in.platform.can_wireless) left.y0 += mode_selector(c, body.x0, body.y0, lw, lan);   // [v3.1 LDN-7]
  create_panel(c, left, false, s);
  float y = list_top + (nh > 0 ? nh + 16 : 0.0f);
  y += party_room_banner(c, ImVec2(inner.x0, y), inner.w());   // [v22-party]
  if (s.local_blocked) {
    const Rect box = Rect::xywh(inner.x0, y, inner.w(), 62);
    p.dashed_rrect(box, 16, col::kDash, 2);
    const char* msg = c.T("İzin verince odalar burada görünecek.", "Rooms will show up here once access is allowed.");
    const float gw = p.measure(Face::Black, 16, msg).x;
    const float cx = box.cx() - (gw + 30) / 2;
    paint_icon(p, ImVec2(cx + 10, box.cy()), Icon::WifiOff, 22, col::kFaint);
    p.text(ImVec2(cx + 30, box.cy()), Align::LeftCenter, Face::Black, 16, col::kSoft, msg);
    return;
  }
  if (!s.rooms.empty()) {
    room_rows(c, Rect{inner.x0, y, inner.x1, inner.y1}, s.rooms, s.join_busy || s.bios_lock, "lan_rows", true);
    return;
  }
  // the empty state (after 10 s; room_list.cpp list_empty)
  const ListEmpty e = list_empty(c, s, lan_seconds_in_screen(c));
  if (e.kind == ListEmpty::Kind::NoLink) {   // [3.7 X-ODA H-173] a tablet held sideways draws this board: "Wi-Fi bağlı değil" here too
    const ImVec2 nc(inner.cx(), (y + inner.y1) / 2 - 60);
    p.circle_filled(nc, 44, col::kRow);
    p.dashed_rrect(Rect::center_size(nc, 88, 88), 44, col::kDash, 2);
    paint_icon(p, nc, Icon::WifiOff, 36, col::kFaint);
    p.text(ImVec2(nc.x, nc.y + 72), Align::CenterCenter, Face::Display, 26, col::kText, p.fit(e.title, Face::Display, 26, inner.w()));
    p.text_block(ImVec2(nc.x, nc.y + 92), e.body, Face::Bold, 16, col::kMuted, std::min(420.0f, inner.w() - 40), true);
    return;
  }
  if (e.kind != ListEmpty::Kind::Lan) return;
  const auto& tips = e.tips;
  const float tip_h = 58 + float(tips.size()) * 34;
  const Rect tip = Rect::xywh(inner.x0, inner.y1 - tip_h, inner.w(), tip_h);
  const float mid = (y + tip.y0) / 2 - 20;
  const ImVec2 cc(inner.cx(), mid - 40);
  p.circle_filled(cc, 44, col::kRow);
  p.dashed_rrect(Rect::center_size(cc, 88, 88), 44, col::kDash, 2);
  if (wireless) paint_signal_bars(p, cc, 3, 34, col::kHoverBlue, col::kHoverBlue);   // [v3.1 LDN-7]
  else paint_icon(p, cc, Icon::Wifi, 36, col::kHoverBlue);
  p.text(ImVec2(cc.x, cc.y + 72), Align::CenterCenter, Face::Display, 26, col::kText, e.title);
  p.text_block(ImVec2(cc.x, cc.y + 92), e.body, Face::Bold, 16, col::kMuted, std::min(420.0f, inner.w() - 40), true);
  p.rect_filled(tip, 16, col::kRow);
  p.rect_stroke(tip, 16, 2, col::kPanelBorder);
  p.text(ImVec2(tip.x0 + 20, tip.y0 + 30), Align::LeftCenter, Face::Black, 18, col::kText, list_tips_title(c));
  for (size_t k = 0; k < tips.size(); ++k) {
    const float ly = tip.y0 + 64 + float(k) * 34;
    paint_icon(p, ImVec2(tip.x0 + 30, ly), tips[k].first, 18, rgb(160, 180, 255));
    p.text(ImVec2(tip.x0 + 54, ly), Align::LeftCenter, Face::Bold, 15.5f, col::kSoft, p.fit(tips[k].second, Face::Bold, 15.5f, tip.w() - 74));
  }
}

}  // namespace blt2::ui::screens
