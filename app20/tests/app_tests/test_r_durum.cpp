// app20/tests/app_tests/test_r_durum.cpp -- [3.7 R-DURUM] the round-start state transfer's two pure rules
// (app/durum_rules.h; docs/v37/R-DURUM.md): the host's held OK is capped per Results screen (H-373 DURUM-OK-TEKRAR-TUTMA,
// P20-HELD) and a READY_BAD behind a MISSED does not end a newcomer's transfer (H-377 DURUM-READYBAD-YARIS, P20-RACE).
// Synthetic times and keys only.
#include <algorithm>
#include <cmath>

#include "app/durum_rules.h"
#include "test_main.h"

using namespace blt2::durum_rules;

namespace {

// 3.6's rule (app_state.cpp durum_tick until 3.7): each granted newcomer held the OK 65 s from the later of its grant and the
// screen's J
bool hold_36(double t, double j_t, double since) { return t - std::max(since, j_t) < 65.0; }

}  // namespace

TEST(r_durum_hold_runs_from_the_screens_j) {
  const double J = 1000.0;
  CHECK(!ok_hold(J + 1, J, false, true).on);   // a round runs (the newest container is an R): never held
  CHECK(!ok_hold(J + 1, J, true, false).on);   // nobody granted waits
  CHECK(ok_hold(J, J, true, true).on);
  CHECK(ok_hold(J + 64.9, J, true, true).on);
  CHECK(!ok_hold(J + 65.0, J, true, true).on);
  CHECK(!ok_hold(J + 400.0, J, true, true).on);
  CHECK_EQ(ok_hold(J + 10, J, true, true).left_s, 50.0);   // the card counts the relay's minute down
  CHECK_EQ(ok_hold(J + 62, J, true, true).left_s, 0.0);
  CHECK_EQ(ok_hold(J + 70, J, true, true).left_s, 0.0);
}

TEST(r_durum_hold_is_capped_per_results_screen_whatever_the_returns) {
  // P20-HELD: on one Results screen a player leaves and comes back every 57 s (each return a new grant, "granted" again in
  // the lobby; the relay puts the ones after its minute off to the next round's J). Ten minutes in 0.1 s steps: 3.6 held the
  // OK for as long as the returns went on, now the screen holds it 65 s in all.
  const double J = 500.0, step = 0.1;
  double held_36 = 0, held_37 = 0, last_37 = -1;
  for (int i = 0; i < 6000; ++i) {
    const double t = J + i / 10.0;
    const double since = J + 57.0 * std::floor((t - J) / 57.0) + 2.0;   // the current registration's grant
    const bool waiting = t >= since;                                     // a 2 s gap between leaving and coming back
    if (waiting && hold_36(t, J, since)) held_36 += step;
    if (ok_hold(t, J, true, waiting).on) {
      held_37 += step;
      last_37 = t;
    }
  }
  CHECK(held_36 > 500.0);
  CHECK(held_37 <= 65.0 + 1e-6);
  CHECK(last_37 < J + 65.0);
  // the judge's sharper case: a return after the relay's minute (J+61) held 3.6's OK 65 s more for nothing; now 4 s at most
  double late_36 = 0, late_37 = 0;
  for (int i = 0; i < 2000; ++i) {
    const double t = J + 61.0 + i / 10.0;
    if (hold_36(t, J, J + 61.0)) late_36 += step;
    if (ok_hold(t, J, true, true).on) late_37 += step;
  }
  CHECK(late_36 > 64.0);
  CHECK(late_37 <= 4.0 + 1e-6);
}

TEST(r_durum_ready_bad_behind_a_missed_is_stale) {
  // its own READY (J 7/1500 offered, READY out): the relay's READY_BAD for that key ends the transfer, as in 3.6
  CHECK(ready_bad_ends(true, 7, 1500, 7, 1500));
  // the MISSED came first and cleared the offer (no READY out): the READY_BAD behind it answers the READY the MISSED gave
  // up; the newcomer waits for the next round's pair (P20-RACE)
  CHECK(!ready_bad_ends(false, 7, 1500, 7, 1500));
  CHECK(!ready_bad_ends(false, 0, 0, 7, 1500));
  // a READY out for another J: an answer for an older key is stale too
  CHECK(!ready_bad_ends(true, 7, 2900, 7, 1500));
  CHECK(!ready_bad_ends(true, 8, 1500, 7, 1500));
}
