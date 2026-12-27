// app20/tests/app_tests/test_c_akis2.cpp -- [C-AKIS-2] P2 of docs/v36/C-AKIS-1.md (session/net_late.h): a station that
// is behind the room catches up on its lag, not only on its own stall debt, and never runs ahead of the room.
//   * the lag catch-up needs lag_floor() sets queued at kLagHoldPolls consecutive polls, runs without debt, and stops at
//     the first poll below lag_floor(): the queue never goes below lag_floor() - 1 through it, and the time it gains is
//     never more than the sets it held beyond that;
//   * a short queue spike or sets that arrive in clumps (no stall, nothing behind) never start it;
//   * an on-time station that holds L sets at a small RTT never starts it (lag_floor() is L + 1 there);
//   * arming by lag after max(1, L / 2) consumptions (was L + 1).
// The time model: half-frame ticks; the room releases one set every 2 ticks (optionally late / in clumps); a normal frame
// takes 2 ticks, an early one (factor 2) 1 tick; the tracker is polled at the start of every frame, as net_pace_frame does.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

#include "session/net_late.h"
#include "test_main.h"

namespace nl = blt2::session::netlate;
using nl::LayerC;
using nl::Tracker;

namespace {

constexpr double kTickS = 0.5 / 59.8261;

struct Station {
  Tracker t;
  LayerC c;
  long long tick = 0;            // station time (half frames)
  long long produced_ticks = 0;  // room time
  std::deque<long long> pending; // release ticks of sets not yet delivered
  long long rx = 0, consumed = 0, stalls = 0;
  long long early = 0, lag_early_frames = 0;
  long long min_q_after = 1 << 30;   // the lowest queue seen after `watch_from` (ticks)
  long long watch_from = 1LL << 60;
  double gained_ticks = 0;
  explicit Station(int L, double srtt_ms) {
    c.ds_epoch = 11;
    c.L = L;
    c.sets_rx = 2000;   // counters of an earlier session in this process
    c.sets_consumed = 1990;
    c.stall_frames = 40;
    c.srtt_ms = srtt_ms;
    t.set_cushion_max(0);   // a fixed lag_q / min_q (the cushion has its own tests)
    t.frame(0.0, c);
  }
  long long queued() const { return rx - consumed; }
  // the room releases a set now (delivered `delay` ticks later)
  void release(long long delay = 0) { pending.push_back(tick + delay); }
  void deliver() {
    while (!pending.empty() && pending.front() <= tick) {
      pending.pop_front();
      ++rx;
    }
  }
  // one station frame: poll, decide, consume (or stall); returns true when it ran early. `room` releases sets during it.
  template <class Room>
  bool frame(Room&& room) {
    deliver();
    c.sets_rx = 2000 + rx;
    c.sets_consumed = 1990 + consumed;
    t.frame(double(tick) * kTickS, c);
    const bool e = t.catchup();
    const bool lag_only = e && !t.debt_catchup();
    if (e) t.took_early(2.0);
    const int len = e ? 1 : 2;
    for (int k = 0; k < len; ++k) {
      room(tick);
      ++tick;
      deliver();
    }
    if (rx > consumed) {
      ++consumed;
    } else {
      ++c.stall_frames;
      ++stalls;
    }
    if (e) {
      ++early;
      gained_ticks += 1.0;
    }
    if (lag_only) ++lag_early_frames;
    if (tick >= watch_from) min_q_after = std::min(min_q_after, queued());
    return e;
  }
};

// the room at its own pace: one set every 2 ticks of room time, released with `delay` ticks
struct Room {
  Station& s;
  long long delay = 0;
  void operator()(long long t) {
    if (t % 2 == 0) s.release(delay);
  }
};

}  // namespace

// A station 10 sets behind the room with no stall debt (frames lost to the pacer's resync): the lag rule alone brings it
// back to lag_floor() - 1 queued, gaining exactly the 10 frames, never more; afterwards it paces at the room's rate.
TEST(cakis2_lag_catchup_without_debt_is_bounded_by_the_queue) {
  Station s(5, 52.0);   // lag_q = floor(5 - 3.11) + 2 = 3
  for (int i = 0; i < 2; ++i) s.release();   // 2 sets held: on time (lag_floor() - 1)
  Room room{s};
  for (int f = 0; f < 120; ++f) s.frame(room);   // armed? no: nothing substituted, 2 queued
  CHECK(!s.t.armed());
  CHECK_EQ(s.early, 0LL);
  CHECK_EQ(s.stalls, 0LL);
  CHECK_EQ(s.queued(), 2LL);
  // the room releases 10 more sets than the station consumed (it lost 10 frames to a resync: no debt)
  for (int i = 0; i < 10; ++i) s.release();
  s.watch_from = s.tick;
  const long long q0 = 12;
  for (int f = 0; f < 3 && !s.t.armed(); ++f) s.frame(room);
  CHECK(s.t.armed());     // more than L queued: armed by lag after L / 2 = 2 consumptions (was L + 1 = 6)
  CHECK(s.t.lag_armed());
  CHECK_EQ(s.t.lag_floor(), 3LL);
  for (int f = 0; f < 600; ++f) s.frame(room);
  CHECK_EQ(s.queued(), 2LL);        // back on time: lag_floor() - 1
  CHECK(s.min_q_after >= 2);        // never below it
  CHECK_EQ(s.stalls, 0LL);          // never ran dry
  // time gained = early frames x half a frame; never more than the sets held beyond lag_floor() - 1
  CHECK(s.gained_ticks / 2.0 <= double(q0 - 2) + 1e-9);
  CHECK(s.gained_ticks / 2.0 >= double(q0 - 2) - 1.0);   // and it did catch up (the start debt of 2 frames is part of it)
  CHECK(s.lag_early_frames > 0);
  // on time now: 600 frames without a single early frame
  const long long e0 = s.early;
  for (int f = 0; f < 600; ++f) s.frame(room);
  CHECK_EQ(s.early, e0);
  CHECK_EQ(s.queued(), 2LL);
}

// Without the lag rule's new path the same station (debt only) stays behind: the 3.5 behaviour the change fixes.
TEST(cakis2_debt_rule_alone_leaves_the_lag) {
  Station s(5, 52.0);
  for (int i = 0; i < 12; ++i) s.release();
  Room room{s};
  long long debt_early = 0;
  for (int f = 0; f < 600; ++f) {
    s.deliver();
    s.c.sets_rx = 2000 + s.rx;
    s.c.sets_consumed = 1990 + s.consumed;
    s.t.frame(double(s.tick) * kTickS, s.c);
    const bool e = s.t.debt_catchup();
    if (e) s.t.took_early(2.0), ++debt_early;
    for (int k = 0; k < (e ? 1 : 2); ++k) room(s.tick), ++s.tick, s.deliver();
    if (s.rx > s.consumed) ++s.consumed;
  }
  CHECK(debt_early <= 4);          // the start debt (2 frames) only
  CHECK(s.queued() >= 10);         // still ~10 sets behind
}

// Every set reaches the station 3 frames after the room released it. A spike of the queue at lag_floor() for fewer than
// kLagHoldPolls polls (one set arrives without the delay, the room's next one is then missing: nothing behind) never
// starts the lag catch-up; sets that arrive in clumps of 4 every 4 frames neither (each clump comes when its last set
// would have, i.e. up to 3 frames early: the queue sits at or above lag_floor() for three polls of every four, which a
// rule on the instantaneous queue would have taken as lag): no early frame, no stall, no run-ahead.
TEST(cakis2_no_run_ahead_after_a_burst) {
  Station s(6, 20.0);   // lag_q: 6 - 1.2 -> 4 + 2 = 6; lag_floor() 6: on time with 5 held
  CHECK_EQ(s.t.lag_floor(), 6LL);
  for (int i = 0; i < 12; ++i) s.release();   // 7 behind: the start debt is spent on the way
  Room room{s, 6};
  for (int f = 0; f < 400; ++f) s.frame(room);   // armed by lag, caught up to 5 queued
  CHECK(s.t.armed());
  CHECK_EQ(s.queued(), 5LL);
  CHECK_EQ(s.t.debt(), 0.0);
  const long long e0 = s.early, st0 = s.stalls;
  // spikes of 1 .. kLagHoldPolls - 2 frames (the queue at lag_floor() for at most kLagHoldPolls - 1 polls)
  long long run = 0, run_max = 0;
  for (int len = 1; len <= nl::kLagHoldPolls - 2; ++len) {
    s.release();   // one set early: the queue at lag_floor()
    const long long skip_at = s.tick + 2 * len;
    bool skipped = false;
    for (int f = 0; f < len + 30; ++f) {
      s.frame([&](long long t) {
        if (t % 2 != 0) return;
        if (!skipped && t >= skip_at) { skipped = true; return; }   // the room's next set was the one released early
        s.release(6);
      });
      run = s.t.queued() >= s.t.lag_floor() ? run + 1 : 0;
      run_max = std::max(run_max, run);
    }
    CHECK_EQ(s.queued(), 5LL);
  }
  CHECK(run_max >= 1 && run_max < nl::kLagHoldPolls);
  CHECK_EQ(s.early, e0);
  CHECK_EQ(s.stalls, st0);
  // clumps: the room's sets reach the station 4 at a time, every 4 frames (the k-th set of a clump waits 3 - k frames)
  s.watch_from = s.tick;
  s.min_q_after = 1 << 30;
  long long at_floor = 0;
  for (int f = 0; f < 1200; ++f) {
    s.frame([&](long long t) {
      if (t % 2 == 0) s.release(2 * (3 - (t / 2) % 4));
    });
    if (s.t.queued() >= s.t.lag_floor()) ++at_floor;
    run = s.t.queued() >= s.t.lag_floor() ? run + 1 : 0;
    CHECK(run < nl::kLagHoldPolls);
  }
  CHECK(at_floor > 600);           // the instantaneous queue was at lag_floor() most of the time (an unheld rule would have run early)
  CHECK_EQ(s.early, e0);           // no early frame: never kLagHoldPolls polls in a row
  CHECK_EQ(s.stalls, st0);         // and no stall
  CHECK(s.min_q_after >= 1);
}

// An on-time station at a small RTT can hold L sets in a late-fill room (lag_q is clamped to L there): lag_floor() is
// L + 1, so it never runs early on the lag rule; the same without an RTT sample.
TEST(cakis2_on_time_station_with_L_queued_never_catches_up) {
  for (double srtt : {5.0, -1.0}) {
    Station s(5, srtt);
    CHECK_EQ(s.t.lag_floor(), 6LL);
    for (int i = 0; i < 5; ++i) s.release();
    Room room{s};
    s.c.own_lag_bad += 1;   // armed by a substitute
    for (int f = 0; f < 600; ++f) s.frame(room);
    CHECK(s.t.armed());
    CHECK_EQ(s.lag_early_frames, 0LL);
    CHECK_EQ(s.queued(), 3LL);   // only the start debt (2 frames) was repaid: 4 early frames, 2 sets
  }
  // no RTT budget left (srtt above L x F): lag_floor() is min_q (1 + cushion), never 0
  Station far(5, 120.0);
  CHECK_EQ(far.t.lag_q(), 1LL);
  CHECK_EQ(far.t.lag_floor(), 1LL);
  Station farc(5, 120.0);
  farc.t.set_cushion_override(true, 2);   // a cushion of 2: min_q 3
  farc.t.frame(0.0, farc.c);
  CHECK_EQ(farc.t.min_q(), 3LL);
  CHECK_EQ(farc.t.lag_floor(), 3LL);
  // a cushion moves lag_floor() with lag_q, up to L + 1 (L 5, srtt 20 ms: 5 - 1.2 -> 3 + 2 + 2 = 7, held at 6)
  Station c2(5, 20.0);
  c2.t.set_cushion_override(true, 2);
  c2.t.frame(0.0, c2.c);
  CHECK_EQ(c2.t.lag_q(), 5LL);
  CHECK_EQ(c2.t.lag_floor(), 6LL);
}

// Arming by lag: more than L queued over max(1, L / 2) consumptions (L 5: 2; L 2: 1; L 9: 4); a sighting that drops
// back to <= L restarts the count; a lockstep queue (<= L) never arms.
TEST(cakis2_arming_by_lag_after_half_L) {
  for (int L : {2, 5, 6, 9}) {
    Station s(L, 20.0);
    for (int i = 0; i < L + 3; ++i) s.release();   // L + 3 held
    long long frames = 0;
    Room room{s};
    while (!s.t.armed() && frames < 50) s.frame(room), ++frames;
    CHECK(s.t.lag_armed());
    // first sighting at the first poll (no consumption yet), armed once max(1, L / 2) consumptions later
    CHECK_EQ(frames, (long long)std::max(1, L / 2) + 1);
  }
  Station r(5, 20.0);
  for (int i = 0; i < 5; ++i) r.release();
  Room room{r};
  for (int f = 0; f < 600; ++f) r.frame(room);   // L queued for good: the most lockstep allows
  CHECK(!r.t.armed());
  CHECK_EQ(r.early, 0LL);
}

// The cushion's release: one level per kCushReleaseS = 5 s ([C-AKIS-2] P3, was 10 s).
TEST(cakis2_cushion_release_is_5_seconds) { CHECK_EQ(nl::kCushReleaseS, 5.0); }
