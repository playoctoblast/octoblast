// app20/host/switch/exit_lock.h -- KS-T9 (v3 Switch polish, docs/V3_SWITCH_POLISH.md §4): HOME -> X is a clean exit.
//
// Console finding KS-T9 (RC2, 1 Nov): after HOME -> X of a session started from hbmenu, the next launch showed "Oyun
// beklenmedik şekilde kapandı". In HOME the process is suspended; X made am end it without running any of our code, so
// the session marker (blt2-session.marker, written by the app at a session start, removed at its end) stayed behind.
//
// Fix: the host locks exit (libnx appletLockExit, ISelfController::LockExit). HOME -> X, a power-off or starting another
// title then sends AppletMessage_ExitRequest instead: appletMainLoop returns false (ours, or SDL's pump, which turns it
// into SDL_QUIT), the loop ends, SwitchHostApp::shutdown ends the session as a quit does (the app removes the marker),
// and main unlocks before it returns (libnx: "appletUnlockExit must be used before main() returns"; am force-ends the
// process 15 s after the request if it never comes). After an exit request main leaves through am (exit mode 1:
// ISelfController::Exit), never back into hbloader, so neither hbmenu nor the forwarder runs again in a process the
// system is closing. Crashes are unchanged: crash_exit.h ends the process with svcExitProcess and no session end, so the
// marker stays and the next launch shows the card, as it should.
//
// The NRO name token "nolockexit" turns the lock off (the console A/B check, and the way back without a rebuild).
//
// Portable (no libnx): the libnx calls come in through Ops, so the host tests run the logic (tests/test_exit_lock.cpp).
#pragma once

#include <cstdint>

namespace blt2::switch_host::exit_lock {

struct Ops {
  uint32_t (*lock)() = nullptr;     // appletLockExit (libnx Result: 0 = success)
  uint32_t (*unlock)() = nullptr;   // appletUnlockExit
};

// Locks exit for its lifetime when `want` (application mode and no "nolockexit") and the lock call succeeds; unlocks in
// release() or, at the latest, in the destructor, so every return from main() unlocks.
class Guard {
 public:
  Guard(bool want, const Ops& ops) noexcept;
  ~Guard();
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

  bool held() const noexcept { return held_; }
  bool tried() const noexcept { return tried_; }
  uint32_t lock_rc() const noexcept { return lock_rc_; }
  void release() noexcept;   // unlock now; idempotent

 private:
  Ops ops_;
  bool held_ = false;
  bool tried_ = false;
  uint32_t lock_rc_ = 0;
};

enum class ExitPath : uint8_t {
  ReturnToLoader,   // main returns 0: hbmenu loads again (title takeover) or the forwarder ends through am (as before)
  ProcessExit,      // svcExitProcess: fastmem was active and the exit lock is off (nolockexit), so the loader must not run in this address space (as before)
  AppletExit,       // the system asked us to exit, or [3.5 F17] fastmem was active with the exit lock held: main returns with libnx exit mode 1 (ISelfController::Exit)
};

// `exit_lock_held` (Guard::held()): fastmem was active and the app quit by itself -> AppletExit when held (F17: no error
// screen under the forwarder), ProcessExit when not (the NRO token nolockexit, the console A/B way back).
ExitPath choose_exit(bool exit_requested, bool fastmem_was_active, bool exit_lock_held = false);
const char* exit_path_name(ExitPath p);

}  // namespace blt2::switch_host::exit_lock
