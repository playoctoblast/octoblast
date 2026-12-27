// app20/host/switch/exit_lock.cpp -- see exit_lock.h (KS-T9).
#include "exit_lock.h"

namespace blt2::switch_host::exit_lock {

Guard::Guard(bool want, const Ops& ops) noexcept : ops_(ops) {
  if (!want || ops_.lock == nullptr) return;
  tried_ = true;
  lock_rc_ = ops_.lock();
  held_ = lock_rc_ == 0;
}

Guard::~Guard() { release(); }

void Guard::release() noexcept {
  if (!held_) return;
  held_ = false;
  if (ops_.unlock != nullptr) ops_.unlock();
}

ExitPath choose_exit(bool exit_requested, bool fastmem_was_active, bool exit_lock_held) {
  // An exit request wins: the process is closing either way, and am's Exit is the ending am expects (the fastmem
  // mappings die with the process, so the reason for ProcessExit, a later loader run, does not exist on this path).
  if (exit_requested) return ExitPath::AppletExit;
  // [3.5 CILA-SWNET F17] fastmem was active and the player quit from the app itself: the loader must not run again in this
  // address space, but svcExitProcess behind am's back shows the "software was closed because an error occurred" screen
  // under the forwarder (F16). While the exit lock is held the same am Exit as after an exit request is open to us (KS-T9,
  // console-proven), so use it; without the lock (token nolockexit) nothing changes.
  if (fastmem_was_active) return exit_lock_held ? ExitPath::AppletExit : ExitPath::ProcessExit;
  return ExitPath::ReturnToLoader;
}

const char* exit_path_name(ExitPath p) {
  switch (p) {
    case ExitPath::ReturnToLoader: return "return to the loader";
    case ExitPath::ProcessExit: return "svcExitProcess (fastmem)";
    case ExitPath::AppletExit: return "applet exit through am (exit request, or fastmem with the exit lock held)";
  }
  return "?";
}

}  // namespace blt2::switch_host::exit_lock
