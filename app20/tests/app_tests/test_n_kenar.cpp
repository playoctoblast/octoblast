// app20/tests/app_tests/test_n_kenar.cpp -- [N-KENAR] the edge rule of session/net_late.h (docs/v37/N-KENAR.md): a station
// with a steady link that sits a few ms behind the late-fill deadline gains one frame, once, and looks again.
//   * it fires on kEdgeHits visible fills, cures the station and stops; two steps when one is not enough; never more than
//     kEdgeSteps in kEdgePerS;
//   * it does nothing for a station that is on time, whose link is spiky, whose L is too low, that still has stall debt, in
//     lockstep, and when the fills cannot be seen (the same keys held).
// The time model (us): the others' inputs are there kOthers before the deadline D(n) = D0 + n F; this station's input of set
// n leaves when it consumes set n - L; the relay closes set n when the last input is there, at the latest at D(n) (then the
// slot is filled); the station tries one set per frame and polls the tracker right after it, as net_pace_frame does.
// `locked`: the pacer's child phase lock (net_pace_frame: filter 0.2, gain 0.03, at most 1.5 %) holds the station's frames at
// a fixed point of the host's.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>

#include "session/net_late.h"
#include "test_main.h"

namespace nl = blt2::session::netlate;

namespace {

constexpr double kF = nl::kFrameMs;   // ms

struct Sim {
  nl::Tracker t;
  nl::LayerC c;
  int L;
  double up = 14.0, down = 14.0;
  double factor = 2.0;
  double due = 0.0;
  long long n = 0;                       // the set to consume next
  std::map<long long, double> at;        // when set n is here
  std::map<long long, bool> filled;
  std::function<bool(long long)> edge = [](long long s) { return s % 12 == 0; };   // the keys change with this input
  std::function<double(double)> spike_up = [](double) { return 0.0; }, spike_down = spike_up;
  bool locked = false;
  double lock = 0.0;
  long long sets = 0, fills = 0, stalls = 0, early = 0;
  double last_up = 0.0, last_down = 0.0;

  // `late`: ms behind the deadline of every input at the start (< 0: ahead of it)
  Sim(int l, double late) : L(l) {
    c.ds_epoch = 5;
    c.L = L;
    c.sets_rx = 700;   // counters of an earlier session
    c.sets_consumed = 700;
    c.own_lag_bad = 9;
    c.stall_frames = 30;
    due = 1000.0;
    d0_ = due + up - late - L * kF;   // set n's input leaves at due + (n - L) F and is `late` behind D(n)
    for (long long i = 0; i < L; ++i) send(i, due + double(i - L) * kF);
    c.srtt_ms = up + down;
    t.frame(due / 1000.0, c);
    t.took_early(1e30);   // the start debt (kDebtStart) is spent, as after every real session start
    t.took_early(1e30);
  }
  double deadline(long long s) const { return d0_ + double(s) * kF; }
  void send(long long s, double now) {
    last_up = std::max(last_up, now + up + spike_up(now));
    const double d = deadline(s);
    filled[s] = last_up > d;
    const double closed = std::max(d - kOthers, std::min(last_up, d));
    last_down = std::max(last_down, closed + down + spike_down(closed));
    at[s] = last_down;
  }
  void frame() {
    const double now = due;
    if (at.count(n) && at[n] <= now) {
      ++sets;
      if (filled[n]) {
        ++fills;
        if (edge(n)) ++c.own_lag_bad;
      }
      send(n + L, now);
      ++n;
      ++c.sets_consumed;
    } else {
      ++stalls;
      ++c.stall_frames;
    }
    long long here = 0;
    for (long long s = n; at.count(s) && at[s] <= now + 2.0; ++s) ++here;
    c.sets_rx = c.sets_consumed + here;
    t.frame((now + 2.0) / 1000.0, c);
    double p = kF;
    if (locked) {
      double e = (due - 1000.0) / kF;
      e -= std::floor(e + 0.5);
      lock = lock * 0.8 - e * 0.2;
      p *= 1.0 + std::clamp(lock * 0.03, -0.015, 0.015);
    }
    if (t.catchup()) {
      t.took_early(factor);
      p /= factor;
      ++early;
    }
    due += p;
  }
  void run(double secs) {
    for (const double end = due + secs * 1000.0; due < end;) frame();
  }
  double late() const { return due + up - deadline(n + L); }

  static constexpr double kOthers = 40.0;

 private:
  double d0_ = 0.0;
};

}  // namespace

// 4 ms behind: every input is filled. One step (a frame), then nothing is filled any more and nothing else happens.
TEST(nkenar_one_step_cures_a_station_at_the_edge) {
  Sim s(5, 4.0);
  s.run(10.0);
  CHECK_EQ(s.t.edge_steps(), 1LL);
  CHECK_EQ(s.early, 2LL);
  CHECK(s.fills > 10 && s.fills < 100);   // about two key changes' worth
  CHECK(s.late() < 0.0 && s.late() > -kF);
  const long long f0 = s.fills;
  s.run(300.0);
  CHECK_EQ(s.fills, f0);
  CHECK_EQ(s.t.edge_steps(), 1LL);
  CHECK_EQ(s.early, 2LL);
  CHECK_EQ(s.stalls, 0LL);
  CHECK_EQ(s.t.lag_early(), 0LL);
}

// With the child phase lock (every child in the real app): one step holds, also over five minutes and at both factors.
TEST(nkenar_the_step_holds_under_the_phase_lock) {
  for (double factor : {2.0, 1.25}) {
    for (double late : {1.0, 4.0, 9.0, 15.0}) {
      Sim s(5, late);
      s.locked = true;
      s.factor = factor;
      s.run(300.0);
      CHECK_EQ(s.t.edge_steps(), 1LL);
      CHECK(s.late() < late - 0.9 * kF && s.late() > late - 1.1 * kF);
      CHECK_EQ(s.stalls, 0LL);
    }
  }
}

// More than a frame behind: the first step is looked at (new hits are needed), then a second one.
TEST(nkenar_a_second_step_needs_new_proof) {
  Sim s(5, 20.0);
  while (s.t.edge_steps() < 1 && s.sets < 2000) s.frame();
  const double t1 = s.due;
  while (s.t.edge_steps() < 2 && s.sets < 4000) s.frame();
  CHECK_EQ(s.t.edge_steps(), 2LL);
  CHECK((s.due - t1) / 1000.0 > nl::kEdgeSettleS);
  s.run(120.0);
  CHECK_EQ(s.t.edge_steps(), 2LL);
  CHECK_EQ(s.stalls, 0LL);
  CHECK(s.late() < 0.0);
}

// The Switch's factor: the same frame, in five shorter steps.
TEST(nkenar_the_same_gain_at_factor_1_25) {
  Sim s(5, 4.0);
  s.factor = 1.25;
  s.run(60.0);
  CHECK_EQ(s.t.edge_steps(), 1LL);
  CHECK_EQ(s.early, 5LL);
  CHECK(s.late() < 0.0);
}

// On time (also just so): never. Same keys all the time: the fills cannot be seen, nothing happens (a known limit).
TEST(nkenar_nothing_for_a_station_on_time_or_blind) {
  for (double late : {-30.0, -8.0, -1.0}) {
    Sim s(5, late);
    s.run(120.0);
    CHECK_EQ(s.early, 0LL);
    CHECK_EQ(s.t.edge_steps(), 0LL);
    CHECK(!s.t.armed());
  }
  Sim s(5, 4.0);
  s.edge = [](long long) { return false; };
  s.run(60.0);
  CHECK_EQ(s.early, 0LL);
  CHECK(s.fills > 3000);
}

// L too low for the round trip: running early cannot help, it would only starve him.
TEST(nkenar_nothing_when_L_is_too_low) {
  Sim s(2, 5.0);
  s.up = s.down = 10.5;   // 21 ms: L - rtt = 0.74 frames
  s.c.srtt_ms = 21.0;
  s.run(60.0);
  CHECK_EQ(s.t.edge_steps(), 0LL);
}

// A spiky link (every ~1.1 s both directions hold for 20-150 ms, the shape of 16 Dec): his fills come from the link and he
// stalls on it, so the hits never add up.
TEST(nkenar_nothing_for_a_spiky_link) {
  Sim s(5, -10.0);
  auto hold = [](double now) {
    const long long k = (long long)(now / 1100.0);
    const double len = 20.0 + double((k * 7919) % 131), in = now - double(k) * 1100.0;
    return in < len ? len - in : 0.0;
  };
  s.spike_up = s.spike_down = hold;
  s.run(300.0);
  CHECK(s.t.armed());
  CHECK(s.fills > 300);
  CHECK(s.stalls > 60);
  CHECK(s.t.edge_steps() <= 3);
}

// Proof that never ends (somebody keeps filling him although he runs early): the cap holds.
TEST(nkenar_the_cap_per_minute) {
  nl::Tracker t;
  nl::LayerC c;
  c.ds_epoch = 1;
  c.L = 5;
  c.srtt_ms = 28.0;
  t.frame(0.0, c);
  t.took_early(1e30);
  t.took_early(1e30);
  long long early = 0;
  double first = -1.0;
  for (int f = 1; f <= 60 * 180; ++f) {
    ++c.sets_consumed;
    c.sets_rx = c.sets_consumed + 3;
    if (f % 15 == 0) ++c.own_lag_bad;
    const double now = double(f) / 60.0;
    t.frame(now, c);
    if (t.catchup()) {
      ++early;
      t.took_early(2.0);
      if (first < 0.0) first = now;
    }
    if (now < first + nl::kEdgePerS - 0.1) CHECK(t.edge_steps() <= nl::kEdgeSteps);
  }
  CHECK_EQ(t.edge_steps(), 9LL);   // three a minute
  CHECK_EQ(early, 18LL);
}

// Stall debt first (the debt rule repays it), an own stall clears the hits, a new session starts from nothing.
TEST(nkenar_debt_stall_and_a_new_session) {
  nl::Tracker t;
  nl::LayerC c;
  c.ds_epoch = 1;
  c.L = 5;
  c.srtt_ms = 28.0;
  t.frame(0.0, c);   // kDebtStart
  double now = 0.0;
  auto step = [&](bool bad, bool stall) {
    now += 1.0 / 60.0;
    if (!stall) ++c.sets_consumed;
    c.sets_rx = c.sets_consumed + 3;
    c.own_lag_bad += bad;
    c.stall_frames += stall;
    t.frame(now, c);
  };
  for (int f = 1; f <= 60; ++f) step(f % 15 == 0, false);
  CHECK(t.debt() > 0.0);
  CHECK_EQ(t.edge_steps(), 0LL);
  t.took_early(1e30);
  t.took_early(1e30);
  CHECK_EQ(t.debt(), 0.0);
  for (int f = 1; f <= 25; ++f) step(f % 15 == 0, false);   // one hit
  CHECK_EQ(t.edge_steps(), 0LL);
  step(false, true);   // an own stall: from nothing (and one frame of debt, repaid here)
  t.took_early(1e30);
  for (int f = 1; f <= 25; ++f) step(f % 15 == 0, false);
  CHECK_EQ(t.edge_steps(), 0LL);
  for (int f = 1; f <= 15; ++f) step(f == 15, false);
  CHECK_EQ(t.edge_steps(), 1LL);
  CHECK(t.edge_catchup());
  step(false, true);   // a stall during the step ends it
  CHECK(!t.edge_catchup());
  c.ds_epoch = 2;
  step(false, false);
  CHECK_EQ(t.edge_steps(), 0LL);
  CHECK(!t.armed());
}
