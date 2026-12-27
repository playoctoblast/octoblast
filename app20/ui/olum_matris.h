// app20/ui/olum_matris.h -- [3.5 OLUM-MATRIS, ruling 225] "Kim kimi patlattı?": the who-blew-up-whom matrix of the running game, the pure
// rules (std only: app_tests checks them; the overlay ui/overlay/olum_matris.cpp draws them; docs/v35/OLUM-MATRIS.md).
//
// Where the numbers come from: the Oyun Karnesi's tracker (session/karne_ram.*), which every station runs over its own emulated RAM,
// read only, once per emulated frame (the same lockstep state everywhere, so every station shows the same numbers without a network
// message). The tracker already keeps, per seat, everything the matrix needs; nothing new is read and nothing is written:
//   * seat[k].kills_on[v]  deaths of v that the game credited to k (k != v): the victim's killer byte (+0x1D6 low 7 bits) at the death;
//                          the game writes there the owner of the blast that covers the victim's cell (field cell +5), i.e. the PLACER of
//                          that bomb, also after a kick or a throw, and in a chain the owner of the bomb whose own blast reached the victim
//                          (not whoever set the chain off); with a revenge bomb (bit 7) the thrower
//   * seat[v].self_kills   deaths of v by v's own bomb (killer byte == own number; a skull's forced bombs count as own bombs)
//   * seat[v].deaths       every death of v, any cause
// so the deaths with no player cause (killer byte 0: a falling block / the pressure block, bomb type 2, the blocks rule clearing a dead
// owner's credit, the original disconnect path) are deaths - self_kills - sum_k kills_on[k][v] (the "diğer" row; shown only when > 0).
// One game = the tracker's game (reset at the start of a new game, kept across its rounds); a new session's tracker is a new game too.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "ui/ui_input.h"

namespace blt2 {

// ── the matrix ──
struct MatrisAward {
  bool any = false;       // somebody qualifies (else the chip shows the neutral dash)
  int who = -1;           // the first seat in seat order that holds it (the killer of the feud pair)
  int whom = -1;          // the feud's victim (-1 for the other two awards)
  int value = 0;          // kills / repeats / self kills
  int others = 0;         // how many MORE seats (pairs) share the value: the chip says "+N"
};

struct MatrisView {
  int n = 0;                                                // seats in the game (rows and columns, seat order 0..n-1)
  int rounds = 0;                                           // rounds closed
  int round_now = 0;                                        // the round on the pill: closed + the open one
  bool live = false;                                        // a battle game is tracked
  std::array<std::array<uint16_t, kMaxPlayers>, kMaxPlayers> cell{};   // cell[k][v]: v blown up by k; the diagonal = by one's own bomb
  std::array<uint16_t, kMaxPlayers> other{};                // per victim: deaths with no player cause
  bool has_other = false;                                   // the "diğer" row is shown
  std::array<uint16_t, kMaxPlayers> kills{};                // row totals (the flame column): kills of OTHER players, the diagonal not counted
  std::array<uint16_t, kMaxPlayers> died{};                 // column totals (the "patladı" row): every death, the diagonal and "diğer" included
  int leader = -1;                                          // the crown: the ONE seat with the most kills (>= 1); a tie at the top = nobody
  MatrisAward top;                                          // Bombacıbaşı: most kills (>= 1)
  MatrisAward feud;                                         // Kan davası: the most repeated ordered pair k -> v, k != v (>= 2 times)
  MatrisAward self;                                         // Kendi kuyusunu kazan: most deaths by one's own bomb (>= 1)
};

constexpr int kMatrisFeudMin = 2;   // one kill is no feud

inline int matris_players(const UiKarne& k) {
  int n = std::clamp(k.n_players, 0, kMaxPlayers);
  if (n == 0)
    for (int s = 0; s < kMaxPlayers; ++s)
      if (k.seat[size_t(s)].present) n = s + 1;
  return n;
}

inline MatrisView matris_build(const UiKarne& k) {
  MatrisView m;
  m.live = k.live;
  m.n = matris_players(k);
  m.rounds = std::max(0, k.rounds);
  m.round_now = m.rounds + (k.round_open ? 1 : 0);
  const int n = m.n;
  for (int a = 0; a < n; ++a) {
    const UiKarneSeat& s = k.seat[size_t(a)];
    for (int v = 0; v < n; ++v) {
      if (v == a) continue;
      m.cell[size_t(a)][size_t(v)] = s.kills_on[size_t(v)];
      m.kills[size_t(a)] = uint16_t(std::min<int>(0xFFFF, m.kills[size_t(a)] + s.kills_on[size_t(v)]));
    }
    m.cell[size_t(a)][size_t(a)] = s.self_kills;
  }
  for (int v = 0; v < n; ++v) {
    int by_players = 0;
    for (int a = 0; a < n; ++a) by_players += m.cell[size_t(a)][size_t(v)];   // the diagonal (self) included
    const int deaths = k.seat[size_t(v)].deaths;
    const int other = std::max(0, deaths - by_players);
    m.other[size_t(v)] = uint16_t(other);
    m.has_other = m.has_other || other > 0;
    m.died[size_t(v)] = uint16_t(std::min(0xFFFF, by_players + other));
  }
  // the awards and the crown (ties: the first seat in seat order, "+N" for the others; the crown only for a single leader)
  auto best = [&](auto value_of, int min) {
    MatrisAward w;
    for (int s = 0; s < n; ++s) {
      const int v = value_of(s);
      if (v < min) continue;
      if (!w.any || v > w.value) {
        w = MatrisAward{};
        w.any = true, w.who = s, w.value = v;
      } else if (v == w.value) {
        ++w.others;
      }
    }
    return w;
  };
  m.top = best([&](int s) { return int(m.kills[size_t(s)]); }, 1);
  m.self = best([&](int s) { return int(m.cell[size_t(s)][size_t(s)]); }, 1);
  m.leader = m.top.any && m.top.others == 0 ? m.top.who : -1;
  for (int a = 0; a < n; ++a)
    for (int v = 0; v < n; ++v) {
      if (a == v) continue;
      const int c = m.cell[size_t(a)][size_t(v)];
      if (c < kMatrisFeudMin) continue;
      if (!m.feud.any || c > m.feud.value) {
        m.feud = MatrisAward{};
        m.feud.any = true, m.feud.who = a, m.feud.whom = v, m.feud.value = c;
      } else if (c == m.feud.value) {
        ++m.feud.others;
      }
    }
  return m;
}

// the heat of a cell: 0 = neutral (a dot), 1 light yellow, 2 stronger yellow, 3 = three or more (orange-red, light text)
inline int matris_heat(int count) { return count <= 0 ? 0 : count >= 3 ? 3 : count; }

// ── when the open button is offered ──
// A battle game is tracked (the tracker saw a battle of this game: other 8-player modes have no battle scene, so no button there) and
//   * this device watches the game (a spectator) or plays a recording: always;
//   * otherwise: between rounds (no battle frame now: the round result, Results, The Result), once the round is decided (the game's
//     end-of-round show), or while the own bomber is dead in the round. Never while the own bomber is alive in a running round.
struct MatrisOfferIn {
  bool live = false;          // UiKarne::live
  int n = 0;                  // players of the game
  bool watcher = false;       // spectator or a replay
  bool battle = false;        // UiRamSnapshot::valid (a battle frame)
  bool decided = false;       // UiRamSnapshot::decided
  int own = -1;               // the own seat (-1 none)
  bool own_valid = false;     // its RAM slot passed the guard
  bool own_alive = true;      // its bomber is alive
};
inline bool matris_offered(const MatrisOfferIn& i) {
  if (!i.live || i.n < 2) return false;
  if (i.watcher) return true;
  if (!i.battle || i.decided) return true;
  if (i.own < 0 || i.own >= i.n) return false;   // a battle frame without an own bomber (a party guest list, a seat the game does not have)
  return i.own_valid && !i.own_alive;
}

// ── the shortcut (ruling 239, KUCUK-2) ──
// L3 (a pad's left stick click) on every platform, and one keyboard key (app/matris_keys.h): the host takes the press itself (never the game's,
// never read through the session's DS keys, so it works in every kind of game: room, single, party, spectating, replay) and hands the UI a
// one-frame UiInputInfo::matris_shortcut. The UI opens the card only when matris_offered(): while the own bomber is dead, between rounds, for
// a watcher or a replay. The short-Select opening of OLUM-MATRIS (grace / hold logic) is gone: Select reaches only the game again.
// The card closes by itself when a new round starts (matris_round_started), except for a watcher / a replay.
struct MatrisRoundIn {
  bool round_open_at_open = false;   // UiKarne::round_open when the card opened
  uint16_t key_at_open = 0;          // UiKarne::round_key when the card opened
  uint32_t tracker_at_open = 0;      // UiKarne::tracker when the card opened
  bool round_open = false;           // now
  uint16_t key = 0;
  uint32_t tracker = 0;
};
inline bool matris_round_started(const MatrisRoundIn& i) {
  if (i.tracker != 0 && i.tracker_at_open != 0 && i.tracker != i.tracker_at_open) return true;   // a new match
  return i.round_open && (!i.round_open_at_open || i.key != i.key_at_open);
}

// ── the texts (TR + EN; one table so they can change in one place; approved by the owner 29 Nov 2026, rulings 236-238) ──
struct MatrisText {
  const char* tr;
  const char* en;
};
namespace matris_text {
constexpr MatrisText kButton{"Patlatma skorları", "Blast scores"};   // ruling 236 (was "Kim kimi?")
constexpr MatrisText kTitle{"Kim kimi patlattı?", "Who blew up whom?"};
constexpr MatrisText kRound{"Tur %d", "Round %d"};
constexpr MatrisText kCorner{"patlatan \xE2\x86\x93 \xC2\xB7 patlayan \xE2\x86\x92", "bomber \xE2\x86\x93 \xC2\xB7 blown up \xE2\x86\x92"};
constexpr MatrisText kDied{"patladı", "blown up"};
constexpr MatrisText kOther{"diğer", "other"};
constexpr MatrisText kOtherHint{"blok, süre", "blocks, time"};
constexpr MatrisText kYou{"sen", "you"};
constexpr MatrisText kTop{"Bombacıbaşı", "Chief bomber"};
constexpr MatrisText kFeud{"Kan davası", "Blood feud"};
constexpr MatrisText kSelf{"Kendi kuyusunu kazan", "Own goal"};
constexpr MatrisText kTimes{"%d kez", "%d times"};
constexpr MatrisText kOnce{"%d kez", "%d time"};
constexpr MatrisText kLegend{"Kesik çizgili kutu: kendi bombasıyla patlama", "Dashed box: blown up by one's own bomb"};
constexpr MatrisText kBack{"Geri", "Back"};
constexpr MatrisText kEmpty{"Bu oyunda henüz kimse patlamadı.", "Nobody has been blown up in this game yet."};
constexpr MatrisText kMenuRow{"Kim kimi patlattı?", "Who blew up whom?"};
}  // namespace matris_text

}  // namespace blt2
