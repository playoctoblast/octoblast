// app20/host/common/session_starter.h -- [3.7 X-KONSOL, H-128 / H-029] a session is built beside the drawing loop.
//
// EngineSession::create reads the 64 MiB game image, hashes it and makes the console: 2.6-3.7 s on the PS4, 0.3 s (the image cached) to
// 5.6 s (not cached) on the Switch. The hosts with a loop of their own (Switch, PS4) called it on that loop, so the picture stood still at
// the start of every game. The desktop's emulation thread and the «Analiz» job already build their sessions on a thread of their own;
// this is that construct alone, for a host that steps the session on its drawing loop afterwards:
//   start(cfg, hooks)   hooks.prepare on the loop (what touches the window, the devices of the menus, the pads), then a thread runs
//                       hooks.create (empty: EngineSession::create); the loop goes on drawing
//   poll()              once per frame, on the loop: the session handed over (Ready), a failed build (Failed), or a build nobody wanted any
//                       more that is gone now (Dropped: what the host held for a session may be let go)
//   drop()              nobody wants the build any more (leave, the room closed, another start): returns at once. create cannot be cut short;
//                       the thread destroys what it built and poll() says Dropped
//   shutdown()          the app ends: waits for the thread; nothing of it is left
// One emulator per process: a start while an unwanted build still runs waits for it (the last start counts), without stopping the loop.
// Between the start and Ready the host has no session (its pointer stays null): events, keys and settings do not reach one. What the app
// asks of the session meanwhile is kept by note() and applied by apply_noted() (sound and volumes: apply_session_settings, as always).
// The app's recorder belongs to the loop: what create tells it (its identities) waits in HeldSink until Ready and never arrives when the
// build is dropped, so the app may close the recording while the thread runs.
// Header only, like analysis_runner.h (no build file changes on any platform).
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "app/app_api.h"
#include "session/session_api.h"

namespace blt2::host::common {

// The session's ReplaySink while it is built: calls wait here until release() (the loop, after the thread has ended), then pass through.
class HeldSink final : public session::ReplaySink {
 public:
  explicit HeldSink(std::shared_ptr<session::ReplaySink> to) : to_(std::move(to)) {}
  void identity(const std::string& static_id, const std::string& class_id, const std::string& engine) override {
    run([=](session::ReplaySink& s) { s.identity(static_id, class_id, engine); });
  }
  void sim_identity(const std::string& sim_static, const std::string& sim_class) override {
    run([=](session::ReplaySink& s) { s.sim_identity(sim_static, sim_class); });
  }
  void seed(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override {
    if (live_) return to_->seed(at, std::move(blobs));
    auto b = std::make_shared<std::vector<session::ReplayBlob>>(std::move(blobs));
    held_.push_back([at, b](session::ReplaySink& s) { s.seed(at, std::move(*b)); });
  }
  void point(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override {
    if (live_) return to_->point(at, std::move(blobs));
    auto b = std::make_shared<std::vector<session::ReplayBlob>>(std::move(blobs));
    held_.push_back([at, b](session::ReplaySink& s) { s.point(at, std::move(*b)); });
  }
  void set(const session::ReplaySet& s) override {
    if (live_) return to_->set(s);
    held_.push_back([s](session::ReplaySink& t) { t.set(s); });
  }
  void mark(const session::ReplayMark& m) override {
    if (live_) return to_->mark(m);
    held_.push_back([m](session::ReplaySink& t) { t.mark(m); });
  }
  void release() {
    if (live_) return;
    live_ = true;
    for (auto& f : held_) f(*to_);
    held_.clear();
  }

 private:
  template <class F>
  void run(F f) {
    if (live_) f(*to_);
    else held_.push_back(std::move(f));
  }
  std::shared_ptr<session::ReplaySink> to_;
  bool live_ = false;   // no lock: the build thread is joined before release()
  std::vector<std::function<void(session::ReplaySink&)>> held_;
};

struct StartHooks {
  bool on_loop = false;              // no thread: a session whose renderer needs this loop's GL context (the Switch's gl test builds)
  size_t stack = size_t(16) << 20;   // the emulator wants a main-thread-sized stack (as the desktop's emulation thread)
  std::function<void()> prepare;     // the loop, right before the thread starts (after an unwanted build is gone)
  std::function<void()> begin;       // first call of the thread: its core and priority
  // the thread: builds the session (the Switch: the cached image, zeroed memory); empty = EngineSession::create
  std::function<std::unique_ptr<session::EngineSession>(session::SessionConfig&, std::string*)> create;
};

class SessionStarter {
 public:
  enum class What { None, Ready, Failed, Dropped };
  struct Result {
    What what = What::None;
    std::unique_ptr<session::EngineSession> session;   // Ready
    session::SessionConfig cfg;                        // Ready, Failed: what was asked for
    std::string error;                                 // Failed
    double prepare_ms = 0;   // of it, on the loop
    double build_ms = 0;     // on the thread
    unsigned polls = 0;      // frames of the loop while the thread ran
    double longest_ms = 0;   // the longest time between two of them
  };

  SessionStarter() = default;
  SessionStarter(const SessionStarter&) = delete;
  SessionStarter& operator=(const SessionStarter&) = delete;
  ~SessionStarter() { shutdown(); }

  // a session is being built or waits to be: the emulator (and the game's sound device) is taken
  bool busy() const { return job_ != nullptr || next_ != nullptr; }
  // ... and the app still wants it
  bool wanted() const { return next_ != nullptr || (job_ && !job_->dropped); }

  void start(const session::SessionConfig& cfg, StartHooks hooks) {
    drop();
    late_ = Noted{};
    next_ = std::make_unique<Ask>(Ask{cfg, std::move(hooks)});
    if (!job_) launch();
  }

  void drop() {
    next_.reset();
    if (job_) job_->dropped = true;
  }

  Result poll() {
    Result r;
    if (!job_) return r;
    ++job_->polls;
    const Clock::time_point now = Clock::now();
    job_->longest_ms = std::max(job_->longest_ms, std::chrono::duration<double, std::milli>(now - job_->last_poll).count());
    job_->last_poll = now;
    if (!job_->done.load(std::memory_order_acquire)) return r;
    std::unique_ptr<Job> j = std::move(job_);
    j->join();
    if (j->dropped) {   // the ask to drop came after the thread's last look: what it built goes here
      j->session.reset();
      if (next_) launch();
      else r.what = What::Dropped;
      return r;
    }
    r.what = j->session ? What::Ready : What::Failed;
    r.session = std::move(j->session);
    if (r.session && j->sink) j->sink->release();
    r.cfg = std::move(j->asked);
    r.error = std::move(j->error);
    r.prepare_ms = j->prepare_ms;
    r.build_ms = j->build_ms;
    r.polls = j->polls;
    r.longest_ms = j->longest_ms;
    return r;
  }

  void shutdown() {
    drop();
    if (!job_) return;
    job_->join();
    job_.reset();
  }

  // The requests of a frame that has no session yet (host/common/session_control.h apply_common_requests sends them to a running one)
  void note(const app::AppRequests& r) {
    if (!wanted()) return;
    if (r.input_blocked) late_.input_blocked = *r.input_blocked;
    if (r.paused) late_.paused = *r.paused;
    if (r.match_host_gone) late_.host_gone = *r.match_host_gone;
    if (r.durum_app_part) late_.app_part = *r.durum_app_part;
    if (r.durum_ok_hold) late_.ok_hold = *r.durum_ok_hold;
  }
  void apply_noted(session::EngineSession& s) {
    if (late_.app_part) session::durum_set_app_part(*late_.app_part);   // process-wide, but a session's end clears them
    if (late_.ok_hold) session::durum_set_ok_hold(*late_.ok_hold);
    if (late_.input_blocked) s.set_input_blocked(*late_.input_blocked);
    if (late_.paused) s.set_paused(*late_.paused);
    if (late_.host_gone) s.set_match_host_gone(*late_.host_gone);
    late_ = Noted{};
  }

 private:
  using Clock = std::chrono::steady_clock;
  static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

  struct Ask {
    session::SessionConfig cfg;
    StartHooks hooks;
  };
  struct Noted {
    std::optional<bool> input_blocked, paused, host_gone, ok_hold;
    std::optional<std::string> app_part;
  };
  struct Job {
    session::SessionConfig asked, cfg;   // the app's, and the thread's (the held recorder)
    StartHooks hooks;
    std::shared_ptr<HeldSink> sink;
    std::atomic<bool> dropped{false}, done{false};
    // the thread's until `done`
    std::unique_ptr<session::EngineSession> session;
    std::string error;
    double prepare_ms = 0, build_ms = 0;
    unsigned polls = 0;   // the loop's, as the two below
    double longest_ms = 0;
    Clock::time_point last_poll{};
#if defined(_WIN32)
    std::thread thread;
#else
    pthread_t thread{};
#endif
    bool joinable = false;

    void run() {
      if (hooks.begin) hooks.begin();
      const Clock::time_point t0 = Clock::now();
      if (!dropped) session = hooks.create ? hooks.create(cfg, &error) : session::EngineSession::create(cfg, &error);
      build_ms = ms_since(t0);
      if (dropped) session.reset();   // nobody waits for it: it ends where it was made, the loop does not stop for that
      done.store(true, std::memory_order_release);
    }
    void join() {
      if (!joinable) return;
#if defined(_WIN32)
      thread.join();
#else
      pthread_join(thread, nullptr);
#endif
      joinable = false;
    }
  };

  void launch() {
    std::unique_ptr<Ask> a = std::move(next_);
    job_ = std::make_unique<Job>();
    Job& j = *job_;
    j.asked = a->cfg;
    j.cfg = std::move(a->cfg);
    j.hooks = std::move(a->hooks);
    if (j.cfg.replay_sink) {
      j.sink = std::make_shared<HeldSink>(j.cfg.replay_sink);
      j.cfg.replay_sink = j.sink;
    }
    const Clock::time_point t0 = Clock::now();
    if (j.hooks.prepare) j.hooks.prepare();
    j.prepare_ms = ms_since(t0);
    j.last_poll = Clock::now();
#if defined(_WIN32)
    if (!j.hooks.on_loop) {
      j.thread = std::thread([&j] { j.run(); });
      j.joinable = true;
    }
#else
    // one attribute object per process, never destroyed: pthread_attr_destroy is not in the PS4's import list (as analysis_job.cpp)
    static pthread_attr_t attr;
    static const bool attr_ok = pthread_attr_init(&attr) == 0;
    if (attr_ok) pthread_attr_setstacksize(&attr, j.hooks.stack);
    j.joinable = !j.hooks.on_loop && attr_ok && pthread_create(&j.thread, &attr, [](void* self) -> void* {
                   static_cast<Job*>(self)->run();
                   return nullptr;
                 }, &j) == 0;
#endif
    if (!j.joinable) {   // no thread (or none could be made): the game still starts, the loop waits for it as it always did
      j.hooks.begin = nullptr;
      j.run();
    }
  }

  std::unique_ptr<Job> job_;
  std::unique_ptr<Ask> next_;
  Noted late_;
};

}  // namespace blt2::host::common
