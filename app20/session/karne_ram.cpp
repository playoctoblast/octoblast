// app20/session/karne_ram.cpp -- the Maç Karnesi tally (see karne_ram.h). Read-only; one update per game tick (3.6 D-KARNE).
#include "session/karne_ram.h"

#include <algorithm>
#include <atomic>
#include <cstdio>

namespace blt2::session::karne {

namespace {

struct Ram {
  const uint8_t* p;
  uint32_t mask;
  uint8_t u8(uint32_t a) const { return p[a & mask]; }
  uint16_t u16(uint32_t a) const { return uint16_t(u8(a) | (u8(a + 1) << 8)); }
  uint32_t u32(uint32_t a) const { return uint32_t(u16(a)) | (uint32_t(u16(a + 2)) << 16); }
  int8_t s8(uint32_t a) const { return int8_t(u8(a)); }
  int16_t s16(uint32_t a) const { return int16_t(u16(a)); }
  int32_t s32(uint32_t a) const { return int32_t(u32(a)); }
};

// a main-RAM pointer as the game stores it: 0x02000000..0x023FFFFF, 4-aligned
bool ram_pointer(uint32_t p) { return p >= 0x02000000u && p < 0x02400000u && (p & 3u) == 0; }

// bomber object fields
constexpr uint32_t kObjSlot = 0x1C8, kObjState = 0x1CA, kObjItems = 0x1CF, kObjKiller = 0x1D6, kObjKey = 0x1E1,
                   kObjGoal = 0x2B4, kObjX = 0x04, kObjY = 0x06;
// bomb object fields
constexpr uint32_t kBombFuse = 0x178, kBombOwner = 0x17C, kBombKicker = 0x17F, kBombHolder = 0x189, kBombState = 0x42,
                   kBombX = 0x10, kBombY = 0x14, kBombArms = 0x16C;
constexpr uint8_t kBombStateKicked = 2, kBombStateFlame = 3, kBombStateHeld = 4, kBombStateThrown = 5,
                  kBombStateRevenge = 8;   // [KARNE-2] static_report 3.x: +0x42 == 8 is the revenge bomb (from code)
constexpr uint16_t kDying = 6;

// [3.6 D-SAHIP-CEVAP OLM-5] the game's team setting per seat: 0..3 = Team 1..4, -1 = no team. The same rule as session/v22_ram.cpp read_teams (this
// file stays std only, so it carries its own copy): the seat kinds 0x0210E0AC + s (0 none, 1 human, 4 / 5 COM) and the team bytes 0x0210E0B5 + s
// (0..3, 4 none) are the host's rules, equal on every station; some present seat has a team and the present seats form at least two groups
// (the game refuses one team of everyone and caps a team at players - 1), else the battle has no teams. Bytes that look wrong: no teams.
constexpr uint32_t kSlotKinds = 0x0210E0ACu, kSlotTeams = 0x0210E0B5u;
std::array<int8_t, kMaxPlayers> read_team_ids(const Ram& r) {
  std::array<int8_t, kMaxPlayers> team{{-1, -1, -1, -1, -1, -1, -1, -1}};
  int present = 0, assigned = 0, alone = 0, first = -1;
  bool two_teams = false;
  for (int s = 0; s < kMaxPlayers; ++s) {
    const uint8_t kind = r.u8(kSlotKinds + uint32_t(s));
    const uint8_t t = r.u8(kSlotTeams + uint32_t(s));
    if (kind > 8 || t > 4) return {{-1, -1, -1, -1, -1, -1, -1, -1}};
    if (kind == 0) continue;
    ++present;
    if (t < 4) {
      team[size_t(s)] = int8_t(t);
      ++assigned;
      if (first < 0) first = t;
      else if (t != first) two_teams = true;
    } else {
      ++alone;
    }
  }
  if (present < 2 || assigned == 0 || (!two_teams && alone == 0)) return {{-1, -1, -1, -1, -1, -1, -1, -1}};
  return team;
}

}  // namespace

namespace {
uint32_t next_serial() {   // [v3.1 B13] one per Tracker: a new session is a new match for the bets' board
  static std::atomic<uint32_t> n{0};
  return ++n;
}
}  // namespace

Tracker::Tracker() : serial_(next_serial()) {}

void Tracker::reset() {
  const bool en = enabled_;
  *this = Tracker();
  enabled_ = en;
}

void Tracker::start_game() {
  ++game_;
  n_ = 0;   // [3.6 D-KARNE, H-148] the game's seats are the most the game had in any of its rounds (round open sets it again)
  live_ = true;
  finished_ = false;
  rounds_ = 0;
  key_mode_ = false;
  seat_ = {};
  cur_streak_ = {};
  round_open_ = false;
  key_now_ = 0;
  steal_chain_ = {};
  d_ = Debug{};
}

void Tracker::close_round(uint8_t winners_mask) {
  if (!round_open_) return;
  round_open_ = false;
  ++rounds_;
  // [v3.1 B13] the round's result for the Ölüler Bahsi (an undecided round settles nothing)
  results_[size_t(results_total_ % uint32_t(kBahisResultRing))] =
      UiBahisResult{round_key_, round_decided_ ? winners_mask : uint8_t(0), round_decided_, round_decided_ ? round_end_tick_ : 0u,
                    round_decided_ ? round_alive_end_ : uint8_t(0)};   // [3.6 D-KAHIN] + the decision tick and who was alive then
  ++results_total_;
  round_end_tick_ = 0;
  round_alive_end_ = 0;
  for (int s = 0; s < kMaxPlayers; ++s) {
    seat_[size_t(s)].steps += round_steps_[size_t(s)];
    d_.game_kicks[size_t(s)] += round_kicks_[size_t(s)];
    d_.game_throws[size_t(s)] += round_throws_[size_t(s)];
    if (round_goal_[size_t(s)] && seat_[size_t(s)].goals < 0xFFFF) ++seat_[size_t(s)].goals;
    // [3.7 W-LIDER] the round's winners (a decided round only; the mask is the game's own, the same on every station)
    if (round_decided_ && (winners_mask >> s) & 1u && seat_[size_t(s)].round_wins < 0xFFFF) ++seat_[size_t(s)].round_wins;
  }
  round_decided_ = false;
  karne2_close_round();   // [KARNE-2] before the round's tables are cleared
  round_steps_ = {};
  round_kicks_ = {};
  round_throws_ = {};
  round_goal_ = {};
  for (auto& b : bomb_) b = Bomb{};
  for (auto& f : flames_) f = Flame{};
  hist_ = {};         // [3.7 P-ANLAR]
  flame_hist_ = {};
  for (auto& p : pend_) p = Pending{};
  have_prev_ = {};
  final_dead_ = {};
  lost_key_tick_ = {};
  key_now_ = 0;        // [ANAHTAR-KARNE] no round, nobody carries; the Uzman hırsız chains are round-local
  steal_chain_ = {};
}

// The exploding bombs of this frame go into the ring (with the latches); the latches follow every bomb in the table.
void Tracker::note_flames(const uint8_t* ram, uint32_t size) {
  const Ram r{ram, size - 1u};
  for (int i = 0; i < kBombSlots; ++i) {
    Bomb& b = bomb_[size_t(i)];
    const uint32_t p = r.u32(kBombTable + 4u * uint32_t(i));
    if (!ram_pointer(p)) {
      b = Bomb{};
      continue;
    }
    const uint8_t owner = r.u8(p + kBombOwner);
    const uint8_t state = r.u8(p + kBombState);
    const uint16_t fuse = r.u16(p + kBombFuse);
    if (owner < 1 || owner > kMaxPlayers) {
      b = Bomb{};
      continue;
    }
    // a new bomb in the same table slot: another block or owner, a fuse that went up (held bombs only slow down), or a
    // flame that ended (the slot is reused at once)
    History& h = hist_[size_t(i)];
    const bool fresh = b.ptr != p || b.owner != owner || (b.state == kBombStateFlame && state != kBombStateFlame) ||
                       (b.fuse != 0 && state != kBombStateFlame && fuse > uint16_t(b.fuse + 4));
    if (fresh) {
      b = Bomb{};
      h = History{};
      b.ptr = p;
      b.owner = owner;
      if (state != kBombStateFlame) ++d_.bombs_seen[size_t(owner - 1)];   // [KARNE-2] cross-check of "Bomba fabrikası"
    }
    if (state == kBombStateRevenge) ++d_.revenge_bomb_frames;             // [KARNE-2] cross-check of "Mezardan vuran"
    b.fuse = fuse;
    b.state = state;
    const uint8_t kick = r.u8(p + kBombKicker);
    note_history(h, kick, state, r.u8(p + kBombHolder));   // [3.7 P-ANLAR]
    if (kick >= 1 && kick <= kMaxPlayers) {
      b.kicker = kick;
      if (!b.counted_kick) {
        b.counted_kick = true;
        ++d_.kicked_bombs[size_t(kick - 1)];
      }
    }
    if (state == kBombStateHeld || state == kBombStateThrown) {
      const uint8_t h = r.u8(p + kBombHolder);
      if (h >= 1 && h <= kMaxPlayers) b.holder = h;
      if (state == kBombStateThrown) {
        b.thrown = true;
        if (!b.counted_throw && b.holder >= 1 && b.holder <= kMaxPlayers) {   // [review round 1] range at the point of use too
          b.counted_throw = true;
          ++d_.thrown_bombs[size_t(b.holder - 1)];
        }
      }
    }
    if (state == kBombStateFlame) {
      Flame& f = flames_[size_t(flame_next_)];
      flame_next_ = (flame_next_ + 1) % kFlameRing;
      f.owner = owner;
      f.col = int8_t(r.s32(p + kBombX) >> 12);
      f.row = int8_t(r.s32(p + kBombY) >> 12);
      for (int k = 0; k < 4; ++k) f.arm[k] = r.s8(p + kBombArms + uint32_t(k));
      f.kicker = b.kicker;
      f.holder = b.holder;
      f.thrown = b.thrown;
      f.frame = tick_;
      flame_hist_[size_t(&f - flames_.data())] = h;   // [3.7 P-ANLAR]
    }
  }
}

// [3.7 P-ANLAR] The history of one bomb, for the highlight list only (Tekme düellosu, Karışık kombo). Measured on the two real 3.6
// matches of 16 Dec 2026, 3528 bombs (docs/v37/P-ANLAR.md §2): the kicker byte holds the seat while the bomb slides and is 0 again when
// it stops; every kick writes it anew, the second one by another seat (A -> B: 2 bombs) and the next one by the same seat (4 bombs) alike.
// A seat that keeps walking against a bomb kicks it again at every stop: its kicks in a row are one link.
void Tracker::note_history(History& h, uint8_t kick, uint8_t state, uint8_t holder) const {
  auto add = [&h](uint8_t number, bool thrown) {
    if (h.n > 0 && h.link[h.n - 1].seat == int8_t(number - 1) && h.link[h.n - 1].thrown == thrown) return;
    if (h.n == kBombLinks) {   // the newest ones stay
      std::move(h.link.begin() + 1, h.link.end(), h.link.begin());
      --h.n;
    }
    h.link[h.n++] = UiBombLink{int8_t(number - 1), thrown};
  };
  if (kick != h.kick && kick >= 1 && kick <= kMaxPlayers) add(kick, false);
  h.kick = kick;
  if (state == kBombStateThrown && h.state != kBombStateThrown && holder >= 1 && holder <= kMaxPlayers) add(holder, true);
  h.state = state;
}

void Tracker::on_death(int s, int killer_number, int col, int row) {
  ++d_.deaths[size_t(s)];
  const int killer = killer_number - 1;   // seat, -1 = nobody
  const bool valid_killer = killer >= 0 && killer < n_;
  death_killer_[size_t(s)] = valid_killer ? int8_t(killer) : int8_t(-1);   // [3.6 D-SAHIP-CEVAP K9] the last death's killer, a team mate included
  // [3.6 D-SAHIP-CEVAP OLM-5] a team mate's bomb: the death counts, the kill does not (a self-kill is not a team kill: team_mates needs two seats)
  const bool team_kill = valid_killer && team_mates(killer, s);
  if (team_kill) {
    ++d_.team_kill_deaths[size_t(s)];
  } else if (valid_killer && killer != s) {
    UiKarneSeat& k = seat_[size_t(killer)];
    if (k.kills < 0xFFFF) ++k.kills;
    if (k.kills_on[size_t(s)] < 0xFFFF) ++k.kills_on[size_t(s)];   // [CILA-UI] Baş belası: who killed whom
    if (!dead_before_[size_t(killer)] && ++cur_streak_[size_t(killer)] > k.streak) k.streak = cur_streak_[size_t(killer)];
  } else if (valid_killer) {
    ++d_.self_kills[size_t(s)];
  } else {
    ++d_.no_killer_deaths;
  }
  // the combo credit: the credited owner's bomb in its flame that covers the victim's cell (none for a team kill: it is no kill)
  if (valid_killer && !team_kill) {
    const Flame* best = nullptr;
    for (const Flame& f : flames_) {
      if (f.owner != killer_number || f.frame + 6 < tick_ || f.frame > tick_) continue;
      const bool hit = (row == f.row && f.col + f.arm[0] <= col && col <= f.col + f.arm[1]) ||
                       (col == f.col && f.row + f.arm[2] <= row && row <= f.row + f.arm[3]);
      if (!hit) continue;
      if (!best || ((f.kicker || f.thrown) && !(best->kicker || best->thrown))) best = &f;
    }
    if (!best) {
      ++d_.combo_unmatched;
    } else {
      const int kicker = best->kicker ? best->kicker - 1 : -1;
      const int thrower = best->thrown && best->holder ? best->holder - 1 : -1;
      auto credit = [&](int who, bool is_kick) {
        if (who < 0 || who >= n_ || who == s) return;
        UiKarneSeat& q = seat_[size_t(who)];
        if (is_kick) { if (q.kick_kills < 0xFFFF) ++q.kick_kills; }
        else if (q.throw_kills < 0xFFFF) ++q.throw_kills;
      };
      credit(kicker, true);
      credit(thrower, false);
      // [3.7 P-ANLAR] a bomb with more than one kick / throw behind it: its whole history goes to the highlight list
      if (const History& h = flame_hist_[size_t(best - flames_.data())]; h.n >= 2) {
        UiBombKill& q = bomb_kills_[size_t(bomb_kills_total_ % uint32_t(kBombKillRing))];
        q.victim = int8_t(s);
        q.n = h.n;
        q.link = h.link;
        ++bomb_kills_total_;
      }
      std::array<bool, kMaxPlayers> once{};
      for (int who : {kicker, thrower}) {
        if (who < 0 || who >= n_ || who == s || once[size_t(who)]) continue;
        once[size_t(who)] = true;
        if (seat_[size_t(who)].combo_kills < 0xFFFF) ++seat_[size_t(who)].combo_kills;
      }
    }
  }
  // the dead bomber's own run ends here (after its kills of this frame were counted)
  run_ends_[size_t(s)] = true;   // applied after this update's kills: a trade (both die in one frame) keeps both kills in the peak
  final_dead_[size_t(s)] = true;
}

void Tracker::update(const uint8_t* ram, uint32_t size, uint64_t frame, bool tick) {
  frame_ = frame;
  if (!enabled_ || !ram || size != kRamSize) {
    ++tick_;
    return;
  }
  const Ram r{ram, size - 1u};
  const uint32_t scene = r.u32(kSceneCur);
  if (!tick && scene == kSceneBattle) return;   // [3.6 D-KARNE, H-137/H-148] not a game tick of the battle (see update())
  ++tick_;
  const uint8_t winners = r.u8(kWinnersMask);
  scene_the_result_ = scene == kSceneTheResult;
  if (scene_the_result_) {
    if (round_open_) close_round(winners);
    if (live_) finished_ = true;
    key_now_ = 0;
    return;
  }
  if (scene != kSceneBattle) {
    if (round_open_) close_round(winners);   // the round ended (round end, Results, a menu)
    key_now_ = 0;
    return;
  }
  // ── scene 0x18: the battle guard (the same as the Python analysis' battle()) ──
  const int n = r.u8(kPlayerCount);
  bool ok = r.u32(kBlockPtr) == kBlockSelf && n >= 2 && n <= kMaxPlayers;
  uint32_t obj[kMaxPlayers] = {};
  for (int s = 0; ok && s < n; ++s) {
    obj[s] = r.u32(kSlotTable + 4u * uint32_t(s));
    if (!ram_pointer(obj[s]) || obj[s] < 0x02200000u || r.u16(obj[s] + kObjSlot) != uint16_t(s)) ok = false;
  }
  if (!ok) {
    if (round_open_) ++d_.guard_fail_frames;
    return;
  }
  team_ = read_team_ids(r);   // [3.6 D-SAHIP-CEVAP OLM-5] the host's team setting, re-read every battle tick (equal on every station)
  if (!round_open_) {
    // a new round; a new game when none is running, The Result was seen, or the rounds-played counter restarted at 0
    const uint16_t played = r.u16(kRoundsPlayed);
    if (!live_ || finished_ || (played == 0 && rounds_ > 0)) start_game();
    round_open_ = true;
    round_frames_ = 0;
    round_decided_ = false;
    round_end_tick_ = 0;   // [3.6 D-KAHIN]
    round_alive_end_ = 0;
    death_killer_ = {{-1, -1, -1, -1, -1, -1, -1, -1}};   // [3.6 D-SAHIP-CEVAP K9] the killers of the new round
    round_key_ = uint16_t(((game_ & 0xFFu) << 8) | (uint32_t(played) & 0xFFu));   // [v3.1 B13]
    // [3.6 D-KARNE, H-148] a seat of the game stays a seat of the card for the whole game: a round that the tally opened while the
    // game's player count still read lower must not drop seats (and their tally) from the card and the Kim kimi matrix
    if (n_ > 0 && n < n_) ++n_short_;
    n_ = std::max(n_, n);
    for (int s = 0; s < kMaxPlayers; ++s) seat_[size_t(s)].present = s < n_;
    for (int s = 0; s < n; ++s) {
      prev_items_[size_t(s)] = r.u8(obj[s] + kObjItems);
      prev_state_[size_t(s)] = r.u16(obj[s] + kObjState);
      prev_key_[size_t(s)] = r.u8(obj[s] + kObjKey);
      have_prev_[size_t(s)] = true;
    }
  } else if (n > n_) {
    // [3.6 D-KARNE, H-148] the game's player count grew inside an open round (the round was opened in the middle of the battle's set-up):
    // the new seats join the game from here, with this tick as their first one
    ++n_grow_;
    for (int s = n_; s < n; ++s) {
      seat_[size_t(s)].present = true;
      prev_items_[size_t(s)] = r.u8(obj[s] + kObjItems);
      prev_state_[size_t(s)] = r.u16(obj[s] + kObjState);
      prev_key_[size_t(s)] = r.u8(obj[s] + kObjKey);
      have_prev_[size_t(s)] = true;
    }
    n_ = n;
  }
  ++round_frames_;
  ++d_.battle_frames;
  {
    const uint32_t rules = r.u32(kRules), stage = (rules >> 16) & 0x7Fu;
    if (((rules >> 23) & 7u) == kRuleModeKey || stage == kKeyStageEscape || stage == kKeyStageCurse) key_mode_ = true;
  }
  note_flames(ram, size);

  const bool decided = r.u16(kDecided) != 0;
  if (decided && !round_decided_) {   // [3.6 D-KAHIN] the decision's tick and the seats not dying at it (as alive_frames counts them; a
    round_end_tick_ = round_frames_;    // bomber that left through the key stage's door is hidden, not dead: +0x0C is not read here)
    round_alive_end_ = 0;
    for (int s = 0; s < n; ++s)
      if (r.u16(obj[s] + kObjState) != kDying) round_alive_end_ = uint8_t(round_alive_end_ | (1u << s));
  }
  if (decided) round_decided_ = true;   // [v3.1 B13]
  dead_before_ = final_dead_;
  run_ends_ = {};
  std::array<bool, kMaxPlayers> gained{}, lost{};
  std::array<bool, kMaxPlayers> goal_rise{}, holds{};   // [ANAHTAR-KARNE] the goal flag rose this frame / the key byte is 8 this frame
  for (int s = 0; s < n; ++s) {
    const uint32_t o = obj[s];
    UiKarneSeat& q = seat_[size_t(s)];
    // items
    const uint8_t it = r.u8(o + kObjItems);
    if (have_prev_[size_t(s)] && it > prev_items_[size_t(s)] && it <= 0x1E) {
      const uint32_t add = uint32_t(it - prev_items_[size_t(s)]);
      q.items = uint16_t(std::min<uint32_t>(0xFFFFu, q.items + add));
    }
    prev_items_[size_t(s)] = it;
    // deaths (the killer byte can lag the state by a frame)
    const uint16_t st = r.u16(o + kObjState);
    const int col = r.s16(o + kObjX) >> 4, row = r.s16(o + kObjY) >> 4;
    if (have_prev_[size_t(s)] && prev_state_[size_t(s)] != kDying && st == kDying) {
      pend_[size_t(s)] = Pending{true, 3, col, row};
    }
    if (st != kDying) final_dead_[size_t(s)] = false;
    // [CILA-UI] Ölüler kulübü: the frames spent dead, until the round is decided (the end-of-round show does not count)
    if (have_prev_[size_t(s)] && st == kDying && !decided && q.dead_frames < 0xFFFFFFFFu) ++q.dead_frames;
    prev_state_[size_t(s)] = st;
    if (pend_[size_t(s)].on) {
      Pending& p = pend_[size_t(s)];
      unsigned kraw = r.u8(o + kObjKiller);
      int k = int(kraw & 0x7Fu);
      if (!k) {
        kraw = r.u8(kKillerTable + uint32_t(s));
        k = int(kraw & 0x7Fu);
      }
      if (k || --p.left <= 0) {
        p.on = false;
        on_death(s, k, p.col, p.row);
        karne2_death(s, k, (kraw & 0x80u) != 0);   // [KARNE-2] bit 7 = the game's "revenge bomb" flag
      }
    }
    // the key
    const uint8_t key = r.u8(o + kObjKey);
    if (key == kKeyHeld) {
      key_mode_ = true;
      if (!decided && q.key_frames < 0xFFFFFFFFu) ++q.key_frames;
    }
    if (have_prev_[size_t(s)]) {
      if (prev_key_[size_t(s)] != kKeyHeld && key == kKeyHeld) gained[size_t(s)] = true;
      if (prev_key_[size_t(s)] == kKeyHeld && key != kKeyHeld && st != kDying) lost[size_t(s)] = true;
    }
    prev_key_[size_t(s)] = key;
    holds[size_t(s)] = key == kKeyHeld;
    // the goal
    if (r.u8(o + kObjGoal) != 0) {
      if (!round_goal_[size_t(s)]) goal_rise[size_t(s)] = true;   // [ANAHTAR-KARNE] the first frame of the round with the flag up
      round_goal_[size_t(s)] = true;
    }
    have_prev_[size_t(s)] = true;
  }
  for (int s = 0; s < n; ++s)
    if (run_ends_[size_t(s)]) cur_streak_[size_t(s)] = 0;
  // a steal: the key changes hands within a frame (one holder loses it while another gains it)
  for (int s = 0; s < n; ++s)
    if (lost[size_t(s)]) lost_key_tick_[size_t(s)] = tick_;
  std::array<bool, kMaxPlayers> stole{};   // [ANAHTAR-KARNE] the steals of this frame (the very ones the Anahtar hırsızı row counts)
  for (int s = 0; s < n; ++s) {
    if (!gained[size_t(s)]) continue;
    ++d_.key_events[size_t(s)];
    for (int t = 0; t < n; ++t) {
      if (t == s || !lost_key_tick_[size_t(t)] || lost_key_tick_[size_t(t)] + 1 < tick_) continue;
      if (seat_[size_t(s)].key_steals < 0xFFFF) ++seat_[size_t(s)].key_steals;
      lost_key_tick_[size_t(t)] = 0;
      stole[size_t(s)] = true;
      break;
    }
  }
  // [ANAHTAR-KARNE] "Uzman hırsız": the goal flag of a seat whose carry began with a steal and has not been interrupted (the chain as it
  // stood BEFORE this frame, or a steal in this very frame); then the chains follow this frame's key bytes
  key_now_ = 0;
  for (int s = 0; s < n; ++s) {
    if (goal_rise[size_t(s)] && (steal_chain_[size_t(s)] || stole[size_t(s)]) && seat_[size_t(s)].key_expert < 0xFFFF) ++seat_[size_t(s)].key_expert;
    if (!holds[size_t(s)]) steal_chain_[size_t(s)] = false;
    else if (stole[size_t(s)]) steal_chain_[size_t(s)] = true;
    if (holds[size_t(s)]) key_now_ = uint8_t(key_now_ | (1u << s));
  }
  // the game's per-round tables: monotone counters, the largest value of the round
  for (int s = 0; s < n; ++s) {
    const uint16_t steps = r.u16(kStepsTable + 2u * uint32_t(s));
    if (steps <= 4000 && steps > round_steps_[size_t(s)]) round_steps_[size_t(s)] = steps;
    const uint16_t kicks = r.u16(kKicksTable + 2u * uint32_t(s));
    if (kicks <= 500 && kicks > round_kicks_[size_t(s)]) round_kicks_[size_t(s)] = kicks;
    const uint16_t throws = r.u16(kThrowsTable + 2u * uint32_t(s));
    if (throws <= 500 && throws > round_throws_[size_t(s)]) round_throws_[size_t(s)] = throws;
  }
  karne2_frame(ram, size, obj, n, decided);   // [KARNE-2]
}

// ── [KARNE-2] the seven titles of the old draft (owner, 22 Nov 2026). Read-only like everything else here. ─────────────────────────
// Kendi kendinin düşmanı = most deaths by one's own bomb; Hayatta kalma uzmanı = most frames alive (until the round is decided);
// Bomba fabrikası = bombs put down (the game's counter S+0x20); Hedef tahtası = deaths by others' bombs (sum of the victim's column
// of kills_on); Dokunulmaz = no death in the whole game; Atıcı = bombs thrown (S+0xB4; kicks do not count); Mezardan vuran = kills
// made after one's own death (bit 7 of the victim's killer byte, the game's revenge flag).
void Tracker::karne2_frame(const uint8_t* ram, uint32_t size, const uint32_t* obj, int n, bool decided) {
  const Ram r{ram, size - 1u};
  for (int s = 0; s < n; ++s) {
    UiKarneSeat& q = seat_[size_t(s)];
    if (!decided && r.u16(obj[s] + kObjState) != kDying && q.alive_frames < 0xFFFFFFFFu) ++q.alive_frames;
    const uint16_t bombs = r.u16(kBombsSetTable + 2u * uint32_t(s));
    if (bombs <= 500 && bombs > round_bombs_[size_t(s)]) round_bombs_[size_t(s)] = bombs;
  }
}

void Tracker::karne2_death(int victim, int killer_number, bool revenge_flag) {
  UiKarneSeat& v = seat_[size_t(victim)];
  if (v.deaths < 0xFFFF) ++v.deaths;
  const int killer = killer_number - 1;
  if (killer < 0 || killer >= n_) return;
  if (revenge_flag) ++d_.revenge_flag_deaths;
  if (killer == victim) {
    if (v.self_kills < 0xFFFF) ++v.self_kills;
    return;
  }
  if (team_mates(killer, victim)) return;   // [3.6 D-SAHIP-CEVAP OLM-5] a team mate's bomb: no kill, so no "from the grave" kill either
  if (dead_before_[size_t(killer)]) ++d_.killer_dead_credits;
  if (revenge_flag) {
    UiKarneSeat& k = seat_[size_t(killer)];
    if (k.grave_kills < 0xFFFF) ++k.grave_kills;
  }
}

void Tracker::karne2_close_round() {
  for (int s = 0; s < kMaxPlayers; ++s) {
    UiKarneSeat& q = seat_[size_t(s)];
    q.bombs_set += round_bombs_[size_t(s)];
    q.throws = uint16_t(std::min<uint32_t>(0xFFFFu, uint32_t(q.throws) + round_throws_[size_t(s)]));
  }
  round_bombs_ = {};
}

void Tracker::karne2_fold_view(UiKarne& k) const {
  for (int s = 0; s < kMaxPlayers; ++s) {
    UiKarneSeat& q = k.seat[size_t(s)];
    q.bombs_set += round_bombs_[size_t(s)];
    q.throws = uint16_t(std::min<uint32_t>(0xFFFFu, uint32_t(q.throws) + round_throws_[size_t(s)]));
  }
}

UiKarne Tracker::view() const {
  UiKarne k;
  k.game = game_;
  k.live = live_;
  k.rounds = rounds_;
  k.n_players = n_;
  k.key_mode = key_mode_;
  k.key_holders = round_open_ ? key_now_ : uint8_t(0);   // [ANAHTAR-HUD]
  k.seat = seat_;
  // the round in progress counts for the live numbers (steps), not for the rounds; the card is shown on The Result,
  // after the last round closed
  for (int s = 0; s < kMaxPlayers && round_open_; ++s) {
    k.seat[size_t(s)].steps += round_steps_[size_t(s)];
    if (round_goal_[size_t(s)] && k.seat[size_t(s)].goals < 0xFFFF) ++k.seat[size_t(s)].goals;
  }
  if (round_open_) karne2_fold_view(k);   // [KARNE-2]
  k.show = enabled_ && scene_the_result_ && live_ && rounds_ > 0;
  // [v3.1 B13] the Ölüler Bahsi's inputs
  k.tracker = serial_;
  k.round_open = enabled_ && round_open_;
  k.round_key = round_key_;
  k.results_total = results_total_;
  k.results = results_;
  k.round_tick = enabled_ && round_open_ ? round_frames_ : 0u;   // [3.6 D-KAHIN] a pick made now carries it
  k.death_killer = death_killer_;   // [3.6 D-SAHIP-CEVAP K9]
  k.bomb_kills_total = bomb_kills_total_;   // [3.7 P-ANLAR]
  k.bomb_kills = bomb_kills_;
  return k;
}

std::string Tracker::json() const {
  std::string o;
  char b[256];
  auto arr = [&](const char* name, auto get) {
    o += "\"";
    o += name;
    o += "\":[";
    for (int s = 0; s < kMaxPlayers; ++s) {
      std::snprintf(b, sizeof b, "%s%llu", s ? "," : "", (unsigned long long)get(s));
      o += b;
    }
    o += "],";
  };
  std::snprintf(b, sizeof b, "{\"enabled\":%s,\"game\":%u,\"live\":%s,\"show\":%s,\"rounds\":%d,\"n\":%d,\"key_mode\":%s,"
                "\"round_open\":%s,\"battle_frames\":%u,\"guard_fail_frames\":%u,\"no_killer_deaths\":%u,\"combo_unmatched\":%u,",
                enabled_ ? "true" : "false", game_, live_ ? "true" : "false", view().show ? "true" : "false", rounds_, n_,
                key_mode_ ? "true" : "false", round_open_ ? "true" : "false", d_.battle_frames, d_.guard_fail_frames,
                d_.no_killer_deaths, d_.combo_unmatched);
  o = b;
  arr("items", [&](int s) { return seat_[size_t(s)].items; });
  arr("kills", [&](int s) { return seat_[size_t(s)].kills; });
  arr("streak", [&](int s) { return seat_[size_t(s)].streak; });
  arr("kick_kills", [&](int s) { return seat_[size_t(s)].kick_kills; });
  arr("throw_kills", [&](int s) { return seat_[size_t(s)].throw_kills; });
  arr("combo_kills", [&](int s) { return seat_[size_t(s)].combo_kills; });
  arr("steps", [&](int s) { return uint64_t(seat_[size_t(s)].steps) + (round_open_ ? round_steps_[size_t(s)] : 0); });
  arr("key_frames", [&](int s) { return seat_[size_t(s)].key_frames; });
  arr("goals", [&](int s) { return seat_[size_t(s)].goals; });
  arr("key_steals", [&](int s) { return seat_[size_t(s)].key_steals; });
  arr("key_expert", [&](int s) { return seat_[size_t(s)].key_expert; });   // [ANAHTAR-KARNE]
  arr("round_wins", [&](int s) { return seat_[size_t(s)].round_wins; });   // [3.7 W-LIDER]
  std::snprintf(b, sizeof b, "\"key_holders\":%u,", unsigned(round_open_ ? key_now_ : 0));   // [ANAHTAR-HUD] bit s = seat s carries the key now
  o += b;
  arr("deaths", [&](int s) { return d_.deaths[size_t(s)]; });
  arr("self_kills", [&](int s) { return d_.self_kills[size_t(s)]; });
  arr("kicked_bombs", [&](int s) { return d_.kicked_bombs[size_t(s)]; });
  arr("thrown_bombs", [&](int s) { return d_.thrown_bombs[size_t(s)]; });
  arr("game_kicks", [&](int s) { return d_.game_kicks[size_t(s)] + (round_open_ ? round_kicks_[size_t(s)] : 0); });
  arr("game_throws", [&](int s) { return d_.game_throws[size_t(s)] + (round_open_ ? round_throws_[size_t(s)] : 0); });
  arr("key_events", [&](int s) { return d_.key_events[size_t(s)]; });
  arr("dead_frames", [&](int s) { return seat_[size_t(s)].dead_frames; });   // [CILA-UI]
  // [KARNE-2] the seven titles' counts (the tracker's own) and their cross-checks
  arr("alive_frames", [&](int s) { return seat_[size_t(s)].alive_frames; });
  arr("bombs_set", [&](int s) { return uint64_t(seat_[size_t(s)].bombs_set) + (round_open_ ? round_bombs_[size_t(s)] : 0); });
  arr("throws", [&](int s) { return uint64_t(seat_[size_t(s)].throws) + (round_open_ ? round_throws_[size_t(s)] : 0); });
  arr("grave_kills", [&](int s) { return seat_[size_t(s)].grave_kills; });
  arr("bombs_seen", [&](int s) { return d_.bombs_seen[size_t(s)]; });
  arr("team_kill_deaths", [&](int s) { return d_.team_kill_deaths[size_t(s)]; });   // [3.6 D-SAHIP-CEVAP OLM-5] deaths by a team mate (not kills)
  o += "\"death_killer\":[";   // [3.6 D-SAHIP-CEVAP K9]
  for (int s = 0; s < kMaxPlayers; ++s) {
    std::snprintf(b, sizeof b, "%s%d", s ? "," : "", int(death_killer_[size_t(s)]));
    o += b;
  }
  o += "],";
  o += "\"kills_on\":[";   // [CILA-UI] kills_on[killer][victim]
  for (int a = 0; a < kMaxPlayers; ++a) {
    o += a ? ",[" : "[";
    for (int v = 0; v < kMaxPlayers; ++v) {
      std::snprintf(b, sizeof b, "%s%u", v ? "," : "", unsigned(seat_[size_t(a)].kills_on[size_t(v)]));
      o += b;
    }
    o += "]";
  }
  o += "],";
  std::snprintf(b, sizeof b, "\"revenge_flag_deaths\":%u,\"killer_dead_credits\":%u,\"revenge_bomb_frames\":%u,", d_.revenge_flag_deaths,
                d_.killer_dead_credits, d_.revenge_bomb_frames);
  o += b;
  if (!o.empty() && o.back() == ',') o.back() = '}';
  else o += "}";
  return o;
}

// ---- [3.6 DURUM-UYGULAMA, H-146] save / restore ------------------------------------------------------------------------------
namespace {
struct SaveW {
  std::vector<uint8_t> b;
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) { u8(uint8_t(v)); u8(uint8_t(v >> 8)); }
  void u32(uint32_t v) { u16(uint16_t(v)); u16(uint16_t(v >> 16)); }
  void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
  void i32(int32_t v) { u32(uint32_t(v)); }
  void bl(bool v) { u8(v ? 1 : 0); }
};
struct SaveR {
  const uint8_t* p;
  size_t n, at = 0;
  bool ok = true;
  SaveR(const uint8_t* q, size_t m) : p(q), n(m) {}
  uint8_t u8() {
    if (!ok || at >= n) { ok = false; return 0; }
    return p[at++];
  }
  uint16_t u16() { uint16_t a = u8(); return uint16_t(a | (uint16_t(u8()) << 8)); }
  uint32_t u32() { uint32_t a = u16(); return a | (uint32_t(u16()) << 16); }
  uint64_t u64() { uint64_t a = u32(); return a | (uint64_t(u32()) << 32); }
  int32_t i32() { return int32_t(u32()); }
  bool bl() {
    uint8_t v = u8();
    if (v > 1) ok = false;
    return v == 1;
  }
};
constexpr uint32_t kSaveMagic = 0x4B524E42u;   // "BNRK" little-endian bytes 'B','N','R','K'
}  // namespace

std::vector<uint8_t> Tracker::save() const {
  SaveW w;
  w.u32(kSaveMagic);
  w.u16(kSaveVersion);
  w.u16(0);
  w.u32(game_);
  w.bl(live_); w.bl(finished_); w.bl(scene_the_result_); w.bl(key_mode_);
  w.i32(rounds_); w.i32(n_);
  for (const UiKarneSeat& s : seat_) {
    w.bl(s.present);
    w.u16(s.items); w.u16(s.kills); w.u16(s.streak); w.u16(s.kick_kills); w.u16(s.throw_kills); w.u16(s.combo_kills);
    w.u32(s.steps); w.u32(s.key_frames); w.u16(s.goals); w.u16(s.key_steals); w.u16(s.kahin_pts); w.u16(s.kahin_hits);
    w.u32(s.dead_frames);
    for (uint16_t k : s.kills_on) w.u16(k);
    w.u32(s.alive_frames); w.u32(s.bombs_set); w.u16(s.throws); w.u16(s.deaths); w.u16(s.self_kills); w.u16(s.grave_kills);
    w.u16(s.key_expert);
    w.u16(s.round_wins);   // [3.7 W-LIDER] (save version 2)
  }
  for (uint16_t v : cur_streak_) w.u16(v);
  w.bl(round_open_); w.u32(round_frames_); w.u16(round_key_); w.bl(round_decided_); w.u32(results_total_);
  for (const UiBahisResult& r : results_) { w.u16(r.key); w.u8(r.winner_mask); w.bl(r.valid); }
  for (int s = 0; s < kMaxPlayers; ++s) {
    w.u16(round_steps_[s]); w.u16(round_kicks_[s]); w.u16(round_throws_[s]); w.u16(round_bombs_[s]); w.bl(round_goal_[s]);
    w.u8(prev_items_[s]); w.u16(prev_state_[s]); w.bl(have_prev_[s]); w.u8(prev_key_[s]);
    w.bl(pend_[s].on); w.i32(pend_[s].left); w.i32(pend_[s].col); w.i32(pend_[s].row);
    w.u64(lost_key_tick_[s]); w.bl(steal_chain_[s]); w.bl(final_dead_[s]); w.bl(dead_before_[s]); w.bl(run_ends_[s]);
  }
  w.u8(key_now_);
  for (const Bomb& b : bomb_) {
    w.u32(b.ptr); w.u8(b.owner); w.u16(b.fuse); w.u8(b.state); w.u8(b.kicker); w.u8(b.holder);
    w.bl(b.thrown); w.bl(b.counted_kick); w.bl(b.counted_throw);
  }
  for (const Flame& f : flames_) {
    w.u8(f.owner); w.u8(uint8_t(f.col)); w.u8(uint8_t(f.row));
    for (int8_t a : f.arm) w.u8(uint8_t(a));
    w.u8(f.kicker); w.u8(f.holder); w.bl(f.thrown); w.u64(f.frame);
  }
  w.i32(flame_next_);
  w.u64(frame_); w.u64(tick_);
  // the debug counters (the `karne` debug command; gates compare them across stations)
  auto arr = [&](const std::array<uint32_t, kMaxPlayers>& a) { for (uint32_t v : a) w.u32(v); };
  arr(d_.kicked_bombs); arr(d_.thrown_bombs); arr(d_.game_kicks); arr(d_.game_throws); arr(d_.deaths); arr(d_.self_kills);
  w.u32(d_.no_killer_deaths); w.u32(d_.combo_unmatched); w.u32(d_.battle_frames); w.u32(d_.guard_fail_frames);
  arr(d_.key_events); arr(d_.bombs_seen);
  w.u32(d_.revenge_flag_deaths); w.u32(d_.killer_dead_credits); w.u32(d_.revenge_bomb_frames);
  return std::move(w.b);
}

uint64_t Tracker::card_fnv() const {
  const UiKarne k = view();
  SaveW w;
  w.bl(k.live); w.u32(k.game); w.i32(k.rounds); w.i32(k.n_players); w.bl(k.key_mode); w.u8(k.key_holders);
  for (const UiKarneSeat& s : k.seat) {
    w.bl(s.present);
    w.u16(s.items); w.u16(s.kills); w.u16(s.streak); w.u16(s.kick_kills); w.u16(s.throw_kills); w.u16(s.combo_kills);
    w.u32(s.steps); w.u32(s.key_frames); w.u16(s.goals); w.u16(s.key_steals); w.u32(s.dead_frames);
    for (uint16_t x : s.kills_on) w.u16(x);
    w.u32(s.alive_frames); w.u32(s.bombs_set); w.u16(s.throws); w.u16(s.deaths); w.u16(s.self_kills); w.u16(s.grave_kills);
    w.u16(s.key_expert);
    w.u16(s.round_wins);   // [3.7 W-LIDER]
  }
  w.bl(k.round_open); w.u16(k.round_key); w.u32(k.results_total);
  for (const UiBahisResult& r : k.results) { w.u16(r.key); w.u8(r.winner_mask); w.bl(r.valid); }
  uint64_t h = 0xcbf29ce484222325ull;
  for (uint8_t b : w.b) {
    h ^= b;
    h *= 0x100000001b3ull;
  }
  return h;
}

bool Tracker::restore(const uint8_t* p, size_t n) {
  if (!p) return false;
  SaveR r(p, n);
  if (r.u32() != kSaveMagic || r.u16() != kSaveVersion || r.u16() != 0) return false;
  Tracker t;   // parse into a copy: a bad blob changes nothing
  t.enabled_ = enabled_;
  t.game_ = r.u32();
  t.live_ = r.bl(); t.finished_ = r.bl(); t.scene_the_result_ = r.bl(); t.key_mode_ = r.bl();
  t.rounds_ = r.i32(); t.n_ = r.i32();
  if (t.rounds_ < 0 || t.n_ < 0 || t.n_ > kMaxPlayers) return false;
  for (UiKarneSeat& s : t.seat_) {
    s.present = r.bl();
    s.items = r.u16(); s.kills = r.u16(); s.streak = r.u16(); s.kick_kills = r.u16(); s.throw_kills = r.u16();
    s.combo_kills = r.u16(); s.steps = r.u32(); s.key_frames = r.u32(); s.goals = r.u16(); s.key_steals = r.u16();
    s.kahin_pts = r.u16(); s.kahin_hits = r.u16(); s.dead_frames = r.u32();
    for (uint16_t& k : s.kills_on) k = r.u16();
    s.alive_frames = r.u32(); s.bombs_set = r.u32(); s.throws = r.u16(); s.deaths = r.u16(); s.self_kills = r.u16();
    s.grave_kills = r.u16(); s.key_expert = r.u16();
    s.round_wins = r.u16();   // [3.7 W-LIDER]
  }
  for (uint16_t& v : t.cur_streak_) v = r.u16();
  t.round_open_ = r.bl(); t.round_frames_ = r.u32(); t.round_key_ = r.u16(); t.round_decided_ = r.bl();
  t.results_total_ = r.u32();
  for (UiBahisResult& x : t.results_) { x.key = r.u16(); x.winner_mask = r.u8(); x.valid = r.bl(); }
  for (int s = 0; s < kMaxPlayers; ++s) {
    t.round_steps_[s] = r.u16(); t.round_kicks_[s] = r.u16(); t.round_throws_[s] = r.u16(); t.round_bombs_[s] = r.u16();
    t.round_goal_[s] = r.bl();
    t.prev_items_[s] = r.u8(); t.prev_state_[s] = r.u16(); t.have_prev_[s] = r.bl(); t.prev_key_[s] = r.u8();
    t.pend_[s].on = r.bl(); t.pend_[s].left = r.i32(); t.pend_[s].col = r.i32(); t.pend_[s].row = r.i32();
    t.lost_key_tick_[s] = r.u64(); t.steal_chain_[s] = r.bl(); t.final_dead_[s] = r.bl(); t.dead_before_[s] = r.bl();
    t.run_ends_[s] = r.bl();
    if (t.pend_[s].left < 0 || t.pend_[s].left > 1000) return false;
  }
  t.key_now_ = r.u8();
  for (Bomb& b : t.bomb_) {
    b.ptr = r.u32(); b.owner = r.u8(); b.fuse = r.u16(); b.state = r.u8(); b.kicker = r.u8(); b.holder = r.u8();
    b.thrown = r.bl(); b.counted_kick = r.bl(); b.counted_throw = r.bl();
    // [review round 1] the player numbers index the per-seat arrays (update() counts a throw at holder - 1): 0 = none, 1..8
    if (b.owner > kMaxPlayers || b.kicker > kMaxPlayers || b.holder > kMaxPlayers) return false;
  }
  for (Flame& f : t.flames_) {
    f.owner = r.u8(); f.col = int8_t(r.u8()); f.row = int8_t(r.u8());
    for (int8_t& a : f.arm) a = int8_t(r.u8());
    f.kicker = r.u8(); f.holder = r.u8(); f.thrown = r.bl(); f.frame = r.u64();
    if (f.owner > kMaxPlayers || f.kicker > kMaxPlayers || f.holder > kMaxPlayers) return false;
  }
  t.flame_next_ = r.i32();
  if (t.flame_next_ < 0 || t.flame_next_ >= kFlameRing) return false;
  t.frame_ = r.u64(); t.tick_ = r.u64();
  auto arr = [&](std::array<uint32_t, kMaxPlayers>& a) { for (uint32_t& v : a) v = r.u32(); };
  arr(t.d_.kicked_bombs); arr(t.d_.thrown_bombs); arr(t.d_.game_kicks); arr(t.d_.game_throws); arr(t.d_.deaths);
  arr(t.d_.self_kills);
  t.d_.no_killer_deaths = r.u32(); t.d_.combo_unmatched = r.u32(); t.d_.battle_frames = r.u32(); t.d_.guard_fail_frames = r.u32();
  arr(t.d_.key_events); arr(t.d_.bombs_seen);
  t.d_.revenge_flag_deaths = r.u32(); t.d_.killer_dead_credits = r.u32(); t.d_.revenge_bomb_frames = r.u32();
  if (!r.ok || r.at != n) return false;
  // a loaded state is a new match for this station's bets' board (the UI restores the host's board on top): `t` keeps the
  // fresh serial its constructor drew
  *this = t;
  return true;
}

}  // namespace blt2::session::karne
