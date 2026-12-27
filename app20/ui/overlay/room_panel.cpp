// app20/ui/overlay/room_panel.cpp -- the right panel (SPEC 4): room name, LAN/İnternet, "N/8 kişi + M bot", the input
// delay "Gecikme 50 ms (otomatik)" from the session's L, the room chat read-only (typing would steal game keys), and the
// "Tab: menü" hint (a click opens the menu too). Party: "Kontrolcü eklemek için bir tuşa bas". Owner: track B.
#include <cmath>
#include <cstdio>

#include "ui/overlay/overlay.h"
#include "ui/pad_hint.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

// "Tab: menü" on a keyboard, "− basılı tut: menü" on a pad / the Switch; returns the pill rect
std::string menu_hint_text(const Ctx& c, float max_w) {
  // the PS4's touch-pad click, a PlayStation pad's SHARE / CREATE / SELECT, [3.7 Q-KOL] an Xbox pad's VIEW / BACK, else "−" (pad_hint.h)
  if (pad_hints(c.in)) {
    const std::string hold = hold_select(c.in, c.lang), full = hold + c.T(": menü", ": menu");
    // [3.7 T-CILASON 3] an unknown pad's «Menü tuşunu basılı tut» already says menu: where the panel is too narrow for the rest, it goes without it
    return select_name(c.in, c.lang).size() > 8 && hint_width(c.p, Face::Black, 15, full, 4000.0f) + 30 > max_w ? hold : full;
  }
  if (touch_hints(c.in)) return c.T("Menü", "Menu");   // [3.7 Q-IOS3]
  return c.T("Tab: menü", "Tab: menu");
}

// [KUCUK-2] the "Patlatma skorları" pill goes above the menu pill when it does not fit whole beside it (its name is long): the chat leaves it room
bool matris_chip_above(Ctx& c, float max_w) {
  const float mw = matris_chip_width(c);
  return mw > 0.0f && std::min(max_w, hint_width(c.p, Face::Black, 15, menu_hint_text(c, max_w), max_w) + 30) + 8 + mw > max_w;
}

Rect menu_hint(Ctx& c, ImVec2 bottom_left, float max_w) {
  const Painter& p = c.p;
  const std::string hint = menu_hint_text(c, max_w);
  const float w = std::min(max_w, hint_width(p, Face::Black, 15, hint, max_w) + 30);
  const Rect r = Rect::xywh(bottom_left.x, bottom_left.y - 34, w, 34);
  const Hit h = hit(c, r, "menu_hint");
  p.rect_filled(r, 17, h.hovered ? col::kRowHover : rgba(11, 16, 48, 178));
  p.rect_stroke(r, 17, 1.5f, col::kPanelBorder);
  paint_hint(p, ImVec2(r.x0 + 15, r.cy()), Face::Black, 15, col::kText, hint, w - 30);   // [3.5 PS4-12] shapes for the PS4's buttons
  if (h.clicked) c.emit(UiActionKind::MenuOpen);
  if (is_ps4(c.in.platform)) {   // [3.5 PS4-12] the touch hint: the lower screen is touched with the right stick + R2 (PS4-9)
    const char* th = c.T("Alt ekran: sağ çubuk + {R2}", "Lower screen: right stick + {R2}");
    const float tw = hint_width(p, Face::Bold, 13, th, max_w) + 24;
    const float mw = matris_chip_width(c);
    if (w + 8 + tw + (mw > 0.0f ? 8 + mw : 0.0f) <= max_w) {
      const Rect tr = Rect::xywh(r.x1 + 8, r.y0, tw, r.h());
      p.rect_filled(tr, 17, rgba(11, 16, 48, 178));
      p.rect_stroke(tr, 17, 1.5f, col::kPanelBorder);
      paint_hint(p, ImVec2(tr.x0 + 12, tr.cy()), Face::Bold, 13, col::kSoft, th, tw - 24);
      const Rect rest{tr.x1 + 8, r.y0, bottom_left.x + max_w, r.y1};
      draw_matris_chip(c, rest, true);
      return r;
    }
  }
  // [3.5 OLUM-MATRIS] "Kim kimi?" beside it while offered (dead / between rounds); above it when the row has no room
  if (!draw_matris_chip(c, Rect{r.x1 + 8, r.y0, bottom_left.x + max_w, r.y1}, true).w())
    draw_matris_chip(c, Rect{bottom_left.x, r.y0 - 42, bottom_left.x + max_w, r.y0 - 8});
  return r;
}

std::string delay_text(const Ctx& c, int L) {
  char b[96];
  const int ms = int(std::lround(double(L) * 1000.0 / 59.8261));
  std::snprintf(b, sizeof b, c.T("Gecikme %d ms (otomatik)", "Delay %d ms (automatic)"), ms);
  return b;
}

void chat_lines(Ctx& c, const Rect& area) {
  const Painter& p = c.p;
  const auto& chat = c.in.room.chat;
  const float size = 14.5f, lh = 19, gap = 6;
  // newest at the bottom; walk back from the end until the area is full
  struct L {
    const UiChatLine* l;
    std::string text;
    float h;
  };
  std::vector<L> shown;
  float total = 0;
  for (size_t i = chat.size(); i-- > 0;) {
    const UiChatLine& cl = chat[i];
    std::string t = c.T(cl.text);
    const float h = cl.system ? p.block_height(t, Face::Bold, size - 1, area.w(), lh)
                              : chat_line(p, ImVec2(0, 0), cl.author + ":", t, 0, area.w(), false, size, lh);
    if (total + h > area.h() && !shown.empty()) break;
    total += h + gap;
    shown.push_back({&cl, std::move(t), h});
  }
  float y = area.y1 - total + gap;
  for (size_t k = shown.size(); k-- > 0;) {
    const L& ln = shown[k];
    if (y < area.y0 - 1) {
      y += ln.h + gap;
      continue;
    }
    if (ln.l->system) {
      p.text_block(ImVec2(area.x0, y), ln.text, Face::Bold, size - 1, rgb(154, 166, 209), area.w(), false, lh);
    } else {
      // [v22-polish-2] G-2: the sender's name wears the same colour as the dots and tags (the team's in a team battle)
      const int cseat = c.in.match.seats.aid_for_slot(ln.l->slot);   // [v3.1 NAME-SEAT] the author's bomber colour
      chat_line(p, ImVec2(area.x0, y), ln.l->author + ":", ln.text, player_text(colour_slot(c, cseat >= 0 ? cseat : ln.l->slot)),
                area.w(), true, size, lh);
    }
    y += ln.h + gap;
  }
}

}  // namespace

Rect draw_menu_hint(Ctx& c, ImVec2 bottom_left, float max_w) { return menu_hint(c, bottom_left, max_w); }

void draw_room_panel(Ctx& c, const Layout& L) {
  const Painter& p = c.p;
  const Rect& r = L.right;
  panel(c, r);
  const UiMatch& m = c.in.match;
  const float x = r.x0 + 18, w = r.w() - 36;
  const float fps_w = c.in.settings.fps_counter_on ? 92.0f : 0.0f;  // the FPS badge sits in the panel's top-right corner
  float y = r.y0 + 26;
  if (m.spect.active) {   // [SEY-9] this device watches: the room, who plays, how many watch, the keys' rule
    const Rect nm = Rect::xywh(x, y - 13, w - fps_w, 26);
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Display, 21, col::kText,
           p.fit(m.spect.room_name.empty() ? std::string(c.T("Oda", "Room")) : m.spect.room_name, Face::Display, 21, nm.w()));
    y += 34;
    const char* tag = m.spect.replay ? c.T("Tekrar", "Replay")   // [B5-2]
                      : m.spect.catching_up ? c.T("Yetişiliyor", "Catching up") : c.T("İzliyorsun", "Watching");
    const float tw = p.measure(Face::Black, 13.5f, tag).x + 40;
    const Rect tr = Rect::xywh(x, y - 13, tw, 26);
    p.rect_filled(tr, 13, rgb(40, 84, 190));
    paint_icon(p, ImVec2(tr.x0 + 14, tr.cy()), Icon::Eye, 15, col::kText);
    p.text(ImVec2(tr.x0 + 28, tr.cy()), Align::LeftCenter, Face::Black, 13.5f, col::kText, tag);
    int humans = 0;
    for (int s : seats(c))
      if (!seat_status(c, s).cpu) ++humans;
    char cnt[64];
    std::snprintf(cnt, sizeof cnt, c.T("%d/8 kişi", "%d/8 players"), humans);
    p.text(ImVec2(tr.x1 + 10, y), Align::LeftCenter, Face::Bold, 15, col::kMuted, cnt);
    y += 30;
    if (!m.spect.replay) {   // [B5-2] a stored replay has no other spectators
      char wn[64];
      std::snprintf(wn, sizeof wn, c.T("İzleyen: %d", "Watching: %d"), std::max(1, m.spect.spectators));
      paint_icon(p, ImVec2(x + 8, y), Icon::Eye, 15, col::kMuted);
      p.text(ImVec2(x + 22, y), Align::LeftCenter, Face::Bold, 15, col::kMuted, wn);
      y += 28;
    }
    const float th = side_toasts(c, ImVec2(r.x0 + 12, y), r.w() - 24, true);
    y += th > 0 ? th + 6 : 6.0f;
    p.line(ImVec2(r.x0 + 14, y), ImVec2(r.x1 - 14, y), 1.5f, col::kPanelBorder);
    y += 14;
    p.text_block(ImVec2(x, y), c.T("İzliyorsun: tuşların oyuna gitmez.", "You are watching: your keys do not reach the game."), Face::Bold, 14.5f,
                 col::kSoft, w, false, 20);
    menu_hint(c, ImVec2(r.x0 + 14, r.y1 - 16), w);
    return;
  }
  if (m.kind == MatchKind::Room) {
    const UiRoom& room = c.in.room;
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Display, 21, col::kText, p.fit(room.name.empty() ? std::string(c.T("Oda", "Room")) : room.name, Face::Display, 21, w - fps_w));
    y += 34;
    const bool inet = room.mode == RoomMode::Internet;
    const char* tag = inet ? c.T("İnternet", "Internet") : "LAN";
    const float tw = p.measure(Face::Black, 13.5f, tag).x + 34;
    const Rect tr = Rect::xywh(x, y - 13, tw, 26);
    p.rect_filled(tr, 13, rgb(29, 62, 143));
    paint_icon(p, ImVec2(tr.x0 + 13, tr.cy()), inet ? Icon::Globe : Icon::Wifi, 14, col::kText);
    p.text(ImVec2(tr.x0 + 24, tr.cy()), Align::LeftCenter, Face::Black, 13.5f, col::kText, tag);
    int humans = 0, bots = 0;
    for (int s : seats(c)) {
      if (seat_status(c, s).cpu) ++bots;
      else ++humans;
    }
    char cnt[64];
    if (bots > 0) std::snprintf(cnt, sizeof cnt, c.T("%d/8 kişi + %d bot", "%d/8 players + %d bots"), humans, bots);
    else std::snprintf(cnt, sizeof cnt, c.T("%d/8 kişi", "%d/8 players"), humans);
    p.text(ImVec2(tr.x1 + 10, y), Align::LeftCenter, Face::Bold, 15, col::kMuted, cnt);
    y += 30;
    const int Ld = m.input_delay_L >= 0 ? m.input_delay_L : room.input_delay_L;
    if (Ld >= 0) {
      paint_icon(p, ImVec2(x + 8, y), Icon::Clock, 15, col::kMuted);
      p.text(ImVec2(x + 22, y), Align::LeftCenter, Face::Bold, 15, col::kMuted, p.fit(delay_text(c, Ld), Face::Bold, 15, w - 22));
      y += 28;
    }
    y += 4;
    const float th = side_toasts(c, ImVec2(r.x0 + 12, y), r.w() - 24, true);  // notices push the chat down
    if (th > 0) y += th + 4;
    p.line(ImVec2(r.x0 + 14, y), ImVec2(r.x1 - 14, y), 1.5f, col::kPanelBorder);
    y += 22;
    paint_icon(p, ImVec2(x + 9, y), Icon::Chat, 18, rgb(120, 170, 255));
    p.text(ImVec2(x + 26, y), Align::LeftCenter, Face::Black, 16, col::kText, c.T("Sohbet", "Chat"));
    p.text(ImVec2(r.x1 - 18, y), Align::RightCenter, Face::Bold, 12.5f, col::kFaint, c.T("oyunda salt okunur", "read-only in a game"));
    y += 18;
    chat_lines(c, Rect{x, y, r.x1 - 18, r.y1 - 64 - (matris_chip_above(c, w) ? 42.0f : 0.0f)});   // [KUCUK-2]
  } else if (m.kind == MatchKind::Party) {
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Display, 21, col::kText, p.fit(c.T("Bu Cihazda", "This Device"), Face::Display, 21, w - fps_w));
    y += 34;
    char cnt[48];
    std::snprintf(cnt, sizeof cnt, c.T("%d oyuncu, tek ekran", "%d players, one screen"), int(seats(c).size()));
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Bold, 15, col::kMuted, cnt);
    y += 24;
    const float th = side_toasts(c, ImVec2(r.x0 + 12, y), r.w() - 24, true);
    y += th > 0 ? th + 6 : 6.0f;
    const Rect box = Rect::xywh(x, y, w, 120);
    p.rect_filled(box, 16, col::kRow);
    p.dashed_rrect(box, 16, col::kFocus, 2);
    const ImVec2 cc(box.x0 + 34, box.cy());
    p.circle_filled(cc, 20, col::kFocus);
    paint_icon(p, cc, Icon::Gamepad, 22, col::kOnAccent);
    p.text_block(ImVec2(box.x0 + 64, box.y0 + 22), c.T("Kontrolcü eklemek için bir tuşa bas", "Press a button to add a pad"), Face::Black, 16, col::kFocus, box.w() - 78, false, 21);
    p.text_block(ImVec2(box.x0 + 64, box.y0 + 70), c.T("Yeni oyuncu bir sonraki oyunda katılır.", "A new player joins from the next game."), Face::Bold, 13.5f,
                 col::kSoft, box.w() - 78, false, 18);
  } else {
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Display, 21, col::kText, p.fit(c.T("Tek oyunculu", "Single player"), Face::Display, 21, w - fps_w));
    y += 34;
    y += p.text_block(ImVec2(x, y - 10), c.T("Menü açıkken oyun duraklar.", "The game pauses while the menu is open."), Face::Bold, 15, col::kMuted, w, false, 20);
    if (is_ps4(c.in.platform))   // [3.5 PS4-12] the touch hint: the lower screen is touched with the right stick + R2 (PS4-9)
      y += hint_block(p, ImVec2(x, y - 10), c.T("Alt ekrana sağ çubukla işaret et, {R2} ile dokun.", "Point at the lower screen with the right stick, touch with {R2}."), Face::Bold, 15, col::kMuted, w, 20);
    side_toasts(c, ImVec2(r.x0 + 12, y), r.w() - 24, true);
  }
  menu_hint(c, ImVec2(r.x0 + 14, r.y1 - 16), w);
}

}  // namespace blt2::ui::overlay
