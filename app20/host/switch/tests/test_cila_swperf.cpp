// app20/host/switch/tests/test_cila_swperf.cpp -- [3.5 CILA-SWPERF] the pure parts of the Switch speed / clock / measurement
// polish (docs/v35/CILA-SWPERF.md): F12 clock contention (clock_hold.h ReapplyChurn), SR-1 / SR-2 / GPU-CSV (the perf CSV's
// session columns and the one-line session numbers), SR-3 (the governor's room-slow counter). FILT-WD-GL's FilterState test is
// in test_display_mode.cpp, REL30-SPIKE's compiled-out header in test_lansrv_spike_off.cpp.
#include "clock_hold.h"
#include "sw1200_policy.h"
#include "sw2d_perf.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

namespace sw = blt2::switch_host::sw1200;
namespace perf = blt2::switch_host::perf;
using blt2::switch_host::ReapplyChurn;

bool ends_with(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void test_churn() {
  using blt2::switch_host::kContentionReapplies;
  using blt2::switch_host::kContentionWindowMs;
  CHECK(kContentionReapplies == 6u && kContentionWindowMs == 10000u);
  {   // the monitor's cooldown is 200 ms and its sample 250 ms: a fighting clock manager gives a re-apply every ~250 ms
    ReapplyChurn c;
    uint64_t t = 1000;
    int episodes = 0;
    int first_at = -1;
    for (int i = 0; i < 80; ++i, t += 250) {   // 20 s of it
      if (c.note(t)) {
        ++episodes;
        if (first_at < 0) first_at = i;
      }
    }
    CHECK(episodes == 1);    // reported once, not every 250 ms
    CHECK(first_at == 5);    // the 6th re-apply inside the window
  }
  {   // ordinary life: the clock drops once after a dock / HOME and is re-applied; a few of those a minute are not contention
    ReapplyChurn c;
    int episodes = 0;
    for (uint64_t t = 0; t < 600000; t += 3000) episodes += c.note(t) ? 1 : 0;   // one re-apply every 3 s for 10 minutes
    CHECK(episodes == 0);
    for (uint64_t t = 700000; t < 760000; t += 15000) episodes += c.note(t) ? 1 : 0;   // one every 15 s
    CHECK(episodes == 0);
  }
  {   // an episode ends after a window with no re-apply; the next burst is a new episode
    ReapplyChurn c;
    int episodes = 0;
    uint64_t t = 5000;
    for (int i = 0; i < 8; ++i, t += 250) episodes += c.note(t) ? 1 : 0;
    CHECK(episodes == 1);
    t += kContentionWindowMs + 1;   // quiet for the whole window
    for (int i = 0; i < 8; ++i, t += 250) episodes += c.note(t) ? 1 : 0;
    CHECK(episodes == 2);
    c.reset();   // a new hold: an empty history
    for (int i = 0; i < 5; ++i, t += 250) episodes += c.note(t) ? 1 : 0;
    CHECK(episodes == 2);
    episodes += c.note(t) ? 1 : 0;
    CHECK(episodes == 3);
  }
  {   // five fast re-applies and then silence never report; six spread over more than the window never report
    ReapplyChurn c;
    int episodes = 0;
    for (uint64_t t = 0; t < 5 * 250; t += 250) episodes += c.note(t) ? 1 : 0;
    CHECK(episodes == 0);
    ReapplyChurn d;
    for (int i = 0; i < 6; ++i) episodes += d.note(uint64_t(i) * 2500) ? 1 : 0;   // spans 12.5 s
    CHECK(episodes == 0);
  }
}

void test_focus_gate() {
  using blt2::switch_host::kTargetPlayHz;
  using blt2::switch_host::should_reapply_clock;
  // the old rule is unchanged while in focus (the default argument)
  CHECK(should_reapply_clock(1020000000u, kTargetPlayHz, false, 250u));
  CHECK(should_reapply_clock(1020000000u, kTargetPlayHz, false, 250u, true));
  // F12: out of focus (the HOME menu: the hook has just given the clock back) nothing is written back within 250 ms
  CHECK(!should_reapply_clock(1020000000u, kTargetPlayHz, false, 250u, false));
  CHECK(!should_reapply_clock(1020000000u, kTargetPlayHz, false, 10000u, false));
  CHECK(!should_reapply_clock(1020000000u, kTargetPlayHz, true, 250u, true));   // the battery gate still pauses it
  CHECK(!should_reapply_clock(kTargetPlayHz, kTargetPlayHz, false, 250u, true));   // at the target: nothing to do
}

void test_csv_session_numbers() {
  const char* tmp = std::getenv("TMPDIR");
  const std::string dir = std::string(tmp && *tmp ? tmp : "/tmp");
  perf::FrameLog log;
  log.enable(dir, "soft");
  perf::FrameRec boot;   // a boot frame: 1785 MHz read back, not a match frame
  boot.match = 0;
  boot.clk_mhz = 1785;
  boot.rd_cpu_mhz = 1785;
  boot.rd_gpu_mhz = 307;
  perf::FrameRec a;
  a.match = 1;
  a.clk_mhz = 1224;
  a.rd_cpu_mhz = 1224;
  a.rd_gpu_mhz = 768;
  a.und = 0;
  a.tmr_pm = -1;   // no window yet
  perf::FrameRec b = a;
  b.und = 3;
  b.tmr_pm = 998;
  perf::FrameRec c = b;
  c.und = 5;
  c.tmr_pm = 1004;
  c.rd_cpu_mhz = 1428;
  log.push(boot);
  log.push(a);
  log.push(b);
  log.push(c);
  const std::vector<perf::FrameRec> v = log.frames();
  const std::string line = perf::FrameLog::session_numbers(v);
  // SR-2: the boot's 1785 is not in the read-back range of the match; SR-1: underruns (last value), timer ratio min / max
  CHECK(line == "game audio underruns 5; match timer ratio 0.998 .. 1.004; clocks read back in the match: cpu 1224..1428 MHz, gpu 768..768 MHz");
  CHECK(perf::FrameLog::session_numbers({}) == "session numbers: n=0");
  perf::FrameRec none;
  none.match = 1;
  CHECK(perf::FrameLog::session_numbers({none}) ==
        "game audio underruns n/a; match timer ratio not measured; clocks read back in the match: cpu not read, gpu not read");
  const std::string path = log.flush("test", "t2d1_1224");
  std::ifstream in(path);
  std::string head, r0, r2, r3;
  std::getline(in, head);
  std::getline(in, r0);
  std::string skip;
  std::getline(in, skip);
  std::getline(in, r2);
  std::getline(in, r3);
  CHECK(ends_with(head, "aud_c2_us,und,tmr_pm,rd_cpu_mhz,rd_gpu_mhz"));
  CHECK(ends_with(r0, ",-1,-1,1785,307"));   // the boot frame (und / tmr_pm default to -1)
  CHECK(ends_with(r2, ",3,998,1224,768"));
  CHECK(ends_with(r3, ",5,1004,1428,768"));
  std::remove(path.c_str());
}

// the governor's own feed (as test_sw1200_policy.cpp's Session)
struct Feed {
  double t = 0;
  uint64_t frames = 0;
  double acc = 0;
  sw::GovernorFrame next(double dt, double fps, double cost_ms) {
    t += dt;
    acc += fps * dt;
    while (acc >= 1.0) { ++frames; acc -= 1.0; }
    sw::GovernorFrame s;
    s.now_s = t;
    s.visible = true;
    s.session_live = true;
    s.session_frames = frames;
    s.own_ms = cost_ms;
    return s;
  }
};

void run(sw::ClockGovernor& g, Feed& f, double secs, double fps, double cost_ms) {
  sw::ClockInputs in;
  in.workers = 1;
  in.in_game = true;
  const double end = f.t + secs;
  while (f.t < end) {
    in.floor_hz = g.floor_hz();
    g.follow(in.knob, sw::choose_play_hz(in), f.t, sw::ladder_applies(in));
    g.on_frame(f.next(1.0 / 60.0, fps, cost_ms));
  }
}

void test_room_slow_counter() {
  {   // a healthy 1224 session: nothing counted
    sw::ClockGovernor g;
    Feed f;
    run(g, f, 40.0, 59.83, 11.0);
    CHECK(g.room_slow_s() == 0.0 && g.steps() == 0);
  }
  {   // the room runs at 50 FPS while this console's cost is 12 ms (another station, or this console's own in-process server
      // thread starving the frame loop outside the own cost): no clock step (unchanged rule), but the seconds are counted
    sw::ClockGovernor g;
    Feed f;
    run(g, f, 8.0, 59.83, 11.0);   // the start settle and a good start
    run(g, f, 30.0, 50.0, 12.0);
    CHECK(g.steps() == 0);         // the rule is unchanged: no step
    CHECK(g.room_slow_s() > 20.0 && g.room_slow_s() < 30.5);   // about 30 s minus the 2 s rate window and the settle
    g.reset();
    CHECK(g.room_slow_s() == 0.0);
  }
  {   // this console is the slow one (cost over budget): the ladder steps, and that is not "room slow"
    sw::ClockGovernor g;
    Feed f;
    run(g, f, 8.0, 59.83, 11.0);
    run(g, f, 10.0, 50.0, 20.0);
    CHECK(g.steps() >= 1);
    CHECK(g.room_slow_s() < 1.5);   // only the moment the cost window is still filling (its mean lags the rate by ~1 s)
  }
  {   // a gap in the samples (a pause, a hitch) counts for at most 0.25 s
    sw::ClockGovernor g;
    Feed f;
    run(g, f, 8.0, 59.83, 11.0);
    run(g, f, 5.0, 50.0, 12.0);
    const double before = g.room_slow_s();
    sw::ClockInputs in;
    in.workers = 1;
    in.in_game = true;
    f.t += 20.0;   // a 20 s hole, then one more slow frame
    g.follow(in.knob, sw::choose_play_hz(in), f.t, true);
    g.on_frame(f.next(1.0 / 60.0, 50.0, 12.0));
    CHECK(g.room_slow_s() - before <= 0.26);
  }
}

}  // namespace

int main() {
  test_churn();
  test_focus_gate();
  test_csv_session_numbers();
  test_room_slow_counter();
  if (g_fail != 0) {
    std::fprintf(stderr, "test_cila_swperf: %d check(s) failed\n", g_fail);
    return 1;
  }
  std::printf("PASS test_cila_swperf\n");
  return 0;
}
