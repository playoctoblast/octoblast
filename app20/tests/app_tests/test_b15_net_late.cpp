// app20/tests/app_tests/test_b15_net_late.cpp -- [B15] the late-fill tracker of the client (session/net_late.h): the
// own network icon follows layer C's own_lag_bad (the relay's substitutes) and a queue of L sets; the pacer's catch-up
// is armed only by a substitute in this DataSharing session, needs a queued set and stops when the station's own stall
// debt is made up; a new session starts clean; a lockstep room (own_lag_bad never rises) never shows the icon and never
// runs a frame early.
#include "session/net_late.h"
#include "test_main.h"

using blt2::session::netlate::LayerC;
using blt2::session::netlate::Tracker;

namespace {

constexpr double F = 1.0 / 59.8261;

// One frame of a station at L = 4: it consumed a set unless `stall`, `rx` sets arrived, `bad` substitutes seen.
struct Sim {
  Tracker t;
  LayerC c;
  double now = 100.0;
  Sim() {
    c.ds_epoch = 3;
    c.L = 4;
    c.sets_rx = 1000;          // counters of an earlier session in this process
    c.sets_consumed = 990;
    c.own_lag_bad = 7;
    c.stall_frames = 50;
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

TEST(b15_lockstep_room_never_shows_the_icon_nor_catches_up) {
  Sim s;
  // L queued sets after a stall burst of its own, as a lockstep room can leave the slowest station ([C-AKIS-2] was 10:
  // lockstep never holds more than L, docs/v35/L26-FIX.md, and more than L now arms by lag after L / 2 consumptions)
  for (int i = 0; i < 10; ++i) s.frame(0, true);
  for (int i = 0; i < 2; ++i) s.frame(3, false);
  for (int i = 0; i < 200; ++i) s.frame(1, false);
  CHECK(s.t.in_session());
  CHECK(!s.t.armed());
  CHECK(!s.t.icon(s.now));
  CHECK(!s.t.catchup());
  CHECK_EQ(s.t.queued(), 4LL);
}

TEST(b15_substitute_shows_the_icon_for_half_a_second) {
  Sim s;
  for (int i = 0; i < 5; ++i) s.frame(1, false);
  CHECK(!s.t.icon(s.now));
  s.frame(1, false, 1);
  CHECK(s.t.armed());
  CHECK(s.t.icon(s.now));
  CHECK_EQ(s.t.substituted(), 1LL);
  // 0.5 s without a substitute (and fewer than L sets queued): gone
  for (int i = 0; i < 25; ++i) s.frame(1, false);
  CHECK(s.t.icon(s.now));
  for (int i = 0; i < 10; ++i) s.frame(1, false);
  CHECK(!s.t.icon(s.now));
  // armed: a queue of L sets shows it too
  for (int i = 0; i < 6; ++i) s.frame(0, true);
  for (int i = 0; i < 2; ++i) s.frame(4, false);
  CHECK(s.t.queued() >= 4);
  CHECK(s.t.icon(s.now));
}

TEST(b15_catchup_needs_a_queued_set_and_stops_with_the_debt) {
  Sim s;
  for (int i = 0; i < 5; ++i) s.frame(1, false);
  // a 3-frame stall (debt 2 + 3), then a substitute with a set queued
  for (int i = 0; i < 3; ++i) s.frame(0, true);
  s.frame(2, false, 1);
  CHECK(s.t.queued() >= 1);
  CHECK(s.t.catchup());
  CHECK(s.t.debt() > 4.9 && s.t.debt() < 5.1);
  // the pacer runs early frames at 2x: half a frame of debt each
  int early = 0;
  while (s.t.catchup() && early < 100) {
    s.t.took_early(2.0);
    ++early;
    s.frame(1, false);   // keeps one set queued
  }
  // stops after L + 2 sets without a substitute (the rule "Replaced") or when the debt is gone
  CHECK(early >= 1 && early <= 10);
  // nothing queued: no catch-up even right after a substitute
  Sim q;
  for (int i = 0; i < 5; ++i) q.frame(1, false);
  q.frame(0, false, 1);
  CHECK(q.t.armed());
  CHECK_EQ(q.t.queued(), 0LL);
  CHECK(!q.t.catchup());
}

TEST(b15_debt_is_capped_and_bounded_by_own_stalls) {
  Sim s;
  s.frame(1, false, 1);
  for (int i = 0; i < 200; ++i) s.frame(0, true);
  CHECK(s.t.debt() <= 60.0);
  for (int i = 0; i < 200; ++i) s.t.took_early(2.0);
  CHECK_EQ(s.t.debt(), 0.0);
  for (int i = 0; i < 3; ++i) s.frame(5, false, 1);
  CHECK(!s.t.catchup());   // queued and replaced, but no debt left: never faster than real time
}

TEST(b15_new_session_starts_clean) {
  Sim s;
  s.frame(1, false, 1);
  CHECK(s.t.armed());
  s.c.ds_epoch = 4;   // the next match
  s.frame(1, false);
  CHECK(!s.t.armed());
  CHECK(!s.t.icon(s.now));
  CHECK_EQ(s.t.substituted(), 0LL);
  // no session (layer C not bound): nothing
  s.c.ds_epoch = -1;
  s.frame(0, false, 1);
  CHECK(!s.t.in_session());
  CHECK(!s.t.icon(s.now));
  CHECK(!s.t.catchup());
}
