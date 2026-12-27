// app20/host/switch/tests/test_sdl_audio_guard.cpp -- [3.5 SW-FREEZE2] the quit never waits for the SDL audio thread without a
// bound (sdl_audio_guard.h; SWFREEZE-1), and the perf CSV's audio columns (SWFREEZE-2).
//   1. the poll and the bounded close against models of the audio thread: alive (callbacks arrive, the close returns),
//      WEDGED (the 10 Nov stall: no callback ever, a real close would wait for ever: it must never be called), alive but
//      the close hangs, late but alive, no helper thread; the quit waits at most kMaxWaitMs in every case;
//   2. the dead state: no device opens again, the audio subsystem is not quit;
//   3. the log lines;
//   4. the CPU meter and the CSV columns;
//   5. the wiring in ../CMakeLists.txt.
// A model, not the console: the wrappers themselves (pthread, svcGetInfo, SDL) are Switch-only; the console steps are in
// docs/v35/SW-FREEZE2.md.
#include "sdl_audio_guard.h"
#include "sw2d_perf.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#ifndef BLT2_TEST_SWITCH_CMAKELISTS
#error "tests/CMakeLists.txt passes ../CMakeLists.txt"
#endif

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

namespace ag = blt2::switch_host::audio_guard;

bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// A model of one audio thread and its device on a fake clock. The thread's life after the resume:
//   first_beat_ms < 0: it never runs a callback (wedged inside PlayDevice's wait);
//   otherwise it runs one callback every period_ms from first_beat_ms after the resume.
// The real close: returns after close_ms (the thread joins), or never (hangs = close_ms < 0).
struct Model final : ag::Ops {
  int64_t first_beat_ms = 0;
  int64_t period_ms = 31;
  int64_t close_ms = 5;
  bool helper_ok = true;
  // what happened
  uint64_t clock = 100000;   // fake ms
  int64_t resumed_at = -1;
  bool real_close_called = false;
  int resumes = 0;
  uint64_t slept = 0;

  void resume() override {
    ++resumes;
    resumed_at = static_cast<int64_t>(clock);
  }
  uint64_t beats() override {
    if (resumed_at < 0 || first_beat_ms < 0) return 0;
    const int64_t since = static_cast<int64_t>(clock) - resumed_at - first_beat_ms;
    return since < 0 ? 0 : static_cast<uint64_t>(since / period_ms) + 1;
  }
  bool close_bounded(uint32_t budget_ms, bool* helper_started) override {
    *helper_started = helper_ok;
    if (!helper_ok) return false;
    real_close_called = true;
    if (close_ms >= 0 && close_ms <= static_cast<int64_t>(budget_ms)) {
      clock += static_cast<uint64_t>(close_ms);
      return true;
    }
    clock += budget_ms;   // the wait runs to its budget
    return false;
  }
  void sleep_ms(uint32_t ms) override {
    clock += ms;
    slept += ms;
  }
  uint64_t now_ms() override { return clock; }
};

void test_budgets() {
  // the quit never waits longer than a few seconds for the audio device, whatever happens
  CHECK(ag::kProbeBudgetMs + ag::kJoinBudgetMs + 100 == ag::kMaxWaitMs);
  CHECK(ag::kMaxWaitMs <= 3000);
  // a live thread runs a callback every 21-31 ms: the poll has room for dozens
  CHECK(ag::kProbeBudgetMs >= 20 * 31);
  CHECK(ag::kBeatsNeeded >= 2);
  CHECK(ag::kSdlInitAudio == 0x10u);   // SDL_INIT_AUDIO (SDL.h)
}

void test_alive() {
  ag::reset_for_test();
  Model m;   // callbacks from the first ms on, the close returns in 5 ms
  const ag::Result r = ag::bounded_close(m);
  CHECK(r.outcome == ag::Outcome::Closed);
  CHECK(!ag::abandoned(r.outcome));
  CHECK(m.resumes == 1);
  CHECK(m.real_close_called);
  CHECK(r.beats_seen >= ag::kBeatsNeeded);
  CHECK(r.probe_ms <= 100);   // two callbacks of a live thread: ~31 ms
  CHECK(r.close_ms == 5);
  CHECK(r.total_ms <= 150);

  // late but alive: the first callback after 600 ms (a busy start), well inside the budget
  Model late;
  late.first_beat_ms = 600;
  const ag::Result rl = ag::bounded_close(late);
  CHECK(rl.outcome == ag::Outcome::Closed);
  CHECK(rl.probe_ms >= 600 && rl.probe_ms <= ag::kProbeBudgetMs);
  CHECK(late.real_close_called);

  // 21 ms period (SDL's 1024 samples at 48 kHz) works the same
  Model fast;
  fast.period_ms = 21;
  CHECK(ag::bounded_close(fast).outcome == ag::Outcome::Closed);
}

void test_wedged() {
  // the 10 Nov stall: the audio thread never runs a callback again. The real close must not be called (it would never
  // return), the main thread waits the poll budget and goes on.
  ag::reset_for_test();
  Model m;
  m.first_beat_ms = -1;
  m.close_ms = -1;
  const ag::Result r = ag::bounded_close(m);
  CHECK(r.outcome == ag::Outcome::ThreadWedged);
  CHECK(ag::abandoned(r.outcome));
  CHECK(!m.real_close_called);
  CHECK(r.beats_seen == 0);
  CHECK(r.probe_ms >= ag::kProbeBudgetMs && r.probe_ms <= ag::kProbeBudgetMs + ag::kProbeStepMs);
  CHECK(r.total_ms <= ag::kMaxWaitMs);
  CHECK(r.close_ms == 0);

  // a thread whose first callback comes after the budget is treated as wedged too (never waits for ever)
  Model too_late;
  too_late.first_beat_ms = 1500;
  too_late.close_ms = -1;
  const ag::Result rt = ag::bounded_close(too_late);
  CHECK(rt.outcome == ag::Outcome::ThreadWedged);
  CHECK(!too_late.real_close_called);
  CHECK(rt.total_ms <= ag::kMaxWaitMs);

  // one callback only (a stale one that was in flight) is not enough
  Model one;
  one.first_beat_ms = 0;
  one.period_ms = 100000;   // exactly one beat, then nothing
  one.close_ms = -1;
  const ag::Result ro = ag::bounded_close(one);
  CHECK(ro.outcome == ag::Outcome::ThreadWedged && !one.real_close_called);
  CHECK(ro.beats_seen == 1);
}

void test_close_hangs() {
  // the thread runs callbacks, then wedges inside PlayDevice before it sees the shutdown flag: the close hangs
  Model m;
  m.close_ms = -1;
  const ag::Result r = ag::bounded_close(m);
  CHECK(r.outcome == ag::Outcome::CloseTimedOut);
  CHECK(ag::abandoned(r.outcome));
  CHECK(m.real_close_called);
  CHECK(r.close_ms == ag::kJoinBudgetMs);
  CHECK(r.total_ms <= ag::kMaxWaitMs);

  // slower than the budget counts as hung
  Model slow;
  slow.close_ms = ag::kJoinBudgetMs + 1;
  CHECK(ag::bounded_close(slow).outcome == ag::Outcome::CloseTimedOut);
  // exactly the budget is fine
  Model edge;
  edge.close_ms = ag::kJoinBudgetMs;
  CHECK(ag::bounded_close(edge).outcome == ag::Outcome::Closed);

  // no helper thread: never an unbounded wait, so the device is left open
  Model nh;
  nh.helper_ok = false;
  const ag::Result rn = ag::bounded_close(nh);
  CHECK(rn.outcome == ag::Outcome::HelperFailed);
  CHECK(ag::abandoned(rn.outcome));
  CHECK(!nh.real_close_called);
  CHECK(rn.total_ms <= ag::kMaxWaitMs);
}

void test_worst_case_bound() {
  // over a grid of thread models: the quit's wait never exceeds kMaxWaitMs, and the real close is called only for a live
  // thread
  for (int64_t first : {-1, 0, 10, 300, 999, 1100, 5000}) {
    for (int64_t period : {21, 31, 400}) {
      for (int64_t close : {-1, 0, 5, 700, 1499, 1500, 1501, 60000}) {
        Model m;
        m.first_beat_ms = first;
        m.period_ms = period;
        m.close_ms = close;
        const ag::Result r = ag::bounded_close(m);
        CHECK(r.total_ms <= ag::kMaxWaitMs);
        if (m.real_close_called) CHECK(r.beats_seen >= ag::kBeatsNeeded);
        if (r.outcome == ag::Outcome::ThreadWedged) CHECK(!m.real_close_called);
        if (r.outcome == ag::Outcome::Closed) CHECK(m.real_close_called && close >= 0 && close <= ag::kJoinBudgetMs);
      }
    }
  }
}

void test_dead_state() {
  ag::reset_for_test();
  CHECK(!ag::dead());
  // alive: nothing is stripped
  CHECK(ag::quit_flags(0x7231u) == 0x7231u);
  CHECK(ag::quit_flags(ag::kSdlInitAudio) == ag::kSdlInitAudio);
  ag::mark_dead();
  CHECK(ag::dead());
  // dead: the audio bit goes, every other bit stays
  CHECK(ag::quit_flags(ag::kSdlInitAudio) == 0u);
  CHECK(ag::quit_flags(0x00000010u | 0x00000001u | 0x00004000u) == (0x00000001u | 0x00004000u));
  CHECK(ag::quit_flags(ag::kSdlInitEverything & ~ag::kSdlInitAudio) == (ag::kSdlInitEverything & ~ag::kSdlInitAudio));
  CHECK((ag::quit_flags(ag::kSdlInitEverything) & ag::kSdlInitAudio) == 0u);
  ag::reset_for_test();
  CHECK(!ag::dead());
}

void test_lines() {
  Model m;
  const ag::Result ok = ag::bounded_close(m);
  const std::string a = ag::close_line(ok, "game");
  CHECK(has(a, "[blt2][switch][audio] close: game device: audio thread alive ("));
  CHECK(has(a, "closed in 5 ms"));
  CHECK(!a.empty() && a.back() == '\n' && a.find('\n') == a.size() - 1);

  Model w;
  w.first_beat_ms = -1;
  const std::string b = ag::close_line(ag::bounded_close(w), "menu sounds");
  CHECK(has(b, "close: menu sounds device: audio thread WEDGED (0 callbacks in "));
  CHECK(has(b, "the close was NOT called"));
  CHECK(has(b, "game audio is off for the rest of this run (SWFREEZE-1)"));

  Model h;
  h.close_ms = -1;
  const std::string c = ag::close_line(ag::bounded_close(h), "");
  CHECK(has(c, "close: device device:") || has(c, "close: device"));
  CHECK(has(c, "did not return in 1500 ms: abandoned"));

  Model nh;
  nh.helper_ok = false;
  CHECK(has(ag::close_line(ag::bounded_close(nh), "x"), "helper thread for the bounded close could not start"));
}

// ------------------------------------------------------------------------------------------------ the CPU meter
void test_meter() {
  CHECK(ag::ticks_to_us(19200000ull) == 1000000);   // the 19.2 MHz system tick
  CHECK(ag::ticks_to_us(19200ull) == 1000);
  CHECK(ag::ticks_to_us(0) == 0);

  ag::CpuMeter mt;
  ag::CpuReading r[ag::kCpuSlots];
  // no device: zeros, the callbacks' baseline
  ag::AudioFrame f = mt.update(r, 50);
  CHECK(f.cb == 0 && f.us == 0 && f.core_us[0] == 0 && f.core_us[1] == 0 && f.core_us[2] == 0);

  // a device appears (fresh: counts from 0)
  r[0].present = true;
  r[0].fresh = true;
  r[0].ok = true;
  r[0].ticks[0] = 1920;     // 100 us
  r[0].ticks[1] = 0;
  r[0].ticks[2] = 3840;     // 200 us
  f = mt.update(r, 53);
  CHECK(f.cb == 3);
  CHECK(f.core_us[0] == 100 && f.core_us[1] == 0 && f.core_us[2] == 200);
  CHECK(f.us == 300);

  // the next frame: deltas
  r[0].fresh = false;
  r[0].ticks[0] += 960;     // 50 us on core 0
  r[0].ticks[2] += 19200;   // 1000 us on core 2
  f = mt.update(r, 56);
  CHECK(f.cb == 3);
  CHECK(f.core_us[0] == 50 && f.core_us[2] == 1000 && f.us == 1050);

  // an unreadable frame keeps the baseline: the next good read holds the whole span
  r[0].ok = false;
  f = mt.update(r, 57);
  CHECK(f.us == 0 && f.cb == 1);
  r[0].ok = true;
  r[0].ticks[2] += 1920;
  r[0].ticks[1] += 1920;
  f = mt.update(r, 58);
  CHECK(f.core_us[2] == 100 && f.core_us[1] == 100 && f.us == 200);

  // a second device (menu sounds) adds to the sum; a slot freed and refilled is fresh again
  r[1].present = true;
  r[1].fresh = true;
  r[1].ok = true;
  r[1].ticks[1] = 960;
  f = mt.update(r, 60);
  CHECK(f.core_us[1] == 50);
  r[0].present = false;   // its device closed
  r[1].fresh = false;
  r[1].ticks[1] += 1920;
  f = mt.update(r, 61);
  CHECK(f.core_us[1] == 100 && f.core_us[0] == 0 && f.core_us[2] == 0);
  r[0].present = true;    // a new session's device in slot 0: counts start from 0 again, no negative delta
  r[0].fresh = true;
  r[0].ok = true;
  r[0].ticks[0] = 100;
  r[0].ticks[1] = 0;
  r[0].ticks[2] = 0;
  r[1].present = false;
  f = mt.update(r, 62);
  CHECK(f.core_us[0] == ag::ticks_to_us(100) && f.us >= 0);

  // a counter that goes backwards (a reused handle) never gives a negative number
  r[0].fresh = false;
  r[0].ticks[0] = 10;
  f = mt.update(r, 62);
  CHECK(f.core_us[0] == 0 && f.us >= 0 && f.cb == 0);

  // reset: the next sample is a baseline again
  mt.reset();
  r[0].fresh = false;
  r[0].ticks[0] = 5000;
  f = mt.update(r, 100);
  CHECK(f.cb == 0 && f.us == 0);
  r[0].ticks[0] = 5000 + 1920;
  f = mt.update(r, 101);
  CHECK(f.us == 100 && f.cb == 1);

  // the desk build has no wrapper: every column stays -1
  const ag::AudioFrame none = ag::sample_audio_frame();
  CHECK(none.cb == -1 && none.us == -1 && none.core_us[2] == -1);
}

void test_csv() {
  const char* tmp = std::getenv("TMPDIR");
  const std::string dir = std::string(tmp && *tmp ? tmp : "/tmp");
  blt2::switch_host::perf::FrameLog log;
  log.enable(dir, "soft");
  blt2::switch_host::perf::FrameRec r;
  r.emu_us = 9000;
  r.match = 1;
  r.clk_mhz = 1224;
  r.aud_cb = 3;
  r.aud_us = 410;
  r.aud_c0_us = 10;
  r.aud_c1_us = 0;
  r.aud_c2_us = 400;
  log.push(r);
  blt2::switch_host::perf::FrameRec n = r;   // a frame the meter did not measure
  n.aud_cb = n.aud_us = n.aud_c0_us = n.aud_c1_us = n.aud_c2_us = -1;
  log.push(n);
  const std::string path = log.flush("test", "t2d2_1224");
  std::ifstream in(path);
  std::string head, row0, row1;
  std::getline(in, head);
  std::getline(in, row0);
  std::getline(in, row1);
  CHECK(has(head, ",gpu_mhz,aud_cb,aud_us,aud_c0_us,aud_c1_us,aud_c2_us,und,tmr_pm,rd_cpu_mhz,rd_gpu_mhz"));
  CHECK(row0 == "0,9000,-1,-1,-1,-1,-1,-1,-1,1,1224,0,3,410,10,0,400,-1,-1,0,0");
  CHECK(row1 == "1,9000,-1,-1,-1,-1,-1,-1,-1,1,1224,0,-1,-1,-1,-1,-1,-1,-1,0,0");
  std::remove(path.c_str());
  // the statistics skip -1 and count the measured frames only
  std::vector<blt2::switch_host::perf::FrameRec> v{r, n, r};
  CHECK(blt2::switch_host::perf::FrameLog::stats(v, &blt2::switch_host::perf::FrameRec::aud_c2_us) ==
        "n=2 mean=0.400 p50=0.400 p90=0.400 p99=0.400 max=0.400 ms");
}

void test_wiring() {
  std::ifstream f(BLT2_TEST_SWITCH_CMAKELISTS, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string cm = ss.str();
  CHECK(!cm.empty());
  for (const char* w : {"-Wl,--wrap=SDL_OpenAudioDevice", "-Wl,--wrap=SDL_CloseAudioDevice", "-Wl,--wrap=SDL_QuitSubSystem",
                        "-Wl,--wrap=SDL_Quit\""}) {
    CHECK(has(cm, w));
  }
  CHECK(has(cm, "BLT2_SDL_AUDIO_GUARD=1"));
  // the four wraps, the define and the priority wrap are in one NINTENDO_SWITCH block (a wrap without its __wrap_ symbol
  // does not link)
  const size_t a = cm.find("-Wl,--wrap=SDL_SYS_SetThreadPriority");
  const size_t b = cm.find("BLT2_SDL_AUDIO_GUARD=1");
  CHECK(a != std::string::npos && b != std::string::npos && b > a && b - a < 1800);
  // the guard's source is part of the Switch target
  CHECK(has(cm, "/sdl_audio_guard.cpp\""));
}

}  // namespace

int main() {
  test_budgets();
  test_alive();
  test_wedged();
  test_close_hangs();
  test_worst_case_bound();
  test_dead_state();
  test_lines();
  test_meter();
  test_csv();
  test_wiring();
  if (g_fail != 0) {
    std::fprintf(stderr, "sdl_audio_guard_test: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("sdl_audio_guard_test: OK (the quit waits at most %u ms for the audio device)\n", unsigned(ag::kMaxWaitMs));
  return 0;
}
