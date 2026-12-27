// app20/host/desktop/emu_thread.cpp -- [T2-17] see emu_thread.h.
#include "host/desktop/emu_thread.h"

#include "host/common/start_gate.h"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>

#if defined(__ANDROID__)
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace blt2::host {
namespace {

using clk = std::chrono::steady_clock;

// The platform default when BLT2_EMU_THREAD is not set (docs/v31/w1_T217.md §5 has the measurement that picks it). macOS: ON
// (ruling 120, 9 Nov 2026); BLT2_EMU_THREAD=0 is the way back. Windows, GL builds, replay / export sessions and
// the CLI never run the thread (emu_thread_choice below).
#if defined(_WIN32)
constexpr bool kEmuThreadDefault = false;   // unused: emu_thread_choice() is always off on Windows
#elif defined(__APPLE__)
constexpr bool kEmuThreadDefault = true;
#elif defined(__ANDROID__)
constexpr bool kEmuThreadDefault = true;   // [AND-3] the phone: emulation off the main (UI / present / Java event) thread
#else
constexpr bool kEmuThreadDefault = false;
#endif

constexpr size_t kScreenPx = size_t(256) * 192;

double now_s() { return std::chrono::duration<double>(clk::now().time_since_epoch()).count(); }

}  // namespace

EmuThreadChoice emu_thread_choice(const session::SessionConfig& cfg) {
  EmuThreadChoice c;
  const char* e = std::getenv("BLT2_EMU_THREAD");
  const bool set = e != nullptr && *e != '\0';
  bool want = kEmuThreadDefault;
  if (set) want = !(std::strcmp(e, "0") == 0 || std::strcmp(e, "off") == 0 || std::strcmp(e, "false") == 0);
#if defined(_WIN32)
  (void)cfg;
  (void)want;
  c.why = "windows";   // not measured on Windows; the main-thread loop stays
  return c;
#else
#if BLT2_RENDERER_GL
  (void)cfg;
  (void)want;
  c.why = "gl renderer";   // the session draws on the main thread's GL context
  return c;
#else
  if (cfg.kind == session::SessionKind::Replay || cfg.av_sink) {
    c.why = "replay";   // the bar's pause / next round / speed act on the very next frame (the replay gate checks it)
    return c;
  }
  c.on = want;
  c.why = set ? (want ? "env" : "env off") : (want ? "default" : "default off");
  return c;
#endif
#endif
}

// The session's ReplaySink on the emulation thread. identity() comes inside EngineSession::create, while the host waits
// for create() (it touches the file header once): forwarded at once. seed/set/mark are queued and delivered by the host's
// next step() on the main thread, where the app also calls RecorderSink::finish(): a set the session hands over after the
// app ended the recording reaches a finished recorder (a no-op), as in the main-thread loop, never a recorder being
// finished on the other thread.
class EmuThreadSession::SinkRelay final : public session::ReplaySink {
 public:
  explicit SinkRelay(EmuThreadSession* owner) : o_(owner) {}
  void identity(const std::string& static_id, const std::string& class_id, const std::string& engine) override {
    if (o_->sink_) o_->sink_->identity(static_id, class_id, engine);
  }
  // [REPLAY-SIMID] the simulation identity, before identity() (forwarded at once, as identity())
  void sim_identity(const std::string& sim_static, const std::string& sim_class) override {
    if (o_->sink_) o_->sink_->sim_identity(sim_static, sim_class);
  }
  void seed(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override {
    SinkCall c;
    c.kind = SinkCall::Kind::Seed;
    c.at = at;
    c.blobs = std::move(blobs);   // moved: the 19 MiB state is never copied
    std::lock_guard<std::mutex> l(o_->m_);
    o_->sink_q_.push_back(std::move(c));
  }
  // [DURUM-TEKRAR] a round point: queued as a seed is (the state moved, never copied)
  void point(const session::ReplaySeedPoint& at, std::vector<session::ReplayBlob> blobs) override {
    SinkCall c;
    c.kind = SinkCall::Kind::Point;
    c.at = at;
    c.blobs = std::move(blobs);
    std::lock_guard<std::mutex> l(o_->m_);
    o_->sink_q_.push_back(std::move(c));
  }
  void set(const session::ReplaySet& s) override {
    SinkCall c;
    c.kind = SinkCall::Kind::Set;
    c.set = s;
    std::lock_guard<std::mutex> l(o_->m_);
    o_->sink_q_.push_back(std::move(c));
  }
  void mark(const session::ReplayMark& m) override {
    SinkCall c;
    c.kind = SinkCall::Kind::Mark;
    c.mark = m;
    std::lock_guard<std::mutex> l(o_->m_);
    o_->sink_q_.push_back(std::move(c));
  }

 private:
  EmuThreadSession* o_;
};

EmuThreadSession::EmuThreadSession() {
  for (Pub* p : {&stage_, &pub_, &front_}) {
    p->top.assign(kScreenPx, 0u);
    p->bottom.assign(kScreenPx, 0u);
  }
}

std::unique_ptr<EmuThreadSession> EmuThreadSession::create(const session::SessionConfig& cfg, bool ram_rom_known,
                                                           bool trust_session_rom, std::string* error) {
  std::string scratch;
  std::string& err = error ? *error : scratch;
  std::unique_ptr<EmuThreadSession> t(new EmuThreadSession());
  t->cfg_ = cfg;
  t->ram_rom_known_ = ram_rom_known;
  t->trust_session_rom_ = trust_session_rom;
  if (cfg.replay_sink) {
    t->sink_ = cfg.replay_sink;
    t->cfg_.replay_sink = std::make_shared<SinkRelay>(t.get());
  }
#if defined(_WIN32)
  err = "the emulation thread is not available on Windows";
  return nullptr;
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, size_t(16) << 20);   // the emulator wants a main-thread-sized stack (as video_export)
  const int rc = pthread_create(&t->thread_, &attr, [](void* self) -> void* {
    static_cast<EmuThreadSession*>(self)->run();
    return nullptr;
  }, t.get());
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    err = "cannot start the emulation thread";
    return nullptr;
  }
  t->joinable_ = true;
  {
    std::unique_lock<std::mutex> l(t->m_);
    t->cv_pub_.wait(l, [&] { return t->created_; });   // EngineSession::create blocks the host today as well
  }
  if (!t->create_ok_) {
    err = t->create_error_;
    t->join();
    return nullptr;
  }
  return t;
#endif
}

EmuThreadSession::~EmuThreadSession() {
  {
    std::lock_guard<std::mutex> l(m_);
    stop_ = true;
  }
  cv_cmd_.notify_all();
  join();
  // what the session recorded after the host's last step(): the main-thread loop handed it over before the destroy too
  std::deque<SinkCall> q;
  {
    std::lock_guard<std::mutex> l(m_);
    q.swap(sink_q_);
  }
  deliver_sink(q);
}

void EmuThreadSession::join() {
#if !defined(_WIN32)
  if (joinable_) {
    pthread_join(thread_, nullptr);
    joinable_ = false;
  }
#else
  joinable_ = false;   // never started on Windows
#endif
}

void EmuThreadSession::run() {
#if defined(_WIN32)
  // (never started on Windows)
#elif defined(__APPLE__)
  pthread_setname_np("blt2-emu");
#else
  pthread_setname_np(pthread_self(), "blt2-emu");
#endif
#if defined(__ANDROID__)
  // [AND-3] SDL's HIGH (session/emu_thread_prio.cpp, called in create below) is a no-op on Android (SCHED_OTHER through
  // pthread_setschedparam: one priority), so this thread would keep the nice value it inherited (-4, SDL's DISPLAY). The
  // value SDL's HIGH means on Linux (-10), before create, so the core's soft-2D workers inherit it. No core pinning (AND-1).
  {
    const int rc = setpriority(PRIO_PROCESS, gettid(), -10);
    std::fprintf(stderr, "[host] emulation thread nice %d (setpriority -10: %s)\n", getpriority(PRIO_PROCESS, gettid()),
                 rc == 0 ? "ok" : "refused");
  }
#endif
  std::string err;
  std::unique_ptr<session::EngineSession> s = session::EngineSession::create(cfg_, &err);
  {
    std::lock_guard<std::mutex> l(m_);
    created_ = true;
    create_ok_ = s != nullptr;
    if (s) {
      rom_known_ = s->rom_known();
      jit_ = s->jit();
      identity_ = s->identity();
      identity_text_ = s->identity_text();
      ram_known_ = ram_rom_known_ && (!trust_session_rom_ || rom_known_);
    } else {
      create_error_ = err;
    }
  }
  cv_pub_.notify_all();
  if (!s) return;
  publish(*s);   // the state before the first frame (Booting, stats 0): the host's first step() sees it
  for (;;) {
    std::deque<Cmd> cmds;
    {
      std::lock_guard<std::mutex> l(m_);
      if (stop_) break;
      cmds.swap(cmds_);
    }
    for (Cmd& c : cmds) c(*s);   // what the host forwarded since the last step: before this step, as in the host loop
    const clk::time_point t0 = clk::now();
    common::start_gate().before_step(*s);   // [3.7 X-GIRIS] the host's START waits for the members on their way
    s->step();
    publish(*s);
    const session::SessionPhase ph = s->phase();
    if (ph == session::SessionPhase::Ended || ph == session::SessionPhase::Crashed) {
      // the session runs no more frames (its step / after_present return at once): idle until the host stops it
      std::unique_lock<std::mutex> l(m_);
      cv_cmd_.wait_for(l, std::chrono::milliseconds(20), [&] { return stop_ || !cmds_.empty(); });
      continue;
    }
    s->after_present();   // the session's audio feed and pacing, on this thread
    const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    {
      std::lock_guard<std::mutex> l(m_);
      ++iterations_;
      if (ms >= kLongMs) ++emu_long_;
      emu_max_ms_ = std::max(emu_max_ms_, ms);
    }
    // test knob (set_test_pace_ms): after the iteration was counted, so the stand-in wait is no "long frame" of the thread
    if (const double pace = pace_ms_.load(); pace > 0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(pace));
  }
  // calls that came in with the stop still get their answer (a waiting call() returns), then the session goes
  std::deque<Cmd> late;
  {
    std::lock_guard<std::mutex> l(m_);
    late.swap(cmds_);
  }
  for (Cmd& c : late) c(*s);
  const double t_destroy = now_s();
  s.reset();   // flushes the save, BYE to the relay, layer A/C reset, emu_prio::revert: on the thread that emulated
  std::fprintf(stderr, "[host] emulation thread: %llu iterations, %llu >= %.0f ms (max %.1f ms); session destroyed in %.0f ms\n",
               (unsigned long long)iterations_, (unsigned long long)emu_long_, kLongMs, emu_max_ms_, (now_s() - t_destroy) * 1000.0);
  {
    std::lock_guard<std::mutex> l(m_);
    done_ = true;
  }
  cv_pub_.notify_all();
}

void EmuThreadSession::publish(session::EngineSession& s) {
  Pub& p = stage_;   // the thread's own; nobody else touches it until the swap below
  const session::FrameView f = s.frame();
  p.pixels = f.kind == session::FrameView::Kind::CpuPixels && f.top != nullptr && f.bottom != nullptr && f.width == 256 &&
             f.height == 192;
  if (p.pixels) {
    std::memcpy(p.top.data(), f.top, kScreenPx * sizeof(uint32_t));
    std::memcpy(p.bottom.data(), f.bottom, kScreenPx * sizeof(uint32_t));
  }
  p.stats = s.stats();
  p.phase = s.phase();
  p.ram_valid = session::ram_view::read(s.main_ram(), s.main_ram_size(), ram_known_, p.ram);
  s.read_ok_wait(p.ok);
  s.read_leave_guard(p.guard);
  s.read_karne(p.karne);
  p.local_keys_valid = s.read_local_keys(p.local_keys);   // [v3.1 BAHIS2] g_kb/g_pad/g_stick and the party masks are the thread's own
  std::vector<session::SessionEvent> ev = s.take_events();
  {
    std::lock_guard<std::mutex> l(m_);
    p.seq = ++seq_;
    std::swap(stage_, pub_);
    for (session::SessionEvent& e : ev) pub_events_.push_back(std::move(e));
  }
  cv_pub_.notify_all();
}

void EmuThreadSession::push(Cmd c) {
  {
    std::lock_guard<std::mutex> l(m_);
    if (done_) return;
    cmds_.push_back(std::move(c));
  }
  cv_cmd_.notify_one();
}

void EmuThreadSession::deliver_sink(std::deque<SinkCall>& q) {
  if (!sink_) return;
  for (SinkCall& c : q) {
    switch (c.kind) {
      case SinkCall::Kind::Seed: sink_->seed(c.at, std::move(c.blobs)); break;
      case SinkCall::Kind::Set: sink_->set(c.set); break;
      case SinkCall::Kind::Mark: sink_->mark(c.mark); break;
      case SinkCall::Kind::Point: sink_->point(c.at, std::move(c.blobs)); break;   // [DURUM-TEKRAR]
    }
  }
  q.clear();
}

// ───────────────────────────────────────────── the host's side (main thread) ─────────────────────────────────────────────

void EmuThreadSession::step() {
  const double t = now_s();
  if (last_pull_s_ > 0) {
    const double ms = (t - last_pull_s_) * 1000.0;
    if (ms >= kLongMs) {
      {
        std::lock_guard<std::mutex> l(m_);
        ++main_long_;
        main_max_ms_ = std::max(main_max_ms_, ms);
      }
      // one line per long host frame, at most one a second (a loaded Mac can have many): the measurement (tools/t217) puts
      // it next to the system event that caused it
      if (t - last_long_log_s_ >= 1.0) {
        const double wall = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::fprintf(stderr, "[host] T2-17 host frame %.1f ms, wall %.3f (the emulation thread kept its pace; %llu more since the last line)\n",
                     ms, wall, (unsigned long long)long_log_skipped_);
        last_long_log_s_ = t;
        long_log_skipped_ = 0;
      } else {
        ++long_log_skipped_;
      }
    } else if (ms > main_max_ms_) {
      std::lock_guard<std::mutex> l(m_);
      main_max_ms_ = std::max(main_max_ms_, ms);
    }
  }
  last_pull_s_ = t;
  std::deque<SinkCall> q;
  {
    std::lock_guard<std::mutex> l(m_);
    if (pub_.seq > front_.seq) {
      if (front_.seq > 0) skipped_ += pub_.seq - front_.seq - 1;   // published frames the host never showed
      std::swap(pub_, front_);
    }
    ++pulls_;
    for (session::SessionEvent& e : pub_events_) front_events_.push_back(std::move(e));
    pub_events_.clear();
    q.swap(sink_q_);
  }
  deliver_sink(q);
}

void EmuThreadSession::after_present() {
  // one host frame per published one: wait for a publish newer than the one this wait saw last time (not only newer
  // than the frame pulled: a host that does not pull, outside the session states, is paced the same way)
  std::unique_lock<std::mutex> l(m_);
  const uint64_t have = std::max(front_.seq, waited_seq_);
  if (!cv_pub_.wait_for(l, std::chrono::milliseconds(kWaitMs), [&] { return pub_.seq > have || done_; })) ++wait_timeouts_;
  waited_seq_ = pub_.seq;
}

session::FrameView EmuThreadSession::frame() const {
  session::FrameView f;
  if (front_.pixels) {
    f.top = front_.top.data();
    f.bottom = front_.bottom.data();
  }
  return f;
}

std::vector<session::SessionEvent> EmuThreadSession::take_events() {
  std::vector<session::SessionEvent> e;
  e.swap(front_events_);
  return e;
}

bool EmuThreadSession::handle_sdl_event(const SDL_Event& e) {
  const SDL_Event copy = e;   // key, pad, mouse and window events: plain values (the router never forwards a drop)
  push([copy](session::EngineSession& s) { s.handle_sdl_event(copy); });
  return true;
}

void EmuThreadSession::set_input_blocked(bool b) {
  push([b](session::EngineSession& s) { s.set_input_blocked(b); });
}
void EmuThreadSession::set_paused(bool p) {
  push([p](session::EngineSession& s) { s.set_paused(p); });
}
void EmuThreadSession::set_sound_on(bool on) {
  push([on](session::EngineSession& s) { s.set_sound_on(on); });
}
void EmuThreadSession::set_volume(int percent) {
  push([percent](session::EngineSession& s) { s.set_volume(percent); });
}
void EmuThreadSession::set_mix_volumes(int music_percent, int effects_percent) {   // [SES-AYRI-1]
  push([music_percent, effects_percent](session::EngineSession& s) { s.set_mix_volumes(music_percent, effects_percent); });
}
void EmuThreadSession::answer_leave_guard(bool leave) {
  push([leave](session::EngineSession& s) { s.answer_leave_guard(leave); });
}
void EmuThreadSession::set_match_host_gone(bool gone) {
  push([gone](session::EngineSession& s) { s.set_match_host_gone(gone); });
}

bool EmuThreadSession::read_ram(UiRamSnapshot& out) const {
  out = front_.ram;
  return front_.ram_valid;
}
bool EmuThreadSession::read_ok_wait(UiOkWait& out) const {
  out = front_.ok;
  return out.active;
}
bool EmuThreadSession::read_leave_guard(UiLeaveGuard& out) const {
  out = front_.guard;
  return out.asking;
}
bool EmuThreadSession::read_karne(UiKarne& out) const {
  out = front_.karne;
  return out.show;
}

bool EmuThreadSession::read_local_keys(UiLocalKeys& out) const {
  out = front_.local_keys;
  return front_.local_keys_valid;
}

std::string EmuThreadSession::debug_command(const std::string& json_line) {
  const std::string line = json_line;
  return call([line](session::EngineSession& s) { return s.debug_command(line); });
}

std::string EmuThreadSession::call(std::function<std::string(session::EngineSession&)> fn, int timeout_ms) {
  struct Box {
    std::string reply;
    bool done = false;
  };
  auto box = std::make_shared<Box>();
  {
    std::lock_guard<std::mutex> l(m_);
    if (done_) return "{\"ok\":false,\"error\":\"the emulation thread has stopped\"}";
    cmds_.push_back([this, box, fn = std::move(fn)](session::EngineSession& s) {
      std::string r = fn(s);
      {
        std::lock_guard<std::mutex> l2(m_);
        box->reply = std::move(r);
        box->done = true;
      }
      cv_pub_.notify_all();
    });
  }
  cv_cmd_.notify_one();
  std::unique_lock<std::mutex> l(m_);
  if (!cv_pub_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return box->done || done_; }) || !box->done)
    return "{\"ok\":false,\"error\":\"the emulation thread did not answer\"}";
  return box->reply;
}

std::string EmuThreadSession::json() const {
  std::lock_guard<std::mutex> l(m_);
  char b[512];
  std::snprintf(b, sizeof b,
                "{\"on\":true,\"iterations\":%llu,\"emu_long\":%llu,\"emu_max_ms\":%.1f,\"host_frames\":%llu,\"host_long\":%llu,"
                "\"host_max_ms\":%.1f,\"skipped\":%llu,\"wait_timeouts\":%llu,\"long_ms\":%.0f}",
                (unsigned long long)iterations_, (unsigned long long)emu_long_, emu_max_ms_, (unsigned long long)pulls_,
                (unsigned long long)main_long_, main_max_ms_, (unsigned long long)skipped_,
                (unsigned long long)wait_timeouts_, kLongMs);
  return b;
}

}  // namespace blt2::host
