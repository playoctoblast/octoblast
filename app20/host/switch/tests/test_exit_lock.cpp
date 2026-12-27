// app20/host/switch/tests/test_exit_lock.cpp -- KS-T9: the exit lock guard and the exit path (exit_lock.h). The libnx
// calls are fakes that count; the console steps in docs/V3_SWITCH_POLISH.md check the real ones.
#include "exit_lock.h"

#include <cstdio>
#include <cstring>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2::switch_host::exit_lock;

int g_locks = 0;
int g_unlocks = 0;
uint32_t g_lock_rc = 0;

uint32_t fake_lock() {
  ++g_locks;
  return g_lock_rc;
}
uint32_t fake_unlock() {
  ++g_unlocks;
  return 0;
}

Ops fakes() {
  Ops o;
  o.lock = fake_lock;
  o.unlock = fake_unlock;
  return o;
}

void reset(uint32_t rc = 0) {
  g_locks = 0;
  g_unlocks = 0;
  g_lock_rc = rc;
}

void locks_once_unlocks_once() {
  reset();
  {
    Guard g(true, fakes());
    CHECK(g.held() && g.tried() && g.lock_rc() == 0);
    CHECK(g_locks == 1 && g_unlocks == 0);
    g.release();                                    // the end of main: unlock before returning
    CHECK(!g.held() && g_unlocks == 1);
    g.release();                                    // idempotent
    CHECK(g_unlocks == 1);
  }
  CHECK(g_unlocks == 1);                            // the destructor does not unlock twice
}

void destructor_unlocks_early_returns() {
  reset();
  {
    Guard g(true, fakes());                         // an early "return 1" in main (SDL_Init failed, ...)
  }
  CHECK(g_locks == 1 && g_unlocks == 1);            // hbmenu never inherits a locked exit
}

void token_off() {
  reset();
  {
    Guard g(false, fakes());                        // NRO token "nolockexit"
    CHECK(!g.held() && !g.tried());
  }
  CHECK(g_locks == 0 && g_unlocks == 0);
}

void lock_failure() {
  reset(0x1159);                                    // libnx: no ISelfController (e.g. not an application)
  {
    Guard g(true, fakes());
    CHECK(!g.held() && g.tried() && g.lock_rc() == 0x1159);
  }
  CHECK(g_locks == 1 && g_unlocks == 0);            // nothing to unlock
  reset();
  {
    Ops none;                                       // no lock function at all
    Guard g(true, none);
    CHECK(!g.held() && !g.tried());
  }
}

void exit_paths() {
  CHECK(choose_exit(false, false) == ExitPath::ReturnToLoader);   // UI quit: back to hbmenu / the forwarder, as before
  CHECK(choose_exit(false, true) == ExitPath::ProcessExit);       // fastmem was active: svcExitProcess, as before
  CHECK(choose_exit(true, false) == ExitPath::AppletExit);        // HOME -> X: end through am, not into the loader
  CHECK(choose_exit(true, true) == ExitPath::AppletExit);         // the process is closing either way
  // [3.5 CILA-SWNET F17] fastmem was active, the app quit by itself: through am while the exit lock is held (no error
  // screen under the forwarder); svcExitProcess only without the lock (token nolockexit)
  CHECK(choose_exit(false, true, true) == ExitPath::AppletExit);
  CHECK(choose_exit(false, true, false) == ExitPath::ProcessExit);
  CHECK(choose_exit(false, false, true) == ExitPath::ReturnToLoader);   // no fastmem: the loader as before, lock or not
  CHECK(std::strstr(exit_path_name(ExitPath::AppletExit), "am") != nullptr);
  CHECK(std::strcmp(exit_path_name(ExitPath::ReturnToLoader), "return to the loader") == 0);
}

}  // namespace

int main() {
  locks_once_unlocks_once();
  destructor_unlocks_early_returns();
  token_off();
  lock_failure();
  exit_paths();
  if (g_fail) {
    std::fprintf(stderr, "exit_lock: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("exit_lock: OK\n");
  return 0;
}
