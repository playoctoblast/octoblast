// app20/host/switch/tests/test_filter_check.cpp -- [v3.1 FILTCHK] the honest display-filter check (filter_check.*, and its
// use in display_mode.* FilterState). Synthetic data only: no game picture is read, stored or compared here.
//
// 6 Nov 2026 (live 3.0, first console, docked, xBRZ): the 3 s menu check passed at 60.01 FPS, then the 10 s watchdog turned
// xBRZ off on the DS's own menu and room screens (25 and 21 FPS, present 20-38 ms); in the party session the same check
// passed and the watchdog fired at 47.82 FPS. Sections 7-8 replay that decision with a frame-time model: the 3.0 check
// (benign picture, no emulation share) passes a filter whose present costs 9 ms; the loaded check refuses it up front, and
// still passes the filters that do hold.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "display_mode.h"
#include "filter_check.h"
#include "sw1200_policy.h"

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace {

using blt2::DisplayFilter;
namespace fc = blt2::switch_host::fcheck;
namespace display = blt2::switch_host::display;
namespace sw = blt2::switch_host::sw1200;

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

// ── 1. the emulation's share of a frame ──
void reference_emulation_cost() {
  // [FILTCHK2] the model is the typical room step at 1224 MHz (10.4 ms), no longer the rooms' p90 (12.7 ms)
  CHECK(near(fc::kRefEmuMs, 10.4), "the model: 10.4 ms");
  CHECK(near(fc::reference_emu_ms(1224000000u), 10.4, 1e-9), "the reference: 10.4 ms at 1224 MHz");
  CHECK(near(fc::reference_emu_ms(1428000000u), 10.4 * 1224.0 / 1428.0, 1e-9), "scaled inversely at 1428 MHz (HQx / xBRZ)");
  CHECK(near(fc::reference_emu_ms(1785000000u), 10.4 * 1224.0 / 1785.0, 1e-9), "and at 1785 MHz (docked)");
  CHECK(fc::reference_emu_ms(1428000000u) < fc::reference_emu_ms(1224000000u), "a faster clock = a smaller share");
  CHECK(near(fc::reference_emu_ms(0), 10.4), "unknown clock: the reference");
  CHECK(near(fc::reference_emu_ms(100000000u), fc::kLoadMaxMs), "clamped above");
  CHECK(near(fc::reference_emu_ms(4000000000u), fc::kLoadMinMs), "and below");
  std::printf("PASS reference_emulation_cost\n");
}

// ── 2. the plan: which picture, how much load ──
void plan_matrix() {
  fc::PlanInput in;
  in.check_hz = sw::kPlayHz1428;
  // nothing known: the synthetic busy picture and the reference load
  fc::CheckPlan p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::SyntheticBusy, "no session, nothing kept: the synthetic busy picture");
  CHECK(near(p.load_ms, fc::reference_emu_ms(sw::kPlayHz1428)), "with the reference load at the check clock");
  CHECK(!p.load_from_play && p.load_why.find("model: 10.40 ms at 1224 MHz, x 1224/1428 = 8.91 ms") == 0, "the log says model");
  CHECK(p.burn == fc::BurnKind::Chase, "the default burn is the chase");
  // an earlier session's frame
  in.captured_ok = true;
  p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::LastSession && p.load_ms > 0, "an earlier session's busy frame is used, the load stays");
  // [FILTCHK2] the run's 1x play step (at 1224 MHz) normalised to the check clock wins when it is under the model
  in.play_ms_ref = 9.5;
  in.play_frames = 8000;
  p = fc::plan_check(in);
  CHECK(near(p.load_ms, 9.5 * 1224.0 / 1428.0, 1e-9), "the play step x 1224/1428 (HQx / xBRZ check clock)");
  CHECK(p.load_from_play, "from play");
  CHECK(p.load_why.find("1x play of this run: 9.50 ms at 1224 MHz over 8000 frames, x 1224/1428 = 8.14 ms, under the model "
                        "8.91 ms") == 0, "the log shows the source and the normalisation");
  in.check_hz = sw::kPlayHz1224;
  CHECK(near(fc::plan_check(in).load_ms, 9.5), "at the CRT check clock: as measured");
  in.check_hz = sw::kPlayHz1785;
  CHECK(near(fc::plan_check(in).load_ms, 9.5 * 1224.0 / 1785.0, 1e-9), "docked (1785): x 1224/1785");
  // a heavy session is capped at the model (one bad session cannot poison every later check)
  in.check_hz = sw::kPlayHz1224;
  in.play_ms_ref = 26.3;
  p = fc::plan_check(in);
  CHECK(near(p.load_ms, 10.4) && !p.load_from_play, "capped at the model (10.4 ms at 1224 MHz)");
  CHECK(p.load_why.find("capped at the model 10.40 ms") != std::string::npos, "and says so");
  in.play_ms_ref = 0.5;
  CHECK(near(fc::plan_check(in).load_ms, fc::kLoadMinMs), "clamped below");
  in.play_ms_ref = -1;
  // a session that does not step: its frame, plus the load
  in = fc::PlanInput();
  in.check_hz = sw::kPlayHz1224;
  in.session_exists = true;
  in.captured_ok = true;
  p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::SessionFrame && near(p.load_ms, 10.4), "a paused session: its frame (not the kept one), the load");
  // a stepping session: real emulation, nothing added
  in.session_stepping = true;
  p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::SessionFrame && p.load_ms == 0, "stepping behind another screen: its frame, no load");
  in.frame_shown = true;
  p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::SessionLive && p.load_ms == 0, "the match screen: real frames and real emulation");
  // the way back
  in = fc::PlanInput();
  in.load_enabled = false;
  in.check_hz = sw::kPlayHz1428;
  p = fc::plan_check(in);
  CHECK(p.source == fc::FrameSource::Benign && p.load_ms == 0, "fchkoff: the 3.0 check");
  in.session_exists = in.session_stepping = in.frame_shown = true;
  CHECK(fc::plan_check(in).source == fc::FrameSource::SessionLive, "fchkoff does not touch a live match's check");
  std::printf("PASS plan_matrix\n");
}

void token() {
  CHECK(fc::check_load_off_token("sdmc:/switch/octoblast_test/octoblast_test_fchkoff_perf.nro"), "the token as a word");
  CHECK(!fc::check_load_off_token("sdmc:/switch/octoblast_test/octoblast_test_perf.nro"), "absent");
  CHECK(!fc::check_load_off_token("sdmc:/switch/octoblast_test/octoblast_test_fchkoffx.nro"), "a longer word is not the token");
  // [FILTCHK2] fchkmem: FILTCHK's traffic burn (A/B)
  CHECK(fc::burn_traffic_token("sdmc:/switch/octoblast_test/octoblast_test_fc2_fchkmem.nro"), "fchkmem as a word");
  CHECK(!fc::burn_traffic_token("sdmc:/switch/octoblast_test/octoblast_test_fc2.nro"), "absent");
  CHECK(!fc::burn_traffic_token("sdmc:/switch/octoblast_test/octoblast_test_fc2_fchkoff.nro"), "fchkoff is not fchkmem");
  fc::PlanInput in;
  in.burn = fc::BurnKind::Traffic;
  CHECK(fc::plan_check(in).burn == fc::BurnKind::Traffic && fc::describe(fc::plan_check(in)).find("burn traffic (fchkmem)") !=
        std::string::npos, "the plan carries the burn and the log names it");
  std::printf("PASS token\n");
}

// ── 3. the pictures ──
uint64_t fnv(const std::vector<uint32_t>& v) {
  uint64_t h = 1469598103934665603ull;
  for (uint32_t w : v) {
    h ^= w;
    h *= 1099511628211ull;
  }
  return h;
}

void pictures() {
  std::vector<uint32_t> a(fc::kBothPixels), b(fc::kBothPixels), flat(fc::kBothPixels, 0xFF202020u), benign(fc::kBothPixels);
  fc::fill_busy_frame(a.data());
  fc::fill_busy_frame(b.data());
  CHECK(a == b, "the busy picture is deterministic");
  CHECK(fnv(a) != 0, "(hash is used below)");
  const double busy = fc::edge_density(a.data(), a.data() + fc::kDsPixels);
  fc::fill_benign_frame(benign.data());
  const double ben = fc::edge_density(benign.data(), benign.data() + fc::kDsPixels);
  std::printf("  edge density: busy %.3f benign %.3f flat %.3f\n", busy, ben,
              fc::edge_density(flat.data(), flat.data() + fc::kDsPixels));
  CHECK(busy > 0.35 && busy < 0.95, "busy: many edges but not white noise");
  CHECK(busy > ben, "busier than the 3.0 pattern");
  CHECK(fc::edge_density(flat.data(), flat.data() + fc::kDsPixels) == 0, "a flat picture has none");
  CHECK(fc::frame_is_busy_enough(a.data(), a.data() + fc::kDsPixels), "the busy picture passes the captured-frame rule");
  CHECK(!fc::frame_is_busy_enough(flat.data(), flat.data() + fc::kDsPixels), "a flat or black last frame is not kept");
  CHECK(fc::edge_density(nullptr, a.data()) == 0, "null is zero");
  std::set<uint32_t> colours(a.begin(), a.end());
  CHECK(colours.size() >= 40, "many distinct colours");
  bool opaque = true;
  for (uint32_t w : a) opaque = opaque && (w >> 24) == 0xFF;
  CHECK(opaque, "all opaque");
  // the two screens differ (the presenter reads both)
  CHECK(!std::equal(a.begin(), a.begin() + long(fc::kDsPixels), a.begin() + long(fc::kDsPixels)), "top and bottom differ");
  std::printf("PASS pictures\n");
}

// ── 4. the load burner ──
double g_t = 0;
int g_calls = 0;
double fake_now() {
  ++g_calls;
  g_t += 0.0005;   // every look at the clock costs 0.5 ms
  return g_t;
}

void burner() {
  for (fc::BurnKind k : {fc::BurnKind::Chase, fc::BurnKind::Traffic}) {
    fc::LoadBurner lb(k, 1 << 16);
    CHECK(lb.kind() == k, "the kind asked for");
    g_t = 0;
    g_calls = 0;
    lb.burn(0, &fake_now);
    CHECK(g_calls == 0, "0 ms: nothing, the clock is not even read");
    const uint64_t s0 = lb.sink();
    lb.burn(10, &fake_now);
    CHECK(g_calls >= 20 && g_calls <= 22, "10 ms of 0.5 ms looks: it stops right after the deadline");
    CHECK(lb.sink() != s0 && lb.steps() >= 256 * 19, "the work was done (256 memory steps per look)");
    CHECK(g_t >= 0.0105 && g_t < 0.0125, "and not much past it");
  }
  // [FILTCHK2] the chase is one cycle through every word (a dependent walk that never settles in a short loop)
  CHECK(fc::LoadBurner(fc::BurnKind::Chase, 1 << 16).chase_is_one_cycle(), "16 K words: one cycle");
  CHECK(fc::LoadBurner(fc::BurnKind::Chase, 3 << 12).chase_is_one_cycle(), "3 K words: one cycle");
  CHECK(fc::LoadBurner(fc::BurnKind::Chase).chase_is_one_cycle(), "the default 4 MB: one cycle (1 M words)");
  CHECK(!fc::LoadBurner(fc::BurnKind::Traffic, 1 << 16).chase_is_one_cycle(), "the traffic burn has no cycle");
  std::printf("PASS burner\n");
}

// ── 5. numbers and the verdict line ──
void cost_and_line() {
  fc::CostStats cs;
  cs.set_budget(16.8);
  cs.add(10);
  cs.add(20);
  cs.add(-1);   // unknown: ignored
  CHECK(cs.frames() == 2 && near(cs.mean_ms(), 15) && near(cs.max_ms(), 20) && cs.over() == 1, "mean, max, over");
  fc::PlanInput in;
  in.check_hz = sw::kPlayHz1428;
  const std::string l = fc::verdict_line("xbrz", "REFUSED", 47.82, 59.5, fc::plan_check(in), cs, 16.81);
  CHECK(l.find("check verdict xbrz REFUSED 47.82 FPS") == 0, "verdict first");
  CHECK(l.find("frame source synthetic-busy") != std::string::npos, "the frame source");
  CHECK(l.find("emulation load 8.9 ms") != std::string::npos, "the load");
  CHECK(l.find("own cost mean 15.0 max 20.0 ms over 2 frames") != std::string::npos, "the cost");
  CHECK(l.find("of which load 8.9 + the rest 6.1 ms") != std::string::npos, "[FILTCHK2] and its split");
  const std::string l2 = fc::verdict_line("crt", "PASS", 60.01, 59.5, fc::plan_check(in), fc::CostStats(), 16.81);
  CHECK(l2.find("own cost unknown") != std::string::npos, "no cost known");
  std::printf("PASS cost_and_line\n");
}

// ── 6. the check through FilterState over a frame-time model ──
struct Win final : display::WindowOps {
  void close_renderer() override {}
  void close_gl() override {}
  void reset_gl_attributes() override {}
  bool open_renderer(std::string*) override { return true; }
  bool open_gl(std::string*) override { return true; }
};

// The app side with the real plan_check of the host (no session, nothing kept): `captured` / `play_ref` are what an
// earlier session of the run left ([FILTCHK2] play_ref = PlayLoad::ms_at_ref(), the typical 1x play step at 1224 MHz).
struct App final : display::AppPort {
  DisplayFilter saved[2] = {DisplayFilter::Standard, DisplayFilter::Standard};
  bool docked = false;
  double now = 100;
  bool load_on = true, captured = false;
  double play_ref = -1;
  double forced_load = -1;   // >= 0: the plan's load is this (the 31a console run: 14.0 ms from a replay's p90)
  std::vector<std::string> lines;
  std::vector<blt2::app::DisplayFilterReport::Kind> kinds;
  DisplayFilter saved_filter() const override { return saved[docked ? 1 : 0]; }
  void set_docked(bool d) override { docked = d; }
  void report(blt2::app::DisplayFilterReport::Kind k, DisplayFilter f, double, const std::string&) override {
    kinds.push_back(k);
    if (k == blt2::app::DisplayFilterReport::Kind::CheckPassed) saved[docked ? 1 : 0] = f;
    if (k == blt2::app::DisplayFilterReport::Kind::WatchdogOff) saved[docked ? 1 : 0] = DisplayFilter::Standard;
  }
  bool session_running() const override { return false; }
  double now_s() const override { return now; }
  void log(const std::string& l) override { lines.push_back(l); }
  void fatal(const std::string&) override { std::exit(2); }
  fc::CheckPlan plan_check(DisplayFilter f) override {
    fc::PlanInput pi;
    pi.captured_ok = captured;
    pi.play_ms_ref = play_ref;
    pi.play_frames = play_ref > 0 ? 8000 : 0;
    pi.check_hz = sw::check_hz(sw::ClockKnob::Auto, f, docked, sw::kSoloWorkers);
    pi.load_enabled = load_on;
    fc::CheckPlan p = fc::plan_check(pi);
    if (forced_load >= 0 && p.load_ms > 0) {
      p.load_ms = forced_load;
      p.load_why = "last session's step p90 (FILTCHK, the 31a console run)";
    }
    return p;
  }
  bool has(const char* needle) const {
    for (const std::string& l : lines) if (l.find(needle) != std::string::npos) return true;
    return false;
  }
};

// Runs a 3 s check of `f` and returns the guard's verdict kind; the host's frame cost is the plan's load plus `present_ms`
// (the filter's draw and swap work), the loop is paced by a 60.0 Hz display. [FILTCHK2] `vsync_whole`: a frame that misses a
// vsync waits for the next one (a GPU-bound filter on the console's two-buffer swap chain: the 3.0 menu check of xBRZ read
// 30.00 FPS on 6 Nov); otherwise a late frame presents when it is done (CRT 18.6 ms read 53.7 FPS on 8 Nov).
double g_last_fps = 0;
blt2::app::DisplayFilterReport::Kind run_check(App& app, DisplayFilter f, double present_ms, bool docked = false,
                                               bool vsync_whole = false) {
  Win win;
  display::FilterState st(win, app, uint8_t(0xF));
  app.docked = docked;
  st.start(docked);
  st.apply(f, true, "player");
  const fc::CheckPlan& plan = st.plan();
  for (int i = 0; i < 600 && st.checking(); ++i) {
    const double cost_ms = plan.load_ms + present_ms;
    double period = std::max(1.0 / 60.0, cost_ms / 1000.0);
    if (vsync_whole) period = std::ceil(cost_ms / (1000.0 / 60.0) - 1e-9) / 60.0;
    app.now += period;
    display::Frame fr;
    fr.now_s = app.now;
    fr.docked = docked;
    fr.local_ms = cost_ms;
    fr.own_ms = cost_ms;
    st.after_present(fr);
  }
  CHECK(!app.kinds.empty(), "the check ended with a report");
  g_last_fps = st.guard().measured_fps();
  return app.kinds.back();
}

using Kind = blt2::app::DisplayFilterReport::Kind;

void the_owner_case() {
  // xBRZ, docked (1785 MHz), live 3.0 on 6 Nov: the benign pattern's present fits the frame (the 3.0 check passed at 60.01),
  // the DS's own busy screens cost the filter 20-38 ms per frame (the watchdog fired at 25.21 FPS). [FILTCHK2] the present
  // depends on the picture: 9 ms on the benign pattern (any value under the frame passes), 20 ms on a busy one
  {
    App a;
    a.load_on = false;   // the 3.0 check
    CHECK(run_check(a, DisplayFilter::Xbrz, 9.0, true) == Kind::CheckPassed, "3.0 check: xBRZ on the benign pattern passes (60 FPS)");
    CHECK(a.has("frame source benign-pattern"), "and says which picture it used");
  }
  {
    App a;
    CHECK(run_check(a, DisplayFilter::Xbrz, 20.0, true) == Kind::CheckFailed, "loaded check: the same xBRZ is refused up front");
    CHECK(a.saved[1] == DisplayFilter::Standard, "the saved setting stays Standart");
    CHECK(a.has("check xbrz (player, docked mode); frame source synthetic-busy, emulation load 7.1 ms (model: 10.40 ms at 1224 "
                "MHz, x 1224/1785 = 7.13 ms (no 1x play yet in this run)), burn chase"), "the start line");
    CHECK(a.has("check verdict xbrz REFUSED"), "the verdict line says refused");
    CHECK(a.has("own cost mean 27.1 max 27.1 ms"), "with the cost it saw (7.1 + 20.0)");
    CHECK(a.has("of which load 7.1 + the rest 20.0 ms"), "and its split");
  }
  // handheld xBRZ at 1428: load 8.9 + a busy present of 20 ms -> refused
  {
    App a;
    CHECK(run_check(a, DisplayFilter::Xbrz, 20.0) == Kind::CheckFailed, "handheld xBRZ with a 20 ms present is refused");
    CHECK(a.has("emulation load 8.9 ms"), "at 1428 MHz the model's share is 8.9 ms");
  }
  std::printf("PASS the_owner_case\n");
}

void filters_that_hold_still_pass() {
  {
    App a;
    CHECK(run_check(a, DisplayFilter::Crt, 3.0) == Kind::CheckPassed, "CRT (1224 MHz: 10.4 + 3.0 = 13.4 ms) passes");
    CHECK(a.saved[0] == DisplayFilter::Crt, "and is saved");
    CHECK(a.has("check verdict crt PASS 6"), "PASS in the log with the rate");
  }
  {
    App a;
    CHECK(run_check(a, DisplayFilter::Hqx, 4.5) == Kind::CheckPassed, "HQx (1428 MHz: 8.9 + 4.5 = 13.4 ms) passes");
  }
  {
    App a;
    CHECK(run_check(a, DisplayFilter::Hqx, 8.4) == Kind::CheckFailed, "HQx at 8.4 ms (17.3 ms in all) is refused");
  }
  {
    App a;
    a.play_ref = 7.0;   // [FILTCHK2] single player ran at 7.0 ms (1224): 6.0 ms at 1428, under the model
    CHECK(run_check(a, DisplayFilter::Hqx, 8.4) == Kind::CheckPassed, "a cheaper measured step lets the same HQx pass");
    CHECK(a.has("1x play of this run: 7.00 ms at 1224 MHz over 8000 frames, x 1224/1428 = 6.00 ms"),
          "the log says where the load came from and how it was normalised");
  }
  {
    App a;
    a.captured = true;
    CHECK(run_check(a, DisplayFilter::Crt, 3.0) == Kind::CheckPassed, "with a kept frame");
    CHECK(a.has("frame source last-session-frame"), "the log names it");
  }
  std::printf("PASS filters_that_hold_still_pass\n");
}

void watchdog_is_still_the_safety_net() {
  App a;
  a.saved[0] = DisplayFilter::Xbrz;
  Win win;
  display::FilterState st(win, a, uint8_t(0xF));
  st.start(false);   // xBRZ saved: on without a check
  uint64_t ds = 0;
  for (int i = 0; i < 40 * 20 && a.kinds.empty(); ++i) {
    a.now += 1.0 / 25.0;   // 25 FPS in play
    display::Frame fr;
    fr.now_s = a.now;
    fr.session_live = true;
    fr.session_frames = ++ds;
    fr.local_ms = 30;
    st.after_present(fr);
  }
  CHECK(!a.kinds.empty() && a.kinds.back() == Kind::WatchdogOff, "25 FPS in play: the watchdog turns xBRZ off");
  CHECK(a.has("watchdog: xbrz under 59.50 FPS"), "and logs what it saw");
  std::printf("PASS watchdog_is_still_the_safety_net\n");
}

// ── 10. [FILTCHK2] the load source: PlayLoad ──
void play_load() {
  fc::PlayLoad pl;
  CHECK(!pl.known() && pl.ms_at_ref() < 0, "nothing known at the start of a run");
  // a room at 1224 MHz: 8000 frames alternating 9.0 / 10.0 ms and a 40-frame save storm at 80 ms
  for (int i = 0; i < 8000; ++i) pl.add(i & 1 ? 10.0 : 9.0, sw::kPlayHz1224);
  for (int i = 0; i < 40; ++i) pl.add(80.0, sw::kPlayHz1224);
  pl.add(-1, sw::kPlayHz1224);   // unknown: ignored
  pl.add(9.0, 0);                // no clock: ignored
  CHECK(pl.session_frames() == 8040, "8040 frames fed");
  CHECK(pl.end_session(), "a session with enough play frames is taken");
  CHECK(near(pl.last_mean_ms(), 9.5, 1e-9) && pl.last_dropped() == 40, "the mean without the storm (over twice the median)");
  CHECK(pl.last_median_ms() >= 9.0 && pl.last_median_ms() <= 10.0, "the median");
  CHECK(near(pl.ms_at_ref(), 9.5, 1e-9) && pl.run_frames() == 8000, "the run's value");
  CHECK(pl.session_frames() == 0, "the session is cleared");
  std::string line = fc::describe_session_end(pl, true);
  CHECK(line.find("play load of this session: 9.50 ms at 1224 MHz over 8000 1x play frames") == 0 &&
        line.find("40 frames over twice the median left out; played at 1224 MHz") != std::string::npos, "its log line");
  // a replay session (main_switch.cpp feeds none of its frames): the run's value stays
  CHECK(!pl.end_session() && near(pl.ms_at_ref(), 9.5, 1e-9), "no play frame: the run's value stays");
  line = fc::describe_session_end(pl, false);
  CHECK(line.find("no 1x play frame in this session") != std::string::npos && line.find("9.50 ms") != std::string::npos,
        "and the log says so");
  // a short visit (< 600 frames) does not replace it either
  for (int i = 0; i < 599; ++i) pl.add(4.0, sw::kPlayHz1224);
  CHECK(!pl.end_session() && near(pl.ms_at_ref(), 9.5, 1e-9), "599 frames: the run's value stays");
  CHECK(fc::describe_session_end(pl, false).find("only 599 1x play frames") != std::string::npos, "logged");
  // normalisation: a session at 1428 MHz (HQx) and a docked one at 1785 say what the step costs at 1224
  for (int i = 0; i < 1000; ++i) pl.add(7.6, sw::kPlayHz1428);
  CHECK(pl.end_session() && near(pl.ms_at_ref(), 7.6 * 1428.0 / 1224.0, 0.01), "1428 MHz: x 1428/1224");
  CHECK(pl.last_min_mhz() == 1428 && pl.last_max_mhz() == 1428, "the clock it ran at");
  for (int i = 0; i < 700; ++i) pl.add(7.0, sw::kPlayHz1224);
  for (int i = 0; i < 700; ++i) pl.add(7.0, sw::kPlayHz1428);   // a ladder step in the session
  CHECK(pl.end_session() && near(pl.ms_at_ref(), 7.0 * (1.0 + 1428.0 / 1224.0) / 2.0, 0.01), "mixed clocks: frame by frame");
  CHECK(fc::describe_session_end(pl, true).find("played at 1224-1428 MHz") != std::string::npos, "both clocks in the log");
  // the overflow bin holds the rest
  for (int i = 0; i < 700; ++i) pl.add(200.0, sw::kPlayHz1224);
  CHECK(pl.end_session() && pl.ms_at_ref() > 150.0, "a step over 80 ms is kept in the last bin with its value");
  // the plan caps such a value at the model
  fc::PlanInput in;
  in.check_hz = sw::kPlayHz1224;
  in.play_ms_ref = pl.ms_at_ref();
  CHECK(near(fc::plan_check(in).load_ms, 10.4), "capped at the model");
  std::printf("PASS play_load\n");
}

// ── 11. [FILTCHK2] the console run of 8 Nov 2026 (TEST set 31a, handheld) replayed with its own numbers ──
// app20.log: two CRT room sessions at 1224 MHz (step p50 of the last 600 frames 8.0 / 8.6 ms; the owner saw normal FPS),
// then a replay at 2x/4x (step p90 26.3 ms) whose p90 made every later check burn 14.0 ms (the clamp):
//   CRT  at 1224: 53.70 / 53.69 / 53.68 FPS, own cost mean 18.9 / 18.6 / 18.6 ms -> the rest 4.6-4.9 ms
//   HQx  at 1428: 40.09 / 39.85 / 40.01 FPS, own cost mean 26.6-26.7 ms         -> the rest 12.6 ms
//   xBRZ at 1428:  8.56 FPS, own cost mean 116.6 ms over 28 frames (7.0 display periods each)
void console_31a() {
  {   // the 31a check (FILTCHK): 14.0 + 4.6 = 18.6 ms -> 53.76 FPS, refused (the console: 53.68-53.70)
    App a;
    a.forced_load = 14.0;
    CHECK(run_check(a, DisplayFilter::Crt, 4.6) == Kind::CheckFailed, "31a: CRT refused with the replay's 14.0 ms");
    CHECK(std::fabs(g_last_fps - 53.7) < 0.3, "at the console's 53.7 FPS (the model reproduces the refusal)");
    std::printf("  31a reproduced: CRT %.2f FPS with 14.0 + 4.6 ms (console 53.68-53.70)\n", g_last_fps);
  }
  {   // FILTCHK2 after those rooms: the replay is not a load source; the last room's typical step (~8.6 ms at 1224)
    App a;
    a.play_ref = 8.6;
    CHECK(run_check(a, DisplayFilter::Crt, 4.9) == Kind::CheckPassed, "FILTCHK2: CRT at 1224 passes (8.6 + 4.9 = 13.5 ms)");
    CHECK(near(g_last_fps, 60.0, 0.05), "at 60 FPS");
  }
  {   // ... and with nothing measured (the model, the heaviest room of 6 Nov): 10.4 + 4.9 = 15.3 ms
    App a;
    CHECK(run_check(a, DisplayFilter::Crt, 4.9) == Kind::CheckPassed, "FILTCHK2: CRT at 1224 passes on the model too");
  }
  {   // HQx at 1428 with the 31a rest of 12.6 ms (the traffic burn on the shared memory): refused whatever the load
    App a;
    a.play_ref = 8.6;   // x 1224/1428 = 7.37 ms
    CHECK(run_check(a, DisplayFilter::Hqx, 12.6) == Kind::CheckFailed, "HQx with the 31a rest (7.4 + 12.6 = 20.0 ms) is refused");
    std::printf("  HQx at 1428 with the 31a rest 12.6 ms after the 31a rooms: refused at %.2f FPS\n", g_last_fps);
  }
  {   // HQx at 1428 with its present in a room (R2, 6 Nov: present p50 8.4-8.7 ms at 1428): it sits on the frame's edge,
      // so the previous play's load decides it (test_filtchk2_replay.cpp replays the rooms themselves)
    App a;
    a.play_ref = 8.6;   // the 31a rooms: 7.37 ms at 1428 -> 15.8 ms in all
    CHECK(run_check(a, DisplayFilter::Hqx, 8.4) == Kind::CheckPassed, "after the lighter 31a rooms HQx passes (7.4 + 8.4 ms)");
    App b;   // the model (= the heaviest 6 Nov room): 8.91 ms at 1428 -> 17.3 ms
    CHECK(run_check(b, DisplayFilter::Hqx, 8.4) == Kind::CheckFailed, "after a heavy room (the model) HQx is refused (8.9 + 8.4)");
  }
  {   // xBRZ handheld is GPU-bound: the burn overlaps the GPU's work, a frame = max(GPU, load + CPU part) and waits for whole
      // display periods. The 3.0 menu check read 30.00 FPS on 6 Nov (benign pattern, GPU 16.7-33.3 ms): with 25 ms of GPU
      // work and the model's 8.9 ms on the CPU the check reads 30 FPS and refuses
    App a;
    const double load = fc::reference_emu_ms(sw::kPlayHz1428), cpu_part = 3.0, gpu = 25.0;
    const double frame = std::max(gpu, load + cpu_part);
    CHECK(run_check(a, DisplayFilter::Xbrz, frame - load, false, true) == Kind::CheckFailed, "xBRZ handheld is refused");
    CHECK(near(g_last_fps, 30.0, 0.2), "at 30 FPS (two display periods per frame), not 8.6");
    std::printf("  xBRZ handheld GPU-bound (25 ms GPU, %.1f ms load): refused at %.2f FPS\n", load, g_last_fps);
    // the 31a picture: 116.6 ms per frame = 7 periods; a busy DS frame costs xBRZ more than the benign pattern (docked 3.0:
    // 60.01 on the pattern, 21-25 FPS on the DS's own screens), and a burn that floods the shared memory slows the GPU too
    App b;
    CHECK(run_check(b, DisplayFilter::Xbrz, 7.0 * 1000.0 / 60.0 - load, false, true) == Kind::CheckFailed && g_last_fps < 9.0,
          "a 7-period frame reads ~8.6 FPS: refused as well");
  }
  {   // docked (1785 MHz): HQx and xBRZ by the same rule, load = the model 7.1 ms (or the play step x 1224/1785)
    App a;
    CHECK(run_check(a, DisplayFilter::Hqx, 6.0, true) == Kind::CheckPassed, "docked HQx with a 6 ms present passes (13.1 ms)");
    App b;
    CHECK(run_check(b, DisplayFilter::Hqx, 10.5, true) == Kind::CheckFailed, "docked HQx with a 10.5 ms present is refused");
    App c;
    c.play_ref = 9.5;   // x 1224/1785 = 6.5 ms
    CHECK(run_check(c, DisplayFilter::Xbrz, 20.0, true, true) == Kind::CheckFailed, "docked xBRZ on busy screens (20 ms) is refused");
    CHECK(c.has("x 1224/1785 = 6.51 ms"), "with the play step normalised to 1785 MHz");
  }
  std::printf("PASS console_31a\n");
}

// ── 12. [FILTCHK2] the watchdog does not judge a replay that does not play at 1x ──
// 31a: a replay at 2x/4x with CRT (2 workers, 1224 MHz) read "rate 30.15 FPS, own frame cost 30.4 ms": SessionStats::frames
// counts presents, and a 4x present steps four DS frames
int watchdog_over_replay(bool flag, double slow_after_s) {
  App a;
  a.saved[0] = DisplayFilter::Crt;
  Win win;
  display::FilterState st(win, a, uint8_t(0xF));
  st.start(false);   // CRT saved: on without a check, the watchdog watches
  uint64_t presents = 0;
  const double t0 = a.now;
  while (a.now - t0 < 60.0 && a.kinds.empty()) {
    const double t = a.now - t0;
    const bool fast = t < 30.0;               // 30 s at 4x, then 1x
    const bool slow = !fast && t >= 30.0 + slow_after_s;
    const double period = fast ? 1.0 / 33.0 : (slow ? 1.0 / 25.0 : 1.0 / 59.83);
    a.now += period;
    display::Frame fr;
    fr.now_s = a.now;
    fr.session_live = true;
    fr.session_frames = ++presents;
    fr.local_ms = fast ? 30.0 : (slow ? 38.0 : 14.0);
    fr.own_ms = fr.local_ms;
    fr.replay_not_1x = flag && fast;
    st.after_present(fr);
  }
  if (a.kinds.empty()) return -1;
  CHECK(a.kinds.back() == Kind::WatchdogOff, "the only report is the watchdog's");
  return int((a.now - t0) * 10.0);   // deciseconds after the start
}

void watchdog_and_replays() {
  CHECK(watchdog_over_replay(false, 1e9) > 0 && watchdog_over_replay(false, 1e9) < 300,
        "mutation (the 31a behaviour): the 4x replay turns CRT off within its 30 s");
  CHECK(watchdog_over_replay(true, 1e9) == -1, "FILTCHK2: a 4x replay is not judged, and 1x play at 60 keeps the filter");
  const int ds = watchdog_over_replay(true, 0.0);   // slow 1x play right after the 4x part (a device that cannot hold it)
  CHECK(ds > 0, "a really slow 1x play is still judged");
  CHECK(ds >= 300 + 30 + 20 + 100 - 2, "but only after the 3 s hold, the 2 s rate window and the 10 s watch");
  std::printf("  slow 1x after a 4x replay: the watchdog fired %.1f s after the 1x part began\n", ds / 10.0 - 30.0);
  // the log says why it does not judge (once per stretch)
  App a;
  a.saved[0] = DisplayFilter::Crt;
  Win win;
  display::FilterState st(win, a, uint8_t(0xF));
  st.start(false);
  for (int i = 0; i < 300; ++i) {
    a.now += 1.0 / 33.0;
    display::Frame fr;
    fr.now_s = a.now;
    fr.session_live = true;
    fr.session_frames = uint64_t(i);
    fr.local_ms = 30;
    fr.replay_not_1x = true;
    st.after_present(fr);
  }
  int said = 0;
  for (const std::string& l : a.lines) if (l.find("not judged while the replay does not play at 1x") != std::string::npos) ++said;
  CHECK(said == 1, "one log line per stretch");
  std::printf("PASS watchdog_and_replays\n");
}

// ── 9. [v3.1 PRES34] "glstd": Standart in the GL present mode is Standart for the check and the clock policy ──
// (main_switch.cpp feeds sw1200_clock_tick with FilterState::active() and check_clock_tick with checking() /
// checking_filter(); the same FilterState with and without the knob must give the same numbers)
sw::ClockInputs in_game(DisplayFilter shown, bool docked, uint32_t floor_hz = 0) {
  sw::ClockInputs ci;
  ci.workers = sw::kRoomWorkers;   // a room (1 worker); the table does not depend on the count once one runs
  ci.in_game = true;
  ci.filter = shown;
  ci.docked = docked;
  ci.floor_hz = floor_hz;
  return ci;
}

void glstd_standard_is_standard_for_the_clock_and_the_check() {
  struct Seen {
    double crt_load = -1, hqx_load = -1;
    std::string crt_plan, hqx_plan;
  } seen[2];
  for (int g = 0; g < 2; ++g) {
    const bool glstd = g == 1;
    App a;
    Win win;
    display::FilterState st(win, a, uint8_t(0xF));
    st.use_gl_for_standard(glstd);
    st.start(false);
    CHECK(st.gl() == glstd, "glstd opens the GL present mode at boot; without it the SDL_Renderer window stays");
    CHECK(st.active() == DisplayFilter::Standard && !st.checking() && !st.guard().watching(), "Standart: no check, no watchdog");
    // handheld in game: 1224 MHz with the ladder; docked: 1785 without; a raised floor holds (owner rulings 96-98)
    sw::ClockInputs ci = in_game(st.active(), false);
    CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1224 && sw::ladder_applies(ci), "Standart handheld: 1224 MHz + ladder");
    CHECK(sw::choose_play_hz(in_game(st.active(), false, sw::kPlayHz1428)) == sw::kPlayHz1428, "a ladder step holds");
    ci = in_game(st.active(), true);
    CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1785 && !sw::ladder_applies(ci), "Standart docked: 1785 MHz, no ladder");
    // a filter's check from here: the same plan and clock as from the SDL_Renderer window
    const auto drive = [&](double present_ms) {
      for (int i = 0; i < 600 && st.checking(); ++i) {
        const double cost_ms = st.plan().load_ms + present_ms;
        a.now += std::max(1.0 / 60.0, cost_ms / 1000.0);
        display::Frame fr;
        fr.now_s = a.now;
        fr.local_ms = cost_ms;
        fr.own_ms = cost_ms;
        st.after_present(fr);
      }
    };
    st.apply(DisplayFilter::Crt, true, "player");
    CHECK(st.checking() && st.checking_filter() == DisplayFilter::Crt && st.gl(), "CRT checked in the GL mode");
    CHECK(sw::check_hz(sw::ClockKnob::Auto, st.checking_filter(), false, sw::kSoloWorkers) == sw::kPlayHz1224,
          "the CRT check clock outside a session: 1224 MHz");
    seen[g].crt_load = st.plan().load_ms;
    seen[g].crt_plan = fc::describe(st.plan());
    drive(3.0);
    CHECK(a.kinds.back() == Kind::CheckPassed && st.active() == DisplayFilter::Crt, "CRT passes (10.4 + 3.0 ms)");
    ci = in_game(st.active(), false);
    CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1224 && sw::ladder_applies(ci), "CRT: 1224 MHz + ladder");
    st.apply(DisplayFilter::Hqx, true, "player");
    seen[g].hqx_load = st.plan().load_ms;
    seen[g].hqx_plan = fc::describe(st.plan());
    CHECK(sw::check_hz(sw::ClockKnob::Auto, st.checking_filter(), false, sw::kSoloWorkers) == sw::kPlayHz1428,
          "the HQx check clock: 1428 MHz");
    drive(4.5);
    CHECK(a.kinds.back() == Kind::CheckPassed && st.active() == DisplayFilter::Hqx, "HQx passes (8.9 + 4.5 ms)");
    ci = in_game(st.active(), false, sw::kPlayHz1785);
    CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1428 && !sw::ladder_applies(ci), "HQx: 1428 fixed, a Standart floor ignored");
    a.saved[0] = DisplayFilter::Standard;   // the player picks Standart (AppMachine saves it at once)
    st.apply(DisplayFilter::Standard, false, "player");
    CHECK(st.gl() == glstd && st.active() == DisplayFilter::Standard && !st.checking(),
          "back to Standart: the GL mode stays with glstd, the SDL_Renderer window without");
    ci = in_game(st.active(), false);
    CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1224 && sw::ladder_applies(ci), "Standart again: 1224 MHz + ladder");
  }
  CHECK(near(seen[0].crt_load, seen[1].crt_load) && seen[0].crt_plan == seen[1].crt_plan, "CRT check: the same plan");
  CHECK(near(seen[0].hqx_load, seen[1].hqx_load) && seen[0].hqx_plan == seen[1].hqx_plan, "HQx check: the same plan");
  std::printf("PASS glstd_standard_is_standard_for_the_clock_and_the_check (CRT %s; HQx %s)\n", seen[1].crt_plan.c_str(),
              seen[1].hqx_plan.c_str());
}

}  // namespace

int main() {
  reference_emulation_cost();
  plan_matrix();
  token();
  pictures();
  burner();
  cost_and_line();
  the_owner_case();
  filters_that_hold_still_pass();
  watchdog_is_still_the_safety_net();
  glstd_standard_is_standard_for_the_clock_and_the_check();
  play_load();
  console_31a();
  watchdog_and_replays();
  std::printf("ALL PASS\n");
  return 0;
}
