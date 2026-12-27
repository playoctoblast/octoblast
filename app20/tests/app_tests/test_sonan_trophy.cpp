// app20/tests/app_tests/test_sonan_trophy.cpp -- [3.6 D-SONAN] the Son An board's trophy (SONAN-KAZANAN-KUPA, O-036) and the Party bets' colour
// (BAHIS-AYNI-EKRAN, O-016). Pure rules, no window, no ROM:
//   * ui/sonan/trophy.h: the trophy goes to the seats of the round's winners mask, looked up under the key of THE round the board shows;
//     none on a draw (mask 0), on a round the game did not decide, when the result is not in the ring (a station that came in after the
//     round, a ring a long stall overran) or when the recorder never saw the round open;
//   * the winners mask comes from the real scorecard tracker (session/karne_ram.cpp) fed synthetic RAM, so the decision is the Ölüler
//     Bahsi's own and the same on every station that saw the round: a win, a draw, a round with no winner, a station that rejoined (the
//     host's tally restored) and a station that never saw the round;
//   * ui/bahis.h bahis_pick_cs: one player per device keeps the green marks, a Party's picks wear the picker's seat colour.
#include <vector>

#include "session/karne_ram.h"
#include "test_main.h"
#include "ui/bahis.h"
#include "ui/sonan/trophy.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::ui::sonan;
namespace k = blt2::session::karne;

namespace {

// a scorecard with `n` closed rounds, the i-th with key 0x0100 + i, winners mask masks[i] (valid when decided[i])
UiKarne karne_with(std::initializer_list<uint8_t> masks, std::initializer_list<bool> decided) {
  UiKarne c;
  c.tracker = 1;
  uint32_t i = 0;
  auto d = decided.begin();
  for (uint8_t m : masks) {
    c.results[size_t(i % uint32_t(kBahisResultRing))] = UiBahisResult{uint16_t(0x0100 + i), m, *d++};
    ++i;
  }
  c.results_total = i;
  return c;
}

// the synthetic battle of the scorecard tests: n seats, every pointer and guard the tracker checks
struct Battle {
  std::vector<uint8_t> ram = std::vector<uint8_t>(k::kRamSize, 0);
  void w8(uint32_t a, uint8_t v) { ram[a & (k::kRamSize - 1u)] = v; }
  void w16(uint32_t a, uint16_t v) { w8(a, uint8_t(v)); w8(a + 1u, uint8_t(v >> 8)); }
  void w32(uint32_t a, uint32_t v) { w16(a, uint16_t(v)); w16(a + 2u, uint16_t(v >> 16)); }
  explicit Battle(int n) {
    w32(k::kSceneCur, k::kSceneBattle);
    w32(k::kBlockPtr, k::kBlockSelf);
    w8(k::kPlayerCount, uint8_t(n));
    for (int s = 0; s < n; ++s) {
      const uint32_t o = 0x02200000u + 0x1000u * uint32_t(s);
      w32(k::kSlotTable + 4u * uint32_t(s), o);
      w16(o + 0x1C8u, uint16_t(s));
    }
  }
  void decide(uint8_t mask) {   // the game's round-end sequence starts and its winners mask is written
    w16(k::kDecided, 959);
    w8(k::kWinnersMask, mask);
  }
  void leave_battle() { w32(k::kSceneCur, 0x16u); }   // the round-end screens: the tracker closes the round
};

// one round through a tracker: `decided` false = the round ends without the game's decision (a stale mask byte stays in RAM)
UiKarne play_round(k::Tracker& t, uint8_t mask, bool decided, uint16_t* key_seen) {
  Battle b(3);
  uint64_t f = 0;
  for (int i = 0; i < 5; ++i) t.update(b.ram.data(), k::kRamSize, f++);
  *key_seen = t.view().round_key;
  CHECK(t.view().round_open);
  if (decided) b.decide(mask);
  else b.w8(k::kWinnersMask, mask);
  for (int i = 0; i < 3; ++i) t.update(b.ram.data(), k::kRamSize, f++);
  b.leave_battle();
  t.update(b.ram.data(), k::kRamSize, f++);
  CHECK(!t.view().round_open);
  return t.view();
}

}  // namespace

TEST(sonan_trophy_goes_to_the_winners_mask_seats) {
  const UiKarne c = karne_with({0x04}, {true});
  const uint8_t w = trophy_winners(c, true, 0x0100);
  CHECK_EQ(int(w), 0x04);
  for (int s = 0; s < kMaxPlayers; ++s) CHECK_EQ(trophy_for(w, s), s == 2);
  // a team battle: every seat of the winning team
  const uint8_t team = trophy_winners(karne_with({0x05}, {true}), true, 0x0100);
  CHECK(trophy_for(team, 0) && trophy_for(team, 2) && !trophy_for(team, 1) && !trophy_for(team, 3));
  CHECK(!trophy_for(w, -1) && !trophy_for(w, kMaxPlayers));
}

TEST(sonan_trophy_none_on_a_draw_an_undecided_round_or_an_unknown_round) {
  CHECK_EQ(int(trophy_winners(karne_with({0x00}, {true}), true, 0x0100)), 0);    // a draw: mask 0
  CHECK_EQ(int(trophy_winners(karne_with({0x04}, {false}), true, 0x0100)), 0);   // the game did not decide the round: no winner
  CHECK_EQ(int(trophy_winners(karne_with({0x04}, {true}), false, 0x0100)), 0);   // the recorder never saw the round open
  CHECK_EQ(int(trophy_winners(karne_with({0x04}, {true}), true, 0x0101)), 0);    // that round's result is not in the ring
  CHECK_EQ(int(trophy_winners(UiKarne{}, true, 0x0100)), 0);                      // no round closed at all (a station that came in later)
}

TEST(sonan_trophy_is_looked_up_under_the_round_key) {
  // three rounds closed: the board of the middle one (the newest result is another round's) gets the middle round's winner
  const UiKarne c = karne_with({0x01, 0x08, 0x02}, {true, true, true});
  CHECK_EQ(int(trophy_winners(c, true, 0x0100)), 0x01);
  CHECK_EQ(int(trophy_winners(c, true, 0x0101)), 0x08);
  CHECK_EQ(int(trophy_winners(c, true, 0x0102)), 0x02);
  // the ring holds the newest kBahisResultRing results: a round the ring overran has no result (no guess from the neighbours)
  UiKarne big;
  for (uint32_t i = 0; i < 11; ++i) big.results[size_t(i % uint32_t(kBahisResultRing))] = UiBahisResult{uint16_t(0x0100 + i), uint8_t(1u << (i % 8)), true};
  big.results_total = 11;
  CHECK_EQ(int(trophy_winners(big, true, 0x0100 + 10)), 1 << (10 % 8));
  CHECK_EQ(int(trophy_winners(big, true, 0x0100 + 3)), 1 << 3);   // 11 - 8 = 3: the oldest one the ring still holds
  CHECK_EQ(int(trophy_winners(big, true, 0x0100 + 2)), 0);        // overrun
}

// the real tracker: the trophy decision is the same on every station that saw the round, and the host's tally restored on a station that
// rejoined carries it; a station whose tracker never saw the round has no result and draws none
TEST(sonan_trophy_from_the_tracker_win_draw_no_winner_rejoined_station) {
  uint16_t key = 0;
  // a win by seat 1 (mask 0b010)
  k::Tracker a, b;
  a.set_enabled(true);
  b.set_enabled(true);
  uint16_t ka = 0, kb = 0;
  const UiKarne va = play_round(a, 0x02, true, &ka);
  const UiKarne vb = play_round(b, 0x02, true, &kb);
  CHECK_EQ(int(ka), int(kb));
  CHECK_EQ(int(trophy_winners(va, true, ka)), 0x02);
  CHECK_EQ(int(trophy_winners(va, true, ka)), int(trophy_winners(vb, true, kb)));   // every station: the same seats
  // a draw, then a win: rounds of one tracker (the key moves on only with the game's rounds-played counter, so the second round is looked up by its own key)
  k::Tracker d;
  d.set_enabled(true);
  const UiKarne vd = play_round(d, 0x00, true, &key);
  CHECK_EQ(int(trophy_winners(vd, true, key)), 0);
  CHECK(vd.results_total == 1 && vd.results[0].valid && vd.results[0].winner_mask == 0);
  // a round the game did not decide: a stale winners byte is no winner
  k::Tracker u;
  u.set_enabled(true);
  const UiKarne vu = play_round(u, 0x04, false, &key);
  CHECK(vu.results_total == 1 && !vu.results[0].valid);
  CHECK_EQ(int(trophy_winners(vu, true, key)), 0);
  // a station that rejoined: it restored the host's tally, which holds the result of the round (the same seats)
  k::Tracker r;
  r.set_enabled(true);
  const std::vector<uint8_t> saved = a.save();
  CHECK(r.restore(saved.data(), saved.size()));
  CHECK_EQ(int(trophy_winners(r.view(), true, ka)), 0x02);
  // a station that came in after the round: a new tracker with no result, so no trophy (never a guess from another source)
  k::Tracker late;
  late.set_enabled(true);
  CHECK_EQ(int(trophy_winners(late.view(), true, ka)), 0);
}

TEST(bahis_pick_colour_one_player_green_a_party_in_its_seat_colour) {
  for (int cs = 0; cs < kMaxPlayers; ++cs) {
    CHECK_EQ(bahis_pick_cs(1, cs), -1);   // one player per device (online): the green marks of every earlier build
    CHECK_EQ(bahis_pick_cs(0, cs), -1);
    CHECK_EQ(bahis_pick_cs(2, cs), cs);   // a Party: the picker's seat colour
    CHECK_EQ(bahis_pick_cs(8, cs), cs);
  }
  CHECK_EQ(bahis_pick_cs(3, -1), -1);
  CHECK_EQ(bahis_pick_cs(3, 9), 1);   // never outside the eight colours
}
