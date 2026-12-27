// app20/ui/overlay/durum.cpp -- [3.6 DURUM-UYGULAMA] the round-start state transfer's notices over the match
// (docs/v36/DURUM-UYGULAMA.md "Screens", ruling 287). All of them read UiDurum only; nothing is drawn while it is off.
//  * the held OK (host, Results): takes the "Devam etmek için A'ya bas" card's place while a granted newcomer loads; the
//    host's A does not reach the game until it is ready or the 1-minute cap ends the wait (session/emu_session.cpp);
//  * the question (host): "<isim> oyuna katılmak istiyor" with the way to answer (the Tab menu's two rows: during a match the
//    game owns the keys and the touches, so the card itself has no buttons) and what silence means (H-299);
//  * the progress line (host and newcomer): sending / receiving / loading the state, one line on a phone and a handheld.
// Same look as the other cards of the toast column (toast.cpp), in its place on every layout.
// Every user-visible text below is a PROPOSAL (TR/EN) listed in the report for the owner's wording.
#include <algorithm>
#include <cstdio>
#include <string>

#include "ui/overlay/overlay.h"

namespace blt2::ui::overlay {

namespace {

bool compact_line(const Ctx& c) { return c.f.compact || c.f.mobile_small(); }

// one card: the icon, a title, an optional softer line under it (dropped in the compact form)
float two_line_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw, Icon icon, ImU32 edge, const std::string& title,
                    const std::string& sub) {
  const Painter& p = c.p;
  const bool one = compact_line(c) || sub.empty();
  const float lh = size * 1.3f, sub_size = size - 2.0f, sub_lh = sub_size * 1.3f, gap = 3, tw = w - 54;
  // [3.6 J-CILA-UI] the title wraps (at most three lines: the 960x600 room panel) instead of "Yetişemedin: sonraki turda yeniden d…" in
  // the room panel and on the phones; the softer line is still dropped in the compact form
  const float wrapped = one && p.measure(Face::Black, size, title).x > tw ? p.block_height(title, Face::Black, size, tw, lh) : 0.0f;
  const bool two = wrapped > 0.0f && wrapped <= 3 * lh + 0.5f;
  const float th = one ? (two ? wrapped : lh) : p.block_height(title, Face::Black, size, tw, lh);
  const float sh = one ? 0.0f : p.block_height(sub, Face::Bold, sub_size, tw, sub_lh);
  const float h = std::max(one ? 34.0f : 44.0f, th + (one ? 0.0f : gap + sh) + (one ? 12.0f : 20.0f));
  if (!draw) return h;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, 0.8f));
  p.rect_filled(r, 16, rgb(30, 38, 84));
  p.rect_stroke(r, 16, 2, edge);
  paint_icon(p, ImVec2(r.x0 + 24, r.y0 + h / 2), icon, 18, edge);
  if (one && !two) {
    p.text(ImVec2(r.x0 + 44, r.cy()), Align::LeftCenter, Face::Black, size, col::kText, p.fit(title, Face::Black, size, tw));
    return h;
  }
  if (two) {
    p.text_block(ImVec2(r.x0 + 44, r.y0 + (h - th) / 2), title, Face::Black, size, col::kText, tw, false, lh);
    return h;
  }
  const float y = r.y0 + (h - (th + gap + sh)) / 2;
  p.text_block(ImVec2(r.x0 + 44, y), title, Face::Black, size, col::kText, tw, false, lh);
  p.text_block(ImVec2(r.x0 + 44, y + th + gap), sub, Face::Bold, sub_size, col::kSoft, tw, false, sub_lh);
  return h;
}

std::string fmt1(const char* f, const std::string& a) {
  char b[256];
  std::snprintf(b, sizeof b, f, a.c_str());
  return b;
}
std::string fmt_i(const char* f, int v) {
  char b[128];
  std::snprintf(b, sizeof b, f, v);
  return b;
}
std::string shown_name(const Ctx& c, const std::string& n) { return n.empty() ? std::string(c.T("Yeni oyuncu", "A new player")) : n; }   // PROPOSAL

// the progress line's text; "" = nothing to show
std::string progress_text(const Ctx& c) {
  const UiDurum& d = c.in.durum;
  switch (d.xfer) {
    case 1: return fmt_i(c.T("Oyun durumu gönderiliyor: %%%d", "Sending the game state: %d%%"), d.pct);    // PROPOSAL
    case 2: return fmt_i(c.T("Oyun durumu alınıyor: %%%d", "Receiving the game state: %d%%"), d.pct);      // PROPOSAL
    case 3: return c.T("Oyun durumu yükleniyor…", "Loading the game state…");                              // PROPOSAL
    case 4: return c.T("Hazır: sonraki turda oyundasın.", "Ready: you play from the next round.");         // PROPOSAL
    default: break;
  }
  switch (d.stage) {
    case 1: return c.T("Odanın kurucusunun cevabı bekleniyor…", "Waiting for the room host's answer…");   // PROPOSAL
    case 3: return c.T("Odanın kurucusu bu tur kabul etmedi.", "The room host said no this time.");       // PROPOSAL
    case 4: return c.T("Yetişemedin: sonraki turda yeniden deneniyor.", "Too late: trying again next round.");   // PROPOSAL
    default: break;
  }
  return {};
}

}  // namespace

bool durum_hold_due(const Ctx& c) { return c.in.durum.on && c.in.durum.hold && c.in.match.ok_wait.active; }

float durum_hold_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  if (!durum_hold_due(c)) return 0;
  const UiDurum& d = c.in.durum;
  const std::string title = fmt1(c.T("%s yükleniyor: OK bekletiliyor", "%s is loading: OK is on hold"), shown_name(c, d.hold_name));   // PROPOSAL
  const std::string sub = fmt_i(c.T("En çok %d sn. Sonra tur onsuz başlar.", "At most %d s. Then the round starts without them."),     // PROPOSAL
                                int(d.hold_left_s + 0.999f));
  return two_line_card(c, tl, w, size, draw, Icon::Clock, col::kYellow, title, sub);
}

// [3.7 X-GIRIS H-125] the host, in the game's own lobby: who is still on the way in; after the start press, that it waits for them
bool start_wait_due(const Ctx& c) { return c.in.match.start_wait.waiting; }

float start_wait_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  const UiMatch::StartWait& s = c.in.match.start_wait;
  if (!s.waiting) return 0;
  std::string who = s.names.empty() ? std::string(c.T("Bir oyuncu", "A player")) : s.names.front();
  if (s.names.size() > 1) who += " (+" + std::to_string(s.names.size() - 1) + ")";
  if (!s.pressed)
    return two_line_card(c, tl, w, size, draw, Icon::Clock, rgb(96, 165, 250), fmt1(c.T("%s oyuna giriyor…", "%s is joining the game…"), who), std::string());
  const std::string title = fmt1(c.T("%s bekleniyor", "Waiting for %s"), who) + " \xC2\xB7 " + fmt_i(c.T("%d sn", "%d s"), int(s.left_s + 0.999f));
  return two_line_card(c, tl, w, size, draw, Icon::Clock, col::kYellow, title, c.T("Girince oyun başlar.", "The game starts when they are in."));
}

bool durum_card_due(const Ctx& c) {
  const UiDurum& d = c.in.durum;
  return d.on && (!d.asks.empty() || !d.returning.empty() || !progress_text(c).empty());
}

float durum_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  const UiDurum& d = c.in.durum;
  if (!d.on) return 0;
  float y = tl.y;
  if (!d.asks.empty()) {   // the host's question: the first one, how many more
    std::string title = fmt1(c.T("%s oyuna katılmak istiyor", "%s wants to join the game"), shown_name(c, d.asks.front().name));   // PROPOSAL
    if (d.asks.size() > 1) title += " (+" + std::to_string(d.asks.size() - 1) + ")";
    const std::string sub = c.T("Cevap için menüyü aç. Cevap vermezsen sonraki turda katılmaz.",                                   // PROPOSAL
                                "Open the menu to answer. No answer by the next round means no.");
    y += two_line_card(c, ImVec2(tl.x, y), w, size, draw, Icon::Plus, rgb(96, 165, 250), title, sub) + 8;
  }
  if (!d.returning.empty()) {   // ruling 287 item 2: never asked, only told
    const std::string title = fmt1(c.T("%s kendi yerine dönüyor", "%s is coming back to their seat"), shown_name(c, d.returning.front()));   // PROPOSAL
    y += two_line_card(c, ImVec2(tl.x, y), w, size, draw, Icon::Retry, col::kGreen, title, std::string()) + 8;
  }
  const std::string pr = progress_text(c);
  if (!pr.empty()) y += two_line_card(c, ImVec2(tl.x, y), w, size, draw, Icon::Info, col::kHoverBlue, pr, std::string()) + 8;
  return y > tl.y ? y - tl.y - 8 : 0;
}

std::string durum_yes_label(const Ctx& c, const UiDurumAsk& a) {
  return fmt1(c.T("Evet, %s katılsın", "Yes, let %s join"), shown_name(c, a.name));   // PROPOSAL
}

}  // namespace blt2::ui::overlay
