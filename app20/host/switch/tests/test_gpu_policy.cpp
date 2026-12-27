// app20/host/switch/tests/test_gpu_policy.cpp -- [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98): the
// Switch's GPU clock for HQx / xBRZ in the hand. The play policy (gpu_policy.h: knob tokens, the table, the check's GPU
// clock), ClockHold's hardware rules (clock_hold.h: the 921.6 MHz cap, step snapping, the restore clock, the battery gate)
// and the GPU hold on the host stub of clock_hold.cpp (start clock, restore on target 0 / stop / shutdown, nothing set
// docked), a frame-by-frame walk through a run as main_switch.cpp applies the policy (menus, the check outside a session,
// boot, HQx in game, a filter change, a dock and an undock, the session end), and the clock note at the end of the
// check's verdict and the watchdog lines (display_mode.cpp AppPort::clock_note).
#include "gpu_policy.h"

#include "clock_hold.h"
#include "display_mode.h"
#include "sw1200_policy.h"

#include <cstdio>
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

namespace gpu = blt2::switch_host::gpu;
namespace sw = blt2::switch_host::sw1200;
namespace hw = blt2::switch_host;
namespace tst = blt2::switch_host::testing;
using blt2::DisplayFilter;
using gpu::Knob;

// the Erista GPU table as sys-clk lists it (the console logs its own list at launch)
const uint32_t kErista[] = {76800000u,  153600000u, 230400000u, 307200000u, 384000000u, 460800000u,
                            537600000u, 614400000u, 691200000u, 768000000u, 844800000u, 921600000u};
const int kEristaN = int(sizeof kErista / sizeof kErista[0]);
// Mariko lists more above 921.6 MHz
const uint32_t kMariko[] = {76800000u,  153600000u, 230400000u, 307200000u, 384000000u,  460800000u,  537600000u,
                            614400000u, 691200000u, 768000000u, 844800000u, 921600000u,  998400000u,  1075200000u,
                            1152000000u, 1228800000u, 1267200000u};
const int kMarikoN = int(sizeof kMariko / sizeof kMariko[0]);

void knob_tokens() {
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test.nro") == Knob::Off);   // default OFF
  CHECK(gpu::knob(true, "sdmc:/switch/octoblast_test/octoblast_test.nro") == Knob::Boost768);   // build default ON
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_gpu768.nro") == Knob::Boost768);
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_gpu768_perf.nro") == Knob::Boost768);
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_gpu921_perf.nro") == Knob::Test921);
  CHECK(gpu::knob(true, "sdmc:/switch/octoblast_test/octoblast_test_nogpu_perf.nro") == Knob::Off);   // the way back
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_nogpu_gpu768.nro") == Knob::Off);   // nogpu wins
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/x_gpu921_gpu768.nro") == Knob::Boost768);   // the lower clock wins
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/xgpu768.nro") == Knob::Off);   // whole words only
  CHECK(gpu::knob(false, nullptr) == Knob::Off);
  CHECK(gpu::knob_hz(Knob::Off) == 0u && gpu::knob_hz(Knob::Boost768) == 768000000u &&
        gpu::knob_hz(Knob::Test921) == 921600000u);
  CHECK(std::string(gpu::to_string(Knob::Off)) == "off" && std::string(gpu::to_string(Knob::Boost768)) == "gpu768");
}

void policy_table() {
  const DisplayFilter all[] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
  for (Knob k : {Knob::Off, Knob::Boost768, Knob::Test921}) {
    for (DisplayFilter f : all) {
      for (int docked = 0; docked < 2; ++docked) {
        for (int in_game = 0; in_game < 2; ++in_game) {
          gpu::Inputs in;
          in.knob = k;
          in.filter = f;
          in.docked = docked != 0;
          in.in_game = in_game != 0;
          const uint32_t hz = gpu::choose_hz(in);
          const bool boost = k != Knob::Off && !in.docked && in.in_game &&
                             (f == DisplayFilter::Hqx || f == DisplayFilter::Xbrz);
          CHECK(hz == (boost ? gpu::knob_hz(k) : 0u));
          CHECK(hz <= hw::kGpuMaxHz);                                   // never above the official maximum
          CHECK(gpu::reason(in) != nullptr && *gpu::reason(in) != '\0');
          if (in.in_game) CHECK(gpu::check_hz(k, f, in.docked) == hz);  // the check runs at the play GPU clock
        }
      }
    }
  }
  // the check outside a session is judged as play: HQx / xBRZ boosted in the hand, CRT / Standart and docked not
  CHECK(gpu::check_hz(Knob::Boost768, DisplayFilter::Hqx, false) == 768000000u);
  CHECK(gpu::check_hz(Knob::Boost768, DisplayFilter::Xbrz, false) == 768000000u);
  CHECK(gpu::check_hz(Knob::Boost768, DisplayFilter::Crt, false) == 0u);
  CHECK(gpu::check_hz(Knob::Boost768, DisplayFilter::Xbrz, true) == 0u);
  CHECK(gpu::check_hz(Knob::Off, DisplayFilter::Xbrz, false) == 0u);
  // the CPU policy is unchanged by the GPU knob (ruling 98: HQx / xBRZ 1428 fixed in the hand, no ladder)
  sw::ClockInputs ci;
  ci.workers = 1;
  ci.in_game = true;
  ci.filter = DisplayFilter::Hqx;
  CHECK(sw::choose_play_hz(ci) == sw::kPlayHz1428 && !sw::ladder_applies(ci));
  CHECK(gpu::mhz(0) == "?" && gpu::mhz(768000000u) == "768" && gpu::mhz(921600000u) == "921.6" &&
        gpu::mhz(384000000u) == "384" && gpu::mhz(76800000u) == "76.8");
}

void hardware_rules() {
  // the cap: whatever is asked, never above 921.6 MHz
  CHECK(hw::snap_gpu_hz(0u, kErista, kEristaN, true) == 0u);
  CHECK(hw::snap_gpu_hz(768000000u, kErista, kEristaN, true) == 768000000u);
  CHECK(hw::snap_gpu_hz(921600000u, kErista, kEristaN, true) == 921600000u);
  CHECK(hw::snap_gpu_hz(1267200000u, kMariko, kMarikoN, true) == 921600000u);
  CHECK(hw::snap_gpu_hz(2000000000u, nullptr, 0, false) == hw::kGpuMaxHz);
  CHECK(hw::snap_gpu_hz(950000000u, kMariko, kMarikoN, true) == 921600000u);   // capped, then a listed step
  CHECK(hw::snap_gpu_hz(700000000u, kErista, kEristaN, true) == 768000000u);   // not a step: up to the next
  CHECK(hw::snap_gpu_hz(900000000u, kErista, kEristaN, true) == 921600000u);
  const uint32_t no768[] = {384000000u, 460800000u, 691200000u, 1075200000u};
  CHECK(hw::snap_gpu_hz(768000000u, no768, 4, true) == 691200000u);   // the next above is over the cap: the one below
  CHECK(hw::snap_gpu_hz(768000000u, kErista, kEristaN, false) == 768000000u);   // a range list: as asked
  const uint32_t junk[] = {0u, 5u, 1000u};
  CHECK(hw::snap_gpu_hz(700000000u, junk, 3, true) == 700000000u);   // implausible list: as asked (capped)
  // the restore clock
  CHECK(hw::choose_gpu_restore_hz(384000000u, false, false) == 384000000u);
  CHECK(hw::choose_gpu_restore_hz(460800000u, false, false) == 460800000u);
  CHECK(hw::choose_gpu_restore_hz(307200000u, false, false) == 307200000u);
  CHECK(hw::choose_gpu_restore_hz(768000000u, false, false) == hw::kGpuHandheldDefaultHz);   // read just after an undock
  CHECK(hw::choose_gpu_restore_hz(0u, false, false) == hw::kGpuHandheldDefaultHz);           // not read
  CHECK(hw::choose_gpu_restore_hz(768000000u, true, false) == hw::kGpuHandheldDefaultHz);    // began docked, ends in hand
  CHECK(hw::choose_gpu_restore_hz(384000000u, false, true) == 0u);   // docked now: nothing (the system's docked clock)
  CHECK(hw::choose_gpu_restore_hz(0u, true, true) == 0u);
  // the battery gate: any "no boost" sample pauses the GPU boost; Unknown allows it (as the CPU's)
  CHECK(hw::gpu_boost_allowed(hw::BatteryVoltage::Normal));
  CHECK(hw::gpu_boost_allowed(hw::BatteryVoltage::Unknown));
  CHECK(!hw::gpu_boost_allowed(hw::BatteryVoltage::NoPerformanceBoost));
  CHECK(!hw::gpu_boost_allowed(hw::BatteryVoltage::NeedsSleep));
  CHECK(!hw::gpu_boost_allowed(hw::BatteryVoltage::NeedsShutdown));
}

void clock_hold_stub() {
  auto& ch = hw::ClockHold::instance();
  tst::set_host_gpu_steps(kErista, kEristaN, true);
  tst::set_host_power(true, hw::BatteryVoltage::Normal);
  tst::set_host_docked(false);
  tst::set_host_gpu_hz(384000000u);   // the system's handheld GPU clock
  ch.init();
  CHECK(ch.gpu_step_count() == kEristaN && ch.gpu_step_listed(768000000u) && ch.gpu_step_listed(921600000u));

  // no CPU hold: nothing
  uint32_t calls = tst::host_gpu_set_calls();
  CHECK(!ch.set_gpu_target(768000000u));
  CHECK(ch.gpu_target_hz() == 0u && ch.gpu_asked_hz() == 0u && tst::host_gpu_set_calls() == calls);

  // a hold: the first target reads the start clock and sets the boost; the same target again sets nothing
  ch.start(sw::kPlayHz1428);
  CHECK(ch.set_gpu_target(768000000u));
  CHECK(ch.gpu_target_hz() == 768000000u && ch.gpu_asked_hz() == 768000000u && ch.gpu_start_hz() == 384000000u);
  CHECK(tst::host_gpu_set_calls() == calls + 1 && tst::host_gpu_hz() == 768000000u && ch.read_gpu_hz() == 768000000u);
  CHECK(!ch.set_gpu_target(768000000u) && tst::host_gpu_set_calls() == calls + 1);
  // target 0 (Standart / CRT, menus): the start clock comes back
  CHECK(ch.set_gpu_target(0u));
  CHECK(ch.gpu_target_hz() == 0u && ch.gpu_asked_hz() == 0u && tst::host_gpu_hz() == 384000000u);
  CHECK(tst::host_gpu_set_calls() == calls + 2 && tst::host_gpu_last_set_hz() == 384000000u);
  CHECK(!ch.set_gpu_target(0u) && tst::host_gpu_set_calls() == calls + 2);   // nothing to give back
  // gpu921 (test): 921.6 MHz; anything above is capped
  CHECK(ch.set_gpu_target(921600000u) && tst::host_gpu_hz() == 921600000u);
  CHECK(!ch.set_gpu_target(1267200000u) && ch.gpu_target_hz() == 921600000u && ch.gpu_asked_hz() == 1267200000u);
  CHECK(ch.set_gpu_target(768000000u) && tst::host_gpu_hz() == 768000000u && ch.gpu_start_hz() == 384000000u);
  // the session ends: stop() gives the GPU clock back with the CPU's
  calls = tst::host_gpu_set_calls();
  ch.stop();
  CHECK(!ch.is_holding() && ch.gpu_target_hz() == 0u && tst::host_gpu_hz() == 384000000u &&
        tst::host_gpu_set_calls() == calls + 1);

  // a dock during a GPU hold: the system sets its docked clock; target 0 then sets nothing
  ch.start(sw::kPlayHz1428);
  CHECK(ch.set_gpu_target(768000000u));
  tst::set_host_docked(true);
  tst::set_host_gpu_hz(768000000u);   // the system's docked GPU clock
  calls = tst::host_gpu_set_calls();
  CHECK(!ch.set_gpu_target(0u));
  CHECK(ch.gpu_target_hz() == 0u && tst::host_gpu_set_calls() == calls && tst::host_gpu_hz() == 768000000u);
  // undock: the system sets its handheld clock, but the first read can still show 768 (the race): the restore is 384
  tst::set_host_docked(false);
  CHECK(ch.set_gpu_target(768000000u) && ch.gpu_start_hz() == 768000000u);
  tst::set_host_gpu_hz(384000000u);   // the system applies its handheld profile under the hold (the monitor re-applies)
  CHECK(ch.set_gpu_target(0u) && tst::host_gpu_last_set_hz() == hw::kGpuHandheldDefaultHz);
  ch.stop();

  // the battery says no boost: the target is kept, nothing is set
  ch.start(sw::kPlayHz1428);
  tst::set_host_power(false, hw::BatteryVoltage::NoPerformanceBoost);
  calls = tst::host_gpu_set_calls();
  CHECK(!ch.set_gpu_target(768000000u));
  CHECK(ch.gpu_target_hz() == 768000000u && tst::host_gpu_set_calls() == calls && tst::host_gpu_hz() == 384000000u);
  tst::set_host_power(true, hw::BatteryVoltage::Normal);
  ch.stop();   // the restore sets the start clock (harmless: it is the clock of now)
  CHECK(ch.gpu_target_hz() == 0u && tst::host_gpu_hz() == 384000000u);

  // the app exits while boosted: shutdown() restores
  ch.start(sw::kPlayHz1428);
  CHECK(ch.set_gpu_target(768000000u));
  ch.shutdown();
  CHECK(!ch.is_holding() && ch.gpu_target_hz() == 0u && tst::host_gpu_hz() == 384000000u);
  // the CPU side is untouched by the GPU hold: the CPU restore still ran
  CHECK(tst::host_last_set_hz() == hw::kFallbackRestoreHz);
  tst::set_host_gpu_steps(nullptr, 0, false);
}

// a run, frame by frame, as main_switch.cpp applies the policy: check_clock_tick outside a session, sw1200_clock_tick in
// one (choose_hz with the frame's docked / filter / in-game state; set_gpu_target when the ask changes), stop() at the end
struct Run {
  hw::ClockHold& ch = hw::ClockHold::instance();
  Knob knob = Knob::Boost768;
  std::vector<uint32_t> gpu_seen;   // the system's GPU clock after each step
  void apply(uint32_t want) {
    if (want != ch.gpu_asked_hz()) ch.set_gpu_target(want);
    gpu_seen.push_back(tst::host_gpu_hz());
  }
  // outside a session: a filter check holds the CPU (and now the GPU) at the play clocks, else nothing
  void menu(bool checking, DisplayFilter f, bool docked) {
    if (!checking) {
      if (ch.is_holding()) ch.stop();
      gpu_seen.push_back(tst::host_gpu_hz());
      return;
    }
    const uint32_t cpu = sw::check_hz(sw::ClockKnob::Auto, f, docked, 2);
    if (!ch.is_holding()) ch.start(cpu);
    else if (ch.target_hz() != cpu) ch.set_target(cpu);
    apply(gpu::check_hz(knob, f, docked));
  }
  void session(bool in_game, DisplayFilter f, bool docked) {
    ch.start(sw::kPlayHz1785);   // the per-frame call (no-op while holding)
    sw::ClockInputs ci;
    ci.workers = 1;
    ci.in_game = in_game;
    ci.filter = f;
    ci.docked = docked;
    const uint32_t cpu = sw::choose_play_hz(ci);
    if (cpu != ch.target_hz()) ch.set_target(cpu);
    gpu::Inputs gi;
    gi.knob = knob;
    gi.docked = docked;
    gi.filter = f;
    gi.in_game = in_game;
    apply(gpu::choose_hz(gi));
  }
};

void run_walk(Knob knob) {
  tst::set_host_gpu_steps(kErista, kEristaN, true);
  tst::set_host_power(true, hw::BatteryVoltage::Normal);
  tst::set_host_docked(false);
  tst::set_host_gpu_hz(384000000u);
  Run r;
  r.knob = knob;
  r.ch.init();
  const uint32_t boost = gpu::knob_hz(knob);
  const uint32_t calls0 = tst::host_gpu_set_calls();
  r.menu(false, DisplayFilter::Standard, false);
  CHECK(r.gpu_seen.back() == 384000000u);
  r.menu(true, DisplayFilter::Xbrz, false);   // the xBRZ check in Ayarlar: judged at the play GPU clock
  CHECK(r.ch.target_hz() == sw::kPlayHz1428 && r.gpu_seen.back() == (boost ? boost : 384000000u));
  r.menu(true, DisplayFilter::Xbrz, false);   // the next frame of the check: nothing new
  r.menu(false, DisplayFilter::Standard, false);   // the check is over: both clocks go back
  CHECK(!r.ch.is_holding() && r.gpu_seen.back() == 384000000u);
  r.menu(true, DisplayFilter::Crt, false);    // the CRT check: the system's GPU clock
  CHECK(r.gpu_seen.back() == 384000000u);
  r.menu(false, DisplayFilter::Standard, false);
  // a session with HQx: boot at the system's clock, in game boosted, CRT not, HQx again, docked not, undocked again
  r.session(false, DisplayFilter::Hqx, false);
  CHECK(r.ch.target_hz() == sw::kPlayHz1785 && r.gpu_seen.back() == 384000000u);
  r.session(true, DisplayFilter::Hqx, false);
  CHECK(r.ch.target_hz() == sw::kPlayHz1428 && r.gpu_seen.back() == (boost ? boost : 384000000u));
  r.session(true, DisplayFilter::Crt, false);
  CHECK(r.ch.target_hz() == sw::kPlayHz1224 && r.gpu_seen.back() == 384000000u);
  r.session(true, DisplayFilter::Hqx, false);
  CHECK(r.gpu_seen.back() == (boost ? boost : 384000000u));
  tst::set_host_docked(true);
  tst::set_host_gpu_hz(768000000u);   // the system's docked profile
  r.session(true, DisplayFilter::Hqx, true);
  CHECK(r.ch.target_hz() == sw::kPlayHz1785 && r.ch.gpu_target_hz() == 0u && r.gpu_seen.back() == 768000000u);
  tst::set_host_docked(false);
  tst::set_host_gpu_hz(384000000u);   // the system's handheld profile
  r.session(true, DisplayFilter::Hqx, false);
  CHECK(r.ch.target_hz() == sw::kPlayHz1428 && r.gpu_seen.back() == (boost ? boost : 384000000u));
  r.ch.stop();   // the session ends
  CHECK(tst::host_gpu_hz() == 384000000u && r.ch.gpu_target_hz() == 0u);
  for (uint32_t hz : r.gpu_seen) CHECK(hz <= hw::kGpuMaxHz);
  if (knob == Knob::Off) CHECK(tst::host_gpu_set_calls() == calls0);   // the knob off sets nothing, ever
  r.ch.shutdown();
  tst::set_host_gpu_steps(nullptr, 0, false);
}

// ── [v3.1 XBRZPERF] the docked TEST boost "gpu921dock" (ruling 127): the token, the table, the docked restore, a walk ──
void dock_boost_rules() {
  CHECK(gpu::dock_boost("sdmc:/switch/octoblast_test/octoblast_test_gpu921dock_xbrzprof.nro"));
  CHECK(gpu::dock_boost("sdmc:/switch/octoblast_test/octoblast_test_xbrzall_gpu921dock.nro"));
  CHECK(!gpu::dock_boost("sdmc:/switch/octoblast_test/octoblast_test_nogpu_gpu921dock.nro"));   // nogpu wins
  CHECK(!gpu::dock_boost("sdmc:/switch/octoblast_test/octoblast_test_gpu921_perf.nro"));        // whole words only
  CHECK(!gpu::dock_boost("sdmc:/switch/octoblast_test/octoblast_test.nro") && !gpu::dock_boost(nullptr));
  // the token is not "gpu921": the hand keeps the knob's (or the build default's) clock
  CHECK(gpu::knob(true, "sdmc:/switch/octoblast_test/octoblast_test_gpu921dock.nro") == Knob::Boost768);
  CHECK(gpu::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_gpu921dock.nro") == Knob::Off);
  const DisplayFilter all[] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
  for (Knob k : {Knob::Off, Knob::Boost768, Knob::Test921}) {
    for (DisplayFilter f : all) {
      for (int docked = 0; docked < 2; ++docked) {
        for (int in_game = 0; in_game < 2; ++in_game) {
          gpu::Inputs in;
          in.knob = k;
          in.filter = f;
          in.docked = docked != 0;
          in.in_game = in_game != 0;
          in.dock921 = true;
          const bool bound = f == DisplayFilter::Hqx || f == DisplayFilter::Xbrz;
          uint32_t want = 0;
          if (in.in_game && bound) want = in.docked ? gpu::kDockTestHz : gpu::knob_hz(k);
          CHECK(gpu::choose_hz(in) == want);
          CHECK(gpu::choose_hz(in) <= hw::kGpuMaxHz);
          if (in.in_game) CHECK(gpu::check_hz(k, f, in.docked, true) == want);
          CHECK(gpu::reason(in) != nullptr && *gpu::reason(in) != '\0');
        }
      }
    }
  }
  gpu::Inputs d;
  d.docked = true;
  d.in_game = true;
  d.filter = DisplayFilter::Xbrz;
  d.dock921 = true;
  CHECK(std::string(gpu::reason(d)) == "HQx/xBRZ docked, gpu921dock TEST");
  d.dock921 = false;
  CHECK(gpu::choose_hz(d) == 0u && std::string(gpu::reason(d)) == "boost off (the system's GPU clock)");
  // the docked restore of a boost above the docked clock: the docked start clock, else 768; at or under it: nothing
  CHECK(hw::choose_gpu_restore_hz(768000000u, true, true, 921600000u) == 768000000u);
  CHECK(hw::choose_gpu_restore_hz(0u, true, true, 921600000u) == hw::kGpuDockedStockHz);
  CHECK(hw::choose_gpu_restore_hz(307200000u, false, true, 921600000u) == hw::kGpuDockedStockHz);   // began in the hand
  CHECK(hw::choose_gpu_restore_hz(921600000u, true, true, 921600000u) == hw::kGpuDockedStockHz);   // an implausible start
  CHECK(hw::choose_gpu_restore_hz(768000000u, true, true, 768000000u) == 0u);
  CHECK(hw::choose_gpu_restore_hz(384000000u, false, true, 768000000u) == 0u);
  CHECK(hw::choose_gpu_restore_hz(384000000u, false, false, 921600000u) == 384000000u);   // in the hand: unchanged

  // on the host stub: docked at 768, the boost to 921.6, target 0 gives 768 back; a dock during a handheld 768 hold
  // that then boosts: 768 back too; stop() and the docked default (no dock921) set nothing as before
  auto& ch = hw::ClockHold::instance();
  tst::set_host_gpu_steps(kErista, kEristaN, true);
  tst::set_host_power(true, hw::BatteryVoltage::Normal);
  tst::set_host_docked(true);
  tst::set_host_gpu_hz(768000000u);
  ch.init();
  ch.start(sw::kPlayHz1785);
  CHECK(ch.set_gpu_target(921600000u) && ch.gpu_start_hz() == 768000000u && tst::host_gpu_hz() == 921600000u);
  CHECK(ch.set_gpu_target(0u) && tst::host_gpu_hz() == 768000000u && tst::host_gpu_last_set_hz() == 768000000u);
  CHECK(ch.set_gpu_target(921600000u) && tst::host_gpu_hz() == 921600000u);
  ch.stop();   // the session ends docked with the boost on
  CHECK(!ch.is_holding() && ch.gpu_target_hz() == 0u && tst::host_gpu_hz() == 768000000u);
  tst::set_host_docked(false);
  tst::set_host_gpu_hz(384000000u);
  ch.start(sw::kPlayHz1428);
  CHECK(ch.set_gpu_target(768000000u) && ch.gpu_start_hz() == 384000000u);
  tst::set_host_docked(true);
  tst::set_host_gpu_hz(768000000u);   // docked: the system's docked clock, then the docked boost
  CHECK(ch.set_gpu_target(921600000u) && tst::host_gpu_hz() == 921600000u && ch.gpu_start_hz() == 384000000u);
  CHECK(ch.set_gpu_target(0u) && tst::host_gpu_hz() == 768000000u);
  ch.stop();
  // the walk: a docked session with gpu921dock: boot not boosted, HQx boosted, CRT back to 768, undocked the knob's 768
  Run r;
  r.knob = Knob::Boost768;
  tst::set_host_docked(true);
  tst::set_host_gpu_hz(768000000u);
  r.ch.init();
  auto step = [&](bool in_game, DisplayFilter f, bool docked) {
    r.ch.start(sw::kPlayHz1785);
    gpu::Inputs gi;
    gi.knob = r.knob;
    gi.docked = docked;
    gi.filter = f;
    gi.in_game = in_game;
    gi.dock921 = true;
    r.apply(gpu::choose_hz(gi));
  };
  step(false, DisplayFilter::Xbrz, true);
  CHECK(r.gpu_seen.back() == 768000000u && r.ch.gpu_target_hz() == 0u);
  step(true, DisplayFilter::Xbrz, true);
  CHECK(r.gpu_seen.back() == 921600000u);
  step(true, DisplayFilter::Crt, true);
  CHECK(r.gpu_seen.back() == 768000000u && r.ch.gpu_target_hz() == 0u);
  step(true, DisplayFilter::Hqx, true);
  CHECK(r.gpu_seen.back() == 921600000u);
  tst::set_host_docked(false);
  tst::set_host_gpu_hz(384000000u);   // undocked: the system's handheld profile, then the knob's clock
  step(true, DisplayFilter::Hqx, false);
  CHECK(r.gpu_seen.back() == 768000000u && r.ch.gpu_target_hz() == 768000000u);
  r.ch.stop();
  CHECK(r.ch.gpu_target_hz() == 0u && tst::host_gpu_hz() <= hw::kGpuHandheldDefaultHz);
  for (uint32_t hz : r.gpu_seen) CHECK(hz <= hw::kGpuMaxHz);
  r.ch.shutdown();
  tst::set_host_gpu_steps(nullptr, 0, false);
}

// ── the clock note at the end of the verdict and the watchdog lines ──
class Ops final : public blt2::switch_host::display::WindowOps {
 public:
  void close_renderer() override {}
  void close_gl() override {}
  void reset_gl_attributes() override {}
  bool open_renderer(std::string*) override { return true; }
  bool open_gl(std::string*) override { return true; }
};
class App final : public blt2::switch_host::display::AppPort {
 public:
  double now = 10.0;
  bool session = false;
  std::string note;
  std::vector<std::string> lines;
  DisplayFilter saved_filter() const override { return DisplayFilter::Standard; }
  void set_docked(bool) override {}
  void report(blt2::app::DisplayFilterReport::Kind, DisplayFilter, double, const std::string&) override {}
  bool session_running() const override { return session; }
  double now_s() const override { return now; }
  void log(const std::string& line) override { lines.push_back(line); }
  std::string clock_note() const override { return note; }
  void fatal(const std::string&) override {}
  bool has(const std::string& head, const std::string& tail) const {
    for (const auto& l : lines) {
      if (l.rfind(head, 0) == 0 && l.size() >= tail.size() && l.compare(l.size() - tail.size(), tail.size(), tail) == 0)
        return true;
    }
    return false;
  }
};

void clock_note_lines() {
  Ops ops;
  App app;
  app.note = "; clocks now: cpu 1428 MHz held, gpu 768 MHz (boost 768, knob gpu768)";
  blt2::switch_host::display::FilterState st{ops, app, uint8_t(0xF)};
  st.start(false);
  st.apply(DisplayFilter::Hqx, true, "player");
  uint64_t frames = 0;
  for (int i = 0; i < 4 * 60; ++i) {   // the 3 s check at 60 FPS
    app.now += 1.0 / 60.0;
    blt2::switch_host::display::Frame fr;
    fr.now_s = app.now;
    fr.local_ms = 12.0;
    fr.own_ms = 12.0;
    st.after_present(fr);
  }
  CHECK(app.has("check verdict hqx PASS", app.note));
  // in play at 40 FPS with an own cost over the budget: the watchdog's line ends with the clocks too
  app.session = true;
  st.apply(DisplayFilter::Hqx, false, "saved");
  for (int i = 0; i < 20 * 40; ++i) {
    app.now += 1.0 / 40.0;
    blt2::switch_host::display::Frame fr;
    fr.now_s = app.now;
    fr.session_live = true;
    fr.session_frames = ++frames;
    fr.local_ms = 25.0;
    fr.own_ms = 25.0;
    st.after_present(fr);
  }
  CHECK(app.has("watchdog: hqx under 59.50 FPS", app.note));
  // the default note is empty: the 3.1 lines are unchanged (display_mode_test, filter_check_test)
  struct Plain final : blt2::switch_host::display::AppPort {
    DisplayFilter saved_filter() const override { return DisplayFilter::Standard; }
    void set_docked(bool) override {}
    void report(blt2::app::DisplayFilterReport::Kind, DisplayFilter, double, const std::string&) override {}
    bool session_running() const override { return false; }
    double now_s() const override { return 0; }
    void log(const std::string&) override {}
    void fatal(const std::string&) override {}
  } plain;
  CHECK(plain.clock_note().empty());
}

}  // namespace

int main() {
  knob_tokens();
  policy_table();
  hardware_rules();
  clock_hold_stub();
  run_walk(Knob::Boost768);
  run_walk(Knob::Test921);
  run_walk(Knob::Off);
  dock_boost_rules();   // [v3.1 XBRZPERF]
  clock_note_lines();
  if (g_fail) {
    std::fprintf(stderr, "test_gpu_policy: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_gpu_policy: OK\n");
  return 0;
}
