// app20/tests/app_tests/main.cpp -- runs every registered TEST, optionally filtered by substring.
// Tests named conformance_* talk to a real blt2-server on 127.0.0.1 (ports 26791/26792): they run only when the
// filter names them (`app_tests conformance`) or BLT2_CONFORMANCE=1 is set, so plain `ctest` stays offline.
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "test_main.h"

int main(int argc, char** argv) {
#ifdef BLT2_TEST_BUILD_DIR
  // [3.7 M-PARTI2 MP-1] a ccache build (CCACHE_BASEDIR) compiles with __FILE__ relative to the build folder: run from there, as
  // `cd BUILD && ./app_tests` always did, so the tests that read the sources by their own path find them from any folder
  if (!std::filesystem::path(__FILE__).is_absolute()) {
    std::error_code ec;
    std::filesystem::current_path(BLT2_TEST_BUILD_DIR, ec);
  }
#endif
  const char* filter = argc > 1 ? argv[1] : nullptr;
  const char* conf_env = std::getenv("BLT2_CONFORMANCE");
  const bool conformance = conf_env != nullptr && std::strcmp(conf_env, "1") == 0;
  int ran = 0, failed_cases = 0;
  for (const auto& c : blt2::test::registry()) {
    if (filter != nullptr && std::strstr(c.name, filter) == nullptr) continue;
    if (filter == nullptr && !conformance && std::strncmp(c.name, "conformance_", 12) == 0) continue;
    const int before = blt2::test::failures();
    c.fn();
    ++ran;
    const bool ok = blt2::test::failures() == before;
    if (!ok) ++failed_cases;
    std::printf("[%s] %s\n", ok ? " ok " : "FAIL", c.name);
    std::fflush(stdout);
  }
  std::printf("%d test(s), %d failed\n", ran, failed_cases);
  return failed_cases == 0 && ran > 0 ? 0 : 1;
}
