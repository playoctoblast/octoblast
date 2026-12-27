// app20/host/switch/tests/test_sw1200_policy.cpp -- v3.1 SW-1200 (docs/V31_SW1200.md): the Switch's 2D worker count and
// play clock policy (sw1200_policy.h; owner rulings 96/97: Standart/CRT 1224, HQx/xBRZ 1428, docked 1785), the filter
// check's clock, the fallback ladder 1224 -> 1428 -> 1785 (ClockGovernor over present/filter_guard: fresh watches, each
// step once, GOV-2's own cost / save hold / start settle), ClockHold's set_target and cpu-step snapping on the host stub
// (clock_hold.cpp, not __SWITCH__) and the perf CSV's session tag and clk_mhz column. Tonight's console CSVs replay
// through the governor in tests/test_sw1200_gov2_replay.cpp.
#include "sw1200_policy.h"

#include "clock_hold.h"
#include "sw2d_perf.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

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
using blt2::DisplayFilter;

// one presented frame of a live session: `fps` DS frames per second, this device's own cost `cost_ms`
struct Feed {
  double t = 0;
  uint64_t frames = 0;
  double acc = 0;
  sw::GovernorFrame next(double dt, double fps, double cost_ms, bool live = true, bool save = false) {
    t += dt;
    acc += fps * dt;
    while (acc >= 1.0) { ++frames; acc -= 1.0; }
    sw::GovernorFrame s;
    s.now_s = t;
    s.visible = true;
    s.session_live = live;
    s.session_frames = frames;
    s.own_ms = cost_ms;
    s.save_write = save;
    return s;
  }
};

// a session: the per-frame tick of main_switch.cpp (choose_play_hz with the governor's floor, follow, on_frame); returns
// the time of the first step in this run (-1 = none)
struct Session {
  sw::ClockGovernor g;
  Feed f;
  sw::ClockInputs in;
  uint32_t hz = 0;
  int fired_steps = 0;
  Session() {
    in.workers = 2;
    in.in_game = true;
  }
  double run(double secs, double fps, double cost_ms, bool live = true, bool save = false) {
    const double end = f.t + secs;
    double fired = -1;
    while (f.t < end) {
      in.floor_hz = g.floor_hz();
      hz = sw::choose_play_hz(in);
      g.follow(in.knob, hz, f.t, sw::ladder_applies(in));
      if (g.on_frame(f.next(1.0 / 60.0, fps, cost_ms, live, save))) {
        ++fired_steps;
        if (fired < 0) fired = f.t;
      }
    }
    in.floor_hz = g.floor_hz();
    hz = sw::choose_play_hz(in);
    return fired;
  }
};

}  // namespace

int main() {
  // ── worker tokens: whole words of the NRO name ──
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test.nro") == sw::kNoToken);
  CHECK(sw::workers_token("sdmc:/switch/octoblast/octoblast.nro") == sw::kNoToken);
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test_t2d0_perf.nro") == 0);
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test_t2d1_clk1224_perf.nro") == 1);
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test_t2d2_clk1224_perf.nro") == 2);
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test-t2dinline.nro") == -1);
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test_t2d2_t2d0.nro") == 0);   // t2d0 wins (way back)
  CHECK(sw::workers_token("sdmc:/switch/t2d2/octoblast_test.nro") == sw::kNoToken);            // a folder is no token
  CHECK(sw::workers_token("sdmc:/switch/octoblast_test/octoblast_test_t2d22.nro") == sw::kNoToken);
  CHECK(sw::workers_token(nullptr) == sw::kNoToken);

  // ── worker policy: token > gl renderer > room > outside rooms ──
  CHECK(sw::choose_workers(sw::kNoToken, false, false) == 2);   // owner's choice outside rooms
  CHECK(sw::choose_workers(sw::kNoToken, false, true) == 1);    // R1: rooms keep core 2 for voice and the LAN server
  CHECK(sw::choose_workers(sw::kNoToken, true, false) == 0);    // gl renderer build
  CHECK(sw::choose_workers(sw::kNoToken, true, true) == 0);
  CHECK(sw::choose_workers(2, false, true) == 2);               // the room run's t2d2 NRO
  CHECK(sw::choose_workers(1, false, false) == 1);
  CHECK(sw::choose_workers(0, false, false) == 0);              // t2d0: the 3.0 renderer
  CHECK(sw::choose_workers(-1, false, false) == -1);
  CHECK(sw::kSoloWorkers == 2 && sw::kRoomWorkers == 1);

  // ── clock knobs: clk1785 > clk1428 > clk1224 ──
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test.nro") == sw::ClockKnob::Auto);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk1224_perf.nro") == sw::ClockKnob::Force1224);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_t2d2_clk1428_perf.nro") == sw::ClockKnob::Force1428);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk1785_perf.nro") == sw::ClockKnob::Force1785);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk1224_clk1785.nro") == sw::ClockKnob::Force1785);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk1224_clk1428.nro") == sw::ClockKnob::Force1428);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk1428_clk1785.nro") == sw::ClockKnob::Force1785);
  CHECK(sw::clock_knob("sdmc:/switch/octoblast_test/octoblast_test_clk14280.nro") == sw::ClockKnob::Auto);
  CHECK(sw::clock_knob("sdmc:/switch/clk1428/octoblast_test.nro") == sw::ClockKnob::Auto);   // a folder is no token
  CHECK(std::string(sw::to_string(sw::ClockKnob::Force1428)) == "clk1428 (forced)");
  CHECK(sw::knob_hz(sw::ClockKnob::Auto) == 0 && sw::knob_hz(sw::ClockKnob::Force1428) == sw::kPlayHz1428);
  CHECK(sw::construct_hz(sw::ClockKnob::Auto) == sw::kPlayHz1785);
  CHECK(sw::construct_hz(sw::ClockKnob::Force1785) == sw::kPlayHz1785);
  CHECK(sw::construct_hz(sw::ClockKnob::Force1428) == sw::kPlayHz1428);
  CHECK(sw::construct_hz(sw::ClockKnob::Force1224) == sw::kPlayHz1224);
  CHECK(sw::kPlayHz1785 == blt2::switch_host::kTargetPlayHz);
  CHECK(sw::kPlayHz1428 == 1428000000u && sw::kPlayHz1224 == 1224000000u);

  // ── the clock table (owner rulings 96/97): handheld in game with workers by display mode ──
  CHECK(sw::base_play_hz(DisplayFilter::Standard) == sw::kPlayHz1224);
  CHECK(sw::base_play_hz(DisplayFilter::Crt) == sw::kPlayHz1224);
  CHECK(sw::base_play_hz(DisplayFilter::Hqx) == sw::kPlayHz1428);
  CHECK(sw::base_play_hz(DisplayFilter::Xbrz) == sw::kPlayHz1428);
  {
    const struct { DisplayFilter f; uint32_t hz; const char* why; } table[] = {
        {DisplayFilter::Standard, sw::kPlayHz1224, "standard play with 2D workers"},
        {DisplayFilter::Crt, sw::kPlayHz1224, "CRT filter with 2D workers"},
        {DisplayFilter::Hqx, sw::kPlayHz1428, "HQx/xBRZ filter with 2D workers (1428 fixed, no fallback)"},
        {DisplayFilter::Xbrz, sw::kPlayHz1428, "HQx/xBRZ filter with 2D workers (1428 fixed, no fallback)"},
    };
    for (const auto& row : table) {
      for (int w : {1, 2}) {
        sw::ClockInputs ci;
        ci.workers = w;
        ci.filter = row.f;
        ci.in_game = true;
        CHECK(sw::choose_play_hz(ci) == row.hz);
        CHECK(std::string(sw::clock_reason(ci)) == row.why);
        ci.in_game = false;   // construct and boot fast-forward
        CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1785);
        CHECK(std::string(sw::clock_reason(ci)) == "console construct / boot");
        ci.in_game = true;
        ci.docked = true;     // docked: 1785 whatever the filter
        CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1785 && std::string(sw::clock_reason(ci)) == "docked");
        ci.docked = false;
        ci.floor_hz = sw::kPlayHz1428;   // ladder floor 1428: Standart/CRT go up to it, HQx/xBRZ stay
        CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1428);
        CHECK((std::string(sw::clock_reason(ci)) == "fallback step (over budget at a lower clock)") ==
              (row.hz == sw::kPlayHz1224));
        ci.floor_hz = sw::kPlayHz1785;   // the top step: 1785 for Standart/CRT; HQx/xBRZ ignore the floor (ruling 98)
        if (row.hz == sw::kPlayHz1224) {
          CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1785);
          CHECK(std::string(sw::clock_reason(ci)) == "fallback step (over budget at a lower clock)");
        } else {
          CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1428 && std::string(sw::clock_reason(ci)) == row.why);
        }
        // ruling 98: the ladder watches Standart/CRT only, in game, handheld, with a worker, Auto knob
        ci.floor_hz = 0;
        CHECK(sw::ladder_applies(ci) == (row.hz == sw::kPlayHz1224));
        ci.docked = true;
        CHECK(!sw::ladder_applies(ci));
        ci.docked = false;
        ci.in_game = false;
        CHECK(!sw::ladder_applies(ci));
        ci.in_game = true;
        ci.knob = sw::ClockKnob::Force1224;
        CHECK(!sw::ladder_applies(ci));
        ci.knob = sw::ClockKnob::Auto;
      }
      sw::ClockInputs none;   // no worker (t2d0, or none could be created): 1785
      none.filter = row.f;
      none.in_game = true;
      for (int w : {0, -1}) {
        none.workers = w;
        CHECK(!sw::ladder_applies(none));
        CHECK(sw::choose_play_hz(none) == sw::kPlayHz1785 && std::string(sw::clock_reason(none)) == "no 2D worker");
      }
    }
  }
  // the knobs win everywhere (docked, boot, no worker, filters, a raised floor): measurement
  {
    const struct { sw::ClockKnob k; uint32_t hz; } knobs[] = {
        {sw::ClockKnob::Force1224, sw::kPlayHz1224}, {sw::ClockKnob::Force1428, sw::kPlayHz1428},
        {sw::ClockKnob::Force1785, sw::kPlayHz1785}};
    for (const auto& kn : knobs) {
      for (bool dock : {false, true})
        for (bool game : {false, true})
          for (int w : {0, 1, 2})
            for (DisplayFilter f : {DisplayFilter::Standard, DisplayFilter::Crt, DisplayFilter::Hqx, DisplayFilter::Xbrz}) {
              sw::ClockInputs ci;
              ci.knob = kn.k;
              ci.docked = dock;
              ci.in_game = game;
              ci.workers = w;
              ci.filter = f;
              ci.floor_hz = sw::kPlayHz1785;
              CHECK(sw::choose_play_hz(ci) == kn.hz);
              CHECK(std::string(sw::clock_reason(ci)) == "forced by the NRO token");
              CHECK(sw::check_hz(kn.k, f, dock, w) == kn.hz);
            }
    }
    // the worker count has no operation-mode input: docking never changes it (the session keeps its workers)
    CHECK(sw::choose_workers(sw::kNoToken, false, false) == sw::kSoloWorkers);
    CHECK(sw::choose_workers(sw::kNoToken, false, true) == sw::kRoomWorkers);
  }

  // ── the filter check outside a session runs at the clock the filter will play at ──
  CHECK(sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Crt, false, 2) == sw::kPlayHz1224);
  CHECK(sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Hqx, false, 2) == sw::kPlayHz1428);
  CHECK(sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Xbrz, false, 1) == sw::kPlayHz1428);
  CHECK(sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Xbrz, true, 2) == sw::kPlayHz1785);    // docked
  CHECK(sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Hqx, false, 0) == sw::kPlayHz1785);    // t2d0 kontrol
  // ... and in a session, the filter being checked is the one on screen: the table above already holds its clock
  {
    sw::ClockInputs ci;
    ci.workers = 2;
    ci.in_game = true;
    ci.filter = DisplayFilter::Xbrz;
    CHECK(sw::choose_play_hz(ci) == sw::check_hz(sw::ClockKnob::Auto, DisplayFilter::Xbrz, false, 2));
  }

  // ── the ladder and the own cost ──
  CHECK(sw::next_step_hz(sw::kPlayHz1224) == sw::kPlayHz1428);
  CHECK(sw::next_step_hz(sw::kPlayHz1428) == sw::kPlayHz1785);
  CHECK(sw::next_step_hz(sw::kPlayHz1785) == sw::kPlayHz1785);
  CHECK(sw::own_cost_ms(10000, 3000, 600) == 13.0);          // step + present (a normal swap counts in full)
  CHECK(sw::own_cost_ms(10000, 3000, 4000) == 13.0);         // the cap itself still counts
  CHECK(sw::own_cost_ms(10000, 16000, 14000) == 16.0);       // a 14 ms swap: 10 ms of it waited for the display
  CHECK(sw::own_cost_ms(-1, 3000, 600) < 0 && sw::own_cost_ms(9000, -1, 600) < 0);   // unknown
  CHECK(sw::own_cost_ms(0, 0, 0) == 0.0);

  // ── ClockGovernor::follow: watches only while the policy holds 1224 or 1428 MHz by itself ──
  {
    sw::ClockGovernor g;
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1785, 0.0, true);        // 1785 by policy (docked, boot, no worker, top step)
    CHECK(!g.watching() && g.watched_hz() == 0);
    g.follow(sw::ClockKnob::Force1224, sw::kPlayHz1224, 0.0, true);   // forced: a measurement, no fallback
    CHECK(!g.watching());
    g.follow(sw::ClockKnob::Force1428, sw::kPlayHz1428, 0.0, true);
    CHECK(!g.watching());
    g.follow(sw::ClockKnob::Force1785, sw::kPlayHz1785, 0.0, true);
    CHECK(!g.watching());
    g.follow(sw::ClockKnob::Auto, 0u, 0.0, true);
    CHECK(!g.watching());
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1224, 0.0, true);
    CHECK(g.watching() && g.watched_hz() == sw::kPlayHz1224);
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1428, 0.1, true);        // a filter moved the clock: watch 1428 (fresh)
    CHECK(g.watching() && g.watched_hz() == sw::kPlayHz1428);
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1785, 0.2, true);        // up to 1785: stop
    CHECK(!g.watching());
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1224, 0.3, true);
    CHECK(g.watching());
    g.follow(sw::ClockKnob::Auto, sw::kPlayHz1428, 0.4, false);       // HQx/xBRZ (no ladder): stop, nothing watched
    CHECK(!g.watching() && g.watched_hz() == 0);
  }

  // ── the ladder in a session that cannot hold 59.5 at any clock: 1224 -> 1428 -> 1785, each step once ──
  {
    Session s;
    CHECK(s.run(sw::kGovernorStartSettleS - 0.1, 40.0, 30.0) < 0);   // the first watch's start settle (booting -> match)
    CHECK(s.hz == sw::kPlayHz1224 && s.g.watching());
    const double t0 = s.f.t;
    const double f1 = s.run(10.0, 40.0, 30.0);
    CHECK(f1 > 0 && s.g.steps() == 1 && s.g.floor_hz() == sw::kPlayHz1428 && s.hz == sw::kPlayHz1428);
    CHECK(s.g.fired_from_hz() == sw::kPlayHz1224 && s.g.fired_fps() < 59.5 && s.g.fired_cost_ms() > 16.8);
    std::printf("ladder: 1224 -> 1428 %.3f s after the settle ended (rate window 2 + watch %.1f), cost %.2f ms, %.2f FPS\n",
                f1 - t0, sw::kGovernorWatchS, s.g.fired_cost_ms(), s.g.fired_fps());
    CHECK(f1 - t0 >= sw::kGovernorWatchS && f1 - t0 <= sw::kGovernorWatchS + 2.5);
    CHECK(s.g.watching() == false || s.g.watched_hz() == sw::kPlayHz1428);
    const double t1 = s.f.t;
    const double f2 = s.run(15.0, 40.0, 30.0);   // still over budget at 1428: a fresh watch with its 3 s grace
    CHECK(f2 > 0 && s.g.steps() == 2 && s.g.floor_hz() == sw::kPlayHz1785 && s.hz == sw::kPlayHz1785);
    CHECK(s.g.fired_from_hz() == sw::kPlayHz1428);
    std::printf("ladder: 1428 -> 1785 %.3f s after the first step (grace %.1f + window 2 + watch %.1f)\n", f2 - f1,
                sw::kGovernorGraceS, sw::kGovernorWatchS);
    CHECK(f2 - f1 >= sw::kGovernorGraceS + sw::kGovernorWatchS - 0.05);
    (void)t1;
    CHECK(s.run(30.0, 40.0, 30.0) < 0 && s.g.steps() == 2 && !s.g.watching());   // 1785: never judged again
    s.in.filter = DisplayFilter::Standard;   // a filter change cannot bring the session below its floor
    CHECK(s.run(1.0, 59.83, 11.0) < 0 && s.hz == sw::kPlayHz1785);
    s.g.reset();                             // the next session starts from the table again
    CHECK(s.run(1.0 / 60.0, 59.83, 11.0) < 0 && s.hz == sw::kPlayHz1224 && !s.g.raised() && s.g.steps() == 0);
  }
  // ── ruling 98: HQx / xBRZ hold 1428 fixed, with no ladder; Standart / CRT keep it ──
  for (DisplayFilter hf : {DisplayFilter::Hqx, DisplayFilter::Xbrz}) {
    Session s;
    s.in.filter = hf;
    CHECK(s.run(30.0, 59.83, 12.0) < 0 && s.hz == sw::kPlayHz1428 && !s.g.watching());
    CHECK(s.run(60.0, 45.0, 22.0) < 0 && s.hz == sw::kPlayHz1428 && s.g.steps() == 0 && !s.g.raised());   // slow: no step
  }
  {
    Session c;   // CRT steps to 1428, the player picks HQx, then back to CRT
    c.in.filter = DisplayFilter::Crt;
    CHECK(c.run(8.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1224);
    CHECK(c.run(10.0, 45.0, 22.0) > 0 && c.hz == sw::kPlayHz1428 && c.g.steps() == 1);   // CRT over budget: 1428
    c.in.filter = DisplayFilter::Hqx;     // HQx: 1428 fixed, the ladder stops watching
    CHECK(c.run(10.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1428 && !c.g.watching());
    CHECK(c.run(30.0, 45.0, 22.0) < 0 && c.hz == sw::kPlayHz1428 && c.g.steps() == 1 && c.g.floor_hz() == sw::kPlayHz1428);
    c.in.filter = DisplayFilter::Crt;     // back to CRT: the floor (1428) holds, a fresh watch with grace, one step left
    CHECK(c.run(1.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1428 && c.g.watched_hz() == sw::kPlayHz1428);
    CHECK(c.run(10.0, 45.0, 22.0) > 0 && c.hz == sw::kPlayHz1785 && c.g.steps() == 2);
    c.in.filter = DisplayFilter::Xbrz;    // a floor of 1785 learned in CRT is ignored by xBRZ (ruling 98)
    CHECK(c.run(2.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1428 && !c.g.watching() && c.g.floor_hz() == sw::kPlayHz1785);
    c.in.filter = DisplayFilter::Standard;   // ... and applies again for Standart
    CHECK(c.run(2.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1785 && !c.g.watching());
    c.g.reset();                          // a new session: the table again
    c.in.filter = DisplayFilter::Hqx;
    CHECK(c.run(1.0, 59.83, 12.0) < 0 && c.hz == sw::kPlayHz1428 && c.g.steps() == 0);
  }
  {
    Session d;    // docked HQx / xBRZ: 1785 always, undocked 1428
    d.in.filter = DisplayFilter::Xbrz;
    d.in.docked = true;
    CHECK(d.run(5.0, 40.0, 30.0) < 0 && d.hz == sw::kPlayHz1785 && !d.g.watching());
    d.in.docked = false;
    CHECK(d.run(20.0, 40.0, 30.0) < 0 && d.hz == sw::kPlayHz1428 && !d.g.watching() && d.g.steps() == 0);
  }

  // ── a match: handheld (1224) -> docked (1785) -> undocked (1224) on a device that cannot hold 59.5 at 1224 ──
  {
    Session s;
    CHECK(s.run(6.0, 59.83, 11.0) < 0);   // handheld, healthy at 1224 (the start settle passes)
    CHECK(s.hz == sw::kPlayHz1224 && s.g.watching());
    CHECK(s.run(2.0, 40.0, 30.0) < 0);    // falls behind for 2 s: a bad run under way, no step yet
    s.in.docked = true;                   // docked in the match
    CHECK(s.run(10.0, 40.0, 30.0) < 0);   // 1785 MHz: never judged there (the bad run is forgotten)
    CHECK(s.hz == sw::kPlayHz1785 && !s.g.watching() && !s.g.raised());
    s.in.docked = false;                  // undocked: back to 1224, a FRESH watch with its grace
    const double t_undock = s.f.t;
    CHECK(s.run(sw::kGovernorGraceS - 0.1, 40.0, 30.0) < 0);   // inside the new grace
    CHECK(s.hz == sw::kPlayHz1224 && s.g.watching());
    const double fired = s.run(10.0, 40.0, 30.0);
    CHECK(fired > 0);
    std::printf("after the undock the fallback stepped %.3f s later (grace %.1f + window 2 + watch %.1f)\n",
                fired - t_undock, sw::kGovernorGraceS, sw::kGovernorWatchS);
    CHECK(fired - t_undock >= sw::kGovernorGraceS + sw::kGovernorWatchS - 0.05);   // the grace restarted on the undock
    CHECK(fired - t_undock <= sw::kGovernorGraceS + sw::kGovernorWatchS + 3.0);
    CHECK(s.g.raised() && s.hz == sw::kPlayHz1428);
    s.in.docked = true;                   // dock and undock again: the floor holds for the session
    s.run(1.0, 40.0, 30.0);
    CHECK(s.hz == sw::kPlayHz1785 && !s.g.watching());
    s.in.docked = false;
    s.run(1.0, 59.83, 11.0);
    CHECK(s.hz == sw::kPlayHz1428 && s.g.watched_hz() == sw::kPlayHz1428 && s.g.raised());
  }

  // ── the rule: rate AND own cost for 3 s; another station's slowness, a fast room with high cost: no step ──
  {
    Session s;
    CHECK(s.run(30.0, 59.83, 11.0) < 0);   // a paced, healthy session (p90 ~10-12 ms at 1224 MHz)
    CHECK(s.run(30.0, 50.0, 12.0) < 0);    // the room is slow, this device is not (another station's fault)
    CHECK(s.run(30.0, 59.83, 25.0) < 0);   // own cost high but the rate holds (no step: the game is at speed)
    CHECK(s.run(5.0, 59.83, 11.0) < 0);    // healthy again (the rate window forgets the run above)
    CHECK(s.run(30.0, 50.0, -1.0) < 0);    // GOV-2: no own cost known -> never judged (no rate-only rule)
    CHECK(s.run(5.0, 59.83, 11.0) < 0);
    const double t0 = s.f.t;
    const double fired = s.run(10.0, 50.0, 20.0);   // this device cannot hold 59.5
    CHECK(fired > 0);
    std::printf("fallback stepped %.3f s after the device fell behind\n", fired - t0);
    CHECK(fired - t0 >= 3.0 && fired - t0 <= 6.0);   // 3 s in a row, at most the 2 s rate window more
    CHECK(s.g.steps() == 1 && s.hz == sw::kPlayHz1428);
  }
  // ── GOV-2: save writes and the start settle are not judged; pauses restart the judgement ──
  {
    Session s;   // a 2.2 s save storm (frames of 60-140 ms) 9 s into the match, then healthy play: no step
    CHECK(s.run(9.0, 59.83, 11.0) < 0);
    CHECK(s.run(2.2, 12.0, 80.0, true, true) < 0);   // ~12 DS frames per second, every frame writes the save
    CHECK(s.run(30.0, 59.83, 11.0) < 0 && s.g.steps() == 0);
    // the same storm with the save marks missing (the bug): the old judgement steps
    Session m;
    CHECK(m.run(9.0, 59.83, 11.0) < 0);
    m.run(2.2, 12.0, 80.0, true, false);
    m.run(5.0, 59.83, 11.0);
    CHECK(m.g.steps() == 1);
  }
  {
    // heavy for the first 8 s after booting -> match: the start settle (5 s) + rate window (2 s) + watch (3 s) = 10 s,
    // and the windows forget a heavy run ~1.4 s after it ends, so no step; with the 3 s grace of a later watch (8 s) it
    // would step
    Session s;
    CHECK(s.run(8.0, 40.0, 30.0) < 0);
    CHECK(s.run(30.0, 59.83, 11.0) < 0 && s.g.steps() == 0);
    s.run(8.0, 40.0, 30.0);   // the same 8 s in the middle of the match: steps
    CHECK(s.g.steps() == 1);
  }
  {
    Session s;   // the start settle, then a Tab menu pause (not live) restarts the judgement
    CHECK(s.run(sw::kGovernorStartSettleS - 0.1, 30.0, 33.0) < 0);   // inside the start settle
    CHECK(s.run(4.0, 30.0, 33.0, false) < 0);   // paused: not live
    CHECK(s.run(4.0, 30.0, 33.0) < 0);          // 2 s window + < 3 s bad: not yet
    CHECK(s.run(3.0, 30.0, 33.0) > 0);
  }
  {
    Session s;   // forced and docked sessions never step, however slow
    s.in.knob = sw::ClockKnob::Force1224;
    CHECK(s.run(60.0, 40.0, 30.0) < 0 && s.hz == sw::kPlayHz1224 && !s.g.watching());
    s.in.knob = sw::ClockKnob::Force1428;
    CHECK(s.run(60.0, 40.0, 30.0) < 0 && s.hz == sw::kPlayHz1428 && !s.g.watching());
    s.in.knob = sw::ClockKnob::Auto;
    s.in.docked = true;
    CHECK(s.run(60.0, 40.0, 30.0) < 0 && s.hz == sw::kPlayHz1785 && !s.g.watching() && s.g.steps() == 0);
  }

  // ── ClockHold::set_target (host stub of clock_hold.cpp) ──
  {
    auto& ch = blt2::switch_host::ClockHold::instance();
    CHECK(!ch.set_target(sw::kPlayHz1224));   // not holding: nothing
    ch.start(sw::kPlayHz1785);
    CHECK(ch.is_holding() && ch.target_hz() == sw::kPlayHz1785);
    const uint32_t calls = blt2::switch_host::testing::host_set_calls();
    CHECK(ch.set_target(sw::kPlayHz1224));
    CHECK(ch.target_hz() == sw::kPlayHz1224);
    CHECK(blt2::switch_host::testing::host_set_calls() == calls + 1);
    CHECK(blt2::switch_host::testing::host_last_set_hz() == sw::kPlayHz1224);
    CHECK(!ch.set_target(sw::kPlayHz1224));   // unchanged: no set
    CHECK(blt2::switch_host::testing::host_set_calls() == calls + 1);
    ch.start(sw::kPlayHz1785);                // start() while holding changes nothing (the per-frame call)
    CHECK(ch.target_hz() == sw::kPlayHz1224);
    CHECK(ch.set_target(sw::kPlayHz1785));    // and back up
    CHECK(blt2::switch_host::testing::host_last_set_hz() == sw::kPlayHz1785);
    CHECK(ch.set_target(sw::kPlayHz1428));    // 1428 MHz: no step list on this stub, set as asked
    CHECK(ch.target_hz() == sw::kPlayHz1428 && blt2::switch_host::testing::host_last_set_hz() == sw::kPlayHz1428);
    CHECK(!ch.set_target(0u));
    ch.stop();
    CHECK(!ch.is_holding());
    ch.shutdown();
  }
  // ── cpu steps (owner rulings 96/97): a listed step is used as it is, another goes up to the next listed one ──
  {
    namespace ch_ns = blt2::switch_host;
    // the Erista CPU table as Horizon's pcv lists it (sys-clk's table; the console logs its own list at launch)
    const uint32_t erista[] = {204000000u,  306000000u,  408000000u,  510000000u,  612000000u,  714000000u,
                               816000000u,  918000000u,  1020000000u, 1122000000u, 1224000000u, 1326000000u,
                               1428000000u, 1581000000u, 1683000000u, 1785000000u};
    const int n = int(sizeof erista / sizeof erista[0]);
    CHECK(ch_ns::snap_to_listed_hz(sw::kPlayHz1224, erista, n, true) == sw::kPlayHz1224);
    CHECK(ch_ns::snap_to_listed_hz(sw::kPlayHz1428, erista, n, true) == sw::kPlayHz1428);
    CHECK(ch_ns::snap_to_listed_hz(sw::kPlayHz1785, erista, n, true) == sw::kPlayHz1785);
    CHECK(ch_ns::snap_to_listed_hz(1400000000u, erista, n, true) == sw::kPlayHz1428);   // not a step: up to the next
    CHECK(ch_ns::snap_to_listed_hz(1900000000u, erista, n, true) == 1900000000u);       // none above: as asked
    CHECK(ch_ns::snap_to_listed_hz(1400000000u, erista, n, false) == 1400000000u);      // a range list: as asked
    CHECK(ch_ns::snap_to_listed_hz(1400000000u, nullptr, 0, true) == 1400000000u);      // no list
    const uint32_t junk[] = {0u, 5u, 1100u};
    CHECK(ch_ns::snap_to_listed_hz(sw::kPlayHz1428, junk, 3, true) == sw::kPlayHz1428); // implausible list: as asked
    const uint32_t no1428[] = {1020000000u, 1224000000u, 1581000000u, 1785000000u};
    CHECK(ch_ns::snap_to_listed_hz(sw::kPlayHz1428, no1428, 4, true) == 1581000000u);   // never down
    // ClockHold applies it to start() and set_target() (the host stub's list is read at init)
    ch_ns::testing::set_host_cpu_steps(no1428, 4, true);
    auto& ch = ch_ns::ClockHold::instance();
    ch.init();
    CHECK(ch.cpu_step_count() == 4 && ch.cpu_step_listed(sw::kPlayHz1224) && !ch.cpu_step_listed(sw::kPlayHz1428));
    ch.start(sw::kPlayHz1428);
    CHECK(ch.is_holding() && ch.target_hz() == 1581000000u && ch_ns::testing::host_last_set_hz() == 1581000000u);
    CHECK(ch.set_target(sw::kPlayHz1224) && ch.target_hz() == sw::kPlayHz1224);
    CHECK(ch.set_target(sw::kPlayHz1428) && ch.target_hz() == 1581000000u);
    ch.stop();
    ch.shutdown();
    ch_ns::testing::set_host_cpu_steps(erista, n, true);
    ch.init();
    CHECK(ch.cpu_step_count() == n && ch.cpu_step_listed(sw::kPlayHz1428));
    ch.start(sw::kPlayHz1428);
    CHECK(ch.target_hz() == sw::kPlayHz1428 && ch_ns::testing::host_last_set_hz() == sw::kPlayHz1428);
    ch.stop();
    ch.shutdown();
    ch_ns::testing::set_host_cpu_steps(nullptr, 0, false);
  }

  // ── the perf CSV: session tag in the name, clk_mhz column ──
  {
    const char* tmp = std::getenv("TMPDIR");
    const std::string dir = std::string(tmp && *tmp ? tmp : "/tmp");
    blt2::switch_host::perf::FrameLog log;
    log.enable(dir, "soft");
    blt2::switch_host::perf::FrameRec r;
    r.emu_us = 9000;
    r.match = 1;
    r.clk_mhz = 1224;
    log.push(r);
    const std::string path = log.flush("test", "t2d2_1224");
    CHECK(path.find("/sw2d_perf_soft_t2d2_1224_") != std::string::npos);
    std::ifstream in(path);
    std::string head, row;
    std::getline(in, head);
    std::getline(in, row);
    CHECK(head == "i,emu_us,ui_us,draw_us,swap_us,present_us,gpu_us,probe_us,loop_us,match,clk_mhz,gpu_mhz,aud_cb,aud_us,"
                  "aud_c0_us,aud_c1_us,aud_c2_us,und,tmr_pm,rd_cpu_mhz,rd_gpu_mhz");   // [3.5 SWFREEZE-2] audio columns; [3.5 CILA-SWPERF] session numbers
    CHECK(row == "0,9000,-1,-1,-1,-1,-1,-1,-1,1,1224,0,-1,-1,-1,-1,-1,-1,-1,0,0");   // [v3.1 GPU] gpu_mhz 0 = the system's GPU clock
    std::remove(path.c_str());
    log.push(r);
    const std::string p2 = log.flush("test");
    CHECK(p2.find("/sw2d_perf_soft_") != std::string::npos && p2.find("t2d") == std::string::npos);   // no tag
    std::remove(p2.c_str());
  }

  if (g_fail) {
    std::fprintf(stderr, "test_sw1200_policy: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_sw1200_policy: OK\n");
  return 0;
}
