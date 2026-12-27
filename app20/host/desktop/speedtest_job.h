// app20/host/desktop/speedtest_job.h -- [3.5 HIZ-KAPI] the device speed test job (docs/v35/HIZ-KAPI.md).
//
// One job = one headless run of the heaviest scene: a Party Mode session of eight players (one emulated DS, the player's own ROM and
// the built-in FreeBIOS, the engine a match would use) walks the game's menus into a battle on a throw-away save, driven by two generated input
// scripts (the existing test inputs BLT2_KEY_SCRIPT and BLT2_PARTY_SCRIPT), and the job times `EngineSession::step()` for the
// window of battle frames (app/speedtest.h: threshold, window, verdict). Nothing is presented, no audio device is opened, the
// player's save, replays, settings and the network are never touched; a session of the host cannot exist at the same time (one
// EngineSession per process), so the app refuses to start a match meanwhile and cancels the job first when it needs the emulator.
//
// It runs on a thread of its own with a main-thread-sized stack, like the video export, and the session's own create applies the
// emulation thread's scheduling class on it (session/emu_thread_prio), so the test runs under the match's conditions.
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "app/app_api.h"

namespace blt2::host {

// The test's workload on `cfg` (the player's ROM and names stay): eight Party players driven by the two generated scripts, which are written next
// to cfg->save_path (a throw-away save in a folder of its own); no sound device, no recording, no debug port. False: the scripts cannot be written.
bool speedtest_workload(session::SessionConfig* cfg);

class SpeedTestJob {
 public:
  explicit SpeedTestJob(app::SpeedRequest req);
  ~SpeedTestJob();   // cancel()

  void cancel();                          // asks the thread to stop and waits for it; a finished job keeps its state
  app::SpeedReport report() const;        // thread safe, any time
  bool finished() const;                  // Done, Failed or Cancelled

 private:
  void run();
  // one attempt; fills `out` (Pass / Fail / Invalid) and returns false only when cancelled
  bool attempt(int n, app::speedtest::Result* out, std::string* error);
  void set_progress(int attempt, double progress, bool measuring);
  void finish_with(app::SpeedReport::State s, const std::string& error);

  app::SpeedRequest req_;
#if defined(_WIN32)
  std::thread thread_;
#else
  pthread_t thread_{};
  bool joinable_ = false;
#endif
  std::atomic<bool> cancel_{false};
  mutable std::mutex mu_;
  app::SpeedReport rep_;
  double elapsed_final_ = 0;
  std::chrono::steady_clock::time_point t0_;
};

// The result as the one JSON line the main session collects (also appended to SpeedRequest::json_path):
// {"speedtest":1,"verdict":"pass","fps":..,"p50_ms":..,"p99_ms":..,"p999_ms":..,"max_ms":..,"over_167":..,"frames":..,"attempts":..,
//  "boot_frames":..,"wall_s":..,"engine":"jit","why":"","threshold":{"fps":120,"p99_ms":16.7}}
std::string speedtest_json_line(const app::speedtest::Result& r);

// `blt2 --speedtest --rom FILE [--attempts N] [--engine jit|interp|auto] [--json FILE]
//  [--work DIR]`: the test without a window, for the main session's device rounds and the tests. Prints the JSON line on stdout.
// Exit code: 0 pass, 1 fail, 2 invalid, 3 error (the session could not run). The throw-away folder is DIR/speedtest-tmp.
int speedtest_cli(int argc, char** argv);
bool wants_speedtest_cli(int argc, char** argv);

}  // namespace blt2::host
