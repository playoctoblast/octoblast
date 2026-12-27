// app20/host/switch/tests/test_controller_screen.cpp -- [3.7 X-KONSOL H-118] controller_screen.h with a stand-in for the system's
// controller screen that stays up for a while: in a game that cannot pause the caller goes on at once and one screen opens; elsewhere the
// caller waits, as up to 3.6. And the build: the wrap's line and the function SDL really calls.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

#include "controller_screen.h"

namespace cs = blt2::switch_host::controller_screen;

#define CHECK(c, msg)                                                             \
  do {                                                                            \
    if (!(c)) {                                                                   \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);        \
      std::exit(1);                                                               \
    }                                                                             \
  } while (0)

namespace {
using Clock = std::chrono::steady_clock;
double secs(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
void ms(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }
}  // namespace

int main() {
  std::atomic<int> shown{0};
  std::atomic<bool> close_it{false};
  auto screen = [&] {
    ++shown;
    while (!close_it) ms(2);
    return 5;
  };
  // the menus, a room's lobby, a single-player game: the caller stands still until it closes and gets its result
  close_it = false;
  std::thread closer([&] { ms(300); close_it = true; });
  auto t0 = Clock::now();
  CHECK(cs::request(screen) == 5 && secs(t0) >= 0.28, "without a running room game: as before");
  closer.join();
  CHECK(shown == 1 && !cs::open(), "closed");

  // a room's game: the caller goes on
  close_it = false;
  cs::set_beside(true);
  t0 = Clock::now();
  CHECK(cs::request(screen) == 0, "SDL gets its answer");
  CHECK(secs(t0) < 0.1, "at once");
  ms(50);
  CHECK(cs::open() && shown == 2, "the screen is up");
  int frames = 0;   // 5 s of a game: its frames run, and the pads that change while the player chooses open nothing more
  for (t0 = Clock::now(); secs(t0) < 5.0; ++frames) {
    if (frames % 60 == 30) CHECK(cs::request(screen) == 0, "a change while the screen is up");
    ms(16);
  }
  CHECK(frames > 200 && shown == 2, "one screen, the frames went on");
  close_it = true;
  while (cs::open()) ms(1);
  CHECK(cs::request(screen) == 0 && shown == 2, "the choice itself, read right after: no second screen");
  ms(int(cs::kQuietAfterS * 1000) + 100);
  close_it = false;
  CHECK(cs::request(screen) == 0, "a later change");
  ms(50);
  CHECK(shown == 3 && cs::open(), "opens it again");
  // the game ends while it is up: no second one from the menus either, and the app's end waits for it
  cs::set_beside(false);
  CHECK(cs::request(screen) == 0 && shown == 3, "still one");
  std::thread later([&] { ms(200); close_it = true; });
  t0 = Clock::now();
  cs::shutdown();
  CHECK(secs(t0) >= 0.15 && !cs::open(), "the app's end waited for the thread");
  later.join();

  std::ifstream f(BLT2_TEST_SWITCH_CMAKELISTS);
  std::stringstream ss;
  ss << f.rdbuf();
  CHECK(ss.str().find("--wrap=hidLaShowControllerSupportForSystem") != std::string::npos, "the build wraps SDL's call");
  std::printf("test_controller_screen: all checks passed.\n");
  return 0;
}
