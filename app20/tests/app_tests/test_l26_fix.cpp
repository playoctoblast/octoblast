// app20/tests/app_tests/test_l26_fix.cpp -- [L26-FIX] the late-fill catch-up fix of session/net_late.h
// (docs/v35/L26-FIX.md): arming by lag (more than L sets queued, seen again L + 1 consumptions later; [C-AKIS-2] now
// max(1, L / 2)), the lag rule (lag_q from the station's own RTT) and lagging() for the starve nudge. The audio side is in
// test_l26_yastik_ses.cpp; the lag catch-up without debt (C-AKIS-2) in test_c_akis2.cpp.
#include <cmath>
#include <cstdint>
#include <vector>

#include "session/net_late.h"
#include "test_main.h"

using blt2::session::netlate::LayerC;
using blt2::session::netlate::Tracker;

namespace {

constexpr double F = 1.0 / 59.8261;

struct Sim {   // a station at L = 5 (as test_b15_net_late.cpp, with an RTT)
  Tracker t;
  LayerC c;
  double now = 100.0;
  explicit Sim(double srtt_ms = -1.0) {
    c.ds_epoch = 7;
    c.L = 5;
    c.sets_rx = 500;
    c.sets_consumed = 495;
    c.stall_frames = 20;
    c.srtt_ms = srtt_ms;
    t.frame(now, c);
  }
  void frame(int rx, bool stall, int bad = 0) {
    now += F;
    c.sets_rx += rx;
    if (stall) ++c.stall_frames;
    else ++c.sets_consumed;
    c.own_lag_bad += bad;
    t.frame(now, c);
  }
};

}  // namespace

// A lockstep room holds at most L sets after a consumption: the tracker never arms, whatever the RTT says.
TEST(l26_lockstep_queue_of_L_never_arms) {
  Sim s(55.0);
  for (int i = 0; i < 6; ++i) s.frame(0, true);   // its own stall: the room waits for it
  s.frame(3, false);
  s.frame(3, false);
  s.frame(2, false);   // 5 = L queued
  for (int k = 0; k < 400; ++k) s.frame(1, false);   // L queued for good (the most lockstep allows)
  CHECK_EQ(s.t.queued(), 5LL);
  CHECK(!s.t.armed());
  CHECK(!s.t.lag_armed());
  CHECK(!s.t.catchup());
  CHECK(!s.t.lagging());
}

// More than L queued once: not armed; seen again after max(1, L / 2) further consumptions ([C-AKIS-2]; was L + 1): armed
// by lag. (The clean layer never holds two sessions' sets in its queue: a set of another epoch is counted stale.)
TEST(l26_more_than_L_queued_arms_after_half_L_consumptions) {
  Sim s(55.0);
  s.frame(3, false);
  s.frame(3, false);
  s.frame(3, false);   // 2 + 2 + 2 = 6 > 5: the first sighting
  CHECK(s.t.queued() > 5);
  CHECK(!s.t.armed());
  s.frame(1, false);   // 1 more consumption, still 6 queued
  CHECK(!s.t.armed());
  s.frame(1, false);   // the 2nd = L / 2
  CHECK(s.t.armed());
  CHECK(s.t.lag_armed());
  CHECK_EQ(s.t.substituted(), 0LL);   // no visible substitute was ever seen (B15 F2)
  // a sighting that drops back to <= L restarts the count
  Sim r(55.0);
  r.frame(4, false);
  r.frame(4, false);   // 6 queued: the first sighting
  r.frame(0, false);   // 5: back to L after one consumption
  for (int k = 0; k < 3; ++k) r.frame(0, false);
  r.frame(2, false);   // 2 -> 3
  r.frame(2, false);   // 4
  r.frame(2, false);   // 5
  r.frame(2, false);   // 6 > L: a new first sighting
  CHECK(!r.t.armed());
  r.frame(1, false);   // one consumption after it
  CHECK(!r.t.armed());
}

// The lag rule: lag_q = clamp(floor(L - srtt / F) + 2, 1, L); without an RTT it is L (as built).
TEST(l26_lag_q_follows_the_rtt) {
  Sim a(52.0);   // 5 - 3.11 = 1.89 -> 1 + 2 = 3
  CHECK_EQ(a.t.lag_q(), 3LL);
  Sim b(20.0);   // 5 - 1.20 -> 3 + 2 = 5 (clamped to L)
  CHECK_EQ(b.t.lag_q(), 5LL);
  Sim c(120.0);   // above L * F: 1
  CHECK_EQ(c.t.lag_q(), 1LL);
  Sim d;   // no sample
  CHECK_EQ(d.t.lag_q(), 5LL);
}

// Armed by lag, a station with 3 queued (lag_q 3) runs early while its stall debt lasts; lagging() holds while the queue
// is at lag_q, also without debt (the starve nudge stays off), and never before arming. [C-AKIS-2] Without debt it now
// runs early too once lag_floor() (here lag_q = 3) was queued at kLagHoldPolls polls in a row, down to 2 queued.
TEST(l26_lag_rule_runs_early_with_debt_and_on_lag) {
  Sim s(52.0);
  s.frame(4, false);
  s.frame(4, false);   // 6 queued > L
  CHECK(!s.t.lagging());   // not armed yet
  for (int k = 0; k < 6; ++k) s.frame(1, false);
  CHECK(s.t.armed());
  CHECK(s.t.lagging());
  CHECK(s.t.catchup());   // the start debt (2 frames)
  CHECK(s.t.debt_catchup());
  int early = 0;
  while (s.t.debt_catchup() && early < 100) {
    s.t.took_early(2.0);
    ++early;
    s.frame(1, false);   // the queue does not shrink here: only the debt ends the debt rule
  }
  CHECK_EQ(early, 4);   // 2 frames of debt at half a frame each
  CHECK(s.t.lagging());
  CHECK(!s.t.debt_catchup());
  CHECK_EQ(s.t.lag_early(), 0LL);
  // [C-AKIS-2] still 6 queued (>= lag_floor() 3 at every poll since arming): the lag rule runs it early without debt
  CHECK_EQ(s.t.lag_floor(), 3LL);
  CHECK(s.t.lag_catchup());
  CHECK(s.t.catchup());
  // the pacer's early frames take the queue down one set each; the rule stops at the first poll below lag_floor()
  early = 0;
  while (s.t.catchup() && early < 100) {
    s.t.took_early(2.0);
    ++early;
    s.frame(0, false);
  }
  CHECK_EQ(s.t.queued(), 2LL);   // lag_floor() - 1: never below
  CHECK_EQ(early, 4);            // 6 -> 2
  CHECK_EQ(s.t.lag_early(), 4LL);
  CHECK(!s.t.lagging());
  // a stall adds one frame of debt: the debt rule needs a set queued and (a recent substitute, L or lag_q queued)
  s.frame(0, true);
  CHECK(s.t.debt() > 0.9);
  CHECK(!s.t.catchup());   // 2 queued, nothing replaced recently: neither rule
  // 3 queued (lag_q, below L), nothing replaced: the debt rule runs it early at once (the stall's debt); the lag rule
  // would wait kLagHoldPolls polls
  s.frame(2, false);
  CHECK_EQ(s.t.queued(), 3LL);
  CHECK(s.t.lagging());
  CHECK(s.t.debt_catchup());
  CHECK(!s.t.lag_catchup());
  CHECK(s.t.catchup());
}

// [L26-YASTIK-SES] the crossfade tests (l26_crossfade_cut_is_click_free, l26_crossfade_cut_limits) went with
// crossfade_cut itself: the skip planner replaced it (test_l26_yastik_ses.cpp).
