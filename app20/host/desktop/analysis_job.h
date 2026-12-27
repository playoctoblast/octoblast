// app20/host/desktop/analysis_job.h -- [3.7 P-ANALIZ] the «Analiz» job (docs/v37/P-ANALIZ.md; owner ruling 375).
//
// One job = one replay played headless from its first set to its end on a thread of its own, as fast as the machine runs (the
// session's step() only: after_present, which paces, is never called), with no picture and no sound (no window, no audio device,
// its AvSink only counts the pictures: AnalysisResult::clock, [3.7 P-CILA3]). After every step the job reads the Maç Karnesi (EngineSession::read_karne: read only) and feeds the highlight list
// exactly as a playback feeds it (app/replay/highlight_list.h List::feed), so the result is what watching the whole file would have
// found. At the end the primitives, the round starts and the end of the playback go to the result file (app/replay/analysis.h) and
// the job reports Done; the app then opens the list from that file.
//   * a device replay: a Replay session over the app's ReaderSource (controls fixed: 1x, never paused, no jump), the machinery of
//     the video export (host/desktop/video_export.h, P-KLIP's run_clip) without its writer;
//   * a server replay (.b5r in server_replays/): the spectator rebuild over a file link (session_api.h SpectatorConfig::file_path), a
//     Party session given the link, as the app's own server-replay playback; the rebuild's progress comes through the link.
// The thread owns the emulator while it runs: only one EngineSession exists per process, so the app refuses «Analiz» while a session
// runs and cancels the job before it starts one (app_state.cpp begin_session). Nothing is written but the result file (no save, no
// recording, no round index: the controls and the source hide them).
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "app/app_api.h"
#include "session/session_api.h"

namespace blt2::host {

// What a console adds (host/common/analysis_runner.h); the desktop and Android use the defaults. Every function runs on the job's thread.
struct AnalysisHooks {
  size_t stack = size_t(16) << 20;       // the emulator wants a main-thread-sized stack (as the video export)
  std::function<void()> begin;           // first call of the thread: its core and priority
  // builds the session (the Switch: from zeroed memory, 2D worker count); empty = EngineSession::create
  std::function<std::unique_ptr<session::EngineSession>(const session::SessionConfig&, std::string*)> create;
  std::function<void()> end;             // after the session is gone (also after a failed create)
};

class AnalysisJob {
 public:
  explicit AnalysisJob(app::AnalysisRequest req, AnalysisHooks hooks = AnalysisHooks{});
  ~AnalysisJob();   // cancel()

  void cancel();                       // asks the thread to stop and waits for it; a finished job keeps its state
  // [3.7 P-CILA2 PA-R1] asks the thread to stop and returns at once: the thread ends after its current step (and its session's teardown);
  // the host polls report() until it is not Running and then lets the job go (its destructor's join is then instant)
  void request_cancel() { cancel_.store(true); }
  app::AnalysisReport report() const;  // thread safe, any time
  bool finished() const;

 private:
  void run();
  void finish_with(app::AnalysisReport::State s, const std::string& error, const std::string& facts = std::string());
  void progress(double fraction, int round);

  app::AnalysisRequest req_;
  AnalysisHooks hooks_;
#if defined(_WIN32)
  std::thread thread_;
#else
  pthread_t thread_{};   // a pthread: the emulator wants a main-thread-sized stack (as the video export)
  bool joinable_ = false;
#endif
  std::atomic<bool> cancel_{false};
  mutable std::mutex mu_;
  app::AnalysisReport rep_;
  double elapsed_final_ = 0;
  std::chrono::steady_clock::time_point t0_;
};

}  // namespace blt2::host
