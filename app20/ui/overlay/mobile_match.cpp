// app20/ui/overlay/mobile_match.cpp -- [MUI-1] the in-match top strip of a mobile window (rulings 173, 176: in a portrait match the
// strip STAYS; layouts A phone portrait, B tablet portrait, C phone landscape of docs/v35/MUI-0.md). Adlar (the name tags), a
// row of the players' colour dots (portrait) or the dots column (landscape) and the menu button. Drawn instead of the side panels /
// narrow strips; the touch controller itself is MUI-2's (Layout::touch is its reserved rectangle). Owner: MUI-1.
#include <algorithm>
#include <cstdio>

#include "ui/overlay/overlay.h"
#include "ui/screens/mobile.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

float adlar_width(const Ctx& c) { return c.p.measure(Face::Bold, 16, c.T("Adlar", "Names")).x + 62; }

// the Adlar pill: toggles the name tags (UiSettings::name_tags_on, as the Tab menu row). [3.7 T-BAHIS-DIK] `icon`: the round form without the word
Rect adlar_pill(Ctx& c, float x, float y, bool icon = false) {
  const Painter& p = c.p;
  const bool on = c.in.settings.name_tags_on;
  const char* t = c.T("Adlar", "Names");
  const float w = icon ? screens::kMinTouch : adlar_width(c);
  const Rect r = Rect::xywh(x, y, w, screens::kMinTouch);
  const Hit h = hit(c, r, "m_tags_btn");
  p.rect_filled(r, 24, on ? rgba(60, 50, 10, 215) : (h.hovered || h.focused) ? col::kRowHover : rgba(17, 26, 62, 225));
  p.rect_stroke(r, 24, 2, on ? col::kAccent : col::kPanelBorder);
  paint_icon(p, ImVec2(icon ? r.cx() : r.x0 + 26, r.cy()), Icon::Tag, 18, on ? col::kAccent : col::kText);
  if (!icon) p.text(ImVec2(r.x0 + 44, r.cy()), Align::LeftCenter, Face::Bold, 16, col::kText, t);
  if (h.focused) screens::focus_ring_mobile(c, r, 24);
  if (h.clicked) c.emit(UiActionKind::SetNameTags, on ? 0 : 1);
  return r;
}

Rect menu_button(Ctx& c, float x1, float y) {
  const Rect r = Rect::xywh(x1 - screens::kMinTouch, y, screens::kMinTouch, screens::kMinTouch);
  const Painter& p = c.p;
  const Hit h = hit(c, r, "menu_narrow");
  p.rect_filled(r, 24, (h.hovered || h.focused) ? col::kRowHover : rgba(17, 26, 62, 225));
  p.rect_stroke(r, 24, 2, col::kPanelBorder);
  for (int i = -1; i <= 1; ++i) p.line(ImVec2(r.cx() - 9, r.cy() + float(i) * 6.5f), ImVec2(r.cx() + 9, r.cy() + float(i) * 6.5f), 2.4f, col::kText);
  if (h.focused) screens::focus_ring_mobile(c, r, 24);
  if (h.clicked) c.emit(UiActionKind::MenuOpen);
  return r;
}

// a small colour dot for a seat (the strip of a portrait window): its bomber colour, dim when the player is gone
void tiny_dot(const Ctx& c, int seat, ImVec2 cc, float step) {
  const Painter& p = c.p;
  const SeatMarks mk = seat_marks(c, seat);   // [3.6 I-EKRAN] the same marks as the row and the strip dot; this dot has room for three
  const float a = mk.st.gone ? 0.4f : 1.0f;
  if (mk.carrier) {   // [ANAHTAR-HUD, design B3] a gold ring round the dot (the key under it follows below)
    const float rr = std::clamp(step * 0.6f, 10.5f, 12.0f);   // the dots stand `step` pt apart (17..20): the ring never reaches the next dot's middle
    p.circle_filled(cc, rr, with_alpha(col::kAccent, 0.20f * a));
    p.circle_stroke(cc, rr, 2.0f, with_alpha(col::kAccent, a));
  }
  p.circle_filled(cc, 9, with_alpha(col::kBg, 0.75f));
  p.circle_filled(cc, 7.5f, with_alpha(player_col(mk.cs), a));
  p.circle_stroke(cc, 7.5f, 1.5f, with_alpha(mk.edge, a));
  // [3.6 D-SONAN, O-016] a Party's pick on this seat: a ring in the picker's seat colour (the single player's pick has no mark on this small dot)
  for (size_t i = 0; i < mk.picks.size(); ++i)
    if (mk.picks[i].cs >= 0) {
      p.circle_stroke(cc, 10.0f + 2.0f * float(i), 1.8f, player_border(mk.picks[i].cs));
      if (!state().prewarm) BLT2_TEST_TEXT("pickdot:" + std::to_string(mk.picks[i].local) + ":" + std::to_string(seat) + ":" + std::to_string(mk.picks[i].cs) + ":strip");
    }
  if (mk.st.gone) p.circle_filled(ImVec2(cc.x + 6, cc.y - 6), 3, col::kRed);
  // ... and a small key under it (the carrier's dot is drawn after the others: they stand 20 pt apart, a neighbour's backing disc
  // would cover its ring otherwise)
  if (mk.carrier) {
    paint_key(p, ImVec2(cc.x, cc.y + 17), 13, col::kAccent, col::kInk, a);
    if (!state().prewarm) BLT2_TEST_TEXT("key:" + std::to_string(seat) + ":strip");
  }
}

// [MUI-1B] phone landscape: the players' dots as ONE horizontal row under the Adlar pill, inside the left strip part (strip_left, 100 pt
// high: the pill occupies y 8..56, the row's centre line is y = 80), never in the touch band under it. Rule: the row starts at the
// pill's left edge (x = 20) and ends 12 pt before the picture; step = (room - 6 pt per gap between team groups) / seats, clamped to
// 22..34 pt; the dot's radius is 13 pt when the step is >= 30 and shrinks with it (k = (step - 4) / 26: radius 13 k, the initials and
// the badges scale with it). 8 seats: 800x360 (band 280 pt) -> step 31, k = 1; 915x412 (band 320 pt) -> step 34, k = 1. A team
// battle puts its small "T1".."T4" heading above the first dot of each group (y 63) instead of beside it. The dots are NOT interactive
// (no hit area: the bahis pad cursor and picks are painted on them, the touch picks live in the card), so no 48 dp target rule.
void draw_dots_row(Ctx& c, const Rect& band) {
  const Painter& p = c.p;
  std::vector<PanelRow> rows = panel_rows(c);
  int n = 0, heads = 0;
  for (const PanelRow& r : rows) (r.slot >= 0 ? n : heads)++;
  if (n <= 0 || band.w() <= 0) return;
  const float x0 = 20.0f, cy = 80.0f, gap = 6.0f;
  const float room = band.x1 - 12.0f - x0 - gap * float(std::max(0, heads - 1));
  const float step = std::clamp(room / float(n), 22.0f, 34.0f);
  const float k = std::min(1.0f, (step - 4.0f) / 26.0f);
  float x = x0;
  bool first = true, have_head = false;
  int head_team = 0;
  for (const PanelRow& r : rows) {
    if (r.slot < 0) {
      if (!first) x += gap;
      have_head = true;
      head_team = r.team;
      continue;
    }
    const ImVec2 cc(x + step * 0.5f, cy);
    if (have_head) {
      char b[16];
      if (head_team < 4) std::snprintf(b, sizeof b, "T%d", head_team + 1);
      else std::snprintf(b, sizeof b, "\xE2\x80\x93");
      p.text(ImVec2(cc.x, 63.0f), Align::CenterCenter, Face::Black, 10.5f, col::kSoft, b);
      have_head = false;
    }
    draw_seat_dot(c, r.slot, cc, k, nullptr);
    x += step;
    first = false;
  }
}

}  // namespace

PortraitStrip portrait_strip(const Ctx& c, const Layout& L, bool with_menu) {
  const Frame& f = c.f;
  const float t = screens::kMinTouch, m = f.mob == Mob::TabletP ? 24.0f : 16.0f, y = (L.strip.h() - t) * 0.5f, gap = 8.0f;
  const UiMatch& mt = c.in.match;
  PortraitStrip s;
  s.adlar = Rect::xywh(m, y, adlar_width(c), t);
  s.menu = Rect::xywh(f.w - m - t, y, t, t);
  // the dots: between the Adlar pill and whatever sits left of the menu button (the FPS badge, the late-fill icon)
  float right_limit = s.menu.x0 - 10;
  // [3.5 OLUM-MATRIS] "Kim kimi?" left of the menu button (in a replay, where there is no menu button, in its place)
  const float fps_w = c.in.settings.fps_counter_on ? 92.0f : 0.0f;   // the FPS badge sits left of the menu button
  s.matris = with_menu ? ImVec2(s.menu.x0 - 14 - fps_w - t * 0.5f, s.menu.cy()) : s.menu.center();
  const bool matris = matris_offered_now(c) && with_menu;
  right_limit -= fps_w;
  if (matris) right_limit = s.matris.x - t * 0.5f - 10;
  const bool mark = (mt.net_late && mt.kind == MatchKind::Room) || slow_icon_level(c, L) > 0;
  if (mark && !matris) right_limit -= 36;   // it stands beside the FPS badge
  if (bahis_button_due(c, L)) {   // [3.7 T-BAHIS-DIK] the bet's button; "Adlar" gives way (its icon alone, then nothing: it is in the menu too)
    s.bahis = Rect::xywh(right_limit - t, y, t, t);
    right_limit = s.bahis.x0 - 10;
    if (s.adlar.x1 + gap > s.bahis.x0) s.adlar_icon = true, s.adlar.x1 = s.adlar.x0 + t;
    if (s.adlar.x1 > s.bahis.x0) s.adlar = Rect{};
  }
  if (mark) {
    float fps_badge = 0;   // fps.cpp's own width
    if (c.in.settings.fps_counter_on) {
      char b[32];
      std::snprintf(b, sizeof b, "%.1f FPS", double(mt.fps));
      fps_badge = c.p.measure(Face::Black, 14, b).x + 26;
    }
    const float d = 28;
    s.late = Rect::xywh(f.w - 72 - (fps_badge > 0 ? fps_badge + 8 : 0) - d, 28.0f - d / 2, d, d);   // [MUI-1] left of the FPS badge
    if (matris) {   // there stands "Kim kimi?" now: left of the buttons, or small on the FPS badge's corner where the row is full
      if (right_limit + 2 - d >= s.adlar.x1 + gap) s.late = Rect::xywh(right_limit + 2 - d, 28.0f - d / 2, d, d), right_limit = s.late.x0 - gap;
      else s.late = Rect::center_size(ImVec2(f.w - 72 - fps_badge, 14), 18, 18);
    }
  }
  s.dots_x1 = right_limit;
  return s;
}

void draw_mobile_strip(Ctx& c, const Layout& L, bool with_menu) {
  const Frame& f = c.f;
  if (f.portrait()) {
    const PortraitStrip ps = portrait_strip(c, L, with_menu);
    if (ps.adlar.w() > 0) adlar_pill(c, ps.adlar.x0, ps.adlar.y0, ps.adlar_icon);
    if (with_menu) {
      menu_button(c, ps.menu.x1, ps.menu.y0);
      if (c.in.durum.on && !c.in.durum.asks.empty()) {   // [3.7 T-BAHIS-DIK] somebody waits for an answer: it is in the menu (the card leaves the picture)
        const ImVec2 bc(ps.menu.x1 - 7, ps.menu.y0 + 8);
        c.p.circle_filled(bc, 9, rgb(96, 165, 250));
        c.p.circle_stroke(bc, 9, 2, col::kBg);
        paint_icon(c.p, bc, Icon::Plus, 11, col::kInk);
        if (!state().prewarm) BLT2_TEST_TEXT("askmark");
      }
    }
    draw_matris_round(c, ps.matris, screens::kMinTouch);
    if (ps.bahis.w() > 0) draw_bahis_button(c, ps.bahis);
    const float right_limit = ps.dots_x1;
    std::vector<int> seats_to_draw;
    for (const PanelRow& r : panel_rows(c))
      if (r.slot >= 0) seats_to_draw.push_back(r.slot);
    const float x0 = ps.adlar.x1 + 14;
    // 20 pt per dot; a 360 pt phone leaves a little less (the 8 dots did not fit there before ANAHTAR-HUD: the row was left out), down to 17
    const float step = seats_to_draw.empty() ? 20.0f : std::clamp((right_limit - x0) / float(seats_to_draw.size()), 17.0f, 20.0f);
    const float need = float(seats_to_draw.size()) * step;
    if (!seats_to_draw.empty() && x0 + need <= right_limit) {
      const float start = f.mob == Mob::TabletP ? x0 : x0 + (right_limit - x0 - need) * 0.5f;
      for (int pass = 0; pass < 2; ++pass)   // [ANAHTAR-HUD] the carrier last (its ring over the neighbours' backing discs)
        for (size_t i = 0; i < seats_to_draw.size(); ++i)
          if (key_carrier(c, seats_to_draw[i]) == (pass == 1)) tiny_dot(c, seats_to_draw[i], ImVec2(start + step * (float(i) + 0.5f), L.strip.cy()), step);
    }
    return;
  }
  // phone landscape [MUI-1B]: Adlar top left with the dots as one row under it (both inside strip_left), menu top right
  adlar_pill(c, 20, 8);
  if (with_menu) menu_button(c, f.w - 20, 8);
  // [3.5 OLUM-MATRIS] "Kim kimi?" left of the menu button (and of the FPS badge), in the strip's right part (in the menu's place in a replay)
  {
    float cx = f.w - 20 - screens::kMinTouch * 0.5f;
    if (with_menu) cx -= screens::kMinTouch + 10 + (c.in.settings.fps_counter_on ? 92.0f : 0.0f);
    draw_matris_round(c, ImVec2(cx, 8 + screens::kMinTouch * 0.5f), screens::kMinTouch);
  }
  draw_dots_row(c, L.strip_l);
}

}  // namespace blt2::ui::overlay
