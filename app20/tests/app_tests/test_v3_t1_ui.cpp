// app20/tests/app_tests/test_v3_t1_ui.cpp -- [v3 T1] F1 (ruling 69) UI contract: UiOkWait::countdown_s is -1 (no
// countdown) unless the session fills it, and it travels with the whole struct, as both hosts copy read_ok_wait's output
// into UiMatch::ok_wait (host/desktop/host_loop.cpp, host/switch/main_switch.cpp). The card itself is checked by the
// ui_host states match_countdown_*.json (docs/V3_T1.md, track C).
#include "test_main.h"
#include "ui/ui_input.h"

using namespace blt2;

TEST(v3_t1_ok_wait_countdown_defaults_off) {
  const UiOkWait o;
  CHECK(!o.active);
  CHECK(o.countdown_s == -1.0f);
  const UiMatch m;
  CHECK(m.ok_wait.countdown_s == -1.0f);
  UiOkWait c;
  c.active = true;
  c.countdown_s = 2.5f;
  UiMatch m2;
  m2.ok_wait = c;   // what the hosts do with read_ok_wait's result
  CHECK(m2.ok_wait.active && m2.ok_wait.countdown_s == 2.5f);
  c = UiOkWait{};   // what session_api.h's default read_ok_wait and the stub write first
  CHECK(c.countdown_s == -1.0f && !c.active);
}
