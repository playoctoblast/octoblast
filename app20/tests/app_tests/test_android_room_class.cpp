// app20/tests/app_tests/test_android_room_class.cpp -- [AND-ID] the room-class decision of android/android_room_class.cmake (when the
// Android app may present the desktop room identity) checked case by case by android/tools/andid_room_class_selftest.py: the pinned
// tree is a member; a changed or extra core patch, an Android-only patch folder, the gl renderer, another ABI, the JIT off and the
// fm1 (fastmem) test build are not; fm1 on the live channel does not configure. No device, no ROM, no network. In the tests tree
// (outside every room identity file list), as test_android_tools.cpp. Skipped (reported, not failed) without python3 / android/.
#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "test_main.h"
#include "test_util.h"

TEST(android_room_class_selftest) {
#if defined(_WIN32)
  std::cout << "  (android room class self-test: skipped on Windows)\n";
#else
  namespace fs = std::filesystem;
  const fs::path self = fs::path(__FILE__).lexically_normal();
  const fs::path script =
      self.parent_path().parent_path().parent_path().parent_path() / "android" / "tools" / "andid_room_class_selftest.py";
  if (!fs::exists(script)) {
    std::cout << "  (android room class self-test: " << script.string() << " not found: skipped)\n";
    return;
  }
  if (std::system("python3 -c 'import sys' >/dev/null 2>&1") != 0) {
    std::cout << "  (android room class self-test: python3 not found: skipped)\n";
    return;
  }
  const std::string cmd = "python3 -I '" + script.string() + "' > /dev/null";
  const int rc = std::system(cmd.c_str());
  CHECK_EQ(rc, 0);
#endif
}
