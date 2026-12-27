// app20/host/switch/tests/test_hosting_knobs.cpp -- [v3 stage 4] ruling 69: the Switch's hosting knobs (hosting_knobs.h).
// The shipped build defaults come from ../CMakeLists.txt (read by tests/CMakeLists.txt): F3 BLT2_SWITCH_INET_HOST is ON
// since stage 4 (docs/V3_T2.md §29), F4 BLT2_SWITCH_LAN_HOST is ON since stage 5 (console C3 passed, 5 Nov 2026, PLAN
// 8.1 ruling 90; docs/V3_T2.md §32). The NRO tokens: "inethost" / "lanhost" turn a knob on, "noinethost" / "nolanhost"
// turn it off and win (the way back). The console step for the way back was run in neither C2 nor C3 (a known risk in
// §29 and §32); this test is its desktop stand-in. main_switch.cpp feeds both knobs through hosting_knob().
#include "hosting_knobs.h"

#include <cstdio>

#ifndef BLT2_TEST_INET_DEFAULT
#error "tests/CMakeLists.txt passes the shipped BLT2_SWITCH_INET_HOST default"
#endif
#ifndef BLT2_TEST_LAN_DEFAULT
#error "tests/CMakeLists.txt passes the shipped BLT2_SWITCH_LAN_HOST default"
#endif

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using blt2::switch_host::hosting_knob;

bool inet(bool dflt, const char* nro) { return hosting_knob(dflt, nro, "inethost", "noinethost"); }
bool lan(bool dflt, const char* nro) { return hosting_knob(dflt, nro, "lanhost", "nolanhost"); }

}  // namespace

int main() {
  // the shipped defaults (stage 4, stage 5 / C3): İnternet hosting on, LAN hosting on
  CHECK(BLT2_TEST_INET_DEFAULT == 1);
  CHECK(BLT2_TEST_LAN_DEFAULT == 1);
  const bool di = BLT2_TEST_INET_DEFAULT != 0, dl = BLT2_TEST_LAN_DEFAULT != 0;

  // the shipped NRO names (TEST and live) and hbmenu's argv[0] forms take the build default
  CHECK(inet(di, "sdmc:/switch/octoblast_test/octoblast_test.nro"));
  CHECK(inet(di, "sdmc:/switch/octoblast/octoblast.nro"));
  CHECK(inet(di, "octoblast.nro"));
  CHECK(lan(dl, "sdmc:/switch/octoblast_test/octoblast_test.nro"));
  CHECK(lan(dl, "sdmc:/switch/octoblast/octoblast.nro"));
  CHECK(lan(dl, "octoblast.nro"));
  // the way back: "noinethost" turns the ON default off, also next to other tokens and with '-' / '.' separators
  CHECK(!inet(di, "sdmc:/switch/octoblast_test/octoblast_test_noinethost.nro"));
  CHECK(!inet(di, "sdmc:/switch/octoblast/octoblast-noinethost.nro"));
  CHECK(!inet(di, "sdmc:/switch/octoblast/octoblast_perf.noinethost.nro"));
  CHECK(!inet(di, "sdmc:/switch/octoblast/octoblast_inethost_noinethost.nro"));   // both: "no" wins
  CHECK(!inet(false, "sdmc:/switch/octoblast/octoblast_inethost_noinethost.nro"));
  // the C2 NRO name still works (redundant with the default), and the old OFF build with the token
  CHECK(inet(di, "sdmc:/switch/octoblast_test/octoblast_test_inethost.nro"));
  CHECK(inet(false, "sdmc:/switch/octoblast_test/octoblast_test_inethost.nro"));
  CHECK(!inet(false, "sdmc:/switch/octoblast_test/octoblast_test.nro"));
  // whole words of the file name only: folders and parts of words are no tokens
  CHECK(inet(di, "sdmc:/switch/noinethost/octoblast.nro"));
  CHECK(!inet(false, "sdmc:/switch/inethost/octoblast.nro"));
  CHECK(inet(di, "sdmc:/switch/octoblast/octoblast_xnoinethost.nro"));
  CHECK(!inet(false, "sdmc:/switch/octoblast/octoblast_inethostx.nro"));
  // the LAN way back: "nolanhost" turns the ON default off, also next to other tokens and with '-' / '.' separators
  CHECK(!lan(dl, "sdmc:/switch/octoblast/octoblast_nolanhost.nro"));
  CHECK(!lan(dl, "sdmc:/switch/octoblast_test/octoblast_test_nolanhost.nro"));
  CHECK(!lan(dl, "sdmc:/switch/octoblast/octoblast-nolanhost.nro"));
  CHECK(!lan(dl, "sdmc:/switch/octoblast/octoblast_perf.nolanhost.nro"));
  CHECK(!lan(dl, "sdmc:/switch/octoblast/octoblast_lanhost_nolanhost.nro"));   // both: "no" wins
  CHECK(!lan(true, "sdmc:/switch/octoblast/octoblast_nolanhost.nro"));
  // the C3 NRO name still works (redundant with the default), and the old OFF build with the token
  CHECK(lan(dl, "sdmc:/switch/octoblast_test/octoblast_test_lanhost.nro"));
  CHECK(lan(false, "sdmc:/switch/octoblast_test/octoblast_test_lanhost.nro"));
  CHECK(!lan(false, "sdmc:/switch/octoblast_test/octoblast_test.nro"));
  // whole words of the file name only, for LAN too
  CHECK(lan(dl, "sdmc:/switch/nolanhost/octoblast.nro"));
  CHECK(lan(dl, "sdmc:/switch/octoblast/octoblast_xnolanhost.nro"));
  CHECK(!lan(false, "sdmc:/switch/octoblast/octoblast_lanhostx.nro"));
  // the İnternet tokens never move the LAN knob, and the other way round
  CHECK(lan(dl, "sdmc:/switch/octoblast/octoblast_noinethost.nro"));
  CHECK(!lan(false, "sdmc:/switch/octoblast/octoblast_inethost.nro"));
  CHECK(inet(di, "sdmc:/switch/octoblast/octoblast_nolanhost.nro"));
  CHECK(!inet(false, "sdmc:/switch/octoblast/octoblast_lanhost.nro"));
  CHECK(lan(dl, "sdmc:/switch/octoblast/octoblast_lanhost.nro"));
  // no path: the build default, never a crash
  CHECK(inet(di, nullptr) == di);
  CHECK(lan(dl, nullptr) == dl);

  if (g_fail != 0) {
    std::fprintf(stderr, "hosting_knobs_test: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("hosting_knobs_test: OK (inet default %d, lan default %d)\n", BLT2_TEST_INET_DEFAULT, BLT2_TEST_LAN_DEFAULT);
  return 0;
}
