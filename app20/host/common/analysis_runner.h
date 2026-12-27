// app20/host/common/analysis_runner.h -- [3.7 P-ANALIZ] «Analiz» on the hosts with a loop of their own (Switch, PS4): the desktop's
// job (host/desktop/analysis_job.h: no SDL, no OS window, portable) with the console's thread and construct hooks, and the three calls the
// loop makes (docs/v37/P-ANALIZ.md). The desktop host keeps its own copy of these lines with its automation events.
//   exec_requests: AnalysisRunner::stop before a session starts, cancel_async on cancel_analysis alone ([3.7 P-CILA2] the menus do not wait
//   for the job's last step and teardown), start on start_analysis (after both);
//   every frame: poll (the job's report -> the app; a finished job is let go); shutdown: stop, before the app goes.
#pragma once

#include <cstdio>
#include <memory>
#include <utility>

#include "app/app_api.h"
#include "host/desktop/analysis_job.h"

namespace blt2::host::common {

class AnalysisRunner {
 public:
  bool running() const { return job_ != nullptr; }

  // session_live: the host's own session exists (the app refuses «Analiz» then; kept as the last guard: one emulator per process)
  void start(const app::AnalysisRequest& r, AnalysisHooks h, bool session_live, app::AppMachine& app, const char* tag) {
    if (job_ && asked_) {   // [3.7 P-CILA2] still ending after cancel_async: its last report must not reach the new run
      job_->cancel();
      job_.reset();
    }
    asked_ = false;
    stop(app, tag);
    if (session_live) {
      app::AnalysisReport rep;
      rep.state = app::AnalysisReport::State::Failed;
      rep.error = "the emulator is in use";
      app.on_analysis(rep);
      return;
    }
    std::fprintf(stderr, "[blt2][%s][analysis] start (%s, %d s of play)\n", tag, r.server ? "server file" : "device file", int(r.total_ms / 1000));
    job_ = std::make_unique<AnalysisJob>(r, std::move(h));
  }

  void poll(app::AppMachine& app, const char* tag) {
    if (!job_) return;
    const app::AnalysisReport rep = job_->report();
    app.on_analysis(rep);
    if (rep.state == app::AnalysisReport::State::Running) return;
    std::fprintf(stderr, "[blt2][%s][analysis] %s after %.1f s%s%s\n", tag, app::to_string(rep.state), rep.elapsed_s, rep.error.empty() ? "" : ": ",
                 rep.error.c_str());
    job_.reset();
    asked_ = false;
  }

  void stop(app::AppMachine& app, const char* tag) {
    if (!job_) return;
    job_->cancel();   // joins: the job's session is gone when this returns
    poll(app, tag);
  }

  // [3.7 P-CILA2 PA-R1] the app dropped the job (İptal, a lobby, a watcher's registration) and nothing needs the emulator at once: the thread
  // is asked to stop and poll() lets it go when it has (stop() still waits, for a session or another job)
  void cancel_async(const char* tag) {
    if (!job_) return;
    job_->request_cancel();
    asked_ = true;
    std::fprintf(stderr, "[blt2][%s][analysis] stop asked (not waited for)\n", tag);
  }

 private:
  std::unique_ptr<AnalysisJob> job_;
  bool asked_ = false;   // [3.7 P-CILA2] cancel_async asked it to stop
};

}  // namespace blt2::host::common
