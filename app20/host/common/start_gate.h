// app20/host/common/start_gate.h -- [3.7 X-GIRIS, H-125] the room host's START waits for the members on their way into the game's lobby.
//
// The game's own "Recruiting" screen (the MB lobby) has no idea who is still coming: the host's A takes whoever is in at that moment
// and shuts the door. On 2 Dec 2026 a phone joined 225 ms before that A; the match opened without it and it waited 3.5 minutes.
//
// While the host's Recruiting is open and a seated member of the room is not in the game's lobby yet, this device's own start press
// (A, or a tap on OK) is held back BEFORE the emulator reads it, exactly as the Tab menu holds the devices
// (EngineSession::set_input_blocked). The press is not lost: when everybody is in (and has been for kSettleFrames, the wait the
// spectators' rebuild uses for the same screen) it goes through; kLimitS after the press it goes through anyway. A member that is gone,
// closed or refused is not waited for (the app sends the number from the room's state). Everything else on the screen works as before
// (B asks the leave question and drops a held start). Input of this device only, before it is sent: the game sees the same press a
// little later, so no station simulates anything different (ruling 133). Off (need 0) in a match, in single player, in a local party,
// for members, watchers and returning players. The debug port's keys are never held (as with the leave guard).
//
// StartGateRule is the pure rule (app_tests); StartGate reads the session around it and is called right before every step() on the
// thread that steps (host/desktop emu_thread.cpp, host_loop.cpp; main_switch.cpp; main_ps4.cpp). The app talks to it through
// session_control.h (AppRequests::start_gate, AppMachine::on_start_gate).
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "app/app_api.h"
#include "session/session_api.h"

namespace blt2::host::common {

class StartGateRule {
 public:
  static constexpr double kLimitS = 10.0;      // from the held press
  static constexpr int kSettleFrames = 90;     // everybody in for this long (spect_session.cpp kRbKidsSettle)
  static constexpr int kPressFrames = 12;      // the held press as the game gets it (auto_walk.h kPressFrames)
  struct In {
    bool open = false;     // the host's Recruiting is on screen
    int joined = 0;        // members in the game's lobby (the ones that are gone not counted)
    int need = 0;          // members to wait for (0 = the gate is off)
    bool start = false;    // the devices hold a start press now
    bool cancel = false;   // the leave question is up: a held start is dropped
    double now = 0;
  };
  struct Out {
    bool block = false;    // keep the devices from the game this frame
    bool press = false;    // the held start goes to the game this frame
    app::StartGateView view;
  };
  Out step(const In& i) {
    Out o;
    if (!i.open || i.need <= 0) {
      *this = StartGateRule();
      return o;
    }
    const bool full = i.joined >= i.need;
    full_frames_ = full ? full_frames_ + 1 : 0;
    if (i.cancel) pressed_ = false;
    const bool late = pressed_ && i.now - press_t_ >= kLimitS;
    const bool wait = !over_ && !late && full_frames_ < kSettleFrames;
    if (wait && i.start && !i.cancel && !pressed_) {
      pressed_ = true;
      press_t_ = i.now;
    }
    if (!wait && pressed_ && press_left_ == 0 && !fired_) {
      press_left_ = kPressFrames;
      fired_ = true;
      timed_out_ = late && !full;
    }
    if (late) over_ = true;   // once per Recruiting: the ones that did not make it in time do not hold the next press again
    o.press = press_left_ > 0;
    if (press_left_ > 0 && --press_left_ == 0) pressed_ = fired_ = false;
    o.block = wait && i.start;
    o.view.waiting = wait && !full;
    o.view.pressed = wait && pressed_;
    o.view.left_s = o.view.pressed ? float(kLimitS - (i.now - press_t_)) : 0.0f;
    return o;
  }
  bool timed_out() const { return timed_out_; }

 private:
  int full_frames_ = 0, press_left_ = 0;
  bool pressed_ = false, fired_ = false, over_ = false, timed_out_ = false;
  double press_t_ = 0;
};

// A tap on one of Recruiting's two OK buttons, from the session's own `input_state` answer (the touch as the game would get it, lower screen
// pixels): the big one and the bottom bar's. Measured on the game: at x 224 a tap starts from y 144 on (not at 140), at y 160 from x 192 on (not at
// 186), at y 184 from x 162 on (not at 156). START and a tap anywhere else do nothing on this screen (tools/xgiris_gate.py probe, probex, probebar).
inline bool start_tap(const std::string& state) {
  auto num = [&](const char* k) {
    const size_t p = state.find(k);
    return p == std::string::npos ? -1 : std::atoi(state.c_str() + p + std::strlen(k));
  };
  if (state.find("\"mouse_touch\":true") == std::string::npos) return false;
  const int x = num("\"mouse_x\":"), y = num("\"mouse_y\":");
  return (x >= 187 && y >= 141) || (x >= 157 && y >= 174);
}

class StartGate {
 public:
  // ── the host's side (AppRequests) ──
  void want(const app::StartGateWant& w) {
    std::lock_guard<std::mutex> l(m_);
    want_ = w;
  }
  void app_blocked(bool b) {   // the app's own block (the Tab menu): what the devices go back to
    std::lock_guard<std::mutex> l(m_);
    app_blocked_ = b;
  }
  app::StartGateView view() const {
    std::lock_guard<std::mutex> l(m_);
    return view_;
  }
  // ── right before EngineSession::step(), on its thread ──
  void before_step(session::EngineSession& s) {
    app::StartGateWant w;
    bool ab = false;
    {
      std::lock_guard<std::mutex> l(m_);
      w = want_;
      ab = app_blocked_;
    }
    if (w.need <= 0 && !active_) return;   // everywhere but on a room host with a member under way: nothing is read
    session::ram_view::Recruit r;
    if (w.need > 0) session::ram_view::read_recruit(s.main_ram(), s.main_ram_size(), s.rom_known(), r);
    StartGateRule::In in;
    in.open = r.open;
    in.need = w.need;
    for (int a = 1; a < kMaxPlayers; ++a) in.joined += (r.in & ~w.gone & (1u << a)) != 0;
    in.now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (in.open) {
      if (blocked_) s.set_input_blocked(ab);   // look at the devices as they are; the game does not run in between
      blocked_ = false;
      UiLocalKeys k;
      if (s.read_local_keys(k)) in.start = (k.keys[0] & kDsA) != 0;
      in.start = in.start || (!ab && start_tap(s.debug_command("{\"cmd\":\"input_state\"}")));
      UiLeaveGuard g;
      in.cancel = s.read_leave_guard(g);
    }
    const StartGateRule::Out o = rule_.step(in);
    if (o.block) {
      s.set_input_blocked(true);
      blocked_ = true;
    } else if (blocked_) {
      s.set_input_blocked(ab);
      blocked_ = false;
    }
    if (o.press != pressing_) {
      pressing_ = o.press;
      s.debug_command(o.press ? "{\"cmd\":\"keys\",\"mask\":4094}" : "{\"cmd\":\"keys\",\"mask\":4095}");   // A down / all up
      if (o.press)
        std::fprintf(stderr, "[start] the held start goes to the game (%d of %d in%s)\n", in.joined, in.need, rule_.timed_out() ? ", the wait's limit" : "");
    }
    if (o.view.pressed && !said_) std::fprintf(stderr, "[start] the start waits: %d of %d members in the game's lobby\n", in.joined, in.need);
    said_ = o.view.pressed;
    active_ = in.open || pressing_ || blocked_;
    std::lock_guard<std::mutex> l(m_);
    view_ = o.view;
    view_.in = in.open ? r.in : uint8_t(0);
  }
  // a new session: nothing of the last one stays (the stepping thread's part clears itself: its Recruiting is not open)
  void reset() {
    std::lock_guard<std::mutex> l(m_);
    want_ = app::StartGateWant{};
    view_ = app::StartGateView{};
    app_blocked_ = false;
  }

 private:
  static constexpr uint16_t kDsA = 1u << 0;
  mutable std::mutex m_;
  app::StartGateWant want_;
  app::StartGateView view_;
  bool app_blocked_ = false;
  // the stepping thread's own
  StartGateRule rule_;
  bool active_ = false, blocked_ = false, pressing_ = false, said_ = false;
};

inline StartGate& start_gate() {
  static StartGate g;
  return g;
}

}  // namespace blt2::host::common
