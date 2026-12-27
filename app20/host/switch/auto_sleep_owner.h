// app20/host/switch/auto_sleep_owner.h -- [v3.1 SWSLEEP] the one owner of the Switch applet's auto-sleep
// (docs/v31/w1_SWSLEEP.md).
//
// Found on real consoles on 10 Nov 2026: after a
// long idle wait they went to sleep, even in a game. Up to here only the LDN link turned HOS auto-sleep off
// (ruling 130, ldn/ldn_nx.cpp) and only while a local play network was open; in a Wi-Fi LAN room or an internet room
// nothing did, so an idle wait in the lobby or a quiet stretch of a match let the console sleep and drop out (K1 for a
// member, the room ends for a host).
//
// One owner, several holders:
//   * Holder::Room  main_switch.cpp, once per frame from what the app shows (room_wants_awake): the app is in a network
//                   room (Wi-Fi LAN, internet or local play), in its lobby or in its match;
//   * Holder::Ldn   the LDN link (ldn_nx.cpp's Sys::auto_sleep, on the link's worker thread) while its network is open.
// While any holder holds, auto-sleep is off (appletSetAutoSleepDisabled(true)). The first holder reads the value before
// (appletIsAutoSleepDisabled), the last one to let go puts exactly that value back, so the two holders never fight: a
// closed LDN network does not turn auto-sleep back on under a room, nor the other way round. Every change is one log line
// with the holder and the reason ("[blt2][switch][sleep] auto-sleep OFF ...", "... stays off ...", "... RESTORED ...").
//
// Exit paths: SwitchHostApp::shutdown (a normal quit and HOME -> X, whose exit request runs the same shutdown) drops the
// room's hold, the LDN link lets go in its teardown, then release_all() is the net for anything left; the owner's
// destructor (console(): a static, run by exit()) is the last net. The crash paths (crash_exit.h) end the process with
// svcExitProcess and am drops the application's setting with it; no IPC is added there (exception context, review
// finding 11).
//
// Single player, Parti Modu without a room, the replays and every menu outside a room keep the system's auto-sleep.
// Portable apart from console() (__SWITCH__: the libnx calls); tests/test_auto_sleep.cpp runs the logic on the desk.
// host/switch only: no room identity input.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "ui/ui_input.h"

namespace blt2::switch_host::auto_sleep {

enum class Holder : uint8_t { Room = 0, Ldn = 1 };
constexpr int kHolderCount = 2;
const char* holder_name(Holder h);              // "room" | "ldn"
std::string holders_text(unsigned holders);     // "room+ldn" | "none" (bit 1 << Holder)
std::string rc_text(uint32_t rc);               // "ok" or "2xxx-yyyy" (as ldn::rc_text)

// The system calls (libnx on the console, fakes on the desk)
struct Ops {
  std::function<bool(bool* disabled)> query;    // appletIsAutoSleepDisabled: true = read (*disabled = the flag)
  std::function<uint32_t(bool disabled)> set;   // appletSetAutoSleepDisabled: a Horizon Result (0 = ok)
  std::function<void(const std::string&)> log;  // one line, no newline
};

struct Status {
  bool off = false;              // some holder holds: the owner turned auto-sleep off
  unsigned holders = 0;          // bit 1 << Holder
  bool before_known = false;     // the value before the first holder was read
  bool before_disabled = false;  // ... and auto-sleep was already disabled then (restored as such)
  unsigned sets = 0;             // set calls so far
  uint32_t last_rc = 0;          // the last set's Result
};

class Owner {
 public:
  explicit Owner(Ops ops);
  ~Owner();   // release_all("process exit"): a no-op (and silent) when nothing holds
  Owner(const Owner&) = delete;
  Owner& operator=(const Owner&) = delete;

  // `h` wants auto-sleep off (on) or no longer (!on); idempotent per holder, any thread. Nothing held -> held: the value
  // before is read and auto-sleep goes off. The last holder letting go: the value before is put back.
  void hold(Holder h, bool on, const std::string& why);
  // every holder lets go at once (the exit paths); the value before is put back when anything was held
  void release_all(const std::string& why);
  Status status() const;
  bool held(Holder h) const;

 private:
  void restore_locked(const std::string& who, const std::string& why);

  mutable std::mutex mu_;
  Ops ops_;
  unsigned holders_ = 0;
  bool before_known_ = false;
  bool before_ = false;
  unsigned sets_ = 0;
  uint32_t last_rc_ = 0;
};

// The room's rule (main_switch.cpp, once per frame): auto-sleep stays off while the app is in a network room -- the room
// is on screen or behind it (UiRoom::present: the lobby snapshot, the lobby and its match, the Tab menu's boards, a LAN
// re-home) or a room match runs (Booting / Match / MatchMenu with MatchKind::Room). Single player, Parti Modu without a
// room, the replays and every menu outside a room: false.
bool room_wants_awake(const UiFrameInput& in);
// the log's reason for the room holder: "in a Wi-Fi LAN room as host (screen room)", "left the room (screen home)", ...
// `wireless` = LAN'da Oyna's selector is on Kablosuz (a LAN room is then a local play room)
std::string room_reason(const UiFrameInput& in, bool wireless);

#if defined(__SWITCH__)
// The console's owner (auto_sleep_owner.cpp, libnx): logs to app20.log (stderr, flushed: the changes are rare)
Owner& console();
#endif

}  // namespace blt2::switch_host::auto_sleep
