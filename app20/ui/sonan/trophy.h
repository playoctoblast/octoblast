// app20/ui/sonan/trophy.h -- [3.6 D-SONAN, SONAN-KAZANAN-KUPA O-036] who gets the trophy on the Son An board. Plain C++17, std only: the rule is
// checked ROM-free in tests/app_tests/test_sonan_trophy.cpp.
//
// The owner (5 Dec 2026): a small trophy in the top right corner of the round winner's frame; none on a draw or a round with no winner.
// The winner is NOT a guess of this device. It is the Ölüler Bahsi's judge: the game's own winners mask (0x0210E1E0, bit s = seat s won,
// read by session/karne_ram.cpp at the round's end, the same lockstep RAM on every station), which the tracker keeps in UiKarne::results
// under the round's key. The board asks for the result of THE round it shows: the key the recorder saw while the battle ran (the tracker's
// open round), looked up in the results ring. So a result that is not there (a station that came in after the round, a ring that a long
// stall overran), a draw (mask 0) and a round the game did not decide (valid == false) all give no trophy, and two stations whose tallies
// are equal give the same seats a trophy (a team battle: every seat of the winning team).
#pragma once

#include <cstdint>

#include "ui/ui_input.h"

namespace blt2::ui::sonan {

// The seats that get a trophy on the board of the round with key `key`; `have_key` = the recorder saw that round open (else: 0).
inline uint8_t trophy_winners(const UiKarne& k, bool have_key, uint16_t key) {
  if (!have_key || k.results_total == 0) return 0;
  const uint32_t first = k.results_total > uint32_t(kBahisResultRing) ? k.results_total - uint32_t(kBahisResultRing) : 0u;
  for (uint32_t i = k.results_total; i > first; --i) {   // newest first: a key is reused only after 256 rounds
    const UiBahisResult& r = k.results[size_t((i - 1) % uint32_t(kBahisResultRing))];
    if (r.key != key) continue;
    return r.valid ? r.winner_mask : uint8_t(0);
  }
  return 0;
}

// This seat's tile carries the trophy.
inline bool trophy_for(uint8_t winners, int seat) { return seat >= 0 && seat < kMaxPlayers && ((winners >> seat) & 1u) != 0; }

}  // namespace blt2::ui::sonan
