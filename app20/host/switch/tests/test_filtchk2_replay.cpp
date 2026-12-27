// app20/host/switch/tests/test_filtchk2_replay.cpp -- v3.1 FILTCHK2 (docs/v31/w1_FILTCHK2.md): the honest filter check's
// load source and the 59.5 rules replayed over the console's own frames.
//
//   test_filtchk2_replay GOV2_FIXTURE_DIR FILTCHK2_FIXTURE_DIR [-v]
//
// Fixtures (frame timings only: emu / present / swap per host frame in 0.1 ms, the first in-game row, the clock, the save
// rows): fixtures/sw1200_gov2 (5 Nov 2026: Standart rooms at 1224 MHz with one or two 2D workers, the Switch as a client and
// as the LAN host, single player CRT / HQx with two workers) and fixtures/filtchk2 (6 Nov 2026, sw1200/tools/
// filtchk2_fixtures.py: the CRT room at 1224 and two HQx rooms at 1428, the Switch a client, one worker).
//
// 1. PlayLoad over every fixture: the typical 1x play step (the mean after the frames over twice the median are left out),
//    against the model (kRefEmuMs, 10.4 ms at 1224 MHz) and the old rule (the last 1024 frames' p90).
// 2. The check's decision (display_mode.h FilterState + filter_check.h plan_check over a 60 Hz display) with the load each
//    fixture leaves and the rest of the check's frame measured on the console on 8 Nov (CRT 4.6-4.9 ms) or taken from the
//    same filter in play (HQx: the room's own present p50).
// 3. HQx at 1428 in a room under the rules of play: the 3 s fallback ladder as it ran on 6 Nov (b5cd2d6: the ladder still
//    watched HQx; the model must step near the console's row) and the 10 s watchdog (does it ever turn HQx off?).
// 4. The governor over a replay that does not play at 1x (the 31a replay: "40.15 FPS, own frame cost 24.17 ms" -> 1428 ->
//    1785): flagged = never judged; the same frames unflagged step (the flag is load-bearing).
//
// Time model (as test_sw1200_gov2_replay.cpp): a frame's present ends emu + present + 0.1 ms after it starts; the session
// paces at 59.8261 Hz with a catch-up of at most 2 frames.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "display_mode.h"
#include "filter_check.h"
#include "sw1200_policy.h"

namespace {

namespace sw = blt2::switch_host::sw1200;
namespace fc = blt2::switch_host::fcheck;
namespace display = blt2::switch_host::display;
using blt2::DisplayFilter;
using Kind = blt2::app::DisplayFilterReport::Kind;

int g_fail = 0;
bool g_verbose = false;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

constexpr double kPeriodS = 1.0 / 59.8261;
constexpr double kHostOverheadS = 0.0001;

struct Row {
  int32_t emu_us = 0, present_us = 0, swap_us = 0;
  bool save = false;
};

struct Fixture {
  std::string name, note;
  uint32_t clk_mhz = 0;
  int match_from = 0;
  std::vector<Row> rows;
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
      std::string key, rest;
      ls >> key;
      std::getline(ls, rest);
      if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
      if (key == "run") fx->name = rest;
      else if (key == "note") fx->note = rest;
      else if (key == "clk_mhz") fx->clk_mhz = uint32_t(std::stoul(rest));
      else if (key == "match_from") fx->match_from = std::stoi(rest);
      else if (key == "saves") saves = rest;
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
      for (int i = a; i <= b && i < int(fx->rows.size()); ++i) fx->rows[size_t(i)].save = true;
    }
  }
  return !fx->rows.empty() && data && fx->clk_mhz > 0;
}

double pct(std::vector<double> v, double p) {
  if (v.empty()) return -1;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, size_t(double(v.size()) * p))];
}

// ── 1. the load source ──
struct LoadResult {
  double typical_ms = -1;   // at 1224 MHz
  double median_ms = -1;
  long frames = 0, dropped = 0;
  double old_p90_ms = -1;   // FILTCHK: the p90 of the last 1024 in-game steps, as measured (no clock normalisation)
  double present_p50_ms = -1, present_mean_ms = -1;
  double own_mean_ms = -1;
};

LoadResult load_of(const Fixture& fx) {
  fc::PlayLoad pl;
  std::vector<double> last, pres, own;
  for (size_t i = size_t(fx.match_from); i < fx.rows.size(); ++i) {
    const Row& r = fx.rows[i];
    pl.add(r.emu_us / 1000.0, fx.clk_mhz * 1000000u);
    last.push_back(r.emu_us / 1000.0);
    if (last.size() > 1024) last.erase(last.begin());
    pres.push_back(r.present_us / 1000.0);
    own.push_back(sw::own_cost_ms(r.emu_us, r.present_us, r.swap_us));
  }
  LoadResult out;
  pl.end_session();
  out.typical_ms = pl.last_mean_ms();
  out.median_ms = pl.last_median_ms();
  out.frames = pl.last_frames();
  out.dropped = pl.last_dropped();
  out.old_p90_ms = pct(last, 0.9);
  out.present_p50_ms = pct(pres, 0.5);
  double s = 0;
  for (double v : pres) s += v;
  out.present_mean_ms = pres.empty() ? -1 : s / double(pres.size());
  s = 0;
  for (double v : own) s += v;
  out.own_mean_ms = own.empty() ? -1 : s / double(own.size());
  return out;
}

// ── 2. the check over a 60 Hz display (the host's FilterState and plan) ──
struct Win final : display::WindowOps {
  void close_renderer() override {}
  void close_gl() override {}
  void reset_gl_attributes() override {}
  bool open_renderer(std::string*) override { return true; }
  bool open_gl(std::string*) override { return true; }
};

struct App final : display::AppPort {
  DisplayFilter saved = DisplayFilter::Standard;
  double now = 100;
  double play_ref = -1;
  long play_frames = 0;
  std::vector<Kind> kinds;
  std::vector<std::string> lines;
  DisplayFilter saved_filter() const override { return saved; }
  void set_docked(bool) override {}
  void report(Kind k, DisplayFilter f, double, const std::string&) override {
    kinds.push_back(k);
    if (k == Kind::CheckPassed) saved = f;
  }
  bool session_running() const override { return false; }
  double now_s() const override { return now; }
  void log(const std::string& l) override { lines.push_back(l); }
  void fatal(const std::string&) override { std::exit(2); }
  fc::CheckPlan plan_check(DisplayFilter f) override {
    fc::PlanInput pi;
    pi.play_ms_ref = play_ref;
    pi.play_frames = play_frames;
    pi.check_hz = sw::check_hz(sw::ClockKnob::Auto, f, false, sw::kSoloWorkers);
    return fc::plan_check(pi);
  }
};

struct CheckOut {
  Kind kind = Kind::CheckFailed;
  double fps = 0, load_ms = 0;
  std::string start_line;
};

CheckOut run_check(double play_ref, long frames, DisplayFilter f, double rest_ms) {
  App app;
  app.play_ref = play_ref;
  app.play_frames = frames;
  Win win;
  display::FilterState st(win, app, uint8_t(0xF));
  st.start(false);
  st.apply(f, true, "player");
  CheckOut out;
  out.load_ms = st.plan().load_ms;
  for (int i = 0; i < 600 && st.checking(); ++i) {
    const double cost_ms = st.plan().load_ms + rest_ms;
    app.now += std::max(1.0 / 60.0, cost_ms / 1000.0);
    display::Frame fr;
    fr.now_s = app.now;
    fr.local_ms = cost_ms;
    fr.own_ms = cost_ms;
    st.after_present(fr);
  }
  out.fps = st.guard().measured_fps();
  if (!app.kinds.empty()) out.kind = app.kinds.back();
  for (const std::string& l : app.lines) if (l.rfind("check ", 0) == 0) out.start_line = l;
  return out;
}

// ── 3. HQx in a room under the rules of play ──
struct PlayResult {
  bool ladder_fired = false;
  int ladder_row = -1;
  double ladder_fps = 0, ladder_cost = 0;
  bool watchdog_fired = false;
  int watchdog_row = -1;
  double min_rate = 1e9, max_cost = 0;   // the watchdog's view while judged
  long judged = 0;
};

// `ladder_hz` > 0: the governor as it ran on 6 Nov (b5cd2d6), watching HQx at that clock; the filter watchdog as it runs
// (present/filter_guard.h through display_mode.h, local_ms = the loop to the end of the swap ~ emu + present + 0.1 ms)
PlayResult play_room(const Fixture& fx, uint32_t ladder_hz, int catchup) {
  PlayResult res;
  sw::ClockGovernor gov;
  App app;
  app.saved = DisplayFilter::Hqx;
  Win win;
  display::FilterState st(win, app, uint8_t(0xF));
  double t = 0, deadline = 0;
  uint64_t frames = 0;
  bool started = false;
  for (size_t i = 0; i < fx.rows.size(); ++i) {
    const Row& r = fx.rows[i];
    const bool in_game = int(i) >= fx.match_from;
    if (in_game && !started) {   // the saved filter comes on at the match (the watchdog's grace from here)
      app.now = t;
      st.start(false);
      started = true;
    }
    const double busy = (std::max(r.emu_us, 0) + std::max(r.present_us, 0)) / 1e6 + kHostOverheadS;
    const double tp = t + busy;
    ++frames;
    if (ladder_hz > 0 && !res.ladder_fired) {
      gov.follow(sw::ClockKnob::Auto, ladder_hz, t, in_game);
      sw::GovernorFrame gf;
      gf.now_s = tp;
      gf.session_live = in_game;
      gf.session_frames = frames;
      gf.own_ms = sw::own_cost_ms(r.emu_us, r.present_us, r.swap_us);
      gf.save_write = r.save;
      if (gov.on_frame(gf)) {
        res.ladder_fired = true;
        res.ladder_row = int(i);
        res.ladder_fps = gov.fired_fps();
        res.ladder_cost = gov.fired_cost_ms();
      }
    }
    if (started && !res.watchdog_fired) {
      app.now = tp;
      display::Frame fr;
      fr.now_s = tp;
      fr.session_live = in_game;
      fr.session_frames = frames;
      fr.local_ms = busy * 1000.0;
      fr.own_ms = sw::own_cost_ms(r.emu_us, r.present_us, r.swap_us);
      st.after_present(fr);
      if (!app.kinds.empty() && app.kinds.back() == Kind::WatchdogOff) {
        res.watchdog_fired = true;
        res.watchdog_row = int(i);
      }
      const blt2::present::FilterGuard& g = st.guard();
      if (g.watching() && g.local_cost_ms() > 0) {
        ++res.judged;
        if (g.measured_fps() > 0) res.min_rate = std::min(res.min_rate, g.measured_fps());
        res.max_cost = std::max(res.max_cost, g.local_cost_ms());
      }
    }
    deadline = std::max(deadline + kPeriodS, tp - catchup * kPeriodS);
    t = std::max(tp, deadline);
  }
  return res;
}

// ── 4. the governor over a replay that does not play at 1x ──
// CRT at 1224 MHz with two workers (a replay is outside rooms): 30 s at 4x (presents every 24.9 ms: the 31a "40.15 FPS,
// own frame cost 24.17 ms"), then `tail_s` at 1x with `tail_own_ms`
struct ReplayRun {
  int steps = 0;
  uint32_t final_hz = 0;
  double first_step_s = -1;
  long not_1x = 0;
};

ReplayRun replay_run(bool flag, double tail_s, double tail_own_ms) {
  ReplayRun out;
  sw::ClockGovernor gov;
  double t = 0;
  uint64_t frames = 0;
  while (t < 30.0 + tail_s) {
    const bool fast = t < 30.0;
    sw::ClockInputs ci;
    ci.workers = sw::kSoloWorkers;
    ci.filter = DisplayFilter::Crt;
    ci.in_game = true;
    ci.floor_hz = gov.floor_hz();
    const uint32_t hz = sw::choose_play_hz(ci);
    gov.follow(sw::ClockKnob::Auto, hz, t, sw::ladder_applies(ci));
    const double own = fast ? 24.17 : tail_own_ms;
    t += std::max(own / 1000.0, kPeriodS);
    sw::GovernorFrame gf;
    gf.now_s = t;
    gf.session_live = true;
    gf.session_frames = ++frames;
    gf.own_ms = own;
    gf.replay_not_1x = flag && fast;
    if (gov.on_frame(gf)) {
      ++out.steps;
      if (out.first_step_s < 0) out.first_step_s = t;
    }
  }
  sw::ClockInputs ci;
  ci.workers = sw::kSoloWorkers;
  ci.filter = DisplayFilter::Crt;
  ci.in_game = true;
  ci.floor_hz = gov.floor_hz();
  out.final_hz = sw::choose_play_hz(ci);
  out.not_1x = gov.replay_not_1x_frames();
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: test_filtchk2_replay GOV2_FIXTURE_DIR FILTCHK2_FIXTURE_DIR [-v]\n");
    return 2;
  }
  const std::string gov2 = argv[1], f2 = argv[2];
  g_verbose = argc > 3 && std::strcmp(argv[3], "-v") == 0;
  struct Want {
    const char* dir_kind;
    const char* name;
    bool room;
  };
  const Want wants[] = {{"g", "A1b_room_1224", true},  {"g", "A2_room_2w_1224", true},     {"g", "B1_host_1224", true},
                        {"f", "R2_crt_room_1224", true}, {"g", "C1_solo_crt_1224", false}, {"g", "C2_solo_hqx_1224", false},
                        {"f", "R2_hqx_room_1428a", true}, {"f", "R2_hqx_room_1428b", true}};
  std::vector<Fixture> fxs;
  std::vector<bool> rooms;
  for (const Want& w : wants) {
    Fixture fx;
    const std::string path = std::string(w.dir_kind[0] == 'g' ? gov2 : f2) + "/" + w.name + ".txt";
    const bool ok = load_fixture(path, &fx);
    CHECK(ok);
    if (!ok) {
      std::fprintf(stderr, "cannot read fixture %s\n", path.c_str());
      continue;
    }
    CHECK(fx.name == w.name);
    fxs.push_back(std::move(fx));
    rooms.push_back(w.room);
  }

  // ── 1 ──
  std::printf("1. the load source: typical 1x play step per fixture (at 1224 MHz), model %.2f ms; FILTCHK's p90 of the "
              "last 1024 steps for comparison (as measured, at the fixture's clock)\n", fc::kRefEmuMs);
  std::vector<LoadResult> loads;
  double room_min = 1e9, solo_max = 0;
  for (size_t k = 0; k < fxs.size(); ++k) {
    const LoadResult lr = load_of(fxs[k]);
    loads.push_back(lr);
    std::printf("  %-20s %4u MHz %s: %6ld frames, typical %5.2f ms (median %5.2f, %ld left out), old rule's p90 %5.2f ms "
                "(as measured); present p50 %.2f mean %.2f; own cost mean %.2f\n", fxs[k].name.c_str(), fxs[k].clk_mhz,
                rooms[k] ? "room" : "solo", lr.frames, lr.typical_ms, lr.median_ms, lr.dropped, lr.old_p90_ms,
                lr.present_p50_ms, lr.present_mean_ms, lr.own_mean_ms);
    CHECK(lr.frames >= fc::PlayLoad::kMinPlayFrames);
    CHECK(lr.typical_ms > 0 && lr.typical_ms <= fc::kRefEmuMs + 0.05);   // the model covers every room and solo run seen
    if (rooms[k] && fxs[k].clk_mhz == 1224) room_min = std::min(room_min, lr.typical_ms);
    if (!rooms[k]) solo_max = std::max(solo_max, lr.typical_ms);
  }
  CHECK(solo_max < room_min);   // single player with two workers is lighter than any room

  // ── 2 ──
  std::printf("2. the check after each fixture (FilterState over a 60 Hz display)\n");
  // CRT at 1224 MHz: the rest of the check's frame on the console (8 Nov, 31a): 4.6-4.9 ms; the larger one here
  for (size_t k = 0; k < fxs.size(); ++k) {
    const CheckOut c = run_check(loads[k].typical_ms, loads[k].frames - loads[k].dropped, DisplayFilter::Crt, 4.9);
    std::printf("  CRT  at 1224 after %-20s load %5.2f ms + 4.90 -> %s %.2f FPS\n", fxs[k].name.c_str(), c.load_ms,
                c.kind == Kind::CheckPassed ? "PASS" : "REFUSED", c.fps);
    CHECK(c.kind == Kind::CheckPassed);   // CRT handheld passes with every load seen in real rooms (and solo)
    if (g_verbose) std::printf("    %s\n", c.start_line.c_str());
  }
  {
    const CheckOut c = run_check(-1, 0, DisplayFilter::Crt, 4.9);
    std::printf("  CRT  at 1224 on the model          load %5.2f ms + 4.90 -> %s %.2f FPS\n", c.load_ms,
                c.kind == Kind::CheckPassed ? "PASS" : "REFUSED", c.fps);
    CHECK(c.kind == Kind::CheckPassed);
  }
  // HQx at 1428 MHz: the rest of the frame as in a room at 1428 (the HQx rooms' own present p50)
  double hqx_rest = 0;
  int hqx_n = 0;
  for (size_t k = 0; k < fxs.size(); ++k) {
    if (fxs[k].clk_mhz == 1428) {
      hqx_rest += loads[k].present_p50_ms;
      ++hqx_n;
    }
  }
  CHECK(hqx_n == 2);
  hqx_rest /= std::max(1, hqx_n);
  for (size_t k = 0; k < fxs.size(); ++k) {
    const CheckOut c = run_check(loads[k].typical_ms, loads[k].frames - loads[k].dropped, DisplayFilter::Hqx, hqx_rest);
    std::printf("  HQx  at 1428 after %-20s load %5.2f ms + %.2f -> %s %.2f FPS\n", fxs[k].name.c_str(), c.load_ms, hqx_rest,
                c.kind == Kind::CheckPassed ? "PASS" : "REFUSED", c.fps);
    // the decision follows the frame: the load at 1428 + HQx's present in play against the 59.5 budget (16.81 ms)
    const bool fits = c.load_ms + hqx_rest <= 1000.0 / 59.5 + 1e-6;
    CHECK((c.kind == Kind::CheckPassed) == fits);
    if (!rooms[k]) CHECK(c.kind == Kind::CheckPassed);              // after single player (two workers) HQx passes
    if (fxs[k].clk_mhz == 1428) CHECK(c.kind == Kind::CheckPassed);  // after its own rooms at 1428 too (their own load)
    if (rooms[k] && fxs[k].clk_mhz == 1224) CHECK(c.kind == Kind::CheckFailed);   // a 1224 room's load scaled to 1428: no
  }
  {
    const CheckOut c = run_check(-1, 0, DisplayFilter::Hqx, hqx_rest);
    std::printf("  HQx  at 1428 on the model          load %5.2f ms + %.2f -> %s %.2f FPS\n", c.load_ms, hqx_rest,
                c.kind == Kind::CheckPassed ? "PASS" : "REFUSED", c.fps);
    CHECK(c.kind == Kind::CheckFailed);
  }

  // ── 3 ──
  std::printf("3. HQx at 1428 in its own rooms under the rules of play (time model: pacing 59.83 Hz, catch-up 0 and 2 frames)\n");
  for (size_t k = 0; k < fxs.size(); ++k) {
    if (fxs[k].clk_mhz != 1428) continue;
    const Fixture& fx = fxs[k];
    // HQx's frames are locked to the display (the loop p50 is 16.5 ms at 1428 and at 1785): the model without catch-up
    // is the one that matches the console's ladder (s1: no step in 36 s; s2: the step at its last 1428 row)
    for (int cu : {0, 2}) {
      const PlayResult pr = play_room(fx, sw::kPlayHz1428, cu);
      if (pr.ladder_fired) {
        std::printf("  %-20s catch-up %d: 6 Nov ladder (3 s rule) STEPS at row %d of %zu (%.2f FPS, own %.2f ms); ",
                    fx.name.c_str(), cu, pr.ladder_row, fx.rows.size(), pr.ladder_fps, pr.ladder_cost);
      } else {
        std::printf("  %-20s catch-up %d: 6 Nov ladder (3 s rule) no step in %zu rows; ", fx.name.c_str(), cu, fx.rows.size());
      }
      std::printf("watchdog (10 s rule) %s (min 2 s rate %.2f FPS, max 2 s cost %.2f ms: the match-start save storm)\n",
                  pr.watchdog_fired ? "FIRES" : "never fires", pr.min_rate > 1e8 ? 0.0 : pr.min_rate, pr.max_cost);
      CHECK(!pr.watchdog_fired);   // the watchdog keeps HQx on in both rooms (the console: it never fired)
      if (fx.name == "R2_hqx_room_1428a") CHECK(!pr.ladder_fired);
      if (fx.name == "R2_hqx_room_1428b" && cu == 0) {
        CHECK(pr.ladder_fired);
        CHECK(pr.ladder_row > int(fx.rows.size()) - 900);   // within 15 s of the console's step (the fixture's last row)
      }
    }
  }

  // ── 4 ──
  std::printf("4. the governor over a replay that does not play at 1x (CRT, 1224 MHz, two workers)\n");
  {
    const ReplayRun m = replay_run(false, 20.0, 12.0);
    std::printf("  unflagged (the 31a behaviour): %d step(s), first at %.2f s, final %u MHz\n", m.steps, m.first_step_s,
                m.final_hz / 1000000u);
    CHECK(m.steps == 2 && m.final_hz == sw::kPlayHz1785);   // 1224 -> 1428 -> 1785, as the console did
    const ReplayRun r = replay_run(true, 20.0, 12.0);
    std::printf("  flagged (FILTCHK2): %d step(s), final %u MHz, %ld replay frames not judged\n", r.steps, r.final_hz / 1000000u,
                r.not_1x);
    CHECK(r.steps == 0 && r.final_hz == sw::kPlayHz1224 && r.not_1x > 1000);
    const ReplayRun s = replay_run(true, 30.0, 19.0);   // a device that cannot hold 1x CRT at 1224 after the 4x part
    std::printf("  flagged, then slow 1x (own 19 ms): %d step(s), the first %.2f s after 1x began, final %u MHz\n", s.steps,
                s.first_step_s - 30.0, s.final_hz / 1000000u);
    CHECK(s.steps >= 1 && s.first_step_s - 30.0 >= sw::kGovernorReplayHoldS + 2.0 + sw::kGovernorWatchS - 0.1);
  }

  if (g_fail) {
    std::fprintf(stderr, "test_filtchk2_replay: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_filtchk2_replay: OK\n");
  return 0;
}
