// [CILA-UI] small checks of the 3.5 UI polish batch (docs/v35/CILA-UI.md): the TEST pill's version text (VERS-R1).
#include "test_main.h"
#include "ui/test_pill.h"

using namespace blt2;

// VERS-R1: the TEST pill on the main screen showed "TEST 3" for version "3.1" (it cut at the LAST dot); it follows the real version now
TEST(cilaui_test_pill_version_follows_the_real_version) {
  CHECK_EQ(ui::test_pill_version("3.1"), std::string("3.1"));
  CHECK_EQ(ui::test_pill_version("3.5"), std::string("3.5"));
  CHECK_EQ(ui::test_pill_version("3.5.1"), std::string("3.5"));
  CHECK_EQ(ui::test_pill_version("2.2.0"), std::string("2.2"));
  CHECK_EQ(ui::test_pill_version("4"), std::string("4"));
  CHECK_EQ(ui::test_pill_version(""), std::string(""));
}
