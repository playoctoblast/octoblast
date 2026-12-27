// app20/ui/overlay/toast.cpp -- short notices (SPEC 3): "<isim> koptu, karakteri yerinde duruyor", rematch, connection
// warnings. They never cover the DS screens (user, 2026-10-20: the top-centre toast hid the game): in the wide layout
// they sit in the right panel under the room header and push the chat down (side_toasts, called by room_panel.cpp);
// in the narrow layout they go into the free band right of the DS picture, and only a window with no side room at all
// gets a small translucent one over the top edge. app/ removes a toast after its ttl; the UI fades it in quickly and
// out over the last second. The two newest are shown, newest first. Owner: track B.
// Task E (V21-OK): on the round-end waiting screen, once the own seat has waited 4 s without pressing A, a card in
// the same style and place says "Devam etmek için A'ya bas" (user wording); it goes as soon as the own mark is Pressed.
// [v3 T1] F1 (ruling 69): once the host pressed OK the session counts down to the moment the waiting stations are
// pressed for (UiOkWait::countdown_s). Every station then shows one card in the reminder's place and style: "Tur n sn
// içinde başlıyor" over a smaller "Herkes OK'e basarsa hemen başlar.". It replaces the reminder while it runs (never two
// messages), keeps "0" at the deadline until the screen changes, and never names the host.
#include <algorithm>
#include <cstdio>

#include "ui/overlay/overlay.h"
#include "ui/pad_hint.h"
#include "ui/sonan/sonan.h"   // [3.7 T-BAHIS-DIK] shield_ui
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

struct Style {
  ImU32 edge;
  Icon icon;
};

Style style_for(ToastKind k) {
  switch (k) {
    case ToastKind::Good: return {col::kGreen, Icon::Check};
    case ToastKind::Warn: return {rgb(255, 138, 61), Icon::Shield};
    case ToastKind::Drop: return {rgb(255, 138, 61), Icon::WifiOff};
    case ToastKind::Info: break;
  }
  return {col::kHoverBlue, Icon::Info};
}

float alpha_of(const UiToast& t) { return std::clamp(t.age_s * 6.0f, 0.0f, 1.0f) * std::clamp(t.ttl_s - t.age_s, 0.0f, 1.0f); }

// one card of width `w` at `tl`, text wrapped; returns its height (0 when faded out). draw = false only measures.
float card(const Ctx& c, const UiToast& t, ImVec2 tl, float w, float size, bool draw) {
  const Painter& p = c.p;
  const float a = alpha_of(t);
  if (a <= 0.01f) return 0;
  const float lh = size * 1.3f;
  const std::string& text = c.T(t.text);
  const float th = p.block_height(text, Face::Black, size, w - 54, lh);
  const float h = std::max(44.0f, th + 20);
  if (!draw) return h;
  const Style s = style_for(t.kind);
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, a * 0.8f));
  p.rect_filled(r, 16, with_alpha(rgb(30, 38, 84), a));
  p.rect_stroke(r, 16, 2, with_alpha(s.edge, a));
  paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), s.icon, 18, with_alpha(s.edge, a));
  p.text_block(ImVec2(r.x0 + 44, r.y0 + (h - th) / 2), text, Face::Black, size, with_alpha(col::kText, a), w - 54, false, lh);
  return h;
}

// [v3 T1] F1: the countdown card, in the reminder's style: yellow edge, the clock of the waiting marks, the seconds in
// the first line (the card's whole message), the "everyone presses" rule smaller and softer under it. No fade-in: the
// countdown has no start time of its own, and a card that appears at once reads as "the host pressed".
float countdown_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  const Painter& p = c.p;
  char title[64];
  std::snprintf(title, sizeof title, c.T("Tur %d sn içinde başlıyor", "Next round in %d s"), ok_countdown_secs(c));
  const char* sub = c.T("Herkes OK'e basarsa hemen başlar.", "Starts now if everyone presses OK.");
  const float lh = size * 1.3f, sub_size = size - 2.0f, sub_lh = sub_size * 1.3f, gap = 3, tw = w - 54;
  const float th = p.block_height(title, Face::Black, size, tw, lh);
  const float sh = p.block_height(sub, Face::Bold, sub_size, tw, sub_lh);
  const float h = std::max(44.0f, th + gap + sh + 20);
  if (!draw) return h;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, 0.8f));
  p.rect_filled(r, 16, rgb(30, 38, 84));
  p.rect_stroke(r, 16, 2, col::kYellow);
  paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), Icon::Clock, 18, col::kYellow);
  const float y = r.y0 + (h - (th + gap + sh)) / 2;
  p.text_block(ImVec2(r.x0 + 44, y), title, Face::Black, size, col::kText, tw, false, lh);
  p.text_block(ImVec2(r.x0 + 44, y + th + gap), sub, Face::Bold, sub_size, col::kSoft, tw, false, sub_lh);
  return h;
}

// the card of the round-end waiting screen: the countdown while it runs, else the reminder when it is due
bool ok_card_due(const Ctx& c) { return start_wait_due(c) || durum_hold_due(c) || ok_countdown_on(c) || ok_reminder_due(c); }

// the reminder card (task E), in the toast style: yellow edge, the pad icon; fades in over the first 1/6 s
float ok_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  if (start_wait_due(c)) return start_wait_card(c, tl, w, size, draw);   // [3.7 X-GIRIS] the game's lobby, never on the Results
  if (durum_hold_due(c)) return durum_hold_card(c, tl, w, size, draw);   // [3.6 DURUM-UYGULAMA] the held OK replaces the reminder
  if (ok_countdown_on(c)) return countdown_card(c, tl, w, size, draw);   // [v3 T1] F1: replaces the reminder
  if (!ok_reminder_due(c)) return 0;
  const Painter& p = c.p;
  const float a = std::clamp((c.in.match.ok_wait.seconds - 4.0f) * 6.0f, 0.0f, 1.0f);
  if (a <= 0.01f) return 0;
  const float lh = size * 1.3f;
  // [3.7 Q-KOL] H-474: the game's A by its name on the pad in hand (Xbox B, PlayStation circle, Nintendo A); [3.7 T-CILASON 3] the button or the key the
  // player chose for it (Z by default); a finger: "A", the drawn button's name
  const std::string text = c.lang == Lang::En ? "Press " + game_a_name(c.in, c.lang) + " to continue" : "Devam etmek için " + game_a_press_tr(c.in) + " bas";
  const bool shape = pad_hints(c.in) && ps_glyphs(c.in);
  const float th = shape ? hint_block(p, ImVec2(0, 0), text, Face::Black, size, col::kText, w - 54, lh, false) : p.block_height(text, Face::Black, size, w - 54, lh);
  const float h = std::max(44.0f, th + 20);
  if (!draw) return h;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, a * 0.8f));
  p.rect_filled(r, 16, with_alpha(rgb(30, 38, 84), a));
  p.rect_stroke(r, 16, 2, with_alpha(col::kYellow, a));
  paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), Icon::Gamepad, 18, with_alpha(col::kYellow, a));
  if (!state().prewarm) BLT2_TEST_TEXT("ok_reminder:" + text);
  if (shape) hint_block(p, ImVec2(r.x0 + 44, r.y0 + (h - th) / 2), text, Face::Black, size, with_alpha(col::kText, a), w - 54, lh);
  else p.text_block(ImVec2(r.x0 + 44, r.y0 + (h - th) / 2), text, Face::Black, size, with_alpha(col::kText, a), w - 54, false, lh);
  return h;
}

// [v3.1 B9] the notice for the marked player himself, in the reminder's style: yellow (orange when the room waits often)
// edge, the Wi-Fi mark; his own connection or device, not the others'. Copy: owner ruling 124.
float slow_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  if (!slow_card_due(c, layout_for(c))) return 0;
  const Painter& p = c.p;
  const int lv = slow_level(c, own_seat(c));
  // owner ruling 124 (9 Nov 2026): neutral wording, it fits a slow device as well as a slow connection. [3.7 T-CILASON 2] NG-2, ruling 468: the mark also
  // comes when only this player's keys are late and the room runs at full speed (slowmark.rs), so the text says what is true in both cases.
  // PROPOSAL: the heavy form (level 2)
  const char* text = lv >= 2 ? c.T("Bağlantın ya da cihazın çok geride kalıyor: tuşların çok geç işlenebilir.",
                                   "Your connection or device is far behind: your buttons may react very late.")
                             : c.T("Bağlantın ya da cihazın geride kalıyor: tuşların geç işlenebilir.",
                                   "Your connection or device is falling behind: your buttons may react late.");
  const float lh = size * 1.3f;
  const float th = p.block_height(text, Face::Black, size, w - 54, lh);
  const float h = std::max(44.0f, th + 20);
  if (!draw) return h;
  const ImU32 edge = lv >= 2 ? rgb(255, 138, 61) : col::kYellow;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, 0.8f));
  p.rect_filled(r, 16, rgb(30, 38, 84));
  p.rect_stroke(r, 16, 2, edge);
  paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), Icon::Wifi, 18, edge);
  p.text_block(ImVec2(r.x0 + 44, r.y0 + (h - th) / 2), text, Face::Black, size, col::kText, w - 54, false, lh);
  return h;
}

// [3.7 T-BAHIS-DIK] upright phone / tablet: the state transfer's notice lies over the picture for 8 s each time it says something new; a question
// (which can stay open for a whole round) leaves a mark on the menu button, where it is answered
constexpr double kSlowCardS = 5.0, kDurumCardS = 8.0;
bool durum_card_shown(const Ctx& c) {
  return durum_card_due(c) && (!c.f.portrait() || state().prewarm || c.time() - state().durum_at < kDurumCardS);
}

}  // namespace

bool cards_beside(const Ctx& c, const Layout& L, float* w) {
  const float band = c.f.portrait() ? 0.0f : c.f.w - L.ds.x1;   // [MUI-1] no side band in a portrait window
  const float cw = std::min(band - 16, 300.0f);
  if (w != nullptr) *w = cw;
  return band >= 150 && cw >= 130;
}

void notices_update(const Ctx& c) {
  UiState& st = state();
  if (st.prewarm) return;
  const int own = own_seat(c);
  const int lv = own >= 0 ? slow_level(c, own) : 0;
  if (lv > st.slow_lv) st.slow_at = c.time();   // a new or a heavier mark (the relay's mark does not flicker: slowmark.rs)
  st.slow_lv = lv;
  const UiDurum& d = c.in.durum;
  std::string key;
  if (d.on) {   // what it says, without the percentage
    for (const UiDurumAsk& a : d.asks) key += "a" + std::to_string(a.spect);
    for (const std::string& n : d.returning) key += "r" + n;
    key += "x" + std::to_string(d.xfer) + "s" + std::to_string(d.stage);
  }
  if (key != st.durum_key) st.durum_key = key, st.durum_at = c.time();
}

bool slow_card_due(const Ctx& c, const Layout& L) {
  return slow_notice_due(c) && (L.wide || state().prewarm || cards_beside(c, L) || c.time() - state().slow_at < kSlowCardS);
}

int slow_icon_level(const Ctx& c, const Layout& L) {
  return c.f.portrait() && slow_notice_due(c) && !slow_card_due(c, L) ? slow_level(c, own_seat(c)) : 0;
}

float side_toasts(const Ctx& c, ImVec2 tl, float w, bool draw) {
  const auto& ts = c.in.toasts;
  float y = tl.y;
  if (const float oh = ok_card(c, ImVec2(tl.x, y), w, 15, draw); oh > 0) y += oh + 8;   // task E: the reminder (F1: countdown) first
  if (const float dh = durum_card(c, ImVec2(tl.x, y), w, 15, draw); dh > 0) y += dh + 8;   // [3.6 DURUM-UYGULAMA] question, progress
  if (const float sh = slow_card(c, ImVec2(tl.x, y), w, 15, draw); sh > 0) y += sh + 8;   // [v3.1 B9] the own connection notice
  if (const float rh = bahis_result_card(c, ImVec2(tl.x, y), w, 15, draw); rh > 0) y += rh + 8;   // [v3.1 BAHIS3] what the own pick won
  if (const float bh = bahis_card(c, ImVec2(tl.x, y), w, draw); bh > 0) y += bh + 8;   // [v3.1 BAHIS3] narrow layout: the bet card
  int shown = 0;
  for (size_t i = ts.size(); i-- > 0 && shown < 2;) {
    const float h = card(c, ts[i], ImVec2(tl.x, y), w, 15, draw);
    if (h <= 0) continue;
    y += h + 8;
    ++shown;
  }
  return y - tl.y;
}

void draw_toast(Ctx& c, const Layout& L) {
  const bool bet_line = bahis_button_due(c, L) && bahis_cursor_line(c, Rect{}, false);   // [3.7 T-BAHIS-DIK]
  if (L.wide || (c.in.toasts.empty() && !ok_card_due(c) && !durum_card_due(c) && !slow_notice_due(c) && !bahis_card_due(c) && !bahis_result_due(c) && !bet_line)) return;  // wide: inside the right panel (room_panel.cpp)
  const bool mob_port = c.f.portrait();
  float bw = 0;
  if (cards_beside(c, L, &bw)) {
    // the free band right of the DS picture (its strip only holds the menu button at the bottom), under the FPS badge
    state().bahis_card_at = Rect{};
    side_toasts(c, ImVec2(L.ds.x1 + 8, c.f.mobile_small() ? std::max(64.0f, L.strip_r.y1) : (c.in.settings.fps_counter_on ? 48.0f : 12.0f)), bw, true);
    if (const Rect cr = state().bahis_card_at; cr.w() > 0) {   // [3.7 T-BAHIS-DIK] the card opens the pick page; it lies in the touch controller's area
      sonan::shield_ui(c, cr);
      if (hit(c, cr, "bahis_card", true, false, false).clicked) bahis_sheet_open(c);
    }
    return;
  }
  // no side room at all (a tall window): one small translucent card over the very top edge (the reminder or the
  // countdown wins)
  const float w = std::min(c.f.w - 24, 420.0f);
  const float ty = mob_port ? L.strip.y1 + 6.0f : 6.0f;   // [MUI-1] a portrait window: just under the strip
  if (bet_line) {   // [3.7 T-BAHIS-DIK] what the pad would pick, while its cursor is out: under the picture, over it, or (no room) on its top edge
    const float lh = 30, low = mob_port && L.touch.h() > 0 ? L.touch.y0 : c.f.h, top = mob_port ? L.strip.y1 : 0.0f;
    const float ly = low - L.ds.y1 >= lh + 8 ? L.ds.y1 + 4 : L.ds.y0 - top >= lh + 8 ? L.ds.y0 - lh - 4 : ty;
    bahis_cursor_line(c, Rect::xywh(c.f.w / 2 - w / 2, ly, w, lh), true);
    if (ly == ty) return;
  }
  if (ok_card(c, ImVec2(c.f.w / 2 - w / 2, ty), w, 13, true) > 0) return;
  if (durum_card_shown(c) && durum_card(c, ImVec2(c.f.w / 2 - w / 2, ty), w, 13, true) > 0) return;   // [3.6 DURUM-UYGULAMA]
  if (bahis_result_card(c, ImVec2(c.f.w / 2 - w / 2, ty), w, 13, true) > 0) return;   // [v3.1 BAHIS3]; the bet itself: a button (T-BAHIS-DIK)
  if (slow_card(c, ImVec2(c.f.w / 2 - w / 2, ty), w, 13, true) > 0 || c.in.toasts.empty()) return;   // [v3.1 B9]
  card(c, c.in.toasts.back(), ImVec2(c.f.w / 2 - w / 2, ty), w, 13, true);
}

}  // namespace blt2::ui::overlay
