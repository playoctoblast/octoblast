// app20/ui/overlay/olum_matris.cpp -- [3.5 OLUM-MATRIS, ruling 225] "Kim kimi patlattı?": the open button and the card (the rules and the
// texts are in ui/olum_matris.h; docs/v35/OLUM-MATRIS.md).
//
// The button ("Patlatma skorları" with a grid icon and its shortcut hint) is shown while the own bomber is dead in a round and between
// rounds, for a watcher or a replay while the game is tracked; never while the own bomber is alive in a running round (the shortcut and the
// Tab menu's row do nothing then). It opens the card:
//   * a click / a tap on the button, or the shortcut [KUCUK-2, ruling 239]: L3 on a pad (every platform) or the key K, taken by the host
//     (UiInputInfo::matris_shortcut), in every kind of game: the card opens as a page of the Tab menu (MenuOpen; over a replay as the modal
//     card), Geri / B / Esc / Android back closes the card AND the menu. DS Select reaches only the game (the old short-Select opening is gone);
//   * the Tab menu's row "Kim kimi patlattı?" (keyboard Tab, pad: hold Select / −): Geri goes back to the menu;
//   * a card still open when a new round starts closes by itself (a watcher or a replay: never);
//   * a replay: the button (mouse, touch, the bar's pad focus) opens the card over the replay; Geri closes it.
// The card only draws what the tracker counted (UiKarne); it reads nothing else and writes nothing. In a live game it is a Tab-menu page,
// so it routes exactly like the Tab menu on every platform (the keys and pads go to the UI, the game gets releases).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "imgui_internal.h"
#include "ui/overlay/overlay.h"
#include "ui/screens/mobile.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

// ── the look (one place; the owner may ask for changes) ──
struct Look {
  float cell_min = 22, cell_max = 54;   // a cell's side, design points
  float head_min = 96, head_max = 220;  // the name column
  float total_w_k = 1.05f;              // the flame column, in cells
  float stagger_s = 0.012f;             // the cells' entrance: per cell delay ...
  float fade_s = 0.14f;                 // ... and fade
  float hop_t0 = 0.30f, hop_len = 0.36f, hop_h = 6.0f;   // the crown's hop
  ImU32 heat1_bg = mix(col::kAccent, col::kText, 0.55f), heat1_fg = col::kOnAccent;   // 1: light yellow
  ImU32 heat2_bg = col::kAccent, heat2_fg = col::kOnAccent;                           // 2: stronger yellow
  ImU32 heat3_bg = mix(rgb(255, 138, 61), col::kRed, 0.45f), heat3_fg = col::kText;   // 3+: orange-red, light text
  ImU32 zero_bg = col::kRow, zero_dot = col::kFaint;
  ImU32 self_edge = col::kMuted;
  ImU32 card_edge = rgb(255, 138, 61);
};
const Look& look() {
  static const Look l;
  return l;
}

const char* T(const Ctx& c, const MatrisText& t) { return c.T(t.tr, t.en); }

std::string fmt_int(const Ctx& c, const MatrisText& t, int v) {
  char b[64];
  std::snprintf(b, sizeof b, T(c, t), v);
  return b;
}

std::string fallback_name(int seat) {
  char b[16];
  std::snprintf(b, sizeof b, "P%d", seat + 1);
  return b;
}

// the seat's name on the card: the one the Oyun Karnesi latched for this game (NS-6), else the overlay's
std::string matris_name(const Ctx& c, int s) {
  const UiState& st = state();
  if (st.karne_game == c.in.match.karne.game && !st.karne_names[size_t(s)].empty()) return st.karne_names[size_t(s)];
  if (c.in.match.kind == MatchKind::Replay && !c.in.match.seats.from_server) return fallback_name(s);   // as the card (karne.cpp)
  std::string n = seat_name(c, s, false);
  return n.empty() ? fallback_name(s) : n;
}

// the first two letters of a name for the column badges (UTF-8 aware; the narrow strip's rule)
std::string initials(const std::string& name) {
  std::string out;
  int n = 0;
  for (size_t i = 0; i < name.size() && n < 2;) {
    const unsigned char ch = (unsigned char)name[i];
    const size_t len = ch < 0x80 ? 1 : (ch >> 5) == 6 ? 2 : (ch >> 4) == 14 ? 3 : 4;
    if (ch == ' ' || ch == 0xC2) {   // a space, or the "·" of a party name ("P1 · Ayşe")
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

// ── small icons drawn from shapes (no game art) ──
void icon_bomb(const Painter& p, ImVec2 c, float s, ImU32 body, ImU32 spark) {
  const float r = s * 0.34f;
  const ImVec2 b(c.x - s * 0.06f, c.y + s * 0.08f);
  p.circle_filled(b, r, body);
  p.circle_filled(ImVec2(b.x - r * 0.35f, b.y - r * 0.35f), r * 0.28f, with_alpha(col::kText, 0.35f));
  const ImVec2 n0(b.x + r * 0.62f, b.y - r * 0.62f), n1(c.x + s * 0.34f, c.y - s * 0.36f);
  p.line(n0, n1, std::max(1.2f, s * 0.08f), body);
  p.circle_filled(n1, std::max(1.4f, s * 0.11f), spark);
}

void icon_flame(const Painter& p, ImVec2 c, float s) {
  auto v = [&](float x, float y) { return ImVec2(c.x + x * s, c.y + y * s); };
  p.convex({v(0, -0.48f), v(0.30f, -0.05f), v(0.34f, 0.18f), v(0.22f, 0.40f), v(0, 0.48f), v(-0.22f, 0.40f), v(-0.34f, 0.18f), v(-0.24f, -0.10f)},
           rgb(255, 120, 50));
  p.convex({v(0, -0.12f), v(0.16f, 0.14f), v(0.12f, 0.36f), v(0, 0.42f), v(-0.12f, 0.36f), v(-0.16f, 0.14f)}, col::kAccentTop);
}

void icon_skull(const Painter& p, ImVec2 c, float s, ImU32 bone) {
  const float r = s * 0.36f;
  const ImVec2 h(c.x, c.y - s * 0.06f);
  p.circle_filled(h, r, bone);
  p.rect_filled(Rect::center_size(ImVec2(c.x, c.y + s * 0.26f), r * 1.15f, s * 0.22f), s * 0.05f, bone);
  p.circle_filled(ImVec2(h.x - r * 0.42f, h.y + r * 0.05f), r * 0.27f, col::kPanelSolid);
  p.circle_filled(ImVec2(h.x + r * 0.42f, h.y + r * 0.05f), r * 0.27f, col::kPanelSolid);
  for (int i = -1; i <= 1; ++i) p.line(ImVec2(c.x + float(i) * r * 0.32f, c.y + s * 0.18f), ImVec2(c.x + float(i) * r * 0.32f, c.y + s * 0.36f), 1.2f, col::kPanelSolid);
}

void icon_grid(const Painter& p, ImVec2 c, float s, ImU32 col_on, ImU32 col_hot) {
  const float g = s / 3.0f, q = g * 0.72f;
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 3; ++x) {
      const ImVec2 cc(c.x + (float(x) - 1) * g, c.y + (float(y) - 1) * g);
      p.rect_filled(Rect::center_size(cc, q, q), q * 0.25f, (x == 2 && y == 0) || (x == 1 && y == 1) ? col_hot : col_on);
    }
}

void badge(const Ctx& c, int s, ImVec2 cc, float r, float alpha, bool with_letters) {
  const Painter& p = c.p;
  const int cs = colour_slot(c, s);
  p.circle_filled(cc, r + 1.5f, with_alpha(col::kBg, 0.7f));
  p.circle_filled(cc, r, with_alpha(player_col(cs), alpha));
  p.circle_stroke(cc, r, 1.6f, with_alpha(cs == 1 ? rgb(135, 144, 181) : col::kInk, alpha));
  if (!with_letters || r < 8.0f) return;
  const ImU32 tc = (cs == 1 || cs == 2 || cs == 3) ? col::kText : col::kInk;
  p.text(cc, Align::CenterCenter, Face::Black, std::min(12.0f, r * 0.9f), with_alpha(tc, alpha), initials(matris_name(c, s)));
}

// the shortcut hint of the button [KUCUK-2]: L3 when a pad is the active input (and nothing of the player's binds it), the key on a keyboard or
// a mouse, nothing for a finger; where the shortcut is off (the player bound it to a DS key / push-to-talk) the Tab menu's own hint
std::string key_hint(const Ctx& c) {
  const InputDevice dev = c.in.input.last_device;
  if (dev == InputDevice::Touch) return {};
  if (is_ps4(c.in.platform)) return c.in.input.matris_pad ? std::string("{L3}") : std::string("{PAD}");   // [3.5 PS4-12] chips (the touch pad's click is held)
  const bool pad = c.in.platform.is_switch || dev == InputDevice::Pad;
  if (pad) {   // [3.7 Y-MOBIL] H-407, [3.7 Q-KOL] H-474: L3, else the menu button of the pad in hand, held
    if (c.in.input.matris_pad) return ps_pad(c.in) ? "{L3}" : "L3";
    return hold_select(c.in, c.lang);
  }
  return c.in.input.matris_key.empty() ? std::string("Tab") : c.in.input.matris_key;
}

bool is_watcher(const Ctx& c) { return c.in.match.kind == MatchKind::Replay || c.in.match.spect.active; }

// the own seat for the "sen" tag and the offer (none for a watcher, a replay, a party: every party seat is this device's)
int matris_own(const Ctx& c) {
  if (is_watcher(c) || c.in.match.kind == MatchKind::Party) return -1;
  return own_seat(c);
}

double elapsed(const Ctx& c) {
  const UiState& st = state();
  const double by_time = c.time() - st.matris_t0;
  const double by_frames = double(ImGui::GetFrameCount() - st.matris_frame) / 60.0;
  return std::max(by_time, by_frames);
}

}  // namespace

bool matris_offered_now(const Ctx& c) {
  const UiMatch& m = c.in.match;
  MatrisOfferIn i;
  i.live = m.karne.live;
  i.n = matris_players(m.karne);
  i.watcher = is_watcher(c);
  i.battle = m.ram.valid;
  i.decided = m.ram.decided;
  if (m.kind == MatchKind::Party) {   // a party: every seat is this device's; P1 (the owner's) decides, as for the bets' panel
    i.own = std::clamp(m.ram.own_slot, 0, kMaxPlayers - 1);
  } else {
    i.own = matris_own(c);
  }
  if (i.own >= 0 && i.own < kMaxPlayers) {
    i.own_valid = m.ram.slot[size_t(i.own)].valid;
    i.own_alive = m.ram.slot[size_t(i.own)].alive;
  }
  return matris_offered(i);
}

void matris_open(Ctx& c, bool direct) {
  UiState& st = state();
  if (st.prewarm) return;
  st.matris_menu = true;
  st.matris_direct = direct;
  st.matris_frame = ImGui::GetFrameCount();
  st.matris_t0 = c.time();
  {   // [KUCUK-2] the round this card was opened in: a new round closes it (matris_round_started)
    const UiKarne& k = c.in.match.karne;
    st.matris_in.round_open_at_open = k.round_open;
    st.matris_in.key_at_open = k.round_key;
    st.matris_in.tracker_at_open = k.tracker;
  }
  st.want_default_focus = true;
  if (direct && c.in.state == AppState::Match && c.in.match.kind != MatchKind::Replay) c.emit(UiActionKind::MenuOpen);
  BLT2_TEST_TEXT(std::string("matris:open:") + (direct ? "direct" : "menu"));
}

void matris_close(Ctx& c) {
  UiState& st = state();
  if (st.prewarm) return;
  const bool direct = st.matris_direct;
  st.matris_menu = false;
  st.matris_direct = false;
  st.want_default_focus = true;
  if (direct && c.in.state == AppState::MatchMenu) c.emit(UiActionKind::MenuClose);
}

bool matris_replay_open(const Ctx& c) { return c.in.state == AppState::Match && c.in.match.kind == MatchKind::Replay && state().matris_menu; }

// every frame of a match or a replay (karne_update): the dropped seats' latch, the stale request, the shortcut (L3 / key), the auto-close at a round start
void matris_update(Ctx& c) {
  UiState& st = state();
  if (st.prewarm) return;
  const UiMatch& m = c.in.match;
  const UiKarne& k = m.karne;
  if (k.game != st.matris_game || (k.tracker != 0 && k.tracker != st.matris_tracker)) {   // a new game: the latch starts over
    st.matris_game = k.game;
    st.matris_tracker = k.tracker;
    st.matris_gone = {};
  }
  if (m.kind == MatchKind::Room)
    for (int s = 0; s < kMaxPlayers; ++s) {
      const UiMember& mem = m.roster[size_t(s)];
      if (mem.present && mem.conn == MemberConn::Gone) st.matris_gone[size_t(s)] = mem.left ? 2 : 1;
    }
  const bool offered = matris_offered_now(c);
  // a card asked for from the Match screen whose Tab menu never came (the app refused MenuOpen) lapses
  if (st.matris_menu && c.in.state == AppState::Match && m.kind != MatchKind::Replay && ImGui::GetFrameCount() - st.matris_frame > 20) {
    st.matris_menu = false;
    st.matris_direct = false;
  }
  const bool watcher = is_watcher(c);
  // [KUCUK-2, ruling 239] a new round started and the card is still open: it closes by itself (also for a player who stays dead-flagged), a
  // watcher or a replay keeps it. The old rule stays as the safety: a card never covers a running round the own bomber plays in.
  bool close_now = false;
  if (st.matris_menu && !watcher) {
    st.matris_in.round_open = k.round_open, st.matris_in.key = k.round_key, st.matris_in.tracker = k.tracker;
    close_now = matris_round_started(st.matris_in) || !offered;
  }
  if (close_now && c.in.state == AppState::MatchMenu) {
    if (st.matris_direct) c.emit(UiActionKind::MenuClose);
    st.matris_menu = false;
    st.matris_direct = false;
    st.want_default_focus = true;
    ++st.matris_autoclosed;
  }
  // the shortcut (L3 / the key, taken by the host in every kind of game): only on the game's own screen, with no card, menu or question up
  if (c.in.input.matris_shortcut) {
    const bool open = offered && c.in.state == AppState::Match && !m.leave_guard.asking && !c.modal && !st.matris_menu;
    st.matris_shortcut_last = open ? "open" : "ignored";
    if (open) matris_open(c, true);
  }
  if (!st.matris_shortcut_last.empty()) BLT2_TEST_TEXT("matris:shortcut:" + st.matris_shortcut_last);   // kept: the text list is per frame
  if (st.matris_autoclosed > 0) BLT2_TEST_TEXT("matris:autoclosed:" + std::to_string(st.matris_autoclosed));
}

// ── the button ──
// the width the pill wants whole (label + hint), 0 when it is not offered: the callers that share a row with another pill use it
float matris_chip_width(Ctx& c) {
  if (!matris_offered_now(c)) return 0.0f;
  const std::string hint = key_hint(c);
  return 26 + 22 + c.p.measure(Face::Black, 15, T(c, matris_text::kButton)).x + 12 + (hint.empty() ? 0.0f : 8 + hint_width(c.p, Face::Bold, 13, hint, 1e6f) + 16);
}

// a pill in a row (the wide right panel, next to "Tab: menü"); returns its rect (empty when not offered or no room)
Rect draw_matris_chip(Ctx& c, const Rect& row, bool must_fit) {
  if (!matris_offered_now(c)) return Rect{};
  const Painter& p = c.p;
  const std::string label = T(c, matris_text::kButton);
  std::string hint = key_hint(c);
  float hint_w = hint.empty() ? 0.0f : hint_width(p, Face::Bold, 13, hint, 1e6f) + 16;
  const float base_w = 26 + 22 + p.measure(Face::Black, 15, label).x + 12;   // the name whole, no hint
  // [KUCUK-2] the longer name first: the hint goes before the name is cut (never in a must_fit row: that one is given up for the row above, where the hint fits)
  // [3.6 J-CILA-UI] also when the name alone does not fit: the hint never takes room from a name that is cut ("Patlatma sko… K" in a
  // 1024x768 replay's left panel)
  if (!must_fit && hint_w > 0 && row.w() < base_w + 8 + hint_w) hint_w = 0.0f;
  if (hint_w <= 0.0f) hint.clear();
  const float want = base_w + (hint_w > 0 ? 8 + hint_w : 0);
  const float w = std::min(row.w(), want);
  if (must_fit && row.w() < want) return Rect{};   // the caller wants the whole name (it has another row to try)
  if (w < std::min(want, 150.0f)) return Rect{};   // no room for the label in this row: the caller tries another (the row above)
  const Rect r = Rect::xywh(row.x0, row.y0, w, row.h());
  const Hit h = hit(c, r, "matris_btn");
  p.rect_filled(r, r.h() * 0.5f, h.hovered || h.focused ? col::kRowHover : rgba(60, 30, 10, 215));
  p.rect_stroke(r, r.h() * 0.5f, 1.8f, look().card_edge);
  icon_grid(p, ImVec2(r.x0 + 20, r.cy()), 14, col::kText, look().card_edge);
  const float tx = r.x0 + 34;
  float hx1 = r.x1 - 10;
  if (hint_w > 0) {
    const Rect hr = Rect::xywh(r.x1 - 8 - hint_w, r.cy() - 11, hint_w, 22);
    p.rect_filled(hr, 6, rgba(11, 16, 48, 200));
    p.rect_stroke(hr, 6, 1.2f, col::kPanelBorder);
    paint_hint_centered(p, hr.center(), Face::Bold, 13, col::kSoft, hint, hint_w - 8);   // [3.5 PS4-12] chips on the PS4, plain text elsewhere
    hx1 = hr.x0 - 6;
  }
  p.text(ImVec2(tx, r.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(label, Face::Black, 15, std::max(10.0f, hx1 - tx)));
  if (h.focused) focus_ring(c, r, r.h() * 0.5f);
  BLT2_TEST_TEXT("matris:chip:" + hint);
  BLT2_TEST_TEXT("matris:label:" + label);   // [KUCUK-2]
  if (h.clicked) matris_open(c, true);
  return r;
}

// a round button (the narrow strips, the phone strip): the grid icon only
Rect draw_matris_round(Ctx& c, ImVec2 center, float d) {
  if (!matris_offered_now(c)) return Rect{};
  const Painter& p = c.p;
  const Rect r = Rect::center_size(center, d, d);
  const Hit h = hit(c, r, "matris_btn");
  p.circle_filled(center, d * 0.5f, with_alpha(h.hovered || h.focused ? col::kRowHover : rgb(60, 30, 10), 0.88f));
  p.circle_stroke(center, d * 0.5f, 1.8f, look().card_edge);
  icon_grid(p, center, d * 0.38f, col::kText, look().card_edge);
  if (h.focused) focus_ring(c, r, d * 0.5f);
  BLT2_TEST_TEXT("matris:chip:round");
  if (h.clicked) matris_open(c, true);
  return r;
}

// ── the card ──
namespace {

struct Geo {
  Rect card;
  bool side_awards = false;   // the awards and the footer in a column right of the table (a low, wide window: a phone in landscape)
  float pad = 20;
};

Geo card_geo(const Ctx& c) {
  Geo g;
  const Frame& f = c.f;
  if (f.mobile_small() && f.portrait()) {
    const float w = std::min(f.w, 560.0f);
    g.card = Rect::xywh(f.w / 2 - w / 2, 24, w, f.h - 24);
    g.pad = 14;
  } else if (f.mobile_small()) {
    g.card = Rect{8, 6, f.w - 8, f.h - 6};
    g.side_awards = true;
    g.pad = 12;
  } else {
    const float w = std::min(f.w - 40, 860.0f), h = std::min(f.h - 30, 700.0f);
    g.card = Rect::xywh(f.w / 2 - w / 2, f.h / 2 - h / 2, w, h);
    g.side_awards = f.h < 480 && f.w > 1.6f * f.h;
    g.pad = f.compact ? 16 : 22;
  }
  return g;
}

void award_chip(Ctx& c, const Rect& r, const MatrisText& title, const MatrisAward& a, int kind, float alpha) {
  const Painter& p = c.p;
  p.rect_filled(r, 14, with_alpha(a.any ? rgb(40, 34, 70) : col::kRow, alpha));
  p.rect_stroke(r, 14, 1.5f, with_alpha(a.any ? look().card_edge : col::kPanelBorder, alpha));
  const float ix = r.x0 + 18;
  if (kind == 0) paint_crown(p, ImVec2(ix + 2, r.cy() + 1), with_alpha(col::kAccent, a.any ? alpha : 0.4f * alpha));
  else if (kind == 1) icon_flame(p, ImVec2(ix + 2, r.cy()), 22);
  else icon_bomb(p, ImVec2(ix + 2, r.cy()), 22, with_alpha(col::kMuted, alpha), look().card_edge);
  const float tx = r.x0 + 40, tw = r.w() - 48;
  const bool one_line = r.h() < 36.0f;
  const std::string head = T(c, title);
  std::string value;
  if (!a.any) {
    value = "\xE2\x80\x94";
  } else {
    char b[48];
    const std::string who = matris_name(c, a.who);
    if (kind == 1) {
      std::snprintf(b, sizeof b, " \xC2\xB7 %s", fmt_int(c, a.value == 1 ? matris_text::kOnce : matris_text::kTimes, a.value).c_str());
      value = who + " \xE2\x86\x92 " + matris_name(c, a.whom) + b;
    } else {
      std::snprintf(b, sizeof b, " \xC2\xB7 %d", a.value);
      value = who + b;
    }
    if (a.others > 0) value += " (+" + std::to_string(a.others) + ")";
  }
  if (one_line) {
    const Rect hr = p.text(ImVec2(tx, r.cy()), Align::LeftCenter, Face::Black, 13, with_alpha(col::kMuted, alpha), p.fit(head, Face::Black, 13, tw * 0.5f));
    p.text(ImVec2(hr.x1 + 8, r.cy()), Align::LeftCenter, Face::Bold, 14, with_alpha(a.any ? col::kText : col::kFaint, alpha),
           p.fit(value, Face::Bold, 14, std::max(20.0f, r.x1 - 10 - hr.x1 - 8)));
  } else {
    p.text(ImVec2(tx, r.y0 + r.h() * 0.32f), Align::LeftCenter, Face::Black, 12.5f, with_alpha(col::kMuted, alpha), p.fit(head, Face::Black, 12.5f, tw));
    p.text(ImVec2(tx, r.y0 + r.h() * 0.70f), Align::LeftCenter, Face::Bold, 14.5f, with_alpha(a.any ? col::kText : col::kFaint, alpha),
           p.fit(value, Face::Bold, 14.5f, tw));
  }
  if (!state().prewarm)
    BLT2_TEST_TEXT("matris:award:" + std::to_string(kind) + ":" + (a.any ? std::to_string(a.who) + ":" + std::to_string(a.whom) + ":" + std::to_string(a.value) + ":" +
                                                                                std::to_string(a.others) + ":" + value
                                                                          : std::string("none")));
}

}  // namespace

void draw_matris_menu(Ctx& c) {
  const Painter& p = c.p;
  const Look& lk = look();
  const UiMatch& mt = c.in.match;
  const MatrisView m = matris_build(mt.karne);
  const UiState& st = state();
  const double e = st.prewarm ? 10.0 : elapsed(c);
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 170));
  const Geo g = card_geo(c);
  const Rect& cr = g.card;
  p.rect_filled(cr.translate(0, 8), 24, col::kBg);
  p.rect_filled(cr, 24, col::kPanelSolid);
  p.rect_stroke(cr, 24, 3, lk.card_edge);
  const float pad = g.pad;
  // the header: bomb + title, the round pill on the right
  const float hy = cr.y0 + pad + 16;
  icon_bomb(p, ImVec2(cr.x0 + pad + 14, hy), 30, col::kText, lk.card_edge);
  char rb[32];
  std::snprintf(rb, sizeof rb, T(c, matris_text::kRound), std::max(1, m.round_now));
  const float pw = p.measure(Face::Black, 15, rb).x + 26;
  const Rect pill = Rect::xywh(cr.x1 - pad - pw, hy - 15, pw, 30);
  if (m.live && m.round_now > 0) {
    p.rect_filled(pill, 15, rgba(11, 16, 48, 220));
    p.rect_stroke(pill, 15, 1.5f, col::kPanelBorder);
    p.text(pill.center(), Align::CenterCenter, Face::Black, 15, col::kSoft, rb);
    BLT2_TEST_TEXT(std::string("matris:round:") + rb);
  }
  const float title_size = cr.w() < 460 ? 21.0f : 26.0f;
  p.text(ImVec2(cr.x0 + pad + 36, hy), Align::LeftCenter, Face::Display, title_size, col::kText,
         p.fit(T(c, matris_text::kTitle), Face::Display, title_size, pill.x0 - 10 - (cr.x0 + pad + 36)));
  // the regions: table, awards, footer
  const float footer_h = 44, award_h = g.side_awards ? 46.0f : (cr.w() < 620 ? 44.0f : 52.0f);
  const bool stacked_awards = !g.side_awards && cr.w() < 620;
  Rect table{cr.x0 + pad, hy + 26, cr.x1 - pad, cr.y1 - pad - footer_h - 10};
  Rect awards{};
  if (g.side_awards) {
    const float aw = std::clamp(cr.w() * 0.30f, 180.0f, 270.0f);
    awards = Rect{cr.x1 - pad - aw, table.y0, cr.x1 - pad, cr.y1 - pad - footer_h - 10};
    table.x1 = awards.x0 - 12;
  } else {
    const float ah = stacked_awards ? 3 * award_h + 2 * 8 : award_h;
    awards = Rect{table.x0, table.y1 - ah, table.x1, table.y1};
    table.y1 = awards.y0 - 12;
  }
  // the table's grid: the name column, n cells, the total column; rows: header, n players, [diğer], patladı
  const int n = std::max(0, m.n);
  const int rows = n + (m.has_other ? 1 : 0) + 2;
  const float head_w0 = std::clamp(table.w() * (table.w() < 520 ? 0.33f : 0.26f), lk.head_min, lk.head_max);   // a phone: names before cell width
  float cell = std::min((table.w() - head_w0) / (float(n) + lk.total_w_k + 0.2f), table.h() / (float(rows) - 0.25f));
  cell = std::clamp(cell, lk.cell_min, lk.cell_max);
  const float total_w = cell * lk.total_w_k;
  // the name column takes what the cells leave (long names), the whole table is centred
  const float head_w = std::clamp(table.w() - cell * float(n) - total_w - 8, lk.head_min, std::max(lk.head_min, lk.head_max + 60));
  const float tw = head_w + cell * float(n) + 8 + total_w;
  const float tx0 = table.x0 + std::max(0.0f, (table.w() - tw) * 0.5f);
  const float corner_size = std::min(12.5f, cell * 0.36f + 4);
  const float hdr_h = std::max(std::clamp(cell * 0.85f, 24.0f, 40.0f), p.block_height(T(c, matris_text::kCorner), Face::Bold, corner_size, head_w - 10) + 6);
  const float gy0 = table.y0 + 4;
  const float col0 = tx0 + head_w;
  auto cell_rect = [&](int row, int col) {   // row 0 = the first player; col n = the total column
    const float x = col < n ? col0 + cell * float(col) : col0 + cell * float(n) + 8;
    const float w = col < n ? cell : total_w;
    return Rect::xywh(x + 2, gy0 + hdr_h + cell * float(row) + 2, w - 4, cell - 4);
  };
  if (!g.side_awards && n >= 2 && m.live) {   // the awards follow the table (a tall window leaves room under it)
    const float used = hdr_h + cell * float(rows - 1) + 4;
    const float lift = table.h() - used - 6;
    if (lift > 0) awards = awards.translate(0, -lift);
  }
  if (n < 2 || !m.live) {
    p.text_block(ImVec2(table.cx(), table.cy() - 10), T(c, matris_text::kEmpty), Face::Bold, 16, col::kMuted, table.w(), true);
  } else {
    // header row: the corner label, the victims' badges, the flame
    p.text_block(ImVec2(tx0, gy0 + 2), T(c, matris_text::kCorner), Face::Bold, corner_size, col::kMuted, head_w - 10, false, 0);
    const float br = std::min(cell * 0.34f, 13.0f);
    for (int v = 0; v < n; ++v) badge(c, v, ImVec2(col0 + cell * (float(v) + 0.5f), gy0 + hdr_h * 0.5f), br, st.matris_gone[size_t(v)] ? 0.5f : 1.0f, true);
    icon_flame(p, ImVec2(col0 + cell * float(n) + 8 + total_w * 0.5f, gy0 + hdr_h * 0.5f), std::min(26.0f, cell * 0.62f));
    // the player rows
    const float name_size = std::clamp(cell * 0.36f, 12.5f, 16.0f);
    int idx = 0;
    for (int k = 0; k < n; ++k) {
      const float ry = gy0 + hdr_h + cell * float(k);
      const float rcy = ry + cell * 0.5f;
      if (k % 2 == 0) p.rect_filled(Rect{tx0, ry, col0 + cell * float(n) + 8 + total_w, ry + cell}, 8, rgba(255, 255, 255, 8));
      const uint8_t gone = st.matris_gone[size_t(k)];
      const float a = gone ? 0.55f : 1.0f;
      badge(c, k, ImVec2(tx0 + br + 4, rcy), br, a, false);
      float nx = tx0 + br * 2 + 12;
      const float nx1 = col0 - 6;
      // the tags at the end of the name: crown (the leader), "sen", "koptu" / "çıktı"
      std::string tag_you = k == matris_own(c) ? T(c, matris_text::kYou) : "";
      std::string tag_gone = gone == 2 ? c.T("çıktı", "left") : gone == 1 ? c.T("koptu", "dropped") : "";
      const float you_w = tag_you.empty() ? 0.0f : p.measure(Face::Black, 11.5f, tag_you).x + 12;
      const float gone_w = tag_gone.empty() ? 0.0f : p.measure(Face::Bold, 12, tag_gone).x + 6;
      const bool crown = m.leader == k;
      const float crown_w = crown ? 28.0f : 0.0f;
      const float room = std::max(24.0f, nx1 - nx - you_w - gone_w - crown_w - (you_w > 0 ? 4 : 0));
      const std::string name = matris_name(c, k);
      const Rect nr = p.text(ImVec2(nx, rcy), Align::LeftCenter, Face::Black, name_size, with_alpha(col::kText, a), p.fit(name, Face::Black, name_size, room));
      nx = nr.x1 + 6;
      if (crown) {
        float hop = 0;
        if (e > lk.hop_t0 && e < lk.hop_t0 + lk.hop_len) hop = -lk.hop_h * float(std::sin(3.14159265 * (e - lk.hop_t0) / lk.hop_len));
        paint_crown(p, ImVec2(nx + 12, rcy + hop), col::kAccent);
        nx += crown_w;
        BLT2_TEST_TEXT("matris:crown:" + std::to_string(k));
      }
      if (!tag_you.empty()) {
        const Rect yr = Rect::xywh(nx, rcy - 10, you_w, 20);
        p.rect_filled(yr, 10, col::kAccent);
        p.text(yr.center(), Align::CenterCenter, Face::Black, 11.5f, col::kOnAccent, tag_you);
        nx = yr.x1 + 4;
        BLT2_TEST_TEXT("matris:you:" + std::to_string(k));
      }
      if (!tag_gone.empty()) {
        p.text(ImVec2(nx, rcy), Align::LeftCenter, Face::Bold, 12, col::kRedText, tag_gone);
        BLT2_TEST_TEXT("matris:gone:" + std::to_string(k) + ":" + tag_gone);
      }
      BLT2_TEST_TEXT("matris:name:" + std::to_string(k) + ":" + name);
      for (int v = 0; v < n; ++v, ++idx) {
        const Rect r = cell_rect(k, v);
        const float ca = std::clamp(float((e - lk.stagger_s * double(idx)) / lk.fade_s), 0.0f, 1.0f);
        const int cnt = m.cell[size_t(k)][size_t(v)];
        BLT2_TEST_TEXT("matris:cell:" + std::to_string(k) + ":" + std::to_string(v) + ":" + std::to_string(cnt));
        if (ca <= 0.0f) continue;
        const float fs = std::clamp(cell * 0.42f, 12.0f, 19.0f);
        char num[8];
        std::snprintf(num, sizeof num, "%d", cnt);
        if (v == k) {   // by one's own bomb: dashed box, a small bomb, the count
          p.dashed_rrect(r, 7, with_alpha(lk.self_edge, ca), 1.6f, 4, 3);
          if (cnt > 0) {
            icon_bomb(p, ImVec2(r.x0 + r.w() * 0.30f, r.cy()), std::min(16.0f, r.w() * 0.42f), with_alpha(col::kMuted, ca), lk.card_edge);
            p.text(ImVec2(r.x0 + r.w() * 0.68f, r.cy()), Align::CenterCenter, Face::Black, fs * 0.9f, with_alpha(col::kText, ca), num);
          } else {
            icon_bomb(p, r.center(), std::min(14.0f, r.w() * 0.38f), with_alpha(col::kFaint, 0.5f * ca), with_alpha(col::kFaint, 0.5f * ca));
          }
          continue;
        }
        const int heat = matris_heat(cnt);
        if (heat == 0) {
          p.rect_filled(r, 7, with_alpha(lk.zero_bg, ca));
          p.circle_filled(r.center(), 2.2f, with_alpha(lk.zero_dot, ca));
          continue;
        }
        const ImU32 bg = heat == 1 ? lk.heat1_bg : heat == 2 ? lk.heat2_bg : lk.heat3_bg;
        const ImU32 fg = heat == 1 ? lk.heat1_fg : heat == 2 ? lk.heat2_fg : lk.heat3_fg;
        p.rect_filled(r, 7, with_alpha(bg, ca));
        p.text(r.center(), Align::CenterCenter, Face::Black, fs, with_alpha(fg, ca), num);
      }
      // the row total (kills of others)
      const Rect tr = cell_rect(k, n);
      char tot[8];
      std::snprintf(tot, sizeof tot, "%d", int(m.kills[size_t(k)]));
      p.rect_filled(tr, 7, rgba(11, 16, 48, 200));
      p.text(tr.center(), Align::CenterCenter, Face::Black, std::clamp(cell * 0.42f, 12.0f, 19.0f), m.kills[size_t(k)] ? col::kText : col::kFaint, tot);
      BLT2_TEST_TEXT("matris:kills:" + std::to_string(k) + ":" + std::to_string(m.kills[size_t(k)]));
    }
    int row = n;
    // the "diğer" row: deaths with no player cause (only when there are some)
    if (m.has_other) {
      const float rcy = gy0 + hdr_h + cell * (float(row) + 0.5f);
      const Rect bx = Rect::center_size(ImVec2(tx0 + br + 4, rcy), br * 1.6f, br * 1.6f);
      p.rect_filled(bx, 3, col::kGreyDot);
      p.rect_stroke(bx, 3, 1.4f, col::kInk);
      const Rect lr = p.text(ImVec2(tx0 + br * 2 + 12, rcy), Align::LeftCenter, Face::Black, name_size, col::kSoft, T(c, matris_text::kOther));
      if (p.measure(Face::Bold, 12, T(c, matris_text::kOtherHint)).x <= col0 - 6 - lr.x1 - 6)   // the hint only where it fits whole
        p.text(ImVec2(lr.x1 + 6, rcy), Align::LeftCenter, Face::Bold, 12, col::kFaint, T(c, matris_text::kOtherHint));
      int sum = 0;
      for (int v = 0; v < n; ++v) {
        const Rect r = cell_rect(row, v);
        const int cnt = m.other[size_t(v)];
        sum += cnt;
        BLT2_TEST_TEXT("matris:other:" + std::to_string(v) + ":" + std::to_string(cnt));
        p.rect_filled(r, 7, col::kRow);
        if (cnt == 0) {
          p.circle_filled(r.center(), 2.2f, lk.zero_dot);
        } else {
          char num[8];
          std::snprintf(num, sizeof num, "%d", cnt);
          p.text(r.center(), Align::CenterCenter, Face::Black, std::clamp(cell * 0.42f, 12.0f, 19.0f), col::kSoft, num);
        }
      }
      (void)sum;
      ++row;
    }
    // the "patladı" row: how often each player was blown up (every cause)
    {
      const float ry = gy0 + hdr_h + cell * float(row);
      p.line(ImVec2(tx0, ry + 1), ImVec2(col0 + cell * float(n), ry + 1), 1.5f, col::kPanelBorder);
      const float rcy = ry + cell * 0.5f;
      icon_skull(p, ImVec2(tx0 + br + 4, rcy), std::min(26.0f, br * 2.2f), col::kSoft);
      p.text(ImVec2(tx0 + br * 2 + 12, rcy), Align::LeftCenter, Face::Black, name_size, col::kSoft, T(c, matris_text::kDied));
      for (int v = 0; v < n; ++v) {
        const Rect r = cell_rect(row, v);
        char num[8];
        std::snprintf(num, sizeof num, "%d", int(m.died[size_t(v)]));
        p.text(r.center(), Align::CenterCenter, Face::Black, std::clamp(cell * 0.42f, 12.0f, 19.0f), m.died[size_t(v)] ? col::kText : col::kFaint, num);
        BLT2_TEST_TEXT("matris:died:" + std::to_string(v) + ":" + std::to_string(m.died[size_t(v)]));
      }
    }
  }
  // the awards
  {
    const float aa = std::clamp(float((e - 0.2) / 0.25), 0.0f, 1.0f);
    const MatrisAward* list[3] = {&m.top, &m.feud, &m.self};
    const MatrisText titles[3] = {matris_text::kTop, matris_text::kFeud, matris_text::kSelf};
    for (int i = 0; i < 3; ++i) {
      Rect r;
      if (g.side_awards || stacked_awards) {
        r = Rect::xywh(awards.x0, awards.y0 + float(i) * (award_h + 8), awards.w(), award_h);
      } else {
        const float w = (awards.w() - 16) / 3.0f;
        r = Rect::xywh(awards.x0 + float(i) * (w + 8), awards.y0, w, award_h);
      }
      award_chip(c, r, titles[i], *list[i], i, n >= 2 && m.live ? aa : 1.0f);
    }
  }
  // the footer: the legend and Geri
  {
    const float fy = cr.y1 - pad - footer_h * 0.5f;
    const std::string back = T(c, matris_text::kBack);
    const float bw = std::max(110.0f, p.measure(Face::Black, 16, back).x + 56);
    const Rect br = Rect::xywh(cr.x1 - pad - bw, fy - footer_h * 0.5f, bw, footer_h);
    const Rect box = Rect::center_size(ImVec2(cr.x0 + pad + 11, fy), 20, 18);
    p.dashed_rrect(box, 5, lk.self_edge, 1.4f, 4, 3);
    const float lx = box.x1 + 8;
    const float lw = br.x0 - 12 - lx;
    if (lw > 60) {
      const std::string legend = T(c, matris_text::kLegend);
      if (p.measure(Face::Bold, 13, legend).x <= lw) p.text(ImVec2(lx, fy), Align::LeftCenter, Face::Bold, 13, col::kMuted, legend);
      else p.text_block(ImVec2(lx, fy - 15), legend, Face::Bold, 12, col::kMuted, lw, false, 15);
    }
    const Hit h = hit(c, br, "matris_back", true, true);
    p.rect_filled(br, footer_h * 0.5f, h.hovered || h.focused ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
    p.rect_stroke(br, footer_h * 0.5f, h.focused || h.hovered ? 3.0f : 1.5f, h.focused || h.hovered ? col::kFocus : col::kPanelBorder);
    paint_icon(p, ImVec2(br.x0 + 24, br.cy()), Icon::Back, 18, col::kText);
    p.text(ImVec2(br.x0 + 42, br.cy()), Align::LeftCenter, Face::Black, 16, col::kText, back);
    if (h.clicked || back_pressed()) {
      matris_close(c);
    } else if (!state().prewarm && c.in.state == AppState::MatchMenu && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {   // Tab: back to the game, as in the menu
      state().matris_menu = false;
      state().matris_direct = false;
      state().want_default_focus = true;
      c.emit(UiActionKind::MenuClose);
    }
  }
  BLT2_TEST_TEXT("matris:card:" + std::to_string(n) + (m.has_other ? ":other" : ""));
}

}  // namespace blt2::ui::overlay
