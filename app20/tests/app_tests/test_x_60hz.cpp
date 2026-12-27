// app20/tests/app_tests/test_x_60hz.cpp -- [3.7 X-60HZ] the display lock (session/xd_lock.h) against a model of a display: which
// displays it takes, how it takes hold, lets go and comes back, what is left of the repeats and skips, and who never gets it.
// docs/v37/X-60HZ.md. BLT2_XD_TABLE=1 prints the model's table.
#include <algorithm>
#include <cstdlib>
#include <random>
#include <vector>

#include "host/desktop/to_glass.h"
#include "session/xd_lock.h"
#include "test_main.h"

using namespace blt2::session;

namespace {

struct Result {
  double secs = 0;
  uint64_t pictures = 0, repeats = 0, skips = 0;   // counted from the model's own flips, not by the Tally
  uint64_t told_repeats = 0, told_skips = 0;       // what the log line's counter says
  double delay_p50 = 0;                            // from a frame's start to the flip that shows it, ms
  double max_speed = 0, min_speed = 9, max_step = 0;
  double locked_part = 0;
  double sound_low = 1e9, sound_high = -1e9;       // the queue against its start, in game frames' worth (ms)
  double taken_at = -1;                            // when it first held its place
};

// One session on one display. The frame timer is net_pace_frame's: a planned start, a frame that costs what it costs, a present that
// the display takes at the next flip.
struct Model {
  double hz = 60.0;            // the display
  double flip_jitter = 0.00005;
  double cost = 0.006, cost_jitter = 0.0008, spike = 0.010, spike_every = 4000;   // seconds; one frame in 4000 takes 10 ms more
  bool lock = true;
  double seconds = 120, first_flip = 1000.0031;
  double other_hz = 0, other_from = 1e9, other_to = 1e9;   // another screen for a while
  double unseen_from = 1e9, unseen_to = 1e9;
  double stall_at = 1e9, stall_s = 0;
  unsigned seed = 1;

  Result run() {
    std::mt19937 rnd(seed);
    std::normal_distribution<double> gauss(0, 1);
    xd::Hub hub;
    SessionConfig cfg;   // Single
    hub.begin(cfg, lock ? xd::Mode::Lock : xd::Mode::Watch);
    Result r;
    double t = 1000.0, due = t, flip = first_flip;
    double shown_at = 0, last_speed = 1, sound = 0;
    uint64_t frame = 0;
    std::vector<double> delays;
    uint64_t locked = 0, steps = 0;
    // the display's flips so far are told in step with the time of the frames
    const auto flips_to = [&](double until) {
      while (flip <= until) {
        const bool other = flip >= other_from && flip < other_to;
        hub.refresh(flip + flip_jitter * gauss(rnd));
        flip += 1.0 / (other ? other_hz : hz);
      }
    };
    std::string line;
    bool stalled = false, on_other = false;
    while (t < 1000.0 + seconds) {
      ++frame;
      hub.started(frame, due);
      double c = cost + cost_jitter * std::abs(gauss(rnd));
      if (rnd() % unsigned(spike_every) == 0) c += spike;
      if (!stalled && t > stall_at) { c += stall_s; stalled = true; }
      const double start = std::max(t, due) + 0.0001 * std::abs(gauss(rnd));
      const double ready = start + c;
      const bool now_other = ready >= other_from && ready < other_to;
      if (now_other != on_other) { hub.display_changed(); on_other = now_other; }
      flips_to(ready);
      const bool seen = !(ready >= unseen_from && ready < unseen_to);
      if (hub.presented(frame, ready, seen, &line)) {
        unsigned long long a = 0, b = 0;
        if (std::sscanf(line.c_str() + line.find("repeats="), "repeats=%llu skips=%llu", &a, &b) == 2) { r.told_repeats += a; r.told_skips += b; }
      }
      // the flip that shows it: the first one after `ready`
      const double p = 1.0 / (now_other ? other_hz : hz);
      if (shown_at > 0 && seen && ready > 1000.0 + 10.0) {
        const long n = std::lround((flip - shown_at) / p);
        const int want = std::max(1, int(std::lround(1.0 / p / 60.0)));
        ++r.pictures;
        r.skips += n == 0;
        r.repeats += n > want ? uint64_t(n - want) : 0;
        delays.push_back(flip - due);
      }
      shown_at = flip;
      t = ready;
      const double period = lock ? hub.next(t, due, true) : xd::kGameS;
      const double sp = lock ? hub.speed() : 1.0;
      r.max_speed = std::max(r.max_speed, sp);
      r.min_speed = std::min(r.min_speed, sp);
      r.max_step = std::max(r.max_step, std::abs(sp - last_speed));
      last_speed = sp;
      ++steps;
      locked += hub.locked();
      if (hub.locked() && r.taken_at < 0) r.taken_at = t - 1000.0;
      sound += xd::kGameS / sp - period;   // the resampler makes a frame's sound last kGameS / speed; the device plays `period`
      r.sound_low = std::min(r.sound_low, sound * 1e3);
      r.sound_high = std::max(r.sound_high, sound * 1e3);
      due += period;
      if (due + 8 * period < t) { due = t; hub.moved(); }
      t = std::max(t, due);
    }
    r.secs = seconds;
    r.locked_part = double(locked) / double(steps);
    if (!delays.empty()) {
      std::nth_element(delays.begin(), delays.begin() + long(delays.size() / 2), delays.end());
      r.delay_p50 = delays[delays.size() / 2] * 1e3;
    }
    return r;
  }
};

Result run(double hz, bool lock, double secs = 600) {
  Model m;
  m.hz = hz;
  m.lock = lock;
  m.seconds = secs;
  return m.run();
}

}  // namespace

TEST(x_60hz_which_displays) {
  CHECK_EQ(xd::refreshes_per_frame(1 / 60.0), 1);
  CHECK_EQ(xd::refreshes_per_frame(1 / 59.94), 1);
  CHECK_EQ(xd::refreshes_per_frame(1 / 59.9999), 1);
  CHECK_EQ(xd::refreshes_per_frame(1 / 119.88), 2);
  CHECK_EQ(xd::refreshes_per_frame(1 / 120.0), 2);
  CHECK_EQ(xd::refreshes_per_frame(1 / 240.0), 4);
  for (const double hz : {50.0, 59.8, 60.2, 75.0, 90.0, 100.0, 144.0, 165.0, 30.0}) CHECK_EQ(xd::refreshes_per_frame(1 / hz), 0);
  CHECK_EQ(xd::refreshes_per_frame(0), 0);
  // the most a session may be sped up
  CHECK(xd::kHighHz * xd::kGameS < xd::kMaxSpeed);
}

TEST(x_60hz_who_may) {
  SessionConfig c;
  CHECK(xd::session_may_lock(c));   // single player
  c.kind = SessionKind::Party;
  c.party_players = 4;
  CHECK(xd::session_may_lock(c));   // this device's own Parti Modu
  for (const SessionKind k : {SessionKind::RoomHost, SessionKind::RoomClient, SessionKind::Replay}) {
    SessionConfig r;
    r.kind = k;
    CHECK(!xd::session_may_lock(r));
  }
  { SessionConfig r = c; r.relay_addr = "127.0.0.1:1"; CHECK(!xd::session_may_lock(r)); }
  { SessionConfig r = c; r.ticket = "b2t1.x.y"; CHECK(!xd::session_may_lock(r)); }
  { SessionConfig r = c; r.room_party_players = 2; CHECK(!xd::session_may_lock(r)); }
  { SessionConfig r = c; r.rejoin_aid = 3; CHECK(!xd::session_may_lock(r)); }          // a returned player
  { SessionConfig r = c; r.take_seat = true; CHECK(!xd::session_may_lock(r)); }        // a newcomer for a computer's seat
  // watching, a returned player and a stored server replay are Party sessions with a link; a replay has a source
  { SessionConfig r = c; r.spectator = std::shared_ptr<SpectatorLink>(reinterpret_cast<SpectatorLink*>(8), [](SpectatorLink*) {}); CHECK(!xd::session_may_lock(r)); }
  { SessionConfig r = c; r.replay_source = std::shared_ptr<ReplaySource>(reinterpret_cast<ReplaySource*>(8), [](ReplaySource*) {}); CHECK(!xd::session_may_lock(r)); }
  { SessionConfig r = c; r.av_sink = std::shared_ptr<AvSink>(reinterpret_cast<AvSink*>(8), [](AvSink*) {}); CHECK(!xd::session_may_lock(r)); }

  // and the switch: unset = where it was measured (macOS); "0" is off everywhere; a session that may not has no lock and no display clock
  // whatever is set
  for (const char* unset : {static_cast<const char*>(nullptr), ""}) {
    CHECK(xd::mode_from(unset, true) == xd::Mode::Lock);
    CHECK(xd::mode_from(unset, false) == xd::Mode::Off);
  }
#if defined(__APPLE__) && TARGET_OS_OSX
  CHECK(xd::kOnHere);
#else
  CHECK(!xd::kOnHere);
#endif
  CHECK(xd::mode_from("0", true) == xd::Mode::Off);
  CHECK(xd::mode_from("0", false) == xd::Mode::Off);
  CHECK(xd::mode_from("1") == xd::Mode::Lock);
  CHECK(xd::mode_from("watch") == xd::Mode::Watch);
  xd::Hub h;
  h.begin(c, xd::Mode::Lock);
  CHECK(h.locks() && h.wants_display());
  SessionConfig room;
  room.kind = SessionKind::RoomHost;
  h.begin(room, xd::Mode::Lock);
  CHECK(!h.locks() && !h.wants_display());
  h.begin(c, xd::Mode::Watch);
  CHECK(!h.locks() && h.wants_display());
  h.end();
  CHECK(!h.locks() && !h.wants_display());
}

TEST(x_60hz_refresh_fit) {
  std::mt19937 rnd(3);
  std::normal_distribution<double> gauss(0, 1);
  xd::Display d;
  for (const double hz : {59.94, 60.0, 120.0, 144.0}) {
    xd::RefreshFit f;
    double t = 5000.0;
    int n = 0;
    for (; n < 300; ++n, t += 1 / hz) {
      if (n % 37 == 20) continue;   // a callback that never came
      f.add(t + 0.0003 * gauss(rnd) + (n % 53 == 0 ? 0.004 : 0.0));   // jitter, and now and then a very late one
    }
    CHECK(f.get(t, &d));
    CHECK(std::abs(1 / d.period - hz) < 0.01);
    const double off = std::remainder(d.at - 5000.0, 1 / hz);
    CHECK(std::abs(off) < 0.0002);
    CHECK(!f.get(t + 0.4, &d));   // asleep: nothing came lately
  }
  xd::RefreshFit v;   // a variable rate: 48 to 120 Hz as it likes
  double t = 0;
  for (int i = 0; i < 300; ++i) v.add(t += 1.0 / (48 + rnd() % 73));
  CHECK(!v.get(t, &d));
  xd::RefreshFit few;
  for (int i = 0; i < 80; ++i) few.add(i / 60.0);
  CHECK(!few.get(80 / 60.0, &d));
}

TEST(x_60hz_model_table) {
  const bool print = std::getenv("BLT2_XD_TABLE") != nullptr;
  if (print) std::printf("display  | repeats+skips in 10 min: today, lock | start to flip p50 ms: today, lock | speed | locked\n");
  for (const double hz : {60.0, 59.94, 120.0, 119.88, 59.8, 144.0, 75.0}) {
    const Result a = run(hz, false), b = run(hz, true);
    const uint64_t na = a.repeats + a.skips, nb = b.repeats + b.skips;
    if (print)
      std::printf("%7.2f  | %6llu %6llu | %5.1f %5.1f | %.5f | %3.0f %%\n", hz, (unsigned long long)na, (unsigned long long)nb, a.delay_p50, b.delay_p50,
                  b.max_speed, 100 * b.locked_part);
    CHECK(b.max_speed <= xd::kMaxSpeed + 1e-9);
    CHECK(b.min_speed >= 1.0 - 1e-9 || xd::refreshes_per_frame(1 / hz) != 0);
    CHECK(b.max_step <= xd::Pace::kStep + 1e-12);
    if (xd::refreshes_per_frame(1 / hz) != 0) {
      CHECK(nb * 10 <= na);          // at least 90 % fewer
      CHECK(b.locked_part > 0.95);
      CHECK(b.delay_p50 <= a.delay_p50 + 2.0);
      CHECK(b.taken_at > 0 && b.taken_at < 12.0);
    } else {   // not for this display: exactly today's game
      CHECK_EQ(nb, na);
      CHECK_EQ(b.max_speed, 1.0);
      CHECK_EQ(b.min_speed, 1.0);
      CHECK_EQ(b.locked_part, 0.0);
    }
  }
}

TEST(x_60hz_counter_tells_the_truth) {   // the log line's counter against the model's own flips
  Model m;
  m.lock = false;
  m.seconds = 130;
  const Result r = m.run();
  CHECK(r.repeats + r.skips > 20);
  const double mine = double(r.repeats + r.skips), told = double(r.told_repeats + r.told_skips);
  CHECK(told > mine * 0.8 && told < mine * 1.25);
}

TEST(x_60hz_any_start_finds_its_place) {
  for (int i = 0; i < 24; ++i) {   // whatever the phase it starts from: in place within 12 s, and it stays there
    Model m;
    m.seconds = 40;
    m.first_flip = 1000.0 + i * (1 / 60.0) / 24;
    m.seed = unsigned(i + 1);
    m.spike = 0;
    const Result r = m.run();
    CHECK(r.taken_at > 0 && r.taken_at < 12.0);
    CHECK(r.repeats + r.skips <= 6);
  }
}

TEST(x_60hz_lets_go_and_comes_back) {
  Model m;
  m.seconds = 90;
  m.other_hz = 144;   // the window is moved to another screen for 20 s
  m.other_from = 1030;
  m.other_to = 1050;
  Result r = m.run();
  CHECK(r.max_step <= xd::Pace::kStep + 1e-12);   // never a jump in the speed
  CHECK(r.locked_part > 0.45 && r.locked_part < 0.75);

  m = Model{};
  m.seconds = 90;
  m.unseen_from = 1030;   // covered, or the Tab menu
  m.unseen_to = 1040;
  r = m.run();
  CHECK(r.max_step <= xd::Pace::kStep + 1e-12);
  CHECK(r.locked_part > 0.6 && r.locked_part < 0.9);

  for (const double stall : {0.05, 0.12, 0.3, 2.0}) {
    m = Model{};
    m.seconds = 60;
    m.stall_at = 1030;
    m.stall_s = stall;
    r = m.run();
    CHECK(r.max_step <= xd::Pace::kStep + 1e-12);
    CHECK(r.locked_part > (stall < 0.13 ? 0.9 : 0.7));   // a short one is caught up without letting go
  }
}

TEST(x_60hz_lead_follows_the_cost) {   // a heavier picture (another filter): the frames start earlier, still no repeats
  Model m;
  m.seconds = 120;
  m.cost = 0.012;
  const Result r = m.run();
  CHECK(r.repeats + r.skips <= 6);
  CHECK(r.locked_part > 0.9);
}

TEST(x_60hz_sound_keeps_its_length) {   // what the resampler makes for a frame lasts as long as the frame
  const Result r = run(60.0, true, 600);
  CHECK(r.sound_low > -0.001 && r.sound_high < 0.001);
}

TEST(x_60hz2_aim_puts_the_middle_picture_there) {   // macOS: the middle of the pause between two pictures, whatever a frame costs
  for (const double cost : {0.004, 0.009}) {
    xd::Hub h;
    h.begin(SessionConfig{}, xd::Mode::Lock);
    h.set_aim(0.0045);
    std::mt19937 rnd(5);
    std::normal_distribution<double> gauss(0, 1);
    double due = 1000.0, flip = 1000.004;
    std::vector<double> there;
    std::string line;
    for (uint64_t f = 1; f < 6000; ++f) {
      h.started(f, due);
      const double ready = due + cost + 0.0006 * std::abs(gauss(rnd));
      while (flip < ready) { h.refresh(flip); flip += 1 / 60.0; }
      h.presented(f, ready, true, &line);
      if (f > 3000) there.push_back(std::remainder(ready - 1000.004, 1 / 60.0));
      due += h.next(ready, due, true);
    }
    std::nth_element(there.begin(), there.begin() + long(there.size() / 2), there.end());
    CHECK(std::abs(there[there.size() / 2] + 0.0045) < 0.0003);
    h.end();
  }
}

TEST(x_60hz2_margin_and_crowded) {
  xd::Hub h;
  h.begin(SessionConfig{}, xd::Mode::Lock);
  CHECK(!h.crowded(1000.0));   // the lock has not the pace: never a picture left out
  double due = 1000.0, flip = 1000.004;
  std::string line;
  for (uint64_t f = 1; f < 1500; ++f) {
    h.started(f, due);
    while (flip < due + 0.006) { h.refresh(flip); flip += 1 / 60.0; }
    h.presented(f, due + 0.006, true, &line);
    due += h.next(due + 0.006, due, true);
  }
  CHECK(h.in_place());
  // in place: the present lies the margin before the refresh (4 ms unless the clock says otherwise)
  const auto before = [&] { return std::remainder(due + 0.006 - 1000.004, 1 / 60.0) * 1e3; };
  CHECK(before() < -3.5 && before() > -4.7);
  h.started(1500, due);
  CHECK(!h.crowded(due + 0.006));
  h.presented(1500, due + 0.006, true, &line);
  CHECK(h.crowded(due + 0.007));    // one more before the same refresh
  CHECK(!h.crowded(due + 0.006 + 1 / 60.0));
  h.moved();   // the timer jumped: the pace is let go at the next frame, without waiting for anybody
  CHECK(h.engaged());
  h.next(due + 0.006, due, true);
  CHECK(!h.engaged());
  h.end();
}

TEST(x_60hz2_way_to_the_glass) {
  using blt2::host::ToGlass;
  ToGlass g;
  double t = 100;
  const auto picture = [&](double way) {   // way < 0: never shown
    const uint64_t n = g.take();
    g.presented(t);
    g.presented(t + 0.004);   // a pass without a new drawable changes nothing
    if (way >= 0) g.shown(n, t + way);
    t += 1 / 60.0;
  };
  CHECK(g.get(t) < 0);
  for (int i = 0; i < 59; ++i) picture(0.0028);
  CHECK(g.get(t) < 0);   // too few yet
  picture(0.0028);
  CHECK(std::abs(g.get(t) - 0.0028) < 1e-6);
  for (int i = 0; i < 300; ++i) picture(i % 2 == 0 ? 0.0225 : 0.0028);   // every second one composited
  CHECK(std::abs(g.get(t) - 0.0028) < 1e-6);
  for (int i = 0; i < 300; ++i) picture(0.0239);   // all of them: the direct way stays as it was
  CHECK(std::abs(g.get(t) - 0.0028) < 1e-6);
  CHECK(g.get(t + 4) < 0);   // no picture for a while
  g.clear();
  CHECK(g.get(t) < 0);
  for (int i = 0; i < 80; ++i) picture(i % 7 == 0 ? -1 : 0.0239);   // composited from the start, some replaced by a newer one
  CHECK_EQ(g.get(t), ToGlass::kUsualS);
  for (int i = 0; i < 40; ++i) picture(0.0035);
  CHECK(std::abs(g.get(t) - 0.0035) < 1e-6);
}
