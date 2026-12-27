// app20/tests/app_tests/test_android_tools.cpp -- [AND-12] the Android test tools' pure parts (android/tools/android_station.py:
// memory rules, serial / package refusals, the `am start -e` command line, frame log -> CSV, the ruling-133 digest comparison)
// run through their own self-test (android/tools/and12_selftest.py). No device, no ROM, no network. This file lives in the
// tests tree (outside every room identity file list) so that ctest runs the self-test without touching app20/CMakeLists.txt.
// Skipped (reported, not failed) where python3 or the android/ folder is not there (a source copy without android/).
#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "test_main.h"
#include "test_util.h"

TEST(android_tools_selftest) {
#if defined(_WIN32)
  std::cout << "  (android tools self-test: skipped on Windows)\n";
#else
  namespace fs = std::filesystem;
  // <repo>/app20/tests/app_tests/test_android_tools.cpp -> <repo>/android/tools/and12_selftest.py
  const fs::path self = fs::path(__FILE__).lexically_normal();
  const fs::path script = self.parent_path().parent_path().parent_path().parent_path() / "android" / "tools" / "and12_selftest.py";
  if (!fs::exists(script)) {
    std::cout << "  (android tools self-test: " << script.string() << " not found: skipped)\n";
    return;
  }
  if (std::system("python3 -c 'import sys' >/dev/null 2>&1") != 0) {
    std::cout << "  (android tools self-test: python3 not found: skipped)\n";
    return;
  }
  const std::string cmd = "python3 -I '" + script.string() + "' > /dev/null";
  const int rc = std::system(cmd.c_str());
  CHECK_EQ(rc, 0);
#endif
}
