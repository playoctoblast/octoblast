// app20/host/switch/tests/test_sw1200_gov2_replay.cpp -- v3.1 SW-1200 GOV-2 (docs/V31_SW1200.md §8): the offline
// regression harness of the clock governor (sw1200_policy.h ClockGovernor). It feeds the governor, frame by frame,
// from the console room run of 5 Nov 2026 (fixtures made by sw1200/tools/gov2_fixtures.py from the perf CSVs and
// app20.log: per host frame emu_us / present_us / swap_us, the first in-game row and the battery-save rows) and from
// synthetic series, exactly as main_switch.cpp does every frame: choose_play_hz (with the governor's floor) ->
// follow -> on_frame with own_cost_ms() and the save mark.
//
//   test_sw1200_gov2_replay FIXTURE_DIR [-v]
//
// Time: the CSV has no clock. A frame's present ends emu + present + 0.1 ms after it starts (loop_us - emu - present
// is ~0.1 ms on the console); the session paces at 59.8261 Hz with a catch-up of at most 2 frames (the audio queue;
// sensitivity: also run with no catch-up). Every frame of a room steps one DS frame. This model reproduces tonight's
// A-1 event with 2184810's governor: it fires at row ~764 at ~53.6 FPS (the console: row 765, 53.72 FPS) -- checked.
//
// Expectations (the task): A1 start, A1b, A2, B1, C1, C2 never step (with and without catch-up); a synthetic series
// with an own cost of 18-20 ms steps within ~6 s of its onset; the ladder climbs 1224 -> 1428 -> 1785 once per step; a
// docked or forced series never steps; with the save marks dropped, A1b steps (the save hold is load-bearing).
#include "sw1200_policy.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace sw = blt2::switch_host::sw1200;
using blt2::DisplayFilter;

int g_fail = 0;
bool g_verbose = false;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

constexpr double kPeriodS = 1.0 / 59.8261;   // the session's DS frame period
constexpr double kHostOverheadS = 0.0001;    // loop_us - emu_us - present_us on the console (p50 ~0.1 ms)

struct Row {
  int32_t emu_us = 0, present_us = 0, swap_us = 0;
  bool save = false;
};

struct Fixture {
  std::string name, note, expect;
  int match_from = 0;
  std::vector<Row> rows;
  int save_rows = 0;
};

bool load_fixture(const std::string& path, Fixture* fx) {
  std::ifstream in(path);
  if (!in) return false;
  std::string line, saves;
  bool data = false;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    if (!data) {
      std::istringstream ls(line);
      std::string key;
      ls >> key;
      std::string rest;
      std::getline(ls, rest);
      if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
      if (key == "run") fx->name = rest;
      else if (key == "note") fx->note = rest;
      else if (key == "match_from") fx->match_from = std::stoi(rest);
      else if (key == "saves") saves = rest;
      else if (key == "expect") fx->expect = rest;
      else if (key == "data") data = true;
      continue;
    }
    int e = 0, p = 0, s = 0;
    if (std::sscanf(line.c_str(), "%d %d %d", &e, &p, &s) != 3) return false;
    Row r;
    r.emu_us = e < 0 ? -1 : e * 100;
    r.present_us = p < 0 ? -1 : p * 100;
    r.swap_us = s < 0 ? -1 : s * 100;
    fx->rows.push_back(r);
  }
  if (saves != "-" && !saves.empty()) {
    std::istringstream ss(saves);
    std::string part;
    while (std::getline(ss, part, ',')) {
      int a = 0, b = 0;
      if (std::sscanf(part.c_str(), "%d-%d", &a, &b) != 2) b = a = std::stoi(part);
      for (int i = a; i <= b && i < int(fx->rows.size()); ++i) {
        fx->rows[size_t(i)].save = true;
        ++fx->save_rows;
      }
    }
  }
  return !fx->rows.empty() && data;
}

// the 2184810 governor (the one that fired tonight): present::FilterGuard with watch 3 s, grace 3 s, the frame's own
// cost = the whole loop (loop_us = emu + present + ~0.1 ms, swap waits included), save frames judged like any other
struct OldGovernor {
  blt2::present::FilterGuard guard{[] {
    blt2::present::GuardConfig c;
    c.watchdog_s = 3.0;
    c.grace_s = 3.0;
    return c;
  }()};
  bool watching = false;
};

struct Result {
  bool fired = false;
  int row = -1;                  // the first step's row
  double t_since_match = -1;     // ... seconds after the first in-game row
  double fps = 0, cost_ms = 0;   // ... the rate and the mean own cost the step saw
  int steps = 0;
  uint32_t final_hz = 0;
  long judged = 0, save_excluded = 0;
  double max_cost_ms = 0;        // the highest 2 s mean own cost while judged
  double min_fps = 1e9;          // the lowest rate while judged
};

enum class Rule { New, Old };

struct ReplayOpts {
  Rule rule = Rule::New;
  int catchup = 2;           // frames the pacer may catch up after a late frame
  bool drop_saves = false;   // mutation: the save marks are lost
  bool docked = false;
  sw::ClockKnob knob = sw::ClockKnob::Auto;
  DisplayFilter filter = DisplayFilter::Standard;
  int workers = 1;
};

Result replay(const Fixture& fx, const ReplayOpts& o) {
  Result res;
  sw::ClockGovernor gov;
  OldGovernor old;
  double t = 0, deadline = 0, t_match = -1;
  uint64_t frames = 0;
  for (size_t i = 0; i < fx.rows.size(); ++i) {
    const Row& r = fx.rows[i];
    const bool in_game = int(i) >= fx.match_from;
    if (in_game && t_match < 0) t_match = t;
    sw::ClockInputs ci;
    ci.knob = o.knob;
    ci.workers = o.workers;
    ci.filter = o.filter;
    ci.in_game = in_game;
    ci.docked = o.docked;
    ci.floor_hz = gov.floor_hz();
    const uint32_t hz = sw::choose_play_hz(ci);
    const double busy = (std::max(r.emu_us, 0) + std::max(r.present_us, 0)) / 1e6 + kHostOverheadS;
    const double tp = t + busy;
    ++frames;
    bool fired = false;
    if (o.rule == Rule::New) {
      gov.follow(o.knob, hz, t, sw::ladder_applies(ci));   // main_switch.cpp: the clock tick runs at the frame's start
      sw::GovernorFrame gf;
      gf.now_s = tp;
      gf.visible = true;
      gf.session_live = in_game;
      gf.session_frames = frames;
      gf.own_ms = sw::own_cost_ms(r.emu_us, r.present_us, r.swap_us);
      gf.save_write = r.save && !o.drop_saves;
      if (gf.save_write) ++res.save_excluded;
      fired = gov.on_frame(gf);
      if (gov.judging()) {
        ++res.judged;
        if (gov.own_cost_window_ms() > res.max_cost_ms) res.max_cost_ms = gov.own_cost_window_ms();
        if (gov.measured_fps() > 0 && gov.measured_fps() < res.min_fps) res.min_fps = gov.measured_fps();
      }
      if (fired) {
        ++res.steps;
        if (!res.fired) {
          res.fps = gov.fired_fps();
          res.cost_ms = gov.fired_cost_ms();
        }
      }
    } else {
      if (in_game && !old.watching && o.knob == sw::ClockKnob::Auto && !o.docked) {
        old.guard.watch(t);
        old.watching = true;
      }
      blt2::present::FrameSample s;
      s.now_s = tp;
      s.session_live = in_game;
      s.session_frames = frames;
      s.local_ms = (std::max(r.emu_us, 0) + std::max(r.present_us, 0)) / 1000.0 + kHostOverheadS * 1000.0;
      if (old.watching && old.guard.on_frame(s) == blt2::present::GuardEvent::WatchdogFired) {
        fired = true;
        ++res.steps;
        if (!res.fired) {
          res.fps = old.guard.measured_fps();
          res.cost_ms = old.guard.local_cost_ms();
        }
        old.watching = false;   // 2184810: 1785 for the rest of the session
      }
    }
    if (fired && !res.fired) {
      res.fired = true;
      res.row = int(i);
      res.t_since_match = tp - t_match;
    }
    deadline = std::max(deadline + kPeriodS, tp - o.catchup * kPeriodS);
    t = std::max(tp, deadline);
  }
  if (o.rule == Rule::New) {
    sw::ClockInputs ci;
    ci.knob = o.knob;
    ci.workers = o.workers;
    ci.filter = o.filter;
    ci.in_game = true;
    ci.docked = o.docked;
    ci.floor_hz = gov.floor_hz();
    res.final_hz = sw::choose_play_hz(ci);
  }
  return res;
}

void print(const char* label, const Fixture& fx, const Result& r) {
  if (r.fired) {
    std::printf("  %-22s %-34s STEP at row %d (%.2f s after the match start): %.2f FPS, own cost %.2f ms; %d step(s)\n",
                fx.name.c_str(), label, r.row, r.t_since_match, r.fps, r.cost_ms, r.steps);
  } else {
    std::printf("  %-22s %-34s no step; judged %ld frames, save frames held out %ld, max 2 s own cost %.2f ms, "
                "min rate %.2f FPS\n", fx.name.c_str(), label, r.judged, r.save_excluded, r.max_cost_ms,
                r.min_fps > 1e8 ? 0.0 : r.min_fps);
  }
}

// a synthetic series: `normal_s` of healthy play (own 12 ms), then `slow_s` with an own cost of 18-20 ms (a fixed
// pseudo-random sequence) at 1224 MHz; `cost_at_1428` (if > 0) replaces the slow cost once the clock is 1428
struct Synth {
  double normal_s = 20, slow_s = 30, cost_at_1428 = -1, cost_at_1785 = -1;
};

struct SynthResult {
  std::vector<double> step_t;   // seconds after the slow onset of each step
  std::vector<uint32_t> step_to;
  uint32_t final_hz = 0;
};

SynthResult run_synth(const Synth& sy, const ReplayOpts& o) {
  SynthResult out;
  sw::ClockGovernor gov;
  double t = 0, deadline = 0;
  uint64_t frames = 0;
  uint32_t lcg = 12345u;
  const double onset = sy.normal_s;
  uint32_t hz = 0;
  while (t < sy.normal_s + sy.slow_s) {
    sw::ClockInputs ci;
    ci.knob = o.knob;
    ci.workers = o.workers;
    ci.filter = o.filter;
    ci.in_game = true;
    ci.docked = o.docked;
    ci.floor_hz = gov.floor_hz();
    hz = sw::choose_play_hz(ci);
    gov.follow(o.knob, hz, t, sw::ladder_applies(ci));
    lcg = lcg * 1103515245u + 12345u;
    const double jitter = double((lcg >> 16) & 0x7FFF) / 32767.0;   // 0..1
    double own = 12.0 + jitter * 0.5;
    if (t >= onset) {
      own = 18.0 + 2.0 * jitter;
      if (hz == sw::kPlayHz1428 && sy.cost_at_1428 > 0) own = sy.cost_at_1428 + jitter * 0.5;
      if (hz == sw::kPlayHz1785 && sy.cost_at_1785 > 0) own = sy.cost_at_1785 + jitter * 0.5;
    }
    const int32_t present_us = 3000;
    const int32_t emu_us = int32_t(own * 1000.0) - present_us;
    const double tp = t + own / 1000.0 + kHostOverheadS;
    ++frames;
    sw::GovernorFrame gf;
    gf.now_s = tp;
    gf.session_live = true;
    gf.session_frames = frames;
    gf.own_ms = sw::own_cost_ms(emu_us, present_us, 600);
    if (gov.on_frame(gf)) {
      out.step_t.push_back(tp - onset);
      out.step_to.push_back(gov.floor_hz());
    }
    deadline = std::max(deadline + kPeriodS, tp - o.catchup * kPeriodS);
    t = std::max(tp, deadline);
  }
  sw::ClockInputs ci;
  ci.knob = o.knob;
  ci.workers = o.workers;
  ci.filter = o.filter;
  ci.in_game = true;
  ci.docked = o.docked;
  ci.floor_hz = gov.floor_hz();
  out.final_hz = sw::choose_play_hz(ci);
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: test_sw1200_gov2_replay FIXTURE_DIR [-v]\n");
    return 2;
  }
  const std::string dir = argv[1];
  g_verbose = argc > 2 && std::strcmp(argv[2], "-v") == 0;
  const char* names[] = {"A1_start", "A1b_room_1224", "A2_room_2w_1224", "B1_host_1224", "C1_solo_crt_1224",
                         "C2_solo_hqx_1224"};
  std::vector<Fixture> fxs;
  for (const char* n : names) {
    Fixture fx;
    const bool ok = load_fixture(dir + "/" + n + ".txt", &fx);
    CHECK(ok);
    if (!ok) {
      std::fprintf(stderr, "cannot read fixture %s/%s.txt\n", dir.c_str(), n);
      continue;
    }
    CHECK(fx.name == n);
    fxs.push_back(std::move(fx));
  }

  std::printf("tonight's console CSVs through the governor (time model: pacing 59.83 Hz, catch-up 2 frames)\n");
  for (const Fixture& fx : fxs) {
    ReplayOpts o;
    const Result r = replay(fx, o);
    print("new (GOV-2), catch-up 2", fx, r);
    CHECK(fx.expect == "nofire");
    CHECK(!r.fired);
    CHECK(r.final_hz == sw::kPlayHz1224);
    CHECK(r.max_cost_ms < 16.8);   // the judged own cost never reached the budget
    if (fx.save_rows > 0) CHECK(r.save_excluded == fx.save_rows);
    ReplayOpts o0;
    o0.catchup = 0;   // sensitivity: no catch-up (every late frame lowers the rate)
    const Result r0 = replay(fx, o0);
    if (g_verbose) print("new (GOV-2), catch-up 0", fx, r0);
    CHECK(!r0.fired);
    // the filter runs (C1 CRT, C2 HQx) as the policy would hold them: CRT watched at 1224; HQx held at 1428 with no ladder watch at
    // all (ruling 98, docs/V31_SW1200.md section 9), so no step and the clock stays 1428
    if (fx.name == "C2_solo_hqx_1224") {
      ReplayOpts oh;
      oh.filter = DisplayFilter::Hqx;
      oh.workers = 2;
      const Result rh = replay(fx, oh);
      if (g_verbose) print("new, HQx held at 1428 (ruling 98: no ladder)", fx, rh);
      CHECK(!rh.fired && rh.final_hz == sw::kPlayHz1428);
    }
  }

  std::printf("2184810's governor on the same frames (the rule that fired tonight)\n");
  for (const Fixture& fx : fxs) {
    ReplayOpts o;
    o.rule = Rule::Old;
    const Result r = replay(fx, o);
    print("old (2184810), catch-up 2", fx, r);
    if (fx.name == "A1_start") {
      // the model reproduces tonight's A-1: the console fired at row 765, 53.72 FPS
      CHECK(r.fired && r.row >= 750 && r.row <= 780);
      CHECK(r.fps > 52.0 && r.fps < 55.5);
    }
  }

  std::printf("mutations (each must change the verdict)\n");
  {
    for (const Fixture& fx : fxs) {
      if (fx.name != "A1b_room_1224") continue;
      ReplayOpts o;
      o.drop_saves = true;
      const Result r = replay(fx, o);
      print("new, save marks dropped", fx, r);
      CHECK(r.fired);   // without the save hold the match-start storm steps the clock: the hold is load-bearing
    }
  }

  std::printf("synthetic series\n");
  {
    ReplayOpts o;
    Synth everywhere;   // 18-20 ms own cost at every clock
    const SynthResult s = run_synth(everywhere, o);
    for (size_t k = 0; k < s.step_t.size(); ++k)
      std::printf("  slow everywhere (own 18-20 ms): step %zu at +%.2f s -> %u MHz\n", k + 1, s.step_t[k],
                  s.step_to[k] / 1000000u);
    CHECK(s.step_t.size() == 2);
    CHECK(!s.step_t.empty() && s.step_t[0] <= 6.0 && s.step_t[0] >= sw::kGovernorWatchS);
    CHECK(s.step_to.size() == 2 && s.step_to[0] == sw::kPlayHz1428 && s.step_to[1] == sw::kPlayHz1785);
    CHECK(s.step_t.size() == 2 && s.step_t[1] - s.step_t[0] >= sw::kGovernorGraceS + sw::kGovernorWatchS - 0.05);
    CHECK(s.final_hz == sw::kPlayHz1785);

    Synth only1224;   // over budget at 1224, 14 ms at 1428: exactly one step
    only1224.cost_at_1428 = 14.0;
    const SynthResult s1 = run_synth(only1224, o);
    std::printf("  slow at 1224 only: %zu step(s)%s%.2f s, final %u MHz\n", s1.step_t.size(),
                s1.step_t.empty() ? "" : ", the first at +", s1.step_t.empty() ? 0.0 : s1.step_t[0], s1.final_hz / 1000000u);
    CHECK(s1.step_t.size() == 1 && s1.final_hz == sw::kPlayHz1428 && s1.step_t[0] <= 6.0);

    ReplayOpts hq;
    for (DisplayFilter hf : {DisplayFilter::Hqx, DisplayFilter::Xbrz}) {
      hq.filter = hf;   // ruling 98: HQx / xBRZ hold 1428 fixed, no ladder, however slow
      const SynthResult sh = run_synth(everywhere, hq);
      std::printf("  %s (1428 fixed) slow: %zu step(s), final %u MHz\n", hf == DisplayFilter::Hqx ? "HQx" : "xBRZ",
                  sh.step_t.size(), sh.final_hz / 1000000u);
      CHECK(sh.step_t.empty() && sh.final_hz == sw::kPlayHz1428);
    }

    ReplayOpts dk;
    dk.docked = true;
    const SynthResult sd = run_synth(everywhere, dk);
    std::printf("  docked slow: %zu step(s), clock %u MHz\n", sd.step_t.size(), sd.final_hz / 1000000u);
    CHECK(sd.step_t.empty() && sd.final_hz == sw::kPlayHz1785);

    for (sw::ClockKnob k : {sw::ClockKnob::Force1224, sw::ClockKnob::Force1428, sw::ClockKnob::Force1785}) {
      ReplayOpts fo;
      fo.knob = k;
      const SynthResult sf = run_synth(everywhere, fo);
      std::printf("  %s slow: %zu step(s), clock %u MHz\n", sw::to_string(k), sf.step_t.size(), sf.final_hz / 1000000u);
      CHECK(sf.step_t.empty() && sf.final_hz == sw::knob_hz(k));
    }
    // the forced and docked runs of tonight's frames never step either
    for (const Fixture& fx : fxs) {
      ReplayOpts f1;
      f1.knob = sw::ClockKnob::Force1224;
      f1.drop_saves = true;
      CHECK(!replay(fx, f1).fired);
      ReplayOpts d1;
      d1.docked = true;
      d1.drop_saves = true;
      CHECK(!replay(fx, d1).fired);
    }
  }

  if (g_fail) {
    std::fprintf(stderr, "test_sw1200_gov2_replay: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_sw1200_gov2_replay: OK\n");
  return 0;
}
