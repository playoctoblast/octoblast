// app20/lansrv/tests/main.cpp -- runs the registered lansrv tests, optionally one suite (argv[1]).
#include <cstring>

#include "test_main.h"

int main(int argc, char** argv) {
  const char* suite = argc > 1 ? argv[1] : nullptr;
  int ran = 0, failed = 0;
  for (const auto& c : lt::registry()) {
    if (suite && std::strcmp(suite, c.suite) != 0) continue;
    const int before = lt::failures();
    c.fn();
    ++ran;
    const bool ok = lt::failures() == before;
    if (!ok) ++failed;
    std::printf("[%s] %s.%s\n", ok ? " ok " : "FAIL", c.suite, c.name);
    std::fflush(stdout);
  }
  std::printf("%d test(s), %d failed\n", ran, failed);
#if defined(_WIN32)
  // [3.7 X-ARAC, H-243] test_server.cpp's cases use POSIX sockets, so on Windows the suite "server" has none: 77 = "skipped"
  // for CTest (SKIP_RETURN_CODE). Every other suite, and every other system, still fails when nothing ran.
  if (ran == 0 && suite && std::strcmp(suite, "server") == 0) return 77;
#endif
  return failed == 0 && ran > 0 ? 0 : 1;
}
