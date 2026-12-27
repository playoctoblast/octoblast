// app20/ui/stats_result.h -- [3.7 W-LIDER] a finished game's scorecard for the leaderboard (rulings 328-331; docs/v37/W-LIDER.md).
//
// The UI hands the app the card of a game when its The Result shows (UiActionKind::StatsResult): the karne's numbers by SEAT (no names), plus
// the Kâhin points the UI's own bets' board holds (ui/bahis.h karne_with_kahin). The app sends them to the internet server (StatsReport); the
// server counts the game only when most of the match's stations sent the same numbers (net/blt2-net src/lobby_stats.rs).
//
// The text between the two (never on the wire, never in a file): "W1 <game> <n> <rounds>" then n x kStatsSeatCols numbers, space separated
// (seat columns in ui/ui_input.h kStatsSeatCols order). This side writes it; app/stats/stats_wire.h parse_card reads it, strictly.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2 {

struct StatsResult {
  uint32_t game = 0;
  int n = 0;
  uint32_t rounds = 0;
  std::vector<std::array<uint32_t, kStatsSeatCols>> seats;
};

// The card's numbers of one seat (the karne with the Kâhin points filled in).
inline std::array<uint32_t, kStatsSeatCols> stats_seat_of(const UiKarneSeat& s) {
  return {uint32_t(s.round_wins), uint32_t(s.kills), uint32_t(s.deaths), uint32_t(s.self_kills), uint32_t(s.kick_kills), uint32_t(s.throw_kills),
          uint32_t(s.combo_kills), uint32_t(s.streak), uint32_t(s.grave_kills), uint32_t(s.items), s.bombs_set, uint32_t(s.goals),
          uint32_t(s.key_steals), uint32_t(s.kahin_pts)};
}

// The scorecard of the game a shown card closed (k = karne_with_kahin(...)); false when it is not one (no game, a seat count out of 2..8).
inline bool stats_result_of(const UiKarne& k, StatsResult* out) {
  if (k.game == 0 || k.n_players < 2 || k.n_players > kMaxPlayers || k.rounds < 1) return false;
  StatsResult r;
  r.game = k.game;
  r.n = k.n_players;
  r.rounds = uint32_t(k.rounds) > kStatsRoundsMax ? kStatsRoundsMax : uint32_t(k.rounds);
  for (int s = 0; s < r.n; ++s) {
    std::array<uint32_t, kStatsSeatCols> v = stats_seat_of(k.seat[size_t(s)]);
    for (uint32_t& x : v) x = x > kStatsSeatValueMax ? kStatsSeatValueMax : x;
    if (v[0] > r.rounds) v[0] = r.rounds;
    r.seats.push_back(v);
  }
  *out = r;
  return true;
}

inline std::string stats_result_text(const StatsResult& r) {
  std::string t = "W1 " + std::to_string(r.game) + " " + std::to_string(r.n) + " " + std::to_string(r.rounds);
  for (const auto& s : r.seats)
    for (uint32_t v : s) t += " " + std::to_string(v);
  return t;
}

}  // namespace blt2
