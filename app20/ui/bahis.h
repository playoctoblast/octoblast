// app20/ui/bahis.h -- Ölüler Bahsi ("Kim kazanır?"), the pure rules (v3.1 B13, PLAN 8.1 rulings 101-102, docs/v31/w1_BAHIS.md).
// Plain C++17, std only: the overlay (ui/overlay/bahis.cpp, tab_menu.cpp, players.cpp, narrow.cpp, karne.cpp) draws it and
// app_tests / ui_host check it.
//
// The rules (owner, 7 Nov 2026):
//   * a player who is DEAD in the current round picks who wins it; it has no effect on the game;
//   * the pick is worth the number of players ALIVE at the moment of the pick (8 alive -> 8 points, 1 alive -> 1);
//   * the pick can be changed until the game decides the round (the winner is then known); the LAST pick counts, with the
//     points of THAT moment;
//   * next to every alive player's name the number of picks on it is shown to everybody;
//   * the result is the round's winners mask (0x0210E1E0, UiKarne::results): a draw (mask 0) has no winner and no points;
//   * the points of the game go to the Oyun Karnesi as the "Kâhin" row: the leader by points, then by hits;
//   * nothing real is at stake.
//
// How the picks travel: each device sends its own pick to the room's server (SetBet) and reads everybody's from the room state
// (RoomDetail::bets); each device judges the rounds itself from its own emulated RAM. The board below merges the two.
//
// [3.6 D-KAHIN, O-035] The owner's rule of 5 Dec 2026 (the "DÜZELTME" line of ACIK_ISLER; it replaces "the last pick counts" once
// few are alive):
//   * 4 or more players alive: a dead player's pick is free: give it, change it, withdraw it (as before);
//   * 3 or fewer alive: every dead player has ONE pick, which cannot be changed or withdrawn. A pick standing when the count drops to
//     3 is that player's locked pick; a player with no pick then (one who dies among the last 3, or one who never picked) may pick
//     once, locked at once. If the picked player dies the pick scores 0 and there is no new pick (ruling 115a, at any count);
//   * a pick must be made at least 5 seconds before the round ends: a pick made in the last kBahisLateTicks game ticks before the
//     round's decision scores 0, even when right. Both numbers are game ticks (the pick's UiBet::at, the tracker's
//     UiBahisResult::end_tick), equal on every device and carried by the server, so every device and the server's list agree;
//   * the lock is also the server's (net/blt2-net lobby_bets.rs, lansrv set_bet: a request with `at`); the UI never offers a change.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2 {

// (the PlaceBet action value helpers, kBahisWithdraw and bahis_action_value / bahis_value_*, are in ui/ui_input.h: the app
// decodes the action and may include only that header from ui/)

// [3.6 D-SONAN, BAHIS-AYNI-EKRAN O-016] The colour a local player's pick marks wear. One player on the device: -1 (the green marks of every
// earlier build, "seçimin"). Several (a Party in a room: owner and guests share one screen): the colour slot of that player's own seat (the
// bomber colour the list's dot, the strip's dot and the pad cursor already carry), so whose pick it is can be told at a glance, also when
// the owner died first and a guest's pick is the one standing.
inline int bahis_pick_cs(size_t n_locals, int colour_slot) { return n_locals > 1 && colour_slot >= 0 ? colour_slot % kMaxPlayers : -1; }

// A seat's bit in a winners mask.
inline bool bahis_hit(uint8_t winner_mask, int pick) { return pick >= 0 && pick < kMaxPlayers && winner_mask != 0 && ((winner_mask >> pick) & 1) != 0; }

// ── [3.6 D-KAHIN, O-035] the lock and the 5-second rule ──
constexpr int kBahisLockAlive = 3;            // with this many alive or fewer a standing pick is locked (lobby_bets.rs BET_LOCK_ALIVE)
constexpr uint32_t kBahisLateTicks = 300;     // 5 s of game ticks at 60 Hz before the round's decision: a pick made in them scores 0
constexpr uint32_t kBahisTickMax = 0x7FFFFFFFu;   // the largest tick the board keeps (BB2 text: 31 bits on every platform)

// Is the standing pick of a dead player locked? `alive_now` = players alive now; `standing_pts` = the points of its standing pick of the
// round (0 = it has none). A pick made with 3 or fewer alive is locked for good (also if a seat came back), one made earlier from the
// moment 3 or fewer are alive.
inline bool bahis_locked(int alive_now, int standing_pts) {
  return standing_pts > 0 && (standing_pts <= kBahisLockAlive || alive_now <= kBahisLockAlive);
}

// Was the pick made in the last 5 seconds? `at` = the pick's tick of the round, `end` = the round's decision tick (UiBahisResult::end_tick).
// Either unknown (0: a pick of an older app, a server that does not carry the tick, a round without a decision) = not late.
inline bool bahis_late(uint32_t at, uint32_t end) { return at != 0 && end != 0 && uint64_t(at) + kBahisLateTicks > uint64_t(end); }

// One pick of one closed round, judged: `right` = the round was decided, the picked seat is among its winners and was not dying at the
// decision; `late` = made in the last 5 seconds; `score` = the points it brings (its pts when right and not late, else 0).
struct BahisJudged {
  bool right = false;
  bool late = false;
  bool dead = false;   // the picked seat was dying at the decision (the pick scores 0)
  int score = 0;
};
inline BahisJudged bahis_judge(uint8_t winner_mask, bool valid, uint32_t end, uint8_t alive_end, int pick, int pts, uint32_t at) {
  BahisJudged j;
  j.dead = end != 0 && pick >= 0 && pick < kMaxPlayers && ((alive_end >> pick) & 1) == 0;
  j.late = bahis_late(at, end);
  j.right = valid && bahis_hit(winner_mask, pick) && !j.dead;
  j.score = j.right && !j.late ? std::clamp(pts, 0, kMaxPlayers) : 0;
  return j;
}

// ── may the own seat pick now? ──
// Pure on what the overlay has: the room match (not single / party / replay), a server that takes bets, a live battle round
// (ram.valid, the tracker's round open), the own seat dead (a bomber that is not alive; an own seat the game does not have, or
// a CPU, never bets), the round not decided yet, and somebody alive to pick.
struct BahisGate {
  bool open = false;
  int own = -1;             // the own seat
  int alive = 0;            // players alive now (the points of a pick made now)
  std::array<bool, kMaxPlayers> candidate{};   // seats that can be picked (alive)
  uint16_t key = 0;         // the round key
  bool out = false;         // [BAHIS2, ruling 115a] the own pick of this round died: the bet is lost, no new pick this round
  uint8_t alive_mask = 0;   // bit s = seat s alive (sent with a pick: the server refuses a pick whose seat died)
  bool locked = false;      // [3.6 D-KAHIN] the own standing pick is locked (3 or fewer alive): it shows, nothing can change it
  uint32_t tick = 0;        // [3.6 D-KAHIN] the round's game tick now (UiKarne::round_tick): a pick made now carries it
};
inline BahisGate bahis_gate(const UiMatch& m, const UiBets& bets, int own_seat) {
  BahisGate g;
  if (m.kind != MatchKind::Room || !bets.supported || !m.ram.valid || !m.karne.round_open) return g;
  const int n = m.ram.n_players;
  if (n < 2 || n > kMaxPlayers) return g;
  for (int s = 0; s < n; ++s) {
    const UiRamSlot& rs = m.ram.slot[size_t(s)];
    if (rs.valid && rs.alive) {
      g.candidate[size_t(s)] = true;
      g.alive_mask = uint8_t(g.alive_mask | (1u << s));
      ++g.alive;
    }
  }
  g.own = own_seat;
  g.key = m.karne.round_key;
  g.tick = m.karne.round_tick;
  if (own_seat < 0 || own_seat >= n || m.ram.decided || g.alive < 1) return g;
  const UiRamSlot& me = m.ram.slot[size_t(own_seat)];
  if (!me.valid || me.alive || me.kind == RamKind::Cpu) return g;
  g.open = true;
  return g;
}

// [3.6 D-KAHIN] The gate of one seat with its standing pick of the round: ruling 115a first (the pick died: `out`, closed), then the lock
// (3 or fewer alive: `locked`, closed: no change, no withdrawal). A seat without a pick stays open (one pick, locked at once if few are alive).
inline BahisGate bahis_gate_with_pick(BahisGate g, bool pick_dead, const std::optional<UiBet>& standing) {
  if (!g.open || !standing) return g;
  if (pick_dead) {
    g.open = false;
    g.out = true;
  } else if (bahis_locked(g.alive, standing->pts)) {
    g.open = false;
    g.locked = true;
  }
  return g;
}

// [BAHIS2, ruling 115a] Is the pick (a seat, or -1) of this round dead? Then the bet is lost and the seat may not pick again.
inline bool bahis_pick_dead(const UiMatch& m, int pick) {
  return pick >= 0 && pick < kMaxPlayers && m.ram.valid && m.ram.slot[size_t(pick)].valid && !m.ram.slot[size_t(pick)].alive;
}

// ── the direct pick with the pad (v3.1 BAHIS2, owner 8 Nov: "an dead player picks directly with the pad") ──
// One cursor per local player (the owner and each party guest of the device). It reads only the player's DS key mask
// (UiLocalKeys: the stick is already folded into the D-pad bits with the session's hysteresis), so it takes nothing from the
// game and nothing from the Tab menu chord: the keys keep going to the game exactly as before, and a dead player's keys do
// nothing there. What keeps it from picking by accident:
//   * the edges are taken from the first frame on, whatever the state: a direction held when the gate opens (the stick the
//     player was steering with when his bomber died) is never a fresh press (REV-CILAUI-2: a held stick is no new press);
//   * nothing counts for kGraceS after the gate opened (the death mash);
//   * the first Left/Right/Up/Down press only SHOWS the cursor (on the player's own pick, else the first / last alive
//     player); further presses move it, cyclically, in the panel's order; A picks what the cursor is on only while it is
//     shown (A alone never picks); it hides again after kIdleS without input and when the gate closes;
//   * a pick is the same pick as a tap: the same player again withdraws it, a new one replaces it, the last counts.
class BahisPadCursor {
 public:
  static constexpr double kGraceS = 0.8;   // the gate must have been open this long before a press counts
  static constexpr double kIdleS = 6.0;    // the cursor hides after this long without a press

  struct Out {
    int cursor = -1;   // the seat the cursor is on (shown) or -1
    int pick = -1;     // A was pressed on `cursor`: the seat to pick (toggle) or -1
  };

  // keys: the player's DS key mask this frame. open: may this seat pick now. order: the alive seats in the panel's order.
  // current: the seat of the player's own pick this round, or -1. suspended: the pads are not the match's (the Tab menu, a card
  // of the session, a replay): whatever is held when it ends is not a fresh press (REV-CILAUI-2), and the grace starts over.
  Out update(uint16_t keys, bool open, const std::vector<int>& order, int current, double now_s, bool suspended = false) {
    const uint16_t edge = suspended ? uint16_t(0) : uint16_t(keys & ~prev_);
    prev_ = suspended ? uint16_t(0xFFFF) : keys;
    Out o;
    if (suspended || !open || order.empty()) {
      cursor_ = -1;
      open_since_ = -1;
      return o;
    }
    if (open_since_ < 0) open_since_ = now_s;
    if (now_s - open_since_ < kGraceS) return o;
    // a seat that died under the cursor: on to the next alive one
    if (cursor_ >= 0 && std::find(order.begin(), order.end(), cursor_) == order.end()) {
      int next = order.front();
      for (int s : order)
        if (s > cursor_) {
          next = s;
          break;
        }
      cursor_ = next;
    }
    if (cursor_ >= 0 && now_s - last_input_ > kIdleS) cursor_ = -1;
    const bool fwd = (edge & (kDsKeyRight | kDsKeyDown)) != 0, back = (edge & (kDsKeyLeft | kDsKeyUp)) != 0;
    if (fwd != back) {   // both at once (an odd chord) is nothing
      last_input_ = now_s;
      if (cursor_ < 0) {
        const bool have = current >= 0 && std::find(order.begin(), order.end(), current) != order.end();
        cursor_ = have ? current : (fwd ? order.front() : order.back());
      } else {
        const size_t i = size_t(std::find(order.begin(), order.end(), cursor_) - order.begin());
        cursor_ = fwd ? order[(i + 1) % order.size()] : order[(i + order.size() - 1) % order.size()];
      }
    } else if ((edge & kDsKeyA) != 0 && cursor_ >= 0) {
      last_input_ = now_s;
      o.pick = cursor_;
    }
    o.cursor = cursor_;
    return o;
  }
  int cursor() const { return cursor_; }
  void reset() { *this = BahisPadCursor(); }

 private:
  uint16_t prev_ = 0;
  int cursor_ = -1;
  double open_since_ = -1;
  double last_input_ = 0;
};

// ── the board: every pick the device knows, and the judged rounds ──
class BahisBoard {
 public:
  static constexpr double kPendingS = 4.0;   // an own pick the server has not echoed yet shields it from an older server list

  void reset() { *this = BahisBoard(); }

  // Every frame of a match: a new tracker = a new match (everything forgotten); the room's list is merged (the last entry
  // of a (slot, round) wins: the server's list is in pick order and a slot's two newest rounds are kept); the rounds the
  // tracker closed since the last frame are taken in.
  void sync(const UiKarne& k, const UiBets& room, const UiSeatMap& seats, double now_s) {
    if (k.tracker != tracker_) {
      reset();
      tracker_ = k.tracker;
    }
    game_ = k.game;
    // the seat each lobby slot plays, latched while the match runs (a player who leaves drops out of the roster, the points stay).
    // [3.6 D-KARNE, H-143] only the settled map of a running battle round replaces a latched seat: right after the match opens the
    // room's map passes through states that still carry lobby-phase seats; outside a round a slot with no seat yet still takes one
    for (int slot = 0; slot < kMaxPlayers; ++slot)
      if (const int seat = seats.aid_for_slot(slot); seat >= 0 && seat < kMaxPlayers && (k.round_open || seat_of_slot_[size_t(slot)] < 0))
        seat_of_slot_[size_t(slot)] = int8_t(seat);
    // the rounds closed since the last sync (a stall longer than the ring loses the oldest: they settle nothing)
    uint32_t from = results_seen_;
    if (k.results_total > from + uint32_t(kBahisResultRing)) from = k.results_total - uint32_t(kBahisResultRing);
    for (uint32_t i = from; i < k.results_total; ++i) {
      const UiBahisResult& r = k.results[size_t(i % uint32_t(kBahisResultRing))];
      Round rr;
      rr.key = r.key;
      rr.mask = r.winner_mask;
      rr.valid = r.valid;
      rr.end = r.end_tick;      // [3.6 D-KAHIN]
      rr.alive_end = r.alive_end;
      rr.at = now_s;   // [BAHIS3] when this device took the result in: the round-end card is shown for a few seconds from here
      rounds_.push_back(rr);
    }
    results_seen_ = std::max(results_seen_, k.results_total);
    if (!room.supported) return;
    supported_ = true;
    for (const UiBet& b : room.list) {
      if (b.slot < 0 || b.slot >= kMaxPlayers || b.pick < 0 || b.pick >= kMaxPlayers || b.pts < 1 || b.pts > kMaxPlayers) continue;
      const uint16_t key = uint16_t(b.rnd & 0xFFFF);
      if (Own* o = own_for(b.slot, key); o && now_s < o->until && !(o->entry.pick == b.pick && o->entry.pts == b.pts)) continue;   // shielded
      // [3.6 D-KAHIN] the server's tick (none from an older server) is every device's; clamped to 31 bits like save() / restore() (no
      // round lasts that long: only a forged value is changed, and the same way everywhere)
      put(b.slot, key, b.pick, b.pts, std::min<uint32_t>(b.at, kBahisTickMax));
      if (Own* o = own_for(b.slot, key); o && o->entry.pick == b.pick && o->entry.pts == b.pts) o->until = 0;   // echoed
    }
    // [3.6 D-KARNE, H-145] The server's list is the truth for every round of this game it still holds whole, the closed ones too: the
    // server keeps a slot's kBetRoundsPerSlot newest picks, so a pick of a seated slot it no longer lists while that slot has fewer
    // newer picks listed was withdrawn (or refused), not trimmed. Every device that polls converges on the same picks for those rounds
    // whenever its polls came (before: only the open round was corrected, so a pick withdrawn or refused around a round's decision stayed
    // on the devices that had seen it, and the Kumarbaz row differed). A trimmed round, or a slot that left the room, keeps what was known;
    // only the own pick in flight is shielded.
    for (auto it = bets_.begin(); it != bets_.end();) {
      if (uint32_t(it->key >> 8) != (k.game & 0xFFu) || seats.aid_for_slot(it->slot) < 0) {
        ++it;
        continue;
      }
      bool listed = false;
      int newer = 0;
      for (const UiBet& b : room.list) {
        if (b.slot != it->slot) continue;
        const uint16_t bk = uint16_t(b.rnd & 0xFFFF);
        listed = listed || bk == it->key;
        newer += bk > it->key ? 1 : 0;
      }
      const Own* o = own_for(it->slot, it->key);
      if (!listed && newer < kBetRoundsPerSlot && !(o && now_s < o->until)) it = bets_.erase(it);
      else ++it;
    }
  }
  // the server keeps this many newest rounds' picks per slot (net/blt2-net lobby_bets.rs BET_ROUNDS_PER_SLOT, lansrv bets_put)
  static constexpr int kBetRoundsPerSlot = 2;

  // The own pick, at once (before the server echoes it): shielded for kPendingS. pick < 0 withdraws it. at = its tick of the round.
  void set_own(int slot, uint16_t key, int pick, int pts, double now_s, uint32_t at = 0) {
    if (pick < 0) {
      erase(slot, key);
      own_.push_back(Own{slot, key, Entry{slot, key, -1, 0, 0}, now_s + kPendingS});
      prune_own();
      return;
    }
    at = std::min(at, kBahisTickMax);
    put(slot, key, pick, pts, at);
    own_.push_back(Own{slot, key, Entry{slot, key, pick, pts, at}, now_s + kPendingS});
    prune_own();
  }

  // ── queries ──
  std::optional<UiBet> pick_of(int slot, uint16_t key) const {
    for (const Entry& e : bets_)
      if (e.slot == slot && e.key == key) return UiBet{e.slot, e.pick, e.pts, e.key, e.at};
    return std::nullopt;
  }
  // picks on seat `seat` in round `key` (everybody's, the own one included)
  int count_on(uint16_t key, int seat) const {
    int n = 0;
    for (const Entry& e : bets_) n += (e.key == key && e.pick == seat) ? 1 : 0;
    return n;
  }
  int bets_in(uint16_t key) const {
    int n = 0;
    for (const Entry& e : bets_) n += e.key == key ? 1 : 0;
    return n;
  }
  bool supported() const { return supported_; }
  int seat_of(int slot) const { return slot >= 0 && slot < kMaxPlayers ? seat_of_slot_[size_t(slot)] : -1; }

  // The Kâhin tally of the game with serial `game` (UiKarne::game), by LOBBY slot of the bettor: the points of the picks that
  // came true and how many. A draw or an undecided round settles nothing. [3.6 D-KAHIN] A pick made in the last 5 seconds, or one
  // whose seat was dying at the decision, scores nothing (bahis_judge) and is no hit; it still counts as a pick made (`bets`).
  struct Tally {
    std::array<uint16_t, kMaxPlayers> pts{};
    std::array<uint16_t, kMaxPlayers> hits{};
    std::array<uint16_t, kMaxPlayers> bets{};
    int rounds = 0;   // judged rounds with a winner
  };
  Tally tally(uint32_t game) const {
    Tally t;
    for (const Round& r : rounds_) {
      if (uint32_t(r.key >> 8) != (game & 0xFF)) continue;
      if (r.valid && r.mask != 0) ++t.rounds;
      for (const Entry& e : bets_) {
        if (e.key != r.key || e.pick < 0) continue;
        if (t.bets[size_t(e.slot)] < 0xFFFF) ++t.bets[size_t(e.slot)];
        const BahisJudged j = bahis_judge(r.mask, r.valid, r.end, r.alive_end, e.pick, e.pts, e.at);
        if (j.score > 0) {
          t.pts[size_t(e.slot)] = uint16_t(std::min<int>(0xFFFF, t.pts[size_t(e.slot)] + j.score));
          if (t.hits[size_t(e.slot)] < 0xFFFF) ++t.hits[size_t(e.slot)];
        }
      }
    }
    return t;
  }
  size_t rounds_judged() const { return rounds_.size(); }

  // ── [3.6 DURUM-UYGULAMA] the board as text (the app part of the host's J; docs/v36/DURUM-UYGULAMA.md "App blob") ──
  // "BB2 <supported> <n_bets> <n_rounds> <seat_of_slot x8> {<slot> <key> <pick> <pts> <at>}x n_bets {<key> <mask> <valid> <end> <alive_end>}x n_rounds"
  // in decimal, one space apart. Bets in (key, slot) order, rounds in the order judged: two stations with the same picks and
  // the same judged rounds write the same text (the gates compare its FNV). The own picks in flight are not carried.
  // [3.6 D-KAHIN] BB2 = BB1 + each pick's tick and each round's decision tick and alive mask (the lock / 5-second rule's inputs);
  // restore() still takes BB1 (those read as unknown: never late, no "dying" check).
  static constexpr size_t kSaveBetsMax = 1024, kSaveRoundsMax = 512;
  std::string save() const {
    std::vector<Entry> b = bets_;
    std::sort(b.begin(), b.end(), [](const Entry& x, const Entry& y) { return x.key != y.key ? x.key < y.key : x.slot < y.slot; });
    if (b.size() > kSaveBetsMax) b.erase(b.begin(), b.end() - long(kSaveBetsMax));
    const size_t r0 = rounds_.size() > kSaveRoundsMax ? rounds_.size() - kSaveRoundsMax : 0;
    std::string s = "BB2 " + std::to_string(supported_ ? 1 : 0) + " " + std::to_string(b.size()) + " " + std::to_string(rounds_.size() - r0);
    for (int8_t v : seat_of_slot_) s += " " + std::to_string(int(v));
    for (const Entry& e : b)
      s += " " + std::to_string(e.slot) + " " + std::to_string(e.key) + " " + std::to_string(e.pick) + " " + std::to_string(e.pts) + " " +
           std::to_string(e.at);
    for (size_t i = r0; i < rounds_.size(); ++i)
      s += " " + std::to_string(rounds_[i].key) + " " + std::to_string(int(rounds_[i].mask)) + " " + std::to_string(rounds_[i].valid ? 1 : 0) + " " +
           std::to_string(rounds_[i].end) + " " + std::to_string(int(rounds_[i].alive_end));
    return s;
  }
  // The host's board on a newcomer that loaded the host's J: everything replaced (the newcomer's own picks of the old view go),
  // `tracker` / `results_total` = the restored scorecard's (UiKarne), so the rounds it closes from here on are taken in once.
  // Strict: any malformed or out-of-range field = false and the board is left as it was.
  bool restore(const std::string& text, uint32_t tracker, uint32_t game, uint32_t results_total) {
    const char* p = text.c_str();
    const char* const end = p + text.size();
    auto num = [&](long lo, long hi, long* out) {
      if (p >= end || *p != ' ') return false;
      ++p;
      if (p >= end || !((*p >= '0' && *p <= '9') || *p == '-')) return false;
      char* e = nullptr;
      // [3.6 S-HAZIRLIK, H-374] strtoll, not strtol: where `long` is 32 bits (Windows, LLP64) strtol("4294967295") saturates to
      // 0x7FFFFFFF and the range check below would let an out-of-range tick through; a 64-bit value saturates beyond every `hi` (all <= 0x7FFFFFFF)
      const long long v = std::strtoll(p, &e, 10);
      if (e == p || e > end || v < (long long)lo || v > (long long)hi) return false;
      p = e;
      *out = long(v);
      return true;
    };
    if (text.size() > 64 * 1024 || (text.compare(0, 3, "BB1") != 0 && text.compare(0, 3, "BB2") != 0)) return false;
    const bool v2 = text.compare(0, 3, "BB2") == 0;   // [3.6 D-KAHIN] + the ticks
    p += 3;
    long sup = 0, nb = 0, nr = 0;
    if (!num(0, 1, &sup) || !num(0, long(kSaveBetsMax), &nb) || !num(0, long(kSaveRoundsMax), &nr)) return false;
    BahisBoard t;
    for (size_t i = 0; i < t.seat_of_slot_.size(); ++i) {
      long v = 0;
      if (!num(-1, kMaxPlayers - 1, &v)) return false;
      t.seat_of_slot_[i] = int8_t(v);
    }
    for (long i = 0; i < nb; ++i) {
      long sl = 0, key = 0, pick = 0, pts = 0, at = 0;
      if (!num(0, kMaxPlayers - 1, &sl) || !num(0, 0xFFFF, &key) || !num(0, kMaxPlayers - 1, &pick) || !num(1, kMaxPlayers, &pts)) return false;
      if (v2 && !num(0, 0x7FFFFFFFL, &at)) return false;
      t.bets_.push_back(Entry{int(sl), uint16_t(key), int(pick), int(pts), uint32_t(at)});
    }
    for (long i = 0; i < nr; ++i) {
      long key = 0, mask = 0, valid = 0, end = 0, alive_end = 0;
      if (!num(0, 0xFFFF, &key) || !num(0, 0xFF, &mask) || !num(0, 1, &valid)) return false;
      if (v2 && (!num(0, 0x7FFFFFFFL, &end) || !num(0, 0xFF, &alive_end))) return false;
      Round r;
      r.key = uint16_t(key);
      r.mask = uint8_t(mask);
      r.valid = valid != 0;
      r.end = uint32_t(end);
      r.alive_end = uint8_t(alive_end);
      r.at = -1e9;   // judged before this station had the match: no round-end card for it
      t.rounds_.push_back(r);
    }
    if (p != end) return false;
    t.supported_ = sup != 0;
    t.tracker_ = tracker;
    t.game_ = game;
    t.results_seen_ = results_total;
    *this = std::move(t);
    return true;
  }

  // [BAHIS3] the newest judged round (its key, winners mask, whether it was decided) and when the board took it in, for the
  // round-end card ("Kâhin: +N puan" / "Tahminin tutmadı"); nullopt before the first one
  struct Settled {
    uint16_t key = 0;
    uint8_t mask = 0;
    bool valid = false;
    double at = 0;
    uint32_t end = 0;        // [3.6 D-KAHIN] the decision tick (0 = unknown)
    uint8_t alive_end = 0;   // ... and the seats not dying at it
  };
  std::optional<Settled> last_settled() const {
    if (rounds_.empty()) return std::nullopt;
    const Round& r = rounds_.back();
    return Settled{r.key, r.mask, r.valid, r.at, r.end, r.alive_end};
  }
  // [3.6 D-KAHIN] a slot's pick of a judged round as the tally counts it (nullopt: no pick, or the round is not judged here)
  std::optional<BahisJudged> judged(int slot, uint16_t key) const {
    const Round* rr = nullptr;
    for (const Round& r : rounds_)
      if (r.key == key) rr = &r;
    if (!rr) return std::nullopt;
    for (const Entry& e : bets_)
      if (e.slot == slot && e.key == key && e.pick >= 0) return bahis_judge(rr->mask, rr->valid, rr->end, rr->alive_end, e.pick, e.pts, e.at);
    return std::nullopt;
  }
  // [3.6 D-KAHIN] the game's judged rounds and picks as one deterministic JSON line (the automation state's "kahin"; the gates compare it
  // byte for byte on every station): {"game":G,"supported":B,"seat_of":[8],"rounds":[{"key":K,"mask":M,"valid":B,"end":E,"alive":A,
  // "picks":[[slot,pick,pts,at,right,late,score],...]}],"pts":[8],"hits":[8],"bets":[8]} (picks by slot; pts / hits / bets by lobby slot)
  std::string judged_json(uint32_t game) const {
    std::string o = "{\"game\":" + std::to_string(game) + ",\"supported\":" + (supported_ ? "true" : "false") + ",\"seat_of\":[";
    for (int i = 0; i < kMaxPlayers; ++i) o += (i ? "," : "") + std::to_string(int(seat_of_slot_[size_t(i)]));
    o += "],\"rounds\":[";
    bool first = true;
    for (const Round& r : rounds_) {
      if (uint32_t(r.key >> 8) != (game & 0xFF)) continue;
      o += first ? "{" : ",{";
      first = false;
      o += "\"key\":" + std::to_string(r.key) + ",\"mask\":" + std::to_string(int(r.mask)) + ",\"valid\":" + (r.valid ? "true" : "false") +
           ",\"end\":" + std::to_string(r.end) + ",\"alive\":" + std::to_string(int(r.alive_end)) + ",\"picks\":[";
      std::vector<Entry> v;
      for (const Entry& e : bets_)
        if (e.key == r.key && e.pick >= 0) v.push_back(e);
      std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.slot < b.slot; });
      for (size_t i = 0; i < v.size(); ++i) {
        const BahisJudged j = bahis_judge(r.mask, r.valid, r.end, r.alive_end, v[i].pick, v[i].pts, v[i].at);
        o += (i ? ",[" : "[") + std::to_string(v[i].slot) + "," + std::to_string(v[i].pick) + "," + std::to_string(v[i].pts) + "," +
             std::to_string(v[i].at) + "," + (j.right ? "1" : "0") + "," + (j.late ? "1" : "0") + "," + std::to_string(j.score) + "]";
      }
      o += "]}";
    }
    const Tally t = tally(game);
    auto arr = [&](const char* name, const std::array<uint16_t, kMaxPlayers>& a) {
      o += ",\"";
      o += name;
      o += "\":[";
      for (int i = 0; i < kMaxPlayers; ++i) o += (i ? "," : "") + std::to_string(a[size_t(i)]);
      o += "]";
    };
    o += "]";
    arr("pts", t.pts);
    arr("hits", t.hits);
    arr("bets", t.bets);
    return o + "}";
  }

 private:
  struct Entry {
    int slot = 0;
    uint16_t key = 0;
    int pick = 0;
    int pts = 1;
    uint32_t at = 0;   // [3.6 D-KAHIN] the pick's tick of the round (0 = unknown)
  };
  struct Round {
    uint16_t key = 0;
    uint8_t mask = 0;
    bool valid = false;
    double at = 0;
    uint32_t end = 0;        // [3.6 D-KAHIN] the decision tick (0 = unknown)
    uint8_t alive_end = 0;   // the seats not dying at it
  };
  struct Own {
    int slot = 0;
    uint16_t key = 0;
    Entry entry;
    double until = 0;
  };

  void put(int slot, uint16_t key, int pick, int pts, uint32_t at = 0) {
    for (Entry& e : bets_)
      if (e.slot == slot && e.key == key) {
        e.pick = pick;
        e.pts = pts;
        e.at = at;
        return;
      }
    bets_.push_back(Entry{slot, key, pick, pts, at});
  }
  void erase(int slot, uint16_t key) {
    bets_.erase(std::remove_if(bets_.begin(), bets_.end(), [&](const Entry& e) { return e.slot == slot && e.key == key; }), bets_.end());
  }
  Own* own_for(int slot, uint16_t key) {
    for (auto it = own_.rbegin(); it != own_.rend(); ++it)
      if (it->slot == slot && it->key == key) return &*it;
    return nullptr;
  }
  void prune_own() {
    if (own_.size() > 16) own_.erase(own_.begin(), own_.begin() + long(own_.size() - 16));
  }

  uint32_t tracker_ = 0;
  uint32_t game_ = 0;
  uint32_t results_seen_ = 0;
  bool supported_ = false;
  std::array<int8_t, kMaxPlayers> seat_of_slot_{{-1, -1, -1, -1, -1, -1, -1, -1}};
  std::vector<Entry> bets_;     // one entry per (slot, round key); a withdrawn pick is removed
  std::vector<Round> rounds_;
  std::vector<Own> own_;
};

// The Kâhin row of the report card: fills UiKarneSeat::kahin_pts / kahin_hits (by SEAT) from the board's tally (by lobby slot
// of the bettor, mapped with the seat the board latched) and `kahin_on` (the match takes bets and a pick was judged).
inline UiKarne karne_with_kahin(const UiKarne& k, const BahisBoard& b) {
  UiKarne out = k;
  out.kahin_on = false;
  if (!b.supported()) return out;
  const BahisBoard::Tally t = b.tally(k.game);
  for (int slot = 0; slot < kMaxPlayers; ++slot) {
    if (t.bets[size_t(slot)] == 0) continue;
    out.kahin_on = true;
    const int seat = b.seat_of(slot);
    if (seat < 0 || seat >= kMaxPlayers) continue;
    out.seat[size_t(seat)].kahin_pts = t.pts[size_t(slot)];
    out.seat[size_t(seat)].kahin_hits = t.hits[size_t(slot)];
  }
  return out;
}

}  // namespace blt2
