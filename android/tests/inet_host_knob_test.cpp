// android/tests/inet_host_knob_test.cpp -- [3.7 Y-ANDKUR] the phone's internet-hosting switch (android/src/android_inet_host.h) on the desk.
// Built and run by android/tools/andkur_hosttest.sh. Exit 0 = every check held.
#include <cstdio>
#include <initializer_list>

#include "../src/android_inet_host.h"

static int g_fail = 0;
#define CHECK(c)                                                       \
  do {                                                                 \
    if (!(c)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++g_fail;                                                        \
    }                                                                  \
  } while (0)

int main() {
  // no test variable (and the live channel, which passes nullptr): the build default
  CHECK(octo::android_inet_host_knob(true, nullptr));
  CHECK(!octo::android_inet_host_knob(false, nullptr));
  CHECK(octo::android_inet_host_knob(true, ""));
  CHECK(!octo::android_inet_host_knob(false, ""));
  // the TEST channel's join-only control and its opposite
  for (const char* off : {"off", "0"}) CHECK(!octo::android_inet_host_knob(true, off));
  for (const char* on : {"on", "1"}) CHECK(octo::android_inet_host_knob(false, on));
  // anything else keeps the build default (a typo never changes the shipped behaviour)
  for (const char* junk : {"OFF", "no", "false", " off", "yes", "2"}) {
    CHECK(octo::android_inet_host_knob(true, junk));
    CHECK(!octo::android_inet_host_knob(false, junk));
  }
  std::printf("inet_host_knob_test: %s (%d failures)\n", g_fail == 0 ? "OK" : "FAIL", g_fail);
  return g_fail == 0 ? 0 : 1;
}
