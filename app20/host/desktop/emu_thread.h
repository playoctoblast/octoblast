// app20/host/desktop/emu_thread.h -- [T2-17] the emulation thread of the desktop host (ACIK_ISLER T2-17; docs/v31/w1_T217.md).
//
// Why: on the Mac a system UI event (a Dock tile added or removed, a notification banner, a widget refresh) makes AppKit
// run its reaction on the main thread of every app, and the present step can wait for the WindowServer; one host frame
// then takes 50-105 ms (V3_T2.md §19). In the main-thread loop the session step and the audio feed share that thread, so
// such a stall empties the ~33 ms audio cushion: a click, 1-3 underruns. FPS, the match timer and lockstep are not hurt.
//
// What: EmuThreadSession is an EngineSession that owns the real one (or the stub) on a thread of its own. That thread
// creates the session (so emu_prio::apply and teardown run where they did, on the thread that emulates), then loops
//   queued host calls -> step() -> publish -> after_present()   (the session's own pacing, audio feed, layer C, relay)
// exactly as the main-thread loop calls them, and destroys the session when the host drops this object. The host's main
// thread keeps the window, the event pump, the UI and the present; it talks to this object only, through the unchanged
// EngineSession interface:
//   step()           takes the newest published frame (pixels copied, stats, phase, events, the RAM-derived reads) and
//                    delivers the recorder calls the session made meanwhile (the app's RecorderSink stays main-thread)
//   after_present()  waits until the thread publishes again (at most kWaitMs), so the host presents once per DS frame
//   frame() stats() phase() take_events() read_ram() read_ok_wait() read_leave_guard() read_karne() read_local_keys()   that copy
//   handle_sdl_event() set_*() answer_leave_guard() set_match_host_gone()   queued, run before the thread's next step
//   call(fn)         runs fn(session) on the thread between two steps and returns its reply (the stub's verbs)
// The emulation is untouched: the same calls in the same order on one thread; only the thread changed. Lockstep, layer C,
// the relay, the pacer (B15's catch-up included), the boot turbo, the debug server (BLT2_RUNNER_DEBUG_PORT) and the
// recordings run as before. A stall of the main thread now freezes the picture only; the thread keeps its pace and the
// audio queue stays fed.
//
// The switch (a runtime choice, read at every session start): BLT2_EMU_THREAD=1|on|0|off; unset = this platform's default
// (kEmuThreadDefault: on for macOS since ruling 120, 9 Nov 2026; off elsewhere). Never on: Windows (not measured there), BLT2_RENDERER=gl builds (the GL context is the main
// thread's), Replay sessions (their pause / next-round controls are frame-exact against the bar), a video export (it has
// its own thread already). Not the CLI mode either (cli_main has its own loop).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "session/session_api.h"

union SDL_Event;

namespace blt2::host {

struct EmuThreadChoice {
  bool on = false;
  std::string why;   // "env" | "default" | "env off" | "default off" | "windows" | "gl renderer" | "replay"
};
// Whether a session of `cfg` runs on the emulation thread (BLT2_EMU_THREAD, then the platform default).
EmuThreadChoice emu_thread_choice(const session::SessionConfig& cfg);

class EmuThreadSession final : public session::EngineSession {
 public:
  // Starts the thread, which creates the session; waits for that (as EngineSession::create blocks today). `ram_rom_known`
  // is the host's ram_view gate (HostOptions::rom_known); `trust_session_rom` = AND it with the session's rom_known() (the
  // real session; the stub always "knows"). nullptr + `error` when the thread or the session could not start.
  static std::unique_ptr<EmuThreadSession> create(const session::SessionConfig& cfg, bool ram_rom_known, bool trust_session_rom,
                                                  std::string* error);
  ~EmuThreadSession() override;   // stops the thread; the session is destroyed on it (save flush, BYE, teardown)

  // EngineSession, main thread only
  void step() override;
  void after_present() override;
  session::FrameView frame() const override;
  const session::SessionStats& stats() const override { return front_.stats; }
  session::SessionPhase phase() const override { return front_.phase; }
  std::vector<session::SessionEvent> take_events() override;
  bool handle_sdl_event(const SDL_Event& e) override;
  void set_input_blocked(bool blocked) override;
  void set_paused(bool paused) override;
  void set_sound_on(bool on) override;
  void set_volume(int percent) override;
  void set_mix_volumes(int music_percent, int effects_percent) override;   // [SES-AYRI-1]
  void answer_leave_guard(bool leave) override;
  void set_match_host_gone(bool gone) override;
  const uint8_t* main_ram() const override { return nullptr; }   // the RAM is the thread's: read_ram() has the copy
  uint32_t main_ram_size() const override { return 0; }
  bool read_ram(UiRamSnapshot& out) const override;
  bool read_ok_wait(UiOkWait& out) const override;
  bool read_leave_guard(UiLeaveGuard& out) const override;
  bool read_karne(UiKarne& out) const override;
  bool read_local_keys(UiLocalKeys& out) const override;   // [v3.1 BAHIS2] the thread's copy, taken at publish like karne
  bool rom_known() const override { return rom_known_; }
  std::string identity() const override { return identity_; }
  std::string identity_text() const override { return identity_text_; }
  bool jit() const override { return jit_; }
  std::string debug_command(const std::string& json_line) override;

  // fn(session) on the emulation thread between two steps; its reply, or an error JSON after `timeout_ms`
  std::string call(std::function<std::string(session::EngineSession&)> fn, int timeout_ms = 2000);
  std::string json() const;   // the thread's counters (the port's `session` verb)
  // Test knob (`filter pace MS`, v3_upscale_gate stall 2b): a wait of MS after every iteration, on the emulation thread, as the
  // pacer waits when a room holds this station back. The DS rate drops, the main thread's frame cost does not. (`filter wait`
  // sleeps on the main thread; with the thread that no longer slows the DS rate, and t217_digest relies on that.)
  void set_test_pace_ms(double ms) { pace_ms_.store(ms > 0 ? ms : 0.0); }

  static constexpr int kWaitMs = 34;        // after_present: two DS frames, then the UI draws again without a new frame
  static constexpr double kLongMs = 48.0;   // the T2-17 threshold for a long frame / iteration

 private:
  struct Pub {   // one published state; three of these rotate (the thread's stage, the published one, the host's front)
    uint64_t seq = 0;
    bool pixels = false;
    std::vector<uint32_t> top, bottom;
    session::SessionStats stats;
    session::SessionPhase phase = session::SessionPhase::Booting;
    UiRamSnapshot ram;
    bool ram_valid = false;
    UiOkWait ok;
    UiLeaveGuard guard;
    UiKarne karne;
    UiLocalKeys local_keys;   // [v3.1 BAHIS2] EngineSession::read_local_keys, taken on the thread right after the step
    bool local_keys_valid = false;
  };
  struct SinkCall {   // a ReplaySink call of the session, delivered to the app's sink on the main thread
    enum class Kind : uint8_t { Seed, Set, Mark, Point } kind = Kind::Set;   // Point: [DURUM-TEKRAR] a round point
    session::ReplaySeedPoint at;
    std::vector<session::ReplayBlob> blobs;
    session::ReplaySet set;
    session::ReplayMark mark;
  };
  class SinkRelay;
  friend class SinkRelay;
  using Cmd = std::function<void(session::EngineSession&)>;

  EmuThreadSession();
  void run();                                   // the thread
  void publish(session::EngineSession& s);      // the thread: stage_ <- the session, then swapped in under m_
  void push(Cmd c);
  void deliver_sink(std::deque<SinkCall>& q);   // main thread
  void join();

  session::SessionConfig cfg_;
  std::shared_ptr<session::ReplaySink> sink_;   // the app's recorder (main thread); cfg_.replay_sink is the relay
  bool ram_rom_known_ = true, trust_session_rom_ = true;

  mutable std::mutex m_;
  std::condition_variable cv_pub_;   // the host waits: a publish, a create result, a call reply, the thread's end
  std::condition_variable cv_cmd_;   // the thread waits (session ended): a command or the stop
  bool created_ = false, create_ok_ = false, stop_ = false, done_ = false;
  std::string create_error_;
  std::deque<Cmd> cmds_;
  std::vector<session::SessionEvent> pub_events_;
  std::deque<SinkCall> sink_q_;
  Pub stage_, pub_;   // the thread's / the published one (pub_ only under m_)
  uint64_t seq_ = 0;  // the thread's publish counter
  std::atomic<double> pace_ms_{0};   // set_test_pace_ms

  // main thread
  Pub front_;
  std::vector<session::SessionEvent> front_events_;
  // fixed after create
  bool rom_known_ = false, jit_ = false, ram_known_ = false;
  std::string identity_, identity_text_;

  // counters (the thread's under m_ when read by json(); the host's on the main thread)
  uint64_t iterations_ = 0, emu_long_ = 0;
  double emu_max_ms_ = 0;
  uint64_t pulls_ = 0, main_long_ = 0, skipped_ = 0, wait_timeouts_ = 0;
  double main_max_ms_ = 0;
  double last_pull_s_ = 0;
  uint64_t waited_seq_ = 0;   // the newest publish after_present saw (under m_)
  double last_long_log_s_ = 0;      // the last "T2-17 host frame" line (main thread)
  uint64_t long_log_skipped_ = 0;   // long host frames since that line, not printed

#if defined(_WIN32)
  bool joinable_ = false;   // never started (emu_thread_choice is off on Windows)
#else
  pthread_t thread_{};
  bool joinable_ = false;
#endif
};

}  // namespace blt2::host
