// app20/ui/overlay/narrow.cpp -- the narrow / 4:3 layout (SPEC "Narrow window"): the side panels collapse to thin
// strips of colour dots + initials at the window edges (one column in HUD order, grouped by team in a team battle,
// [v22-s1]), a small menu button on the right strip; and the menu-chord ring while Select/− is held. Owner: track B.
#include <cmath>

#include "imgui_internal.h"
#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

// the first two letters of a name (UTF-8 aware), upper-cased for ASCII
std::string initials(const std::string& name) {
  std::string out;
  int n = 0;
  for (size_t i = 0; i < name.size() && n < 2;) {
    const unsigned char ch = (unsigned char)name[i];
    size_t len = ch < 0x80 ? 1 : (ch >> 5) == 6 ? 2 : (ch >> 4) == 14 ? 3 : 4;
    if (ch == ' ') {
      i += len;
      continue;
    }
    std::string g = name.substr(i, len);
    if (len == 1 && g[0] >= 'a' && g[0] <= 'z') g[0] = char(g[0] - 32);
    if (n == 1 && len == 1 && g[0] >= 'A' && g[0] <= 'Z') g[0] = char(g[0] + 32);
    out += g;
    i += len;
    ++n;
  }
  return out;
}

}  // namespace

// [MUI-1B] one seat's dot with its badges. k scales everything (k = 1 is the narrow strip's own size, byte for byte as before); the
// pointer of the bahis cursor is drawn only when left_edge is given (the column; the phone's dots row has no room for it).
void draw_seat_dot(Ctx& c, int s, ImVec2 cc, float k, const float* left_edge) {
  const Painter& p = c.p;
  const bool party = c.in.match.kind == MatchKind::Party;
  {
    const SeatMarks mk = seat_marks(c, s);   // [3.6 I-EKRAN] the same marks as the players panel's row
    const SeatStatus& st = mk.st;
    const float a = st.gone ? 0.4f : 1.0f;
    const bool carrier = mk.carrier;   // [ANAHTAR-HUD, design B3]: a gold ring round the dot, the small key on its lower edge (below)
    if (carrier) {
      p.circle_filled(cc, 17 * k, with_alpha(col::kAccent, 0.20f * a));
      p.circle_stroke(cc, 17 * k, std::max(1.5f, 2.5f * k), with_alpha(col::kAccent, a));
    }
    p.circle_filled(cc, 15 * k, with_alpha(col::kBg, 0.7f));
    const int cs = mk.cs;   // [v22-polish-1] V-4: the team's colour in a team battle
    p.circle_filled(cc, 13 * k, with_alpha(player_col(cs), a));
    p.circle_stroke(cc, 13 * k, 2, with_alpha(mk.edge, a));
    std::string ini = party ? "P" + std::to_string(s + 1) : st.cpu ? std::string("C") : initials(seat_name(c, s, true));
    if (!state().prewarm) BLT2_TEST_TEXT("ini:" + std::to_string(s) + ":" + ini);   // [ANAHTAR-KARNE] ui_host checks (KARNE-CPU: the strip's initials)
    const ImU32 tc = (cs == 1 || cs == 3 || cs == 2) ? col::kText : col::kInk;
    p.text(cc, Align::CenterCenter, Face::Black, 11.5f * k, with_alpha(tc, a), ini);
    if (st.gone) p.circle_filled(ImVec2(cc.x + 10 * k, cc.y - 10 * k), 4 * k, col::kRed);
    // task E (V21-OK): the A mark as a small badge on the dot's lower right
    if (mk.ok != OkMark::None) {
      const ImVec2 bc(cc.x + 11 * k, cc.y + 11 * k);
      p.circle_filled(bc, 8 * k, col::kBg);
      paint_ok_mark(c, bc, mk.ok, 11 * k);
    }
    // [v3.1 BAHIS2/BAHIS3] a pick of a local player: a green ring on the dot; the pad cursor: a filled violet disc behind the dot with
    // a pointer (the strongest thing in the strip). The name of what the cursor is on and its points are in the card (bahis_card).
    // [3.6 D-SONAN, O-016] a Party's picks wear the picker's seat colour (a ring each, the next one outside); one player: the green ring as ever
    for (size_t i = 0; i < mk.picks.size(); ++i) {
      const int pcs = mk.picks[i].cs;
      p.circle_stroke(cc, (18 + 3.5f * float(i)) * k, 3.0f, pcs >= 0 ? player_border(pcs) : col::kGreen);
      if (!state().prewarm) BLT2_TEST_TEXT("pickdot:" + std::to_string(mk.picks[i].local) + ":" + std::to_string(s) + ":" + std::to_string(pcs));
    }
    if (!mk.cursors.empty()) {
      p.circle_filled(cc, 21 * k, kBahisCursorFill);
      p.circle_stroke(cc, 21 * k, 2.5f, col::kFocusPurple);
      p.circle_filled(cc, 13 * k, with_alpha(player_col(cs), a));
      p.circle_stroke(cc, 13 * k, 2, with_alpha(mk.edge, a));
      p.text(cc, Align::CenterCenter, Face::Black, 11.5f * k, with_alpha(tc, a), ini);
      if (left_edge != nullptr && cc.x - 21 - 9 >= *left_edge - 2) paint_bahis_pointer(c, ImVec2(cc.x - 29, cc.y), 13, col::kText, col::kInk);
    }
    // [v3.1 B13] Ölüler Bahsi: the number of picks on an alive player, a small violet badge on the dot's upper right
    if (mk.bets > 0) paint_bahis_count(c, ImVec2(cc.x + 11 * k, cc.y - 11 * k), mk.bets, 15 * k, 1.0f);
    // [v3.1 B9] the slows-the-room mark: a small Wi-Fi badge on the dot's lower left
    if (mk.slow > 0) {
      const ImVec2 bc(cc.x - 11 * k, cc.y + 11 * k);
      p.circle_filled(bc, 8 * k, col::kBg);
      paint_slow_mark(c, bc, mk.slow, 11 * k, 1.0f);
    }
    // [v3-voice2] rulings 75 and 77 on the strips: a small microphone on the dot's upper left while the seat's device
    // speaks (green), is muted here (grey, struck) or, for this device, while "Hep açık" is on (dim green)
    if (mk.mic) {
      const ImVec2 bc(cc.x - 11 * k, cc.y - 11 * k);
      p.circle_filled(bc, 8 * k, col::kBg);
      paint_icon(p, bc, mk.mic_off ? Icon::MicOff : Icon::Mic, 11 * k,
                 mk.mic_speaking ? col::kGreen : (mk.mic_off ? col::kMuted : with_alpha(col::kGreen, 0.6f)));
    }
    if (carrier) {   // [ANAHTAR-HUD] last: over the lower badges' corner, centred on the ring's lower edge
      paint_key(p, ImVec2(cc.x, cc.y + 17 * k), 15 * k, col::kAccent, col::kInk, a);
      if (!state().prewarm) BLT2_TEST_TEXT("key:" + std::to_string(s) + ":dot");
    }
  }
}

void draw_narrow_dots(Ctx& c, const Layout& L) {
  const Painter& p = c.p;
  const Rect& sl = L.left;
  const float step = 38;
  // [v22-s1] V22-TEAMS: one column from the top in HUD order; in a team battle a small "T1".."T4" (or "–" for no team)
  // above each group (the panel's "Takım n" headings in the space a strip has)
  float y = sl.y0 + 18;
  for (const PanelRow& r : panel_rows(c)) {
    if (r.slot < 0) {
      char b[16];   // room for any int: GCC's -Wformat-truncation (devkitA64) does not see that team is 0..4
      if (r.team < 4) std::snprintf(b, sizeof b, "T%d", r.team + 1);
      else std::snprintf(b, sizeof b, "\xE2\x80\x93");
      p.text(ImVec2(sl.cx(), y - 4), Align::CenterCenter, Face::Black, 11.0f, col::kSoft, b);
      y += 18;
      continue;
    }
    draw_seat_dot(c, r.slot, ImVec2(sl.cx(), y), 1.0f, &sl.x0);
    y += step;
  }
}

void draw_narrow(Ctx& c, const Layout& L) {
  draw_narrow_dots(c, L);
  const Painter& p = c.p;
  // the right strip: a round menu button at the bottom (the hint text has no room)
  const Rect& sr = L.right;
  const Rect mb = Rect::center_size(ImVec2(sr.cx(), sr.y1 - 20), 40, 40);
  draw_matris_round(c, ImVec2(sr.cx(), mb.y0 - (c.in.match.spect.active ? 64 : 30)), 40);   // [3.5 OLUM-MATRIS] above the menu button (and the eye)
  if (bahis_button_due(c, L)) {   // [3.7 T-BAHIS-DIK] no free band beside the picture: the bet's button at the strip's top, under the FPS badge
    const float d = c.in.platform.mobile() ? 48.0f : 40.0f;
    draw_bahis_button(c, Rect::center_size(ImVec2(std::min(sr.cx(), c.f.w - 2 - d * 0.5f), 44 + d * 0.5f), d, d));
  }
  const Hit h = hit(c, mb, "menu_narrow");
  p.circle_filled(mb.center(), 20, with_alpha(h.hovered ? col::kRowHover : col::kBg, 0.8f));
  p.circle_stroke(mb.center(), 20, 1.5f, col::kPanelBorder);
  for (int i = -1; i <= 1; ++i) p.line(ImVec2(mb.cx() - 8, mb.cy() + float(i) * 6), ImVec2(mb.cx() + 8, mb.cy() + float(i) * 6), 2.2f, col::kText);
  if (h.clicked) c.emit(UiActionKind::MenuOpen);
  if (c.in.match.spect.active) paint_icon(p, ImVec2(sr.cx(), mb.y0 - 18), Icon::Eye, 20, col::kHoverBlue);   // [SEY-9] "İzliyorsun"
}

void draw_chord(Ctx& c, const Layout& L) {
  const float t = std::clamp(c.in.input.menu_chord_progress, 0.0f, 1.0f);
  if (t <= 0.0f || c.in.state != AppState::Match) return;
  const Painter& p = c.p;
  // next to the menu hint / button, outside the DS picture
  const ImVec2 cc = L.wide ? ImVec2(L.right.cx(), L.right.y1 - 96) : ImVec2(L.right.cx(), L.right.y1 - 84);
  p.circle_filled(cc, 34, rgba(11, 16, 48, 200));
  p.circle_stroke(cc, 28, 5, col::kPanelBorder);
  std::vector<ImVec2> arc;
  const int n = std::max(2, int(40 * t));
  for (int i = 0; i <= n; ++i) {
    const float a = (-90.0f + 360.0f * t * float(i) / float(n)) * 3.14159265f / 180.0f;
    arc.push_back(ImVec2(cc.x + 28 * std::cos(a), cc.y + 28 * std::sin(a)));
  }
  p.polyline(arc, 5, col::kFocus);
  p.text(cc, Align::CenterCenter, Face::Black, 13, col::kText, c.T("Menü", "Menu"));
}

}  // namespace blt2::ui::overlay
