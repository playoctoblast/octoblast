// app20/ui/overlay/bahis.cpp -- Ölüler Bahsi, "Kim kazanır?" (v3.1 B13, PLAN 8.1 rulings 101-102, docs/v31/w1_BAHIS.md).
// A player who is dead in the round picks who wins it; it does not touch the game. This file is the UI half: it feeds the
// board (ui/bahis.h) every frame, answers the panels' questions (may I pick, how many picked this seat), draws the left
// panel's note and the Tab menu's pick page, and turns a pick into UiActionKind::PlaceBet. The rules are in ui/bahis.h.
//
// How a dead player picks (every platform): the DIRECT route with the pad (v3.1 BAHIS2): a press of the D-pad / stick shows a
// cursor on the left panel, further presses move it over the alive players, A picks (ui/bahis.h BahisPadCursor; one cursor per
// local player, so a party guest picks with its own pad); touch / click on an alive player's row in the left panel; or the Tab
// menu's "Kim kazanır?" page (hold Select/−, D-pad or stick + A; the menu already has the cila-ui nav and StickNav).
// A pick on one's own pick again withdraws it; a new pick replaces it (the last pick counts, with the points of that moment).
// [3.7 T-BAHIS-DIK] H-507: with the TOUCH controller on the screen the direct route is off for player 1 (its D-pad and bomb are the same DS keys: a dead
// player's thumbs moved the cursor and placed picks nobody asked for); the finger's route is the round button of an upright phone's strip, or a tap on
// the card of a sideways one: both open the pick page as a sheet.
// Party guests (v3.1 BAHIS2): every local player of the device bets for its OWN seat; a click, a tap and the Tab page pick for
// the first local player who may pick now (the owner first).
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "ui/pad_hint.h"
#include "ui/screens/common.h"
#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

namespace {

// the gate of one seat; [BAHIS2, ruling 115a] closed (and `out`) once the seat's own pick of this round is dead; [3.6 D-KAHIN] closed
// (and `locked`) once its standing pick is locked (3 or fewer alive)
BahisGate gate_for_seat(const Ctx& c, int seat) {
  BahisGate g = bahis_gate(c.in.match, c.in.room.bets, seat);
  const UiMatch& m = c.in.match;
  if (g.open && seat >= 0 && seat < kMaxPlayers && m.roster[size_t(seat)].present) {
    const std::optional<UiBet> b = state().bahis.pick_of(m.roster[size_t(seat)].slot, g.key);
    g = bahis_gate_with_pick(g, b && bahis_pick_dead(m, b->pick), b);
  }
  return g;
}

// the first local player who may pick now, else the owner (-1: none at all)
int active_local(const Ctx& c, const std::vector<BahisLocal>& v) {
  for (size_t i = 0; i < v.size(); ++i)
    if (gate_for_seat(c, v[i].seat).open) return int(i);
  return v.empty() ? -1 : 0;
}

// [3.7 T-BAHIS-DIK] do this local player's DS keys come from the touch controller now? Only player 1 has it; while a pad plays P1 it is not on the
// screen, in «Hep açık» both are there and the last input tells
bool keys_from_touch(const Ctx& c, int local_index) {
  if (!c.in.platform.mobile() || local_index != 0 || ui_pad_plays_p1(c.in)) return false;
  const InputDevice dev = c.in.input.last_device;
  if (c.in.input.touch_p1) return true;
  if (c.in.input.pads_connected <= 0) return dev != InputDevice::Keyboard;
  return dev == InputDevice::Touch || dev == InputDevice::Mouse;
}

}  // namespace

// This device's players in the running room match: the owner (the roster's is_me) and the party guests seated for it
// (owner_slot = the owner's lobby slot), guests in ascending lobby slot = the order of the PARTY_INPUT keys = UiLocalKeys.
std::vector<BahisLocal> bahis_locals(const Ctx& c) {
  std::vector<BahisLocal> v;
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room) return v;
  int own = -1;
  for (int s = 0; s < kMaxPlayers; ++s)
    if (m.roster[size_t(s)].present && m.roster[size_t(s)].is_me) own = s;
  if (own < 0) return v;
  const int own_slot = m.roster[size_t(own)].slot;
  v.push_back(BahisLocal{0, own, own_slot});
  std::vector<BahisLocal> guests;
  for (int s = 0; s < kMaxPlayers; ++s) {
    const UiMember& mem = m.roster[size_t(s)];
    if (mem.present && !mem.is_me && mem.owner_slot >= 0 && mem.owner_slot == own_slot) guests.push_back(BahisLocal{0, s, mem.slot});
  }
  std::sort(guests.begin(), guests.end(), [](const BahisLocal& a, const BahisLocal& b) { return a.slot < b.slot; });
  for (BahisLocal& g : guests) {
    g.index = int(v.size());
    v.push_back(g);
  }
  return v;
}

void bahis_update(Ctx& c) {
  state().bahis_texts.clear();   // [BAHIS3] this frame's drawn bet texts (ui_host checks)
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room && !state().bahis.supported()) return;
  state().bahis.sync(m.karne, c.in.room.bets, m.seats, c.time());
  {   // [3.6 DURUM-UYGULAMA] the newcomer: the host's board from the loaded J, once its restored scorecard is the one shown
    const UiDurum& d = c.in.durum;
    if (d.restore_serial != 0 && d.restore_serial != state().durum_restore_seen && d.restore_tracker != 0 && m.karne.tracker == d.restore_tracker) {
      state().durum_restore_seen = d.restore_serial;
      state().bahis.restore(d.restore_text, m.karne.tracker, m.karne.game, m.karne.results_total);
    }
    // every station while the transfer is on: the board's text for the next J (the host's goes into the app blob)
    if (d.on) {
      std::string t = state().bahis.save();
      if (t != state().durum_part_sent) {
        state().durum_part_sent = t;
        c.emit(UiActionKind::DurumAppPart, 0, -1, std::move(t));
      }
    }
  }
  if (!state().prewarm) {   // [3.7 T-BAHIS-DIK]
    UiState& st = state();
    // a page asked for from the game whose menu never came (the app refused MenuOpen) lapses
    if (st.bahis_direct && c.in.state == AppState::Match && ImGui::GetFrameCount() - st.bahis_frame > 20) st.bahis_menu = st.bahis_direct = false;
    const int key = bahis_show_due(c) ? int(m.karne.round_key) : -1;
    if (key != st.bahis_btn_key) st.bahis_btn_key = key, st.bahis_btn_at = c.time();
  }
  // the direct pick: one cursor per local player, fed with its DS keys. Only the Match screen (the Tab menu, a card of the
  // session or a modal has the pads); the cursors keep reading the keys otherwise so no held key is a fresh press later.
  const std::vector<BahisLocal> locals = bahis_locals(c);
  const bool live = c.in.state == AppState::Match && !m.leave_guard.asking && !state().bahis_menu && !c.modal;
  std::vector<int> order;
  if (live) {
    const BahisGate g0 = gate_for_seat(c, locals.empty() ? -1 : locals.front().seat);
    for (const PanelRow& r : panel_rows(c))
      if (r.slot >= 0 && g0.candidate[size_t(r.slot)]) order.push_back(r.slot);
  }
  for (const BahisLocal& l : locals) {
    if (l.index < 0 || l.index >= kMaxPlayers) continue;
    const BahisGate g = gate_for_seat(c, l.seat);
    const uint16_t keys = l.index < m.local_keys.n ? m.local_keys.keys[size_t(l.index)] : uint16_t(0);
    int cur = -1;
    if (const std::optional<UiBet> b = state().bahis.pick_of(l.slot, g.key)) cur = b->pick;
    const BahisPadCursor::Out o = state().bahis_pad[size_t(l.index)].update(keys, g.open && l.index < m.local_keys.n, order, cur, c.time(), !live || keys_from_touch(c, l.index));
    if (o.pick >= 0) bahis_pick_for(c, l, o.pick);
  }
  for (size_t i = locals.size(); i < state().bahis_pad.size(); ++i) state().bahis_pad[i].update(0, false, order, -1, c.time(), true);
}

BahisGate bahis_gate_now(const Ctx& c) {
  const std::vector<BahisLocal> v = bahis_locals(c);
  const int a = active_local(c, v);
  return gate_for_seat(c, a >= 0 ? v[size_t(a)].seat : own_seat(c));
}

int bahis_count(const Ctx& c, int seat) {
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room || !m.karne.round_open || seat < 0 || seat >= kMaxPlayers) return 0;
  const UiRamSlot& rs = m.ram.slot[size_t(seat)];
  if (!m.ram.valid || !rs.valid || !rs.alive) return 0;   // next to an ALIVE player's name only (the owner's rule)
  return state().bahis.count_on(m.karne.round_key, seat);
}

std::optional<UiBet> bahis_own(const Ctx& c) {
  const std::vector<BahisLocal> v = bahis_locals(c);
  const int a = active_local(c, v);
  if (a < 0 || !c.in.match.karne.round_open) return std::nullopt;
  return state().bahis.pick_of(v[size_t(a)].slot, c.in.match.karne.round_key);
}

std::optional<UiBet> bahis_pick_of_local(const Ctx& c, const BahisLocal& l) {
  if (!c.in.match.karne.round_open) return std::nullopt;
  return state().bahis.pick_of(l.slot, c.in.match.karne.round_key);
}

int bahis_cursor_of(const Ctx& c, int local_index) {
  (void)c;
  return local_index >= 0 && local_index < kMaxPlayers ? state().bahis_pad[size_t(local_index)].cursor() : -1;
}

// `seat` for the local player `l` (its gate must be open): the same pick again withdraws it, a new one replaces it
void bahis_pick_for(Ctx& c, const BahisLocal& l, int seat) {
  const BahisGate g = gate_for_seat(c, l.seat);
  if (!g.open || l.slot < 0 || seat < 0 || seat >= kMaxPlayers || !g.candidate[size_t(seat)]) return;
  const int bettor = l.index == 0 ? -1 : l.slot;   // the owner's value is the one of every earlier build
  const std::optional<UiBet> cur = state().bahis.pick_of(l.slot, g.key);
  const std::string at = g.tick ? std::to_string(g.tick) : std::string();   // [3.6 D-KAHIN] text = the pick's tick of the round (SetBet `at`)
  if (cur && cur->pick == seat) {   // the same pick again: withdrawn
    state().bahis.set_own(l.slot, g.key, -1, 0, c.time());
    c.emit(UiActionKind::PlaceBet, bahis_action_value(kBahisWithdraw, 1, g.key, bettor), int(g.alive_mask), at);   // index = the alive mask [BAHIS2]
    return;
  }
  const int pts = std::clamp(g.alive, 1, kMaxPlayers);
  state().bahis.set_own(l.slot, g.key, seat, pts, c.time(), g.tick);
  c.emit(UiActionKind::PlaceBet, bahis_action_value(seat, pts, g.key, bettor), int(g.alive_mask), at);   // index = the alive mask [BAHIS2]
}

// a click, a tap, the Tab menu's page: for the first local player who may pick now
void bahis_pick(Ctx& c, int seat) {
  const std::vector<BahisLocal> v = bahis_locals(c);
  const int a = active_local(c, v);
  if (a >= 0) bahis_pick_for(c, v[size_t(a)], seat);
}

// the small violet pill with the number of picks on a seat
void paint_bahis_count(const Ctx& c, ImVec2 center, int n, float size, float alpha) {
  char b[16];
  std::snprintf(b, sizeof b, "%d", std::clamp(n, 0, 99));
  const Painter& p = c.p;
  p.circle_filled(center, size * 0.5f, with_alpha(col::kFocusPurple, alpha));
  p.text(center, Align::CenterCenter, Face::Black, size * 0.62f, with_alpha(col::kInk, alpha), b);
}

int bahis_total(const Ctx& c, int slot) {
  if (slot < 0 || slot >= kMaxPlayers) return 0;
  return int(state().bahis.tally(c.in.match.karne.game).pts[size_t(slot)]);
}

// ── [v3.1 BAHIS3] names, the pointer and the texts of the bet UI ──

namespace {

[[maybe_unused]] const char* colour_word(const Ctx& c, int cs) {
  static const char* const tr[8] = {"Beyaz", "Siyah", "Kırmızı", "Mavi", "Yeşil", "Sarı", "Pembe", "Turkuaz"};
  static const char* const en[8] = {"White", "Black", "Red", "Blue", "Green", "Yellow", "Pink", "Aqua"};
  return c.lang == Lang::En ? en[cs & 7] : tr[cs & 7];
}

std::string fmts(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmts(const char* f, ...) {
  char b[256];
  va_list ap;
  va_start(ap, f);
  std::vsnprintf(b, sizeof b, f, ap);
  va_end(ap);
  return std::string(b);
}

// one line of the note / the compact card; box: 0 plain, 1 the cursor's pick-to-be, 2 the standing pick, 3 a lost bet
struct NoteLine {
  Face face = Face::Bold;
  float size = 13;
  ImU32 col = 0;
  std::string text;
  int box = 0;
  int dot = -1;   // [3.6 D-SONAN, O-016] a Party's line about one local player: that player's seat colour as a dot in front (-1: none)
  bool lock = false;   // [3.6 D-KAHIN, O-035] a locked pick (3 or fewer alive): a lock at the line's right end, no hint to change it
};

ImU32 box_fill(int box) { return box == 1 ? mix(kBahisCursorFill, col::kBg, 0.45f) : box == 2 ? col::kChipGreenBg : col::kChipRedBg; }
ImU32 box_edge(int box) { return box == 1 ? col::kFocusPurple : box == 2 ? col::kGreen : col::kRed; }

// what each local player's pad cursor would pick, and what A does (the note, the card; [3.7 T-BAHIS-DIK] the one line of an upright phone). Returns
// whether a cursor is out; `shown` = the local players whose standing pick was written here
bool cursor_lines(const Ctx& c, const std::vector<BahisLocal>& locals, const std::string& ok, const std::string& ok_tr, std::vector<NoteLine>& v,
                  std::vector<bool>& shown) {
  const bool party = locals.size() > 1;
  auto add = [&](Face f, float size, ImU32 col, std::string t) { v.push_back(NoteLine{f, size, col, std::move(t), 0, -1}); };
  auto dot_of = [&](const BahisLocal& l) { return party ? colour_slot(c, l.seat) : -1; };
  bool any = false;
  for (const BahisLocal& l : locals) {
    const int cs = bahis_cursor_of(c, l.index);
    if (cs < 0) continue;
    any = true;
    const BahisGate lg = gate_for_seat(c, l.seat);
    if (!lg.open) continue;
    const int pts = std::max(1, lg.alive);
    const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
    const std::string target = bahis_seat_name(c, cs);
    if (pb && pb->pick == cs) {   // A on the standing pick withdraws it
      shown[size_t(l.index)] = true;
      v.push_back(NoteLine{Face::Black, 14, col::kText,
                           party ? fmts(c.T("%s: seçimi: %s · %d puan", pb->pts == 1 ? "%s: pick: %s · %d pt" : "%s: pick: %s · %d pts"), bahis_seat_name(c, l.seat).c_str(), target.c_str(), pb->pts)
                                 : fmts(c.T("Seçimin: %s · %d puan", pb->pts == 1 ? "Your pick: %s · %d pt" : "Your pick: %s · %d pts"), target.c_str(), pb->pts),
                           2, dot_of(l)});
      add(Face::Bold, 12.5f, col::kSoft, fmts(c.T("Geri almak için %s bas.", "Press %s to withdraw it."), (c.lang == Lang::En ? ok : ok_tr).c_str()));
    } else {
      v.push_back(NoteLine{Face::Black, 14, col::kText,
                           party ? fmts(c.T("%s: seçmek üzere %s · şimdi %d puan", pts == 1 ? "%s: about to pick %s · %d pt now" : "%s: about to pick %s · %d pts now"), bahis_seat_name(c, l.seat).c_str(), target.c_str(), pts)
                                 : fmts(c.T("Seçmek üzere: %s · şimdi %d puan", pts == 1 ? "About to pick: %s · %d pt now" : "About to pick: %s · %d pts now"), target.c_str(), pts),
                           1, dot_of(l)});
      add(Face::Bold, 12.5f, col::kSoft, fmts(c.T("%s ile onayla.", "Press %s to confirm."), ok.c_str()));
    }
  }
  return any;
}

// The note's lines. compact: the narrow layout's card (no legend, the explanation only while there is nothing else to read). [3.7 T-BAHIS-DIK] sheet:
// the pick page of a phone (its title and rows are the page's own; no words about the pad: the rows are a menu there)
std::vector<NoteLine> note_lines(const Ctx& c, bool compact, bool sheet = false) {
  std::vector<NoteLine> v;
  const BahisGate g = bahis_gate_now(c);
  const std::vector<BahisLocal> locals = bahis_locals(c);
  const bool party = locals.size() > 1;
  auto add = [&](Face f, float size, ImU32 col, std::string t, int box = 0, int dot = -1) { v.push_back(NoteLine{f, size, col, std::move(t), box, dot}); };
  auto dot_of = [&](const BahisLocal& l) { return party ? colour_slot(c, l.seat) : -1; };
  bool any_count = false;
  for (int s = 0; s < kMaxPlayers; ++s) any_count = any_count || bahis_count(c, s) > 0;
  // which hint: the direct pad route (also the Switch whenever the last input was not a finger), a finger, or the mouse (RV-1)
  const InputDevice dev = c.in.input.last_device;
  const bool pad = dev == InputDevice::Pad || (pad_only(c.in.platform) && dev != InputDevice::Touch);   // [3.5 PS4-12] the PS4 too
  // [3.7 Q-KOL] H-474: the button that picks (the game's A: the right one) by its name on the pad in hand; a finger or the mouse: "A", as before
  // [3.7 T-CILASON 1] ... the button player 1 chose for it (the pick reads the game's A)
  const std::string ok = pad ? game_a_name(c.in, c.lang) : "A", ok_tr = pad ? game_a_press_tr(c.in) : "A'ya";
  if (g.open) {
    if (!sheet) add(Face::Black, 15, col::kFocusPurple, c.T("Kim kazanır?", "Who wins?"));
    // the cursors: what A would pick, and what it is worth now (the points of the moment)
    std::vector<bool> shown_as_cursor(locals.size(), false);
    const bool any_cursor = cursor_lines(c, locals, ok, ok_tr, v, shown_as_cursor);
    // the standing picks (a pick the cursor is on was shown above); [3.6 D-KAHIN] a locked one wears the lock and is no reason for the
    // "pick someone else to change it" hint
    bool any_pick = false;
    for (const BahisLocal& l : locals) {
      const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
      if (!pb) continue;
      const bool locked = gate_for_seat(c, l.seat).locked;
      any_pick = any_pick || !locked;
      if (shown_as_cursor[size_t(l.index)]) continue;
      NoteLine nl{Face::Black, 14, col::kText,
                  party ? fmts(c.T("%s: %s · %d puan", pb->pts == 1 ? "%s: %s · %d pt" : "%s: %s · %d pts"), bahis_seat_name(c, l.seat).c_str(), bahis_seat_name(c, pb->pick).c_str(), pb->pts)
                        : fmts(c.T("Seçimin: %s · %d puan", pb->pts == 1 ? "Your pick: %s · %d pt" : "Your pick: %s · %d pts"), bahis_seat_name(c, pb->pick).c_str(), pb->pts),
                  2, dot_of(l)};
      nl.lock = locked;
      v.push_back(std::move(nl));
    }
    if (!any_cursor) {
      if (any_pick && !compact && !(sheet && pad))
        add(Face::Bold, 12.5f, col::kSoft,
            pad ? fmts(c.T("Başka birini seçersen değişir; aynısına %s: geri alır.", "Pick someone else to change it; %s on the same one withdraws it."), ok.c_str())
                : std::string(dev == InputDevice::Touch ? c.T("Başkasına dokunursan değişir; aynısına dokun: geri alır.", "Tap someone else to change it; tap the same one to withdraw.")
                                            : c.T("Başkasına tıklarsan değişir; aynısına tıkla: geri alır.", "Click someone else to change it; click the same one to withdraw.")));
      else if ((!any_pick || !compact) && !(sheet && pad))
        add(Face::Bold, 12.5f, col::kMuted,
            pad ? fmts(c.T("Yön tuşlarıyla seç, %s ile onayla.", "Pick with the D-pad, confirm with %s."), ok.c_str())
                // [3.7 T-BAHIS-DIK] the card has no rows to tap: a tap on it opens the page. PROPOSAL (both)
                : compact && !sheet ? std::string(dev == InputDevice::Touch ? c.T("Seçmek için dokun.", "Tap to pick.") : c.T("Seçmek için tıkla.", "Click to pick."))
                                    : std::string(dev == InputDevice::Touch ? c.T("Bir oyuncuya dokun.", "Tap a player.") : c.T("Bir oyuncuya tıkla.", "Click a player.")));
    }
    if (party && !pad && !any_cursor) {   // a click picks for the first local player who may
      for (size_t i = 0; i < locals.size(); ++i)
        if (gate_for_seat(c, locals[i].seat).open) {
          add(Face::Bold, 12.5f, col::kSoft, fmts(c.T("Seçen: %s", "Picking: %s"), bahis_seat_name(c, locals[i].seat).c_str()), 0, dot_of(locals[i]));
          break;
        }
    }
    if (!compact || (!any_cursor && !any_pick))
      v.insert(v.begin() + (sheet ? 0 : 1), NoteLine{Face::Bold, 12.5f, col::kMuted,
                                       c.T("Doğru tahmin = seçtiğin an hayatta olan kişi sayısı kadar puan.", "A right pick = as many points as players alive when you pick."), 0});
  }
  // [BAHIS2, ruling 115a] a local player whose pick died: the bet is lost, no new pick this round
  int n_out = 0;
  for (const BahisLocal& l : locals) n_out += gate_for_seat(c, l.seat).out ? 1 : 0;
  if (n_out > 0) {
    if (!party) {
      add(Face::Black, 15, col::kRedText, c.T("Seçimin elendi · 0 puan", "Your pick is out · 0 pts"), 3);
      add(Face::Bold, 12.5f, col::kMuted, c.T("Bu turda yeniden seçemezsin.", "You cannot pick again this round."));
    } else {
      for (const BahisLocal& l : locals)
        if (gate_for_seat(c, l.seat).out)
          add(Face::Black, 14, col::kRedText, fmts(c.T("%s: seçimi elendi · 0 puan", "%s: pick is out · 0 pts"), bahis_seat_name(c, l.seat).c_str()), 3, dot_of(l));
      add(Face::Bold, 12.5f, col::kMuted, c.T("Bu turda yeniden seçemezler.", "They cannot pick again this round."));
    }
  }
  // [3.6 D-KAHIN, O-035] 3 or fewer alive and nobody of this device may pick: the locked picks as they stand, with the lock (no text yet:
  // the owner approves the wording first; the green box and the lock say "your pick, it stays")
  int n_locked = 0;
  for (const BahisLocal& l : locals) {
    if (!gate_for_seat(c, l.seat).locked) continue;
    const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
    if (!pb) continue;
    ++n_locked;
    if (g.open) continue;   // shown with the open gate's picks above
    NoteLine nl{Face::Black, 14, col::kText,
                party ? fmts(c.T("%s: %s · %d puan", pb->pts == 1 ? "%s: %s · %d pt" : "%s: %s · %d pts"), bahis_seat_name(c, l.seat).c_str(), bahis_seat_name(c, pb->pick).c_str(), pb->pts)
                      : fmts(c.T("Seçimin: %s · %d puan", pb->pts == 1 ? "Your pick: %s · %d pt" : "Your pick: %s · %d pts"), bahis_seat_name(c, pb->pick).c_str(), pb->pts),
                2, dot_of(l)};
    nl.lock = true;
    v.push_back(std::move(nl));
  }
  if (g.open || n_out > 0 || n_locked > 0) {   // [BAHIS3] the running total of the match for every local player
    for (const BahisLocal& l : locals)
      add(Face::Black, 13, col::kAccent,
          party ? fmts(c.T("%s: Kumarbaz puanı: %d", "%s: Gambler points: %d"), bahis_seat_name(c, l.seat).c_str(), bahis_total(c, l.slot))
                : fmts(c.T("Kumarbaz puanın: %d", "Your Gambler points: %d"), bahis_total(c, l.slot)),
          0, dot_of(l));
  }
  if (any_count && !compact && (g.open || ((n_out > 0 || n_locked > 0) && !sheet)))   // a sheet with nobody to pick lists no names
    add(Face::Bold, 12.5f, col::kFaint, c.T("Yanındaki sayı: ona oynayanlar", "Number beside a name: picks on it"));
  else if (any_count && !compact && v.empty())
    add(Face::Bold, 12.5f, col::kFaint, c.T("Yanındaki sayı: ona oynayanlar", "Number beside a name: picks on it"));
  return v;
}

// Lays the lines out from (x, y) in a column of width w, stopping before `limit_y`; returns the height used. draw = false measures.
float lay_lines(const Ctx& c, const std::vector<NoteLine>& v, float x, float y, float w, float limit_y, bool draw) {
  const Painter& p = c.p;
  float h = 0;
  for (const NoteLine& l : v) {
    const float pad = l.box ? 8.0f : 0.0f, lh = l.size * 1.3f;
    const float ind = l.dot >= 0 ? l.size * 0.9f + 5.0f : 0.0f;   // [3.6 D-SONAN, O-016] room for the player's colour dot
    const float lock_w = l.lock ? l.size * 1.1f + 6.0f : 0.0f;     // [3.6 D-KAHIN] room for the lock at the right end
    const float tw = w - 2 * pad - ind - lock_w;
    const bool ps4 = ps_glyphs(c.in);   // [3.5 PS4-12] shapes for the cross ([3.7 Y-MOBIL] a PlayStation pad elsewhere too)
    const float th = ps4 ? hint_block(p, ImVec2(0, 0), l.text, l.face, l.size, l.col, tw, lh, false) : p.block_height(l.text, l.face, l.size, tw, lh);
    const float bh = th + (l.box ? 10.0f : 2.0f);
    if (y + h + bh > limit_y) break;
    if (draw) {
      if (!state().prewarm) BLT2_TEST_TEXT(l.text);
      if (l.box) {
        const Rect r = Rect::xywh(x, y + h, w, bh);
        p.rect_filled(r, 10, box_fill(l.box));
        p.rect_stroke(r, 10, 2, box_edge(l.box));
      }
      if (l.dot >= 0) {   // the same dot the list, the strip and the round-end card give this player
        const float r = l.size * 0.44f;
        const ImVec2 dc(x + pad + r + 1, y + h + (l.box ? 5.0f : 1.0f) + lh * 0.5f);
        p.circle_filled(dc, r, player_col(l.dot));
        p.circle_stroke(dc, r, 1.5f, l.dot == 1 ? rgb(135, 144, 181) : col::kInk);
        if (!state().prewarm) BLT2_TEST_TEXT("notedot:" + std::to_string(l.dot) + ":" + l.text);
      }
      if (l.lock) {   // [3.6 D-KAHIN, O-035] the locked pick: Icon::Lock (the private room's lock) at the right end, vertically centred on the box
        paint_icon(p, ImVec2(x + w - pad - lock_w * 0.5f, y + h + bh * 0.5f), Icon::Lock, l.size * 1.1f, col::kGreen);
        if (!state().prewarm) BLT2_TEST_TEXT("notelock:" + l.text);
      }
      if (ps4) hint_block(p, ImVec2(x + pad + ind, y + h + (l.box ? 5.0f : 1.0f)), l.text, l.face, l.size, l.col, tw, lh);
      else p.text_block(ImVec2(x + pad + ind, y + h + (l.box ? 5.0f : 1.0f)), l.text, l.face, l.size, l.col, tw, false, lh);
    }
    h += bh + (l.box ? 4.0f : 2.0f);
  }
  return h;
}

}  // namespace

std::string bahis_seat_name(const Ctx& c, int seat) {
  if (seat < 0 || seat >= kMaxPlayers) return "?";
  std::string n = seat_name(c, seat, false);
  return n;
}

bool bahis_ui_on(const Ctx& c) {
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room || !c.in.room.bets.supported) return false;
  if (bahis_result_due(c)) return true;   // the round-end card names the bots by colour: so do the rows while it shows
  if (!m.karne.round_open) return false;
  for (const BahisLocal& l : bahis_locals(c)) {
    const BahisGate g = gate_for_seat(c, l.seat);
    if (g.open || g.out || bahis_pick_of_local(c, l)) return true;
  }
  for (int s = 0; s < kMaxPlayers; ++s)
    if (bahis_count(c, s) > 0) return true;
  return false;
}

void paint_bahis_pointer(const Ctx& c, ImVec2 ctr, float size, ImU32 fill, ImU32 edge) {
  const std::vector<ImVec2> t = {ImVec2(ctr.x - size * 0.45f, ctr.y - size * 0.55f), ImVec2(ctr.x - size * 0.45f, ctr.y + size * 0.55f),
                                 ImVec2(ctr.x + size * 0.6f, ctr.y)};
  c.p.convex(t, fill);
  c.p.polyline(t, 1.6f, edge, true);
}

// The left panel's note under the list while a local player may pick (wide layout): what the cursor is on and what it is worth,
// the own pick, what is lost. Returns the height used (0 when nothing to say or it does not fit above `limit_y`).
float draw_bahis_note(Ctx& c, const Rect& panel, float y, float limit_y) {
  const std::vector<NoteLine> v = note_lines(c, false);
  if (v.empty()) return 0;
  return lay_lines(c, v, panel.x0 + 16, y, panel.w() - 32, limit_y, true);
}

// [3.7 T-BAHIS-DIK] something to pick or to show: from the own death (a guest's too) until the round is decided
bool bahis_show_due(const Ctx& c) {
  const BahisGate g = bahis_gate_now(c);
  if (g.open) return true;
  for (const BahisLocal& l : bahis_locals(c)) {
    const BahisGate lg = gate_for_seat(c, l.seat);
    if (lg.out || lg.locked) return true;   // [3.6 D-KAHIN] the locked pick shows in the card too
  }
  return false;
}

// Narrow layout: the same note as a compact card in the free band right of the DS picture (the strips only hold dots).
bool bahis_card_due(const Ctx& c) {
  const Layout L = layout_for(c);
  return !L.wide && cards_beside(c, L) && bahis_show_due(c);
}
bool bahis_button_due(const Ctx& c, const Layout& L) { return !L.wide && !cards_beside(c, L) && bahis_show_due(c); }

void bahis_sheet_open(Ctx& c) {
  UiState& st = state();
  if (st.prewarm) return;
  st.bahis_menu = st.bahis_direct = true;
  st.bahis_frame = ImGui::GetFrameCount();
  st.want_default_focus = true;
  c.emit(UiActionKind::MenuOpen);
}

void draw_bahis_button(Ctx& c, const Rect& r) {
  const Painter& p = c.p;
  // whose bet it shows: the player a tap would pick for, else the first whose bet is locked, else lost
  const std::vector<BahisLocal> locals = bahis_locals(c);
  const int a = active_local(c, locals);
  int who = a >= 0 && gate_for_seat(c, locals[size_t(a)].seat).open ? a : -1;
  for (int pass = 0; pass < 2; ++pass)
    for (size_t i = 0; i < locals.size() && who < 0; ++i)
      if (const BahisGate g = gate_for_seat(c, locals[i].seat); pass == 0 ? g.locked : g.out) who = int(i);
  if (who < 0) return;
  const BahisLocal& l = locals[size_t(who)];
  const BahisGate g = gate_for_seat(c, l.seat);
  const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
  const int cs = pb ? colour_slot(c, pb->pick) : -1;
  const Hit h = hit(c, r, "bahis_btn");
  const ImVec2 cc = r.center();
  const float rad = r.w() * 0.5f - 1, k = r.w() / 48.0f;
  // three soft blinks when it comes with nothing picked yet, then it stands still
  const double age = c.time() - state().bahis_btn_at;
  const float blink = cs < 0 && age >= 0 && age < 2.4 ? 0.5f - 0.5f * float(std::cos(age * 2.0 * 3.14159265 / 0.8)) : 0.0f;
  ImU32 fill = cs < 0 ? kBahisCursorFill : player_col(cs);
  if (g.out) fill = mix(col::kBg, fill, 0.35f);
  if (blink > 0) fill = mix(fill, IM_COL32_WHITE, 0.45f * blink);
  p.circle_filled(cc, rad, h.hovered || h.focused ? mix(fill, IM_COL32_WHITE, 0.12f) : fill);
  p.circle_stroke(cc, rad, 2.5f, g.out ? col::kRed : cs < 0 ? mix(col::kFocusPurple, IM_COL32_WHITE, blink) : col::kText);
  const ImU32 ink = g.out ? col::kMuted : cs < 0 || cs == 1 || cs == 2 || cs == 3 ? col::kText : col::kInk;
  paint_icon(p, cc, Icon::Trophy, 24 * k, ink);
  if (g.out || g.locked) {   // the mark on the lower right rim, inside the button's own square
    const ImVec2 bc(r.x1 - 9 * k, r.y1 - 9 * k);
    p.circle_filled(bc, 9 * k, g.out ? col::kRed : col::kBg);
    paint_icon(p, bc, g.out ? Icon::Close : Icon::Lock, 12 * k, g.out ? col::kText : col::kGreen);
  }
  if (h.focused) focus_ring(c, r, r.w() * 0.5f);
  if (!state().prewarm) BLT2_TEST_TEXT("bahisbtn:" + std::string(g.out ? "out" : g.locked ? "locked" : cs < 0 ? "pick" : "own") + ":" + std::to_string(cs));
  if (h.clicked) bahis_sheet_open(c);
}

bool bahis_cursor_line(const Ctx& c, const Rect& r, bool draw) {
  const std::vector<BahisLocal> locals = bahis_locals(c);
  std::vector<NoteLine> v;
  std::vector<bool> shown(locals.size(), false);
  if (!cursor_lines(c, locals, game_a_name(c.in, c.lang), game_a_press_tr(c.in), v, shown) || v.empty()) return false;
  if (!draw) return true;
  // the first cursor's two lines as one ("Seçmek üzere: Şule · şimdi 6 puan · B ile onayla."); what A does goes first when it does not fit
  const Painter& p = c.p;
  const NoteLine& l = v.front();
  const float size = 13, tw = r.w() - 24;
  std::string t = l.text;
  const bool ps = ps_glyphs(c.in);
  if (v.size() > 1 && hint_width(p, l.face, size, t + " \xC2\xB7 " + v[1].text, 1e6f) <= tw) t += " \xC2\xB7 " + v[1].text;
  p.rect_filled(r, r.h() * 0.5f, box_fill(l.box));
  p.rect_stroke(r, r.h() * 0.5f, 2, box_edge(l.box));
  if (ps) paint_hint_centered(p, r.center(), l.face, size, l.col, t, tw);
  else p.text(r.center(), Align::CenterCenter, l.face, size, l.col, p.fit(t, l.face, size, tw));
  if (!state().prewarm) BLT2_TEST_TEXT("cursorline:" + t);
  return true;
}

float bahis_card(const Ctx& c, ImVec2 tl, float w, bool draw) {
  if (!bahis_card_due(c)) return 0;
  const std::vector<NoteLine> v = note_lines(c, true);
  if (v.empty()) return 0;
  const float inner = w - 20;
  const float th = lay_lines(c, v, 0, 0, inner, 1e6f, false);
  const float h = th + 18;
  if (!draw) return h;
  const Painter& p = c.p;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, 0.8f));
  p.rect_filled(r, 16, rgb(30, 38, 84));
  p.rect_stroke(r, 16, 2, col::kFocusPurple);
  lay_lines(c, v, r.x0 + 10, r.y0 + 9, inner, 1e6f, true);
  if (!state().prewarm) state().bahis_card_at = r;   // [3.7 T-BAHIS-DIK] draw_toast makes it the page's button
  return h;
}

// ── the round-end card: what the own pick(s) won ──
namespace {

struct ResultRow {
  std::string who;
  int seat = -1;        // the local player's seat (party titles wear its dot)
  bool hit = false;     // [3.6 D-KAHIN] the pick SCORED (right, not late, its seat not dying at the decision)
  bool right = false;   // [3.6 D-KAHIN] the pick came true (a late right pick scores 0)
  bool late = false;    // [3.6 D-KAHIN] made in the last 5 seconds: scores 0
  int pts = 0;
  std::string pick;
  int pick_seat = -1;   // the seat that was picked
};

constexpr double kResultS = 7.0;   // the card stays this long (fading in and out), measured from when the board took the round in

std::vector<ResultRow> result_rows(const Ctx& c, uint8_t* mask_out, float* alpha_out) {
  std::vector<ResultRow> rows;
  const std::optional<BahisBoard::Settled> st = state().bahis.last_settled();
  if (!st || !st->valid || c.in.match.kind != MatchKind::Room) return rows;
  const double age = c.time() - st->at;
  if (age < 0 || age >= kResultS) return rows;
  for (const BahisLocal& l : bahis_locals(c)) {
    const std::optional<UiBet> pb = state().bahis.pick_of(l.slot, st->key);
    if (!pb || pb->pick < 0) continue;
    ResultRow r;
    r.who = bahis_seat_name(c, l.seat);
    r.seat = l.seat;
    r.pick_seat = pb->pick;
    // [3.6 D-KAHIN] judged exactly as the tally (and every other device) judges it
    const BahisJudged j = bahis_judge(st->mask, st->valid, st->end, st->alive_end, pb->pick, pb->pts, pb->at);
    r.hit = j.score > 0;
    r.right = j.right;
    r.late = j.late;
    r.pts = pb->pts;
    r.pick = bahis_seat_name(c, pb->pick);
    rows.push_back(std::move(r));
  }
  if (mask_out) *mask_out = st->mask;
  if (alpha_out) *alpha_out = std::clamp((float(age) + 0.2f) * 6.0f, 0.0f, 1.0f) * std::clamp(float(kResultS - age), 0.0f, 1.0f)   /* in at once (a static state shows it), out over the last second */;
  return rows;
}

}  // namespace

bool bahis_result_due(const Ctx& c) {
  float a = 0;
  return !result_rows(c, nullptr, &a).empty() && a > 0.01f;
}

// [owner ruling 121] a line of the round-end card: an optional leading colour dot, plain text and "dot name" cells, wrapped at the cell
// boundaries. Every name in the card wears the dot of its seat's bomber colour (the bots are all "CPU": the dot tells them apart, which
// is what "Seçimin: CPU · Kazanan: CPU" lacked). One routine measures and draws, so the card's height always matches what is painted.
namespace {
struct CardTok {
  std::string text;
  int seat = -1;       // >= 0: a colour dot of the seat's bomber colour, then `text` (its name)
  bool glue = false;   // no gap before the next cell (a name followed by ": ...")
};
struct CardLine {
  Face face = Face::Bold;
  float size = 13;
  ImU32 col = 0;
  std::vector<CardTok> toks;
};

constexpr float kCardGap = 6.0f;   // between two cells of a line

float card_dot_w(float size) { return size * 0.9f + 5.0f; }

// Lays `line` out in a column of width `w` from (x, y); returns the height used. draw = false only measures.
float card_line(const Ctx& c, const CardLine& line, float x, float y, float w, float lh, float alpha, bool draw) {
  const Painter& p = c.p;
  float cx = 0, ly = y;
  int rows = 1;
  const float dw = card_dot_w(line.size);
  for (size_t i = 0; i < line.toks.size(); ++i) {
    const CardTok& t = line.toks[i];
    std::string txt = t.text;
    const float own_dw = t.seat >= 0 ? dw : 0.0f;
    float tw = p.measure(line.face, line.size, txt).x + own_dw;
    // a glued cell ("name" + ": ...") wraps together with the cell it is glued to
    const float tail = (t.glue && i + 1 < line.toks.size()) ? p.measure(line.face, line.size, line.toks[i + 1].text).x : 0.0f;
    if (cx > 0 && cx + tw + tail > w) {   // wrap before a cell that does not fit
      cx = 0;
      ly += lh;
      ++rows;
    }
    if (tw + tail > w) {   // wider than the column (a long name): shorten the name
      txt = p.fit(txt, line.face, line.size, std::max(20.0f, w - own_dw - tail));
      tw = p.measure(line.face, line.size, txt).x + own_dw;
    }
    if (draw) {
      float tx = x + cx;
      if (t.seat >= 0) {
        const int cs = colour_slot(c, t.seat);
        const float r = line.size * 0.44f;
        const ImVec2 dc(tx + r + 1, ly + lh * 0.5f);
        p.circle_filled(dc, r, with_alpha(player_col(cs), alpha));
        p.circle_stroke(dc, r, 1.5f, with_alpha(cs == 1 ? rgb(135, 144, 181) : col::kInk, alpha));
        tx += dw;
        if (!state().prewarm) BLT2_TEST_TEXT("carddot:" + std::to_string(t.seat) + ":" + std::to_string(cs) + ":" + t.text);   // the card's own dots
      }
      p.text(ImVec2(tx, ly + lh * 0.5f), Align::LeftCenter, line.face, line.size, with_alpha(line.col, alpha), txt);
    }
    cx += tw + (t.glue ? 0.0f : kCardGap);
  }
  return float(rows) * lh;
}

#if BLT2_UI_TEST_HOOKS
std::string card_flat(const CardLine& line) {   // the line as plain text (the test hook's view of it)
  std::string s;
  for (size_t i = 0; i < line.toks.size(); ++i) {
    s += line.toks[i].text;
    if (!line.toks[i].glue && i + 1 < line.toks.size()) s += ' ';
  }
  return s;
}
#endif

}  // namespace

float bahis_result_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw) {
  uint8_t mask = 0;
  float a = 0;
  const std::vector<ResultRow> rows = result_rows(c, &mask, &a);
  if (rows.empty() || a <= 0.01f) return 0;
  const Painter& p = c.p;
  const bool party = rows.size() > 1;
  const std::vector<BahisLocal> locals = bahis_locals(c);
  bool any_hit = false, any_late = false;
  for (const ResultRow& r : rows) {
    any_hit = any_hit || r.hit;
    any_late = any_late || r.late;   // [3.6 D-KAHIN]
  }
  char b[160];
  // the title of each local player (party: "<dot> <name>: ..."; the name is the local player's seat name)
  std::vector<CardLine> titles;
  for (size_t i = 0; i < rows.size(); ++i) {
    const ResultRow& r = rows[i];
    CardLine t;
    t.face = Face::Black;
    t.size = size;
    t.col = r.hit ? col::kGreen : col::kText;
    std::string txt;
    if (r.hit || (r.right && r.late)) {   // [3.6 D-KAHIN] a right pick made in the last 5 s: "+0", the clock says why
      const int got = r.hit ? r.pts : 0;
      if (party) std::snprintf(b, sizeof b, c.T(": Kumarbaz +%d puan", got == 1 ? ": Gambler +%d pt" : ": Gambler +%d pts"), got);
      else std::snprintf(b, sizeof b, c.T("Kumarbaz: +%d puan", got == 1 ? "Gambler: +%d pt" : "Gambler: +%d pts"), got);
      if (!r.hit) t.col = col::kYellow;
    } else if (mask == 0) {
      std::snprintf(b, sizeof b, "%s", party ? c.T(": berabere, puan yok", ": a draw, no points") : c.T("Tur berabere, puan yok", "A draw, no points"));
    } else {
      std::snprintf(b, sizeof b, "%s", party ? c.T(": tahmini tutmadı", ": pick missed") : c.T("Tahminin tutmadı", "Your pick missed"));
    }
    if (party) {   // "<dot> <name>" glued to the rest: ": Kumarbaz +4 puan" follows the name directly (no gap cell)
      t.toks.push_back(CardTok{r.who, r.seat, true});
      t.toks.push_back(CardTok{b, -1});
    } else {
      t.toks.push_back(CardTok{b, -1});
    }
    titles.push_back(std::move(t));
    if (r.late) {   // [3.6 D-KAHIN, owner 9 Dec] why a pick made in the last 5 s scored 0: under its own title (a party: under that player's title)
      CardLine lt;
      lt.face = Face::Bold;
      lt.size = size - 2.0f;
      lt.col = col::kYellow;
      lt.toks.push_back(CardTok{c.T("Son 5 saniyede verildi · 0 puan", "Given in the last 5 seconds · 0 pts"), -1});
      titles.push_back(std::move(lt));
    }
  }
  // the sub lines, each with the dots in front of the names: what the pick was and who won (a single local player), then the totals
  std::vector<CardLine> subs;
  auto sub_line = [&](const char* label, std::vector<int> seats, const std::string& tail = std::string()) {
    CardLine l;
    l.face = Face::Bold;
    l.size = size - 2.0f;
    l.col = col::kSoft;
    if (label && *label) l.toks.push_back(CardTok{label, -1});
    for (int s : seats) l.toks.push_back(CardTok{bahis_seat_name(c, s), s});
    if (!tail.empty()) l.toks.push_back(CardTok{tail, -1});
    subs.push_back(std::move(l));
  };
  if (!party && mask != 0 && rows[0].right) {   // [3.6 D-KAHIN] also a late right pick (it won, it scored 0)
    sub_line(c.T("Seçtiğin oyuncu kazandı:", "Your pick won:"), {rows[0].pick_seat});
  } else if (!party && mask != 0) {
    sub_line(c.T("Seçimin:", "Your pick:"), {rows[0].pick_seat});
    std::vector<int> win;
    for (int s = 0; s < kMaxPlayers; ++s)
      if ((mask >> s) & 1) win.push_back(s);
    std::string more;
    if (win.size() > 4) {   // a many-way tie: four names and "+N" keep the card short
      std::snprintf(b, sizeof b, "+%d", int(win.size()) - 4);
      more = b;
      win.resize(4);
    }
    sub_line(c.T("Kazanan:", "Winner:"), win, more);
  }
  if (party) {
    for (const BahisLocal& l : locals) {
      CardLine t;
      t.face = Face::Bold;
      t.size = size - 2.0f;
      t.col = col::kSoft;
      std::snprintf(b, sizeof b, c.T(": Kumarbaz puanı %d", ": Gambler points %d"), bahis_total(c, l.slot));
      t.toks.push_back(CardTok{bahis_seat_name(c, l.seat), l.seat, true});
      t.toks.push_back(CardTok{b, -1});
      subs.push_back(std::move(t));
    }
  } else {
    std::snprintf(b, sizeof b, c.T("Kumarbaz puanın: %d", "Your Gambler points: %d"), bahis_total(c, locals.empty() ? -1 : locals[0].slot));
    sub_line(b, {});
  }
  const float lh = size * 1.3f, sub_size = size - 2.0f, sub_lh = sub_size * 1.3f, tw = w - 54;
  float th = 0, sh = 0;
  for (const CardLine& t : titles) th += card_line(c, t, 0, 0, tw, t.size == size ? lh : sub_lh, 1, false) + 2;
  for (const CardLine& l : subs) sh += card_line(c, l, 0, 0, tw, sub_lh, 1, false) + 1;
  const float h = std::max(44.0f, th + sh + 20);
  if (!draw) return h;
#if BLT2_UI_TEST_HOOKS
  if (!state().prewarm) {
    for (const CardLine& t : titles) BLT2_TEST_TEXT(card_flat(t));
    for (const CardLine& l : subs) BLT2_TEST_TEXT(card_flat(l));
    for (const ResultRow& r : rows)   // [3.6 D-KAHIN] ui_host checks: a late pick per local player's seat
      if (r.late) BLT2_TEST_TEXT("bahislate:" + std::to_string(r.seat) + ":" + std::to_string(r.right ? 1 : 0));
  }
#endif
  const ImU32 edge = any_hit ? col::kGreen : col::kHoverBlue;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r.translate(0, 4), 16, with_alpha(col::kBg, a * 0.8f));
  p.rect_filled(r, 16, with_alpha(rgb(30, 38, 84), a));
  p.rect_stroke(r, 16, 2, with_alpha(edge, a));
  // [3.6 D-KAHIN] no pick scored and one was made in the last 5 s: the clock (the round-end OK wait's icon) instead of the info sign
  if (!any_hit && any_late) paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), Icon::Clock, 18, with_alpha(col::kYellow, a));
  else paint_icon(p, ImVec2(r.x0 + 24, r.y0 + 22), any_hit ? Icon::Check : Icon::Info, 18, with_alpha(edge, a));
  float y = r.y0 + (h - th - sh) / 2;
  for (const CardLine& t : titles) y += card_line(c, t, r.x0 + 44, y, tw, t.size == size ? lh : sub_lh, a, true) + 2;
  for (const CardLine& l : subs) y += card_line(c, l, r.x0 + 44, y, tw, sub_lh, a, true) + 1;
  return h;
}

// The Tab menu's pick page (UI-local like the voice page: the app state stays MatchMenu, the match keeps running).
void draw_bahis_menu(Ctx& c) {
  const Painter& p = c.p;
  const BahisGate g = bahis_gate_now(c);
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 150));
  struct Row {
    std::string id;
    int seat;   // -1 = Geri
  };
  std::vector<Row> rows;
  for (int s = 0; s < kMaxPlayers; ++s)
    if (g.open && g.candidate[size_t(s)]) rows.push_back({"b_seat" + std::to_string(s), s});
  rows.push_back({"b_back", -1});
  const std::optional<UiBet> own = bahis_own(c);
  const bool mobile = c.f.mobile_small();   // [MUI-1] a bottom sheet / right panel, 48 pt rows that scroll
  // [3.7 T-BAHIS-DIK] a phone's page (and one opened from the game) also says what the card said: the rule, the standing pick, the points
  const bool direct = state().bahis_direct;
  const bool sideways = mobile && !c.f.portrait();
  float mw = !mobile ? 440.0f : sideways ? std::min(440.0f, c.f.w * 0.55f) : std::min(c.f.w, 560.0f);
  const std::vector<NoteLine> info = mobile || direct ? note_lines(c, sideways, true) : std::vector<NoteLine>();
  const float info_w = mw - 48 - 12, info_h = info.empty() ? 0.0f : lay_lines(c, info, 0, 0, info_w, 1e6f, false) + 8;
  const float step = mobile ? 54.0f : std::clamp((c.f.h - 20 - 170 - info_h) / float(rows.size()), 34.0f, c.f.compact ? 46.0f : 52.0f);
  const float item_h = step - 6, content_h = info_h + float(rows.size()) * step + 8;
  float mh = 118 - (mobile && !g.open ? 30.0f : 0.0f) + info_h + float(rows.size()) * step + 44;
  Rect r = Rect::xywh(c.f.w / 2 - mw / 2, std::max(10.0f, c.f.h / 2 - mh / 2), mw, mh);
  if (mobile) {
    if (c.f.portrait()) {
      mh = std::min(mh, c.f.h - 40.0f);
      r = Rect::xywh(c.f.w / 2 - mw / 2, c.f.h - mh, mw, mh);
    } else {
      r = Rect::xywh(c.f.w - mw, 0, mw, c.f.h);
    }
  }
  bool scroll_rows = mobile;   // [3.5 PS4-ARAYUZ]
  Rect list_rect = fit_page(c, r, mobile, content_h, 44.0f, scroll_rows);
  if (mobile && !g.open) list_rect.y0 -= 30;   // no "Şimdi seçersen" line
  auto close_page = [&] {   // Geri: to the Tab menu, or [3.7 T-BAHIS-DIK] to the game it was opened from
    if (direct) c.emit(UiActionKind::MenuClose);
    state().bahis_menu = state().bahis_direct = false;
    state().want_default_focus = true;
  };
  if (direct && mobile) {   // a tap beside the sheet closes it
    const Rect out = sideways ? Rect{0, 0, r.x0, c.f.h} : Rect{0, 0, c.f.w, r.y0};
    if (hit(c, out, "b_outside", true, false, false).clicked) close_page();
  }
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kFocusPurple);
  p.text(ImVec2(r.x0 + 28, r.y0 + 38), Align::LeftCenter, Face::Display, 28, col::kText, c.T("Kim kazanır?", "Who wins?"));
  char sub[128];
  const std::vector<BahisLocal> locals = bahis_locals(c);   // [v3.1 BAHIS2] party guests: the page picks for the first who may
  if (locals.size() > 1 && g.own >= 0)
    std::snprintf(sub, sizeof sub, c.T("%s için: şimdi seçersen %d puan.", "For %s: pick now for %d points."), bahis_seat_name(c, g.own).c_str(),
                  std::max(1, g.alive));
  else
    std::snprintf(sub, sizeof sub, c.T("Şimdi seçersen %d puan.", "Pick now for %d points."), std::max(1, g.alive));
  if (g.open) p.text(ImVec2(r.x0 + 28, r.y0 + 72), Align::LeftCenter, Face::Bold, 15, col::kMuted, p.fit(sub, Face::Bold, 15, mw - 56));
  auto draw_rows = [&](Ctx& c) {
  const Painter& p = c.p;
  float y = mobile ? list_rect.y0 : r.y0 + 98;
  if (!info.empty()) lay_lines(c, info, r.x0 + 24, y, info_w, 1e6f, true), y += info_h;
  for (size_t i = 0; i < rows.size(); ++i) {
    const Row& it = rows[i];
    const Rect ir = Rect::xywh(r.x0 + 24, y, mw - 48 - (scroll_rows && rows_scroll(content_h, list_rect) ? 12.0f : 0.0f), item_h);
    const Hit h = hit(c, ir, it.id.c_str(), true, i == 0);
    const bool hot = h.focused || h.hovered;
    const bool mine = it.seat >= 0 && own && own->pick == it.seat;
    p.rect_filled(ir, item_h / 2, hot ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
    p.rect_stroke(ir, item_h / 2, hot ? 3.0f : (mine ? 2.5f : 1.5f), hot ? col::kFocus : (mine ? col::kFocusPurple : col::kPanelBorder));
    if (it.seat < 0) {
      paint_icon(p, ImVec2(ir.x0 + 26, ir.cy()), Icon::Back, 19, col::kText);
      p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, 17, col::kText, c.T("Geri", "Back"));
    } else {
      const int cs = colour_slot(c, it.seat);
      const ImVec2 dc(ir.x0 + 26, ir.cy());
      p.circle_filled(dc, 10, player_col(cs));
      p.circle_stroke(dc, 10, 2, cs == 1 ? rgb(135, 144, 181) : col::kInk);
      float right = ir.x1 - 14;
      if (const int n = state().bahis.count_on(g.key, it.seat); n > 0) {
        paint_bahis_count(c, ImVec2(right - 11, ir.cy()), n, 24, 1.0f);
        right -= 34;
      }
      if (locals.size() > 1) {
        // [3.6 D-SONAN, O-016] a Party: every local player's pick on this seat is a disc in that player's seat colour with its number (P1..)
        for (const BahisLocal& l : locals) {
          const std::optional<UiBet> pb = bahis_pick_of_local(c, l);
          if (!pb || pb->pick != it.seat) continue;
          const int pcs = colour_slot(c, l.seat);
          const ImVec2 pc(right - 9, ir.cy());
          p.circle_filled(pc, 9, player_border(pcs));
          p.circle_stroke(pc, 9, 1.5f, col::kInk);
          char pn[8];
          std::snprintf(pn, sizeof pn, "%d", l.index + 1);
          p.text(pc, Align::CenterCenter, Face::Black, 11.5f, (pcs == 2 || pcs == 3) ? col::kText : col::kInk, pn);
          if (!state().prewarm) BLT2_TEST_TEXT("pickdot:" + std::to_string(l.index) + ":" + std::to_string(it.seat) + ":" + std::to_string(pcs) + ":menu");
          right -= 24;
        }
      } else if (mine) {
        p.text(ImVec2(right, ir.cy()), Align::RightCenter, Face::Bold, 14, col::kFocusPurple, c.T("seçimin", "your pick"));
        right -= p.measure(Face::Bold, 14, c.T("seçimin", "your pick")).x + 10;
      }
      p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, 17, col::kText,
             p.fit(bahis_seat_name(c, it.seat), Face::Black, 17, std::max(40.0f, right - (ir.x0 + 48) - 8)));
    }
    if (h.clicked) {
      if (it.seat >= 0) {
        bahis_pick(c, it.seat);
        state().bahis_menu = state().bahis_direct = false;
        c.emit(UiActionKind::MenuClose);   // back to the game: the pick is made
      } else {
        close_page();
      }
    }
    y += step;
  }
  };
  if (scroll_rows) screens::scroll_area(c, list_rect, "m_menu_rows", content_h, draw_rows);
  else draw_rows(c);
  const bool pad = pad_hints(c.in);   // [3.5 PS4-12]
  if (!mobile && !touch_hints(c.in)) paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 26), Face::Bold, 13, col::kFaint,
         pad ? fmts(c.T("%s: seç · seçimine tekrar %s: geri al · %s: geri", "%s: pick · %s on your pick: withdraw · %s: back"), confirm_name(c.in), confirm_name(c.in), back_name(c.in))   // [3.7 Q-KOL]
             : std::string(c.T("Tıkla: seç · seçimine tekrar tıkla: geri al · Esc: geri", "Click: pick · click your pick: withdraw · Esc: back")), r.w() - 24);
  if (back_pressed()) close_page();
}

}  // namespace blt2::ui::overlay
