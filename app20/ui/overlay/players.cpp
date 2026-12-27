// app20/ui/overlay/players.cpp -- the left panel (SPEC 1; U3_PLAN 2.2): one row per seat in the game's own HUD order;
// fixed bomber colours by seat (= DS aid; [v3.1 NAME-SEAT] match.roster is by seat, its members' lobby slots differ
// when the stations associated out of slot order); name, ping or the quality dot, "CPU" for computer bombers, "koptu"
// dimmed for a dropped player (K1 statue). Party variant: P1-P8 with the input device. Owner: track B.
// [v22-s1] V22-TEAMS (21 Oct: one list instead of an upper and a lower screen part, grouped
// when a team game is chosen): ONE list from the top (the "Alt ekran" split is gone); in a team battle
// (match.ram.teams, read from the game's RAM on every screen) the seats are grouped under "Takım 1..4" headings, only
// teams with members, players without a team last under "Takımsız"; colours unchanged.
// Task E (V21-OK): on the round-end waiting screen the right-hand status is the seat's A mark instead (a green check =
// pressed, a gently pulsing yellow clock = waiting); "koptu" rows keep their look.
// [v3 T1] F1 (ruling 69): ok_countdown_on / ok_countdown_secs feed the round-start countdown card (toast.cpp).
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

std::vector<int> seats(const Ctx& c) {
  const UiMatch& m = c.in.match;
  std::vector<int> v;
  if (m.ram.valid && m.ram.n_players >= 2 && m.ram.n_players <= kMaxPlayers) {
    for (int s = 0; s < m.ram.n_players; ++s) v.push_back(s);
    return v;
  }
  for (int s = 0; s < kMaxPlayers; ++s) {
    const bool present = m.kind == MatchKind::Party ? (s == 0 || c.in.party.slots[size_t(s)].joined) : m.roster[size_t(s)].present;
    if (present) v.push_back(s);
  }
  if (v.empty()) v.push_back(0);
  return v;
}

int hud_row(const Ctx& c, int slot) {
  const UiRamSlot& rs = c.in.match.ram.slot[size_t(slot)];
  if (c.in.match.ram.valid && rs.valid) return rs.hud_row != 0 ? 1 : 0;
  return slot >= 4 ? 1 : 0;
}

SeatStatus seat_status(const Ctx& c, int slot) {
  const UiMatch& m = c.in.match;
  SeatStatus st;
  st.cpu = seat_is_cpu(c, slot);   // [KARNE-CPU] a seat a present room member holds is never "CPU" (the RAM kind byte can read so for a frame)
  if (m.kind == MatchKind::Party) {
    const UiPartySlot& ps = c.in.party.slots[size_t(slot)];
    if (st.cpu && !ps.joined && slot != 0) {
      st.text = "CPU", st.col = col::kMuted;
      return st;
    }
    char b[32];
    // [CILA2-UI] CILAUI K3: a Switch has no keyboard; the app still reports P1 as keyboard (+ pad) there (app_state.cpp), so the row
    // names the pad, as Parti Modu's card does (party.cpp SWP-4)
    const bool sw_keys = pad_only(c.in.platform) && (   // [3.5 PS4-12] the PS4 too
                         ps.device == DeviceKind::Keyboard || ps.device == DeviceKind::KeyboardAndPad ||
                                                     (ps.device == DeviceKind::None && slot == 0));
    switch (sw_keys ? DeviceKind::Pad : ps.device) {
      case DeviceKind::Keyboard: st.text = c.T("Klavye", "Keyboard"); break;
      case DeviceKind::KeyboardAndPad: st.text = c.T("Klavye + kontrolcü", "Keys + pad"); break;
      case DeviceKind::Pad:
        std::snprintf(b, sizeof b, c.T("Kontrolcü %d", "Pad %d"), ps.pad_number > 0 ? ps.pad_number : slot + 1);
        st.text = b;
        break;
      case DeviceKind::None: st.text = slot == 0 ? c.T("Klavye", "Keyboard") : c.T("boş", "empty"); break;
    }
    st.col = col::kMuted;
    return st;
  }
  if (st.cpu) {
    st.text = "CPU", st.col = col::kMuted;
    return st;
  }
  const UiMember& mem = m.roster[size_t(slot)];
  if (mem.present && mem.conn == MemberConn::Gone) {
    st.text = mem.left ? c.T("çıktı", "left") : c.T("koptu", "dropped"), st.col = col::kRedText, st.gone = true;   // [3.5 VI-1]
    return st;
  }
  if (m.kind != MatchKind::Room) return st;  // single player: no network, nothing on the right
  const int rtt = mem.is_me ? m.own_rtt_ms : mem.rtt_ms;  // own ping from the wmnet client stats
  if (rtt > 0 || (mem.is_me && rtt == 0)) {
    char b[24];
    std::snprintf(b, sizeof b, "%d ms", rtt);
    st.text = b;
    st.col = rtt_color(float(rtt));
    return st;
  }
  // no per-member RTT yet (the additive lobby field, PLAN 8.1 ruling 37): the quality dot from the member state
  st.dot_only = true;
  st.dot = mem.conn == MemberConn::Connected ? col::kGreen : mem.conn == MemberConn::Slow ? col::kYellow : col::kGreyDot;
  if (mem.conn == MemberConn::Slow) st.text = c.T("yavaş", "slow"), st.col = col::kYellow;
  return st;
}

// [v3.1 B9] (ruling 101, "visible to everybody") the relay's slows-the-room mark of a seat: only real, connected players
// of a room match carry one (a CPU, a dropped player and a V22 virtual player never do)
int slow_level(const Ctx& c, int slot) {
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room || slot < 0 || slot >= kMaxPlayers) return 0;
  const UiMember& mem = m.roster[size_t(slot)];
  if (!mem.present || mem.conn == MemberConn::Gone || mem.owner_slot >= 0) return 0;
  if (seat_is_cpu(c, slot)) return 0;
  return std::clamp(mem.slow, 0, 2);
}

// a small Wi-Fi mark: yellow = the room waits for this player now and then, orange = often
void paint_slow_mark(const Ctx& c, ImVec2 center, int level, float size, float alpha) {
  const ImU32 col = level >= 2 ? rgb(255, 138, 61) : col::kYellow;
  paint_icon(c.p, center, Icon::Wifi, size, with_alpha(col, alpha));
}

// the notice for the player himself (toast.cpp) is due while his own seat is marked
bool slow_notice_due(const Ctx& c) {
  const int own = own_seat(c);
  return own >= 0 && slow_level(c, own) > 0;
}

int colour_slot(const Ctx& c, int slot) {
  const UiTeams& t = c.in.match.ram.teams;
  if (!t.on || slot < 0 || slot >= kMaxPlayers) return slot;
  const int team = t.team[size_t(slot)];
  if (team < 0 || team >= 4) return slot;
  for (int s = 0; s < slot; ++s)
    if (t.team[size_t(s)] == team) return s;
  return slot;
}

OkMark ok_mark(const Ctx& c, int slot) {
  const UiOkWait& ok = c.in.match.ok_wait;
  if (!ok.active || slot < 0 || slot >= kMaxPlayers) return OkMark::None;
  // [v22-party] a V22 virtual player copies the host's flag and decides nothing (V22_S1 S1-1): no mark
  if (c.in.match.roster[size_t(slot)].present && c.in.match.roster[size_t(slot)].owner_slot >= 0) return OkMark::None;
  return ok.mark[size_t(slot)];
}

int own_seat(const Ctx& c) {
  const UiMatch& m = c.in.match;
  if (m.kind == MatchKind::Room) {
    for (int s = 0; s < kMaxPlayers; ++s) {
      if (m.roster[size_t(s)].present && m.roster[size_t(s)].is_me) return s;
    }
    return -1;
  }
  return std::clamp(m.ram.own_slot, 0, kMaxPlayers - 1);
}

bool ok_countdown_on(const Ctx& c) { return c.in.match.ok_wait.active && c.in.match.ok_wait.countdown_s >= 0.0f; }

int ok_countdown_secs(const Ctx& c) {
  const float s = c.in.match.ok_wait.countdown_s;
  if (!(s > 0.0f)) return 0;   // 0 at the deadline (kept until the screen changes); never negative
  return int(std::ceil(std::min(s, 999.0f)));
}

bool ok_reminder_due(const Ctx& c) {
  const int own = own_seat(c);
  // F1 (ruling 69): while the round-start countdown runs it replaces the "press A" reminder (one message, not two)
  return own >= 0 && c.in.match.ok_wait.active && !ok_countdown_on(c) && c.in.match.ok_wait.seconds >= 4.0f &&
         ok_mark(c, own) == OkMark::Waiting;
}

void paint_ok_mark(const Ctx& c, ImVec2 center, OkMark m, float size, float alpha) {
  if (m == OkMark::Pressed) {
    paint_icon(c.p, center, Icon::Check, size, with_alpha(col::kGreen, alpha));
  } else if (m == OkMark::Waiting) {
    const float pulse = 0.6f + 0.4f * (0.5f + 0.5f * std::sin(float(c.time()) * 3.5f));   // gentle, ~0.55 Hz
    paint_icon(c.p, center, Icon::Clock, size, with_alpha(col::kYellow, alpha * pulse));
  }
}

SeatMarks seat_marks(const Ctx& c, int slot) {
  const UiMatch& m = c.in.match;
  SeatMarks k;
  k.st = seat_status(c, slot);
  k.cs = colour_slot(c, slot);   // [v22-polish-1] V-4: the team's colour in a team battle
  k.edge = k.cs == 1 ? rgb(135, 144, 181) : col::kInk;
  const UiRamSlot& rs = m.ram.slot[size_t(slot)];
  k.dead = m.ram.valid && rs.valid && !rs.alive;
  k.carrier = key_carrier(c, slot);   // [ANAHTAR-HUD, design B3]
  const bool gone = k.st.gone;
  k.ok = gone ? OkMark::None : ok_mark(c, slot);   // task E: "koptu" keeps its look
  k.bets = gone ? 0 : bahis_count(c, slot);         // [v3.1 B13]
  k.slow = gone ? 0 : slow_level(c, slot);          // [v3.1 B9]
  // [v3-voice] [v3-voice2] rulings 75 and 77: one microphone per device, so a party's players carry their device's marks (voice_slot_of);
  // this device's seats keep a microphone while "Hep açık" is on
  const int vslot = m.roster[size_t(slot)].present ? voice_slot_of(m.roster[size_t(slot)], m.roster[size_t(slot)].slot) : -1;   // [v3.1 NAME-SEAT] lobby slots
  if (c.in.voice.available && m.kind == MatchKind::Room && !gone && vslot >= 0 && vslot < kMaxPlayers) {   // [3.7 X-GIRIS H-106] -1: a newcomer whose voice seat is not known
    const UiMember* vm = roster_member_of_slot(m, vslot);
    const bool mine = vm && vm->is_me;
    const UiVoiceSeat& vs = c.in.voice.seats[size_t(vslot)];
    const bool speaking = mine ? c.in.voice.talking : vs.speaking;
    const bool muted = !mine && vs.muted;
    const bool open = mine && c.in.voice.enabled && c.in.voice.always_on;
    const bool deaf = mine && c.in.voice.enabled && !c.in.voice.can_talk;   // [v3-switch-voice] listens only (no microphone)
    k.mic = speaking || muted || open || deaf;
    k.mic_speaking = speaking;
    k.mic_off = muted || deaf;
  }
  // [v3.1 B13 / BAHIS2 / BAHIS3] this device's picks on the seat and the pad cursors on it
  const std::vector<BahisLocal> locals = bahis_locals(c);
  k.n_locals = locals.size();
  for (const BahisLocal& l : locals) {
    const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
    if (pb && pb->pick == slot) k.picks.push_back(SeatPick{l.index, pb->pts, bahis_pick_cs(locals.size(), colour_slot(c, l.seat))});
    if (bahis_cursor_of(c, l.index) == slot) k.cursors.push_back(l);
  }
  return k;
}

namespace {

#if BLT2_UI_TEST_HOOKS
std::string name_for_dot(const Ctx& c, int slot) { return seat_name(c, slot, false); }
#endif

void seat_row(Ctx& c, const Rect& r, int slot) {
  const Painter& p = c.p;
  const SeatMarks k = seat_marks(c, slot);
  const SeatStatus& st = k.st;
  const UiMatch& m = c.in.match;
  const bool me = m.kind == MatchKind::Room ? m.roster[size_t(slot)].is_me : slot == std::max(0, m.ram.own_slot);
  const bool bet = bahis_ui_on(c);   // [v3.1 BAHIS3] the bet shows: bots carry their colour in the name, the own row a "sen" tag (no yellow border)
  const bool dead = k.dead;
  const float a = st.gone ? 0.45f : 1.0f;
  p.rect_filled(r, 12, with_alpha(col::kRow, a));
  // [ANAHTAR-HUD, design B3] the key carrier's row: gold fill and edge (the key itself sits at the right end below)
  const bool carrier = k.carrier;
  if (carrier) {
    p.rect_filled(r, 12, with_alpha(col::kAccent, 0.20f * a));
    p.rect_stroke(r, 12, 2.0f, with_alpha(col::kAccent, a));
  }
  if (me && !bet) p.rect_stroke(r, 12, 1.5f, with_alpha(col::kFocus, 0.7f * a));   // [BAHIS3] while the bet shows the own row is tagged "sen" instead
  // [v3.1 B13] the own pick of this round: a green outline and a "seçimin" badge after the name (the picks on a seat are counted
  // next to its name below); [v3.1 BAHIS2] also the picks of this device's party guests; [BAHIS3] the pad cursor of each local
  // player is a FILLED violet row with a pointer (the strongest thing in the list; the own-row marker is no longer a yellow border)
  struct Badge {
    std::string full, shorter;
    ImU32 fill, ink;
  };
  // [3.6 D-SONAN, O-016] a Party's picks wear the picker's seat colour (the single player's stay green); the black bomber's outline is its light ring
  auto pick_fill = [](const SeatPick& pk) { return pk.cs >= 0 ? player_border(pk.cs) : col::kGreen; };
  auto pick_ink = [](const SeatPick& pk) { return pk.cs == 2 || pk.cs == 3 ? col::kText : col::kInk; };
  std::vector<Badge> badges;
  float cur_shift = 0;
  {
    for (const SeatPick& pk : k.picks) {
      char f[48], sh[24];
      if (k.n_locals > 1) {
        std::snprintf(f, sizeof f, c.T("P%d seçimi · %d puan", pk.pts == 1 ? "P%d pick · %d pt" : "P%d pick · %d pts"), pk.local + 1, pk.pts);
        std::snprintf(sh, sizeof sh, c.T("P%d seçimi", "P%d pick"), pk.local + 1);
      } else {
        std::snprintf(f, sizeof f, c.T("seçimin · %d puan", pk.pts == 1 ? "your pick · %d pt" : "your pick · %d pts"), pk.pts);
        std::snprintf(sh, sizeof sh, "%s", c.T("seçimin", "your pick"));
      }
      badges.push_back(Badge{f, sh, pick_fill(pk), pick_ink(pk)});
      if (!state().prewarm) BLT2_TEST_TEXT("pickdot:" + std::to_string(pk.local) + ":" + std::to_string(slot) + ":" + std::to_string(pk.cs));   // ui_host checks: local player -> picked seat -> colour slot (-1 green)
    }
    // the outline: one green ring for a single player; a Party's picks each wear their own colour, the next one inside the first
    for (size_t i = 0; i < k.picks.size(); ++i) p.rect_stroke(i == 0 ? r : r.shrink2(3.0f * float(i), 3.0f * float(i)), i == 0 ? 12 : 10, 2.5f, with_alpha(pick_fill(k.picks[i]), a));
    if (!k.cursors.empty()) {
      p.rect_filled(r, 12, kBahisCursorFill);
      p.rect_stroke(r, 12, 3.0f, col::kFocusPurple);
      p.rect_stroke(r.shrink2(3, 3), 10, 1.5f, rgba(255, 255, 255, 150));
      cur_shift = 16;
      const float n = float(k.cursors.size()), ps = k.cursors.size() > 1 ? 11.0f : 14.0f;
      for (size_t i = 0; i < k.cursors.size(); ++i) {
        const float oy = (float(i) - (n - 1) * 0.5f) * (ps + 1);
        const int cs2 = colour_slot(c, k.cursors[i].seat);
        paint_bahis_pointer(c, ImVec2(r.x0 + 16, r.cy() + oy), ps, k.cursors.size() > 1 ? player_col(cs2) : col::kText,
                            k.cursors.size() > 1 ? (cs2 == 1 ? rgb(135, 144, 181) : col::kInk) : col::kInk);
      }
    }
  }
  const ImVec2 dc(r.x0 + 20 + cur_shift, r.cy());
  const int cs = k.cs;
  if (!state().prewarm) BLT2_TEST_TEXT("dot:" + std::to_string(slot) + ":" + std::to_string(cs) + ":" + name_for_dot(c, slot));   // [BAHIS3] ui_host checks: seat -> colour slot (+ the name on the row)
  if (!state().prewarm) BLT2_TEST_TEXT("status:" + std::to_string(slot) + ":" + st.text);   // [CILA2-UI] ui_host checks: the row's state word
  p.circle_filled(dc, 9, with_alpha(player_col(cs), dead ? 0.35f * a : a));
  p.circle_stroke(dc, 9, 2, with_alpha(k.edge, a));
  if (dead) {
    p.line(ImVec2(dc.x - 5, dc.y - 5), ImVec2(dc.x + 5, dc.y + 5), 2, with_alpha(col::kText, a));
    p.line(ImVec2(dc.x + 5, dc.y - 5), ImVec2(dc.x - 5, dc.y + 5), 2, with_alpha(col::kText, a));
  }
  float right_w = 0;
  const OkMark mark = k.ok;
  if (mark != OkMark::None) {
    right_w = 30;
    paint_ok_mark(c, ImVec2(r.x1 - 20, r.cy()), mark, 20);
  } else if (st.dot_only) {
    right_w = 22 + (st.text.empty() ? 0.0f : p.measure(Face::Bold, 14, st.text).x + 6);
    const ImVec2 qd(r.x1 - 18, r.cy());
    p.circle_filled(qd, 9, with_alpha(st.dot, 0.2f * a));
    p.circle_filled(qd, 5, with_alpha(st.dot, a));
    if (!st.text.empty()) p.text(ImVec2(qd.x - 12, r.cy()), Align::RightCenter, Face::Bold, 14, with_alpha(st.col, a), st.text);
  } else if (!st.text.empty()) {
    right_w = p.measure(Face::Bold, 14, st.text).x + 12;
    p.text(ImVec2(r.x1 - 12, r.cy()), Align::RightCenter, Face::Bold, 14, with_alpha(st.col, a), st.text);
  }
  // [ANAHTAR-HUD] the key at the row's right end, left of the status word / mark; the voice, slow and bet marks move left of it. It moves
  // with the carrier in the same frame (the row is drawn from this frame's match.karne.key_holders)
  if (carrier) {
    paint_key(p, ImVec2(r.x1 - right_w - 19, r.cy()), 26, col::kAccent, col::kInk, a);
    right_w += 32;
    if (!state().prewarm) BLT2_TEST_TEXT("key:" + std::to_string(slot) + ":row");   // ui_host checks
  }
  // [v3.1 B13] Ölüler Bahsi: how many picked this (alive) player, shown to everybody
  if (k.bets > 0) {
    paint_bahis_count(c, ImVec2(r.x1 - right_w - 16, r.cy()), k.bets, 22, a);
    right_w += 30;
  }
  // [v3.1 B9] the slows-the-room mark, next to the status (everybody sees it, ruling 101)
  if (k.slow > 0) {
    paint_slow_mark(c, ImVec2(r.x1 - right_w - 16, r.cy()), k.slow, 18, a);
    right_w += 26;
  }
  // [v3-voice] the voice mark left of the status: a green microphone while the seat speaks (this device: while it transmits), a
  // struck-through one when this device muted it or listens only; dim green while "Hep açık" is on
  if (k.mic) {
    const bool speaking = k.mic_speaking, off = k.mic_off;
    const float pulse = speaking ? 0.7f + 0.3f * (0.5f + 0.5f * std::sin(float(c.time()) * 9.0f)) : 1.0f;
    const ImVec2 ic(r.x1 - right_w - 16, r.cy());
    const ImU32 mc = speaking ? col::kGreen : (off ? col::kMuted : with_alpha(col::kGreen, 0.55f));
    paint_icon(p, ic, off ? Icon::MicOff : Icon::Mic, 18, with_alpha(mc, pulse * a));
    right_w += 26;
  }
  const std::string name = bet ? bahis_seat_name(c, slot) : seat_name(c, slot, false);
  if (bet && !state().prewarm) BLT2_TEST_TEXT("row:" + name);   // [BAHIS3] ui_host checks
  // [v3.1 BAHIS3] tags after the name: "sen" on the own row while the bet shows, "seçimin · N puan" on the picked row
  const float nx = r.x0 + 38 + cur_shift;
  float name_w = r.w() - 38 - cur_shift - right_w - 10;
  struct Pill {
    std::string text;
    ImU32 fill, ink;
    float w;
    bool pick = false;   // a "seçimin" / "P2 seçimi" badge (its short text is used when the row is tight)
  };
  std::vector<Pill> pills;
  auto pill_w = [&](const std::string& t) { return p.measure(Face::Black, 12, t).x + 14; };
  if (me && bet) pills.push_back(Pill{c.T("sen", "you"), rgb(58, 74, 140), col::kText, 0});
  for (const Badge& bd : badges) pills.push_back(Pill{bd.full, bd.fill, bd.ink, 0, true});
  auto total = [&] {
    float t = 0;
    for (Pill& pl : pills) t += (pl.w = pill_w(pl.text)) + 5;
    return t;
  };
  if (!pills.empty() && p.measure(Face::Black, 16, name).x + total() > name_w) {   // no room: the short badge text
    for (size_t i = 0, bi = 0; i < pills.size(); ++i)
      if (pills[i].pick && bi < badges.size()) pills[i].text = badges[bi++].shorter;
  }
  const float pills_w = total();
  const float shown_w = std::min(p.measure(Face::Black, 16, name).x, std::max(50.0f, name_w - pills_w));
  p.text(ImVec2(nx, r.cy()), Align::LeftCenter, Face::Black, 16, with_alpha(col::kText, a), p.fit(name, Face::Black, 16, std::max(50.0f, name_w - pills_w)));
  float px = nx + shown_w + 8;
  for (const Pill& pl : pills) {
    if (px + pl.w > r.x1 - right_w - 6) break;
    const Rect pr2 = Rect::xywh(px, r.cy() - 9, pl.w, 18);
    p.rect_filled(pr2, 9, with_alpha(pl.fill, a));
    p.text(pr2.center(), Align::CenterCenter, Face::Black, 12, with_alpha(pl.ink, a), pl.text);
    px += pl.w + 5;
  }
}

}  // namespace

bool match_kick_ok(const Ctx& c, int lobby_slot) {
  if (c.in.match.kind != MatchKind::Room || c.in.match.spect.active || !c.in.room.can_kick) return false;
  if (lobby_slot < 0 || lobby_slot >= kMaxPlayers) return false;
  const UiMember& m = c.in.room.members[size_t(lobby_slot)];   // the room's own member list (a newcomer's roster entry is not one)
  return m.present && !m.is_me && !m.is_host && m.owner_slot < 0;
}

std::vector<PanelRow> panel_rows(const Ctx& c) {
  const std::vector<int> v = seats(c);   // slot order = the HUD order (top HUD 0-3, then the lower HUD 4-7)
  std::vector<PanelRow> rows;
  const UiTeams& t = c.in.match.ram.teams;
  if (!t.on) {
    for (int s : v) rows.push_back(PanelRow{s, -1});
    return rows;
  }
  for (int team = 0; team <= 4; ++team) {   // Takım 1..4, then the players without a team (4)
    bool heading = false;
    for (int s : v) {
      const int ts = t.team[size_t(s)];
      if ((team < 4 && ts != team) || (team == 4 && ts >= 0 && ts < 4)) continue;
      if (!heading) rows.push_back(PanelRow{-1, team});
      heading = true;
      rows.push_back(PanelRow{s, team < 4 ? team : -1});
    }
  }
  return rows;
}

void draw_players(Ctx& c, const Layout& L) {
  const Painter& p = c.p;
  const Rect& pr = L.left;
  panel(c, pr);
  const Rect ht = p.text(ImVec2(pr.x0 + 18, pr.y0 + 26), Align::LeftCenter, Face::Display, 21, col::kText, c.T("Oyuncular", "Players"));
  const std::vector<int> v = seats(c);
  char cnt[16];
  std::snprintf(cnt, sizeof cnt, "%d/8", int(v.size()));
  const Rect cr = p.text(ImVec2(ht.x1 + 8, pr.y0 + 26), Align::LeftCenter, Face::Black, 17, col::kSoft, cnt);
  // [v3-voice2] ruling 75: the open microphone beside the count (ui::draw paints it last). RV2-P1: any match kind (a
  // replay played from a room's Tekrarlar too; it shows only while this device is in a room). RV2-P6: a panel too narrow
  // for it beside the count (a 4:3 window) gets it on its own line under the title, never over the DS picture; a panel
  // narrower than the pill leaves it to the default place (ui.cpp).
  float top = pr.y0 + 52;
  if (open_mic_anchor(c, cr.x1 + 12, pr.y0 + 26, pr.x1 - 12 - (cr.x1 + 12)) <= 0.0f &&
      open_mic_anchor(c, pr.x0 + 14, pr.y0 + 58, pr.w() - 28) > 0.0f) {
    top += 36;
  }
  const std::vector<PanelRow> rows = panel_rows(c);
  // one list from the top; rows 40 high every 46, headings 26; squeezed evenly when 8 seats and their headings do not
  // fit the window (a short window in a team battle), never below 30-high rows
  float need = 0;
  for (const PanelRow& r : rows) need += r.slot < 0 ? 26.0f : 46.0f;
  const float avail = pr.y1 - 12 - top;
  const float k = need > avail && need > 0 ? std::max(0.75f, avail / need) : 1.0f;
  const float row_h = 40 * k, step = 46 * k, head_h = 26 * k;
  const float x = pr.x0 + 12, w = pr.w() - 24;
  float y = top;
  const BahisGate gate = bahis_gate_now(c);   // [v3.1 B13]
  for (const PanelRow& r : rows) {
    if (r.slot < 0) {
      char b[32];
      if (r.team < 4) std::snprintf(b, sizeof b, c.T("Takım %d", "Team %d"), r.team + 1);
      else std::snprintf(b, sizeof b, "%s", c.T("Takımsız", "No team"));
      p.text(ImVec2(x + 4, y + head_h * 0.5f + 1), Align::LeftCenter, Face::Black, 14.5f, col::kSoft, b);
      p.line(ImVec2(x + 4 + p.measure(Face::Black, 14.5f, b).x + 10, y + head_h * 0.5f + 1), ImVec2(x + w - 4, y + head_h * 0.5f + 1), 1.5f,
             with_alpha(col::kFaint, 0.45f));
      y += head_h;
      continue;
    }
    // [3.5 ODA-AT] ruling 253: no "At" chip beside the player any more (a mouse-only target: neither a pad nor a keyboard could reach it
    // during a game, CO-4). The host kicks from the Tab menu's "Oyuncu at" list.
    const Rect row = Rect::xywh(x, y, w, row_h);
    seat_row(c, row, r.slot);
    // [v3.1 B13] a dead player taps (clicks) an alive player's row to pick the winner; the pad has its own cursor ([v3.1 BAHIS2]) and the Tab menu's page
    if (gate.open && gate.candidate[size_t(r.slot)]) {
      char hid[24];
      std::snprintf(hid, sizeof hid, "bahis_seat%d", r.slot);
      const Hit h = hit(c, row, hid, true);
      if (h.hovered) p.rect_stroke(row, 12, 2.0f, col::kFocusPurple);
      if (h.clicked) bahis_pick(c, r.slot);
    }
    y += step;
  }
  // [v3.1 B13] the note under the list: what to do, the own pick, the legend of the numbers (above the report card's pill)
  draw_bahis_note(c, pr, y + 6, pr.y1 - (c.in.match.karne.show ? 60.0f : 14.0f));
}

}  // namespace blt2::ui::overlay
