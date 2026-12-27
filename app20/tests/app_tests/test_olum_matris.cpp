// app20/tests/app_tests/test_olum_matris.cpp -- [3.5 OLUM-MATRIS, ruling 225] "Kim kimi patlattı?" (ui/olum_matris.h):
//   * the accounting from the tracker's tally: cell[k][v] = kills_on, the diagonal = self kills (not in the row total, in "patladı"),
//     the "diğer" row = deaths without a player cause (shown only when there are some), the column totals = every death;
//   * a new game starts from zero (the tracker resets its seats; a new tracker serial is a new game), the rounds of a game add up;
//   * the crown (a single leader only; a tie = nobody), the three awards (ties: the first seat + "+N"; the feud needs 2 repeats);
//   * 8 players; the heat steps; when the button is offered; [KUCUK-2] a new round closes the open card.
#include "test_main.h"
#include "ui/olum_matris.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {

// a tally as the tracker builds it: kill(k, v) is a death of v credited to k (k == v: own bomb; k < 0: no player cause)
struct Tally {
  UiKarne k;
  explicit Tally(int n) {
    k.live = true, k.game = 1, k.n_players = n, k.tracker = 7;
    for (int s = 0; s < n; ++s) k.seat[size_t(s)].present = true;
  }
  void kill(int killer, int victim, int times = 1) {
    for (int i = 0; i < times; ++i) {
      UiKarneSeat& v = k.seat[size_t(victim)];
      ++v.deaths;
      if (killer < 0) continue;
      if (killer == victim) {
        ++v.self_kills;
      } else {
        ++k.seat[size_t(killer)].kills;
        ++k.seat[size_t(killer)].kills_on[size_t(victim)];
      }
    }
  }
};

}  // namespace

TEST(olum_matris_cells_totals_self_and_other) {
  Tally t(4);
  t.kill(0, 1, 2);   // A -> B twice
  t.kill(0, 2);      // A -> C
  t.kill(1, 0);      // B -> A
  t.kill(2, 2);      // C by its own bomb
  t.kill(-1, 3);     // D: a falling block
  const MatrisView m = matris_build(t.k);
  CHECK_EQ(m.n, 4);
  CHECK_EQ(int(m.cell[0][1]), 2);
  CHECK_EQ(int(m.cell[0][2]), 1);
  CHECK_EQ(int(m.cell[1][0]), 1);
  CHECK_EQ(int(m.cell[2][2]), 1);   // the diagonal
  CHECK_EQ(int(m.kills[0]), 3);
  CHECK_EQ(int(m.kills[1]), 1);
  CHECK_EQ(int(m.kills[2]), 0);     // a self kill is not a kill
  CHECK_EQ(int(m.died[0]), 1);
  CHECK_EQ(int(m.died[1]), 2);
  CHECK_EQ(int(m.died[2]), 2);      // by A + by itself
  CHECK_EQ(int(m.died[3]), 1);      // "diğer"
  CHECK(m.has_other);
  CHECK_EQ(int(m.other[3]), 1);
  CHECK_EQ(int(m.other[0]), 0);
  // every death is in exactly one cell of its column
  for (int v = 0; v < 4; ++v) {
    int sum = m.other[size_t(v)];
    for (int k = 0; k < 4; ++k) sum += m.cell[size_t(k)][size_t(v)];
    CHECK_EQ(sum, int(t.k.seat[size_t(v)].deaths));
  }
}

TEST(olum_matris_no_other_row_without_such_deaths) {
  Tally t(2);
  t.kill(0, 1);
  t.kill(1, 1);
  const MatrisView m = matris_build(t.k);
  CHECK(!m.has_other);
  CHECK_EQ(int(m.died[1]), 2);
}

TEST(olum_matris_rounds_add_up_and_a_new_game_starts_from_zero) {
  Tally t(3);
  t.k.rounds = 1;
  t.k.round_open = true;
  t.kill(0, 1);
  MatrisView m = matris_build(t.k);
  CHECK_EQ(m.round_now, 2);   // "Tur 2": one closed + the open one
  t.k.rounds = 2;
  t.kill(0, 1);               // the next round: the tracker keeps adding
  m = matris_build(t.k);
  CHECK_EQ(int(m.cell[0][1]), 2);
  CHECK_EQ(m.round_now, 3);
  // the tracker's start_game(): every seat back to zero, game + 1
  Tally next(3);
  next.k.game = 2;
  next.k.round_open = true;
  m = matris_build(next.k);
  CHECK_EQ(int(m.cell[0][1]), 0);
  CHECK_EQ(int(m.kills[0]), 0);
  CHECK_EQ(m.round_now, 1);
  CHECK(!m.top.any);
  CHECK_EQ(m.leader, -1);
}

TEST(olum_matris_crown_and_awards_with_ties) {
  Tally t(4);
  t.kill(0, 1, 3);   // A -> B x3 (the feud)
  t.kill(2, 3, 3);   // C -> D x3 (the same: a tie)
  t.kill(3, 3, 2);   // D by itself x2
  t.kill(1, 1);      // B by itself x1
  MatrisView m = matris_build(t.k);
  CHECK(m.top.any);
  CHECK_EQ(m.top.who, 0);
  CHECK_EQ(m.top.value, 3);
  CHECK_EQ(m.top.others, 1);   // C has 3 too
  CHECK_EQ(m.leader, -1);      // a tie at the top: no crown
  CHECK(m.feud.any);
  CHECK_EQ(m.feud.who, 0);
  CHECK_EQ(m.feud.whom, 1);
  CHECK_EQ(m.feud.value, 3);
  CHECK_EQ(m.feud.others, 1);
  CHECK(m.self.any);
  CHECK_EQ(m.self.who, 3);
  CHECK_EQ(m.self.value, 2);
  CHECK_EQ(m.self.others, 0);
  t.kill(2, 0);                // C pulls ahead: the crown
  m = matris_build(t.k);
  CHECK_EQ(m.leader, 2);
  CHECK_EQ(m.top.others, 0);
}

TEST(olum_matris_feud_needs_two_and_empty_awards) {
  Tally t(3);
  t.kill(0, 1);
  t.kill(1, 2);
  MatrisView m = matris_build(t.k);
  CHECK(!m.feud.any);   // single kills are no feud
  CHECK(!m.self.any);
  CHECK(m.top.any);
  CHECK_EQ(m.top.others, 1);
  Tally none(3);
  m = matris_build(none.k);
  CHECK(!m.top.any);
  CHECK(!m.feud.any);
  CHECK(!m.self.any);
  CHECK_EQ(m.leader, -1);
}

TEST(olum_matris_eight_players) {
  Tally t(8);
  for (int k = 0; k < 8; ++k)
    for (int v = 0; v < 8; ++v) t.kill(k, v, (k + v) % 4);
  const MatrisView m = matris_build(t.k);
  CHECK_EQ(m.n, 8);
  int all = 0;
  for (int k = 0; k < 8; ++k) {
    int row = 0;
    for (int v = 0; v < 8; ++v)
      if (v != k) row += m.cell[size_t(k)][size_t(v)];
    CHECK_EQ(row, int(m.kills[size_t(k)]));
    all += m.died[size_t(k)];
  }
  int deaths = 0;
  for (int s = 0; s < 8; ++s) deaths += t.k.seat[size_t(s)].deaths;
  CHECK_EQ(all, deaths);
  CHECK(!m.has_other);
  // n from the present seats when the count is not known
  t.k.n_players = 0;
  CHECK_EQ(matris_build(t.k).n, 8);
}

TEST(olum_matris_heat_steps) {
  CHECK_EQ(matris_heat(0), 0);
  CHECK_EQ(matris_heat(1), 1);
  CHECK_EQ(matris_heat(2), 2);
  CHECK_EQ(matris_heat(3), 3);
  CHECK_EQ(matris_heat(9), 3);
}

TEST(olum_matris_offer_dead_breaks_watchers_never_alive) {
  MatrisOfferIn i;
  i.live = true, i.n = 4, i.battle = true, i.own = 1, i.own_valid = true, i.own_alive = true;
  CHECK(!matris_offered(i));   // alive in a running round: never
  i.own_alive = false;
  CHECK(matris_offered(i));    // dead
  i.own_alive = true, i.decided = true;
  CHECK(matris_offered(i));    // the round is decided (the end-of-round show)
  i.decided = false, i.battle = false;
  CHECK(matris_offered(i));    // between rounds
  i.battle = true, i.watcher = true;
  CHECK(matris_offered(i));    // a spectator / a replay: always
  i.watcher = false, i.live = false;
  CHECK(!matris_offered(i));   // no battle game tracked (another mode, before the first round)
  i.live = true, i.own = -1;
  CHECK(!matris_offered(i));   // a battle frame and no own bomber
}

// [KUCUK-2, ruling 239] a card still open when a new round starts closes; the same round (or the same state) never does
TEST(olum_matris_round_start_closes_the_card) {
  MatrisRoundIn r;
  r.tracker_at_open = r.tracker = 7;
  // opened while dead in a running round (round open, key 0x0101): the same round going on: no close
  r.round_open_at_open = true, r.key_at_open = 0x0101;
  r.round_open = true, r.key = 0x0101;
  CHECK(!matris_round_started(r));
  // the round ends (between rounds: not open): nothing yet
  r.round_open = false;
  CHECK(!matris_round_started(r));
  // the next round starts (a new key): close
  r.round_open = true, r.key = 0x0102;
  CHECK(matris_round_started(r));
  // opened between rounds (no round open, the old round's key stale): the next round start closes it, whatever its key
  MatrisRoundIn b;
  b.tracker_at_open = b.tracker = 7;
  b.round_open_at_open = false, b.key_at_open = 0x0102;
  b.round_open = false, b.key = 0x0102;
  CHECK(!matris_round_started(b));
  b.round_open = true;
  CHECK(matris_round_started(b));
  // a new match (the tracker's serial changed) closes it; 0 = not known never does
  MatrisRoundIn t;
  t.tracker_at_open = 7, t.tracker = 9, t.round_open_at_open = false, t.round_open = false;
  CHECK(matris_round_started(t));
  t.tracker = 0;
  CHECK(!matris_round_started(t));
  t.tracker_at_open = 0, t.tracker = 9;
  CHECK(!matris_round_started(t));
}
