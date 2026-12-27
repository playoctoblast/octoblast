// app20/tests/app_tests/test_y_cila.cpp -- [3.7 Y-CILA] the SDL-free decisions of the sprint Y polish (host/common/input_kind.h):
//   * Y-MOB-1: in a match a player's game buttons do not pick the hints' glyphs; menus, the select hold (menu), L3 and the Son An key do;
//   * Y-MOB-2 / Y-MOB-3: on Android the Java side's report (a real, alphabetic, non-gamepad keyboard attached now) decides the keyboard page,
//     following plugging and unplugging; the first-key latch only counts until that report.
#include "host/common/input_kind.h"
#include "test_main.h"

using namespace blt2;

TEST(y_cila_pad_press_drives_ui) {
  // outside a match every press picks the glyphs (the pad navigating the menus)
  CHECK(host::pad_press_drives_ui(false, false, false));
  CHECK(host::pad_press_drives_ui(false, false, true));
  // in a match: a game button (to the session) does not; the select hold (also sent to the game) does; a host key (L3, Son An) does
  CHECK(!host::pad_press_drives_ui(true, true, false));
  CHECK(host::pad_press_drives_ui(true, true, true));
  CHECK(host::pad_press_drives_ui(true, false, false));
}

TEST(y_cila_hardware_keyboard_present) {
  // no report from the Java side yet (and every non-Android platform): Y-MOBIL's first-key latch
  CHECK(!host::hardware_keyboard_present(-1, false));
  CHECK(host::hardware_keyboard_present(-1, true));
  // the Java side's report wins both ways: unplugged after a key press -> no page (Y-MOB-2); a floating on-screen keyboard or an
  // arrow-sending pad latched the key flag but no keyboard device is attached -> no page (Y-MOB-3); attached but never pressed -> page
  CHECK(!host::hardware_keyboard_present(0, true));
  CHECK(!host::hardware_keyboard_present(0, false));
  CHECK(host::hardware_keyboard_present(1, false));
  CHECK(host::hardware_keyboard_present(1, true));
  // the shared state starts at "no report"
  CHECK_EQ(host::g_hw_keyboard_state.load(), -1);
}
