// [3.5 SURUM-YAZI] the label beside the version on the main screen: ui/build_stamp.h build_label (std only). The number itself comes from
// cmake/blt2_build_stamp.cmake (tests/ui_host/check_build_stamp.sh); the drawing is checked by `ui_host --label-check`
// (tests/ui_host/check_build_label.sh).
#include "test_main.h"
#include "ui/build_stamp.h"

using namespace blt2;

TEST(surumyazi_label_is_version_then_build_in_brackets) {
  CHECK_EQ(ui::build_label("3.5", "1234"), std::string("3.5 (1234)"));
  CHECK_EQ(ui::build_label("3.5.0", "7"), std::string("3.5.0 (7)"));
  CHECK_EQ(ui::build_label("2.2.0", "99999"), std::string("2.2.0 (99999)"));
}

TEST(surumyazi_label_without_a_build_number_is_the_version_alone) {
  CHECK_EQ(ui::build_label("3.5", ""), std::string("3.5"));   // a tree with neither git nor app20/BUILD_STAMP
  CHECK_EQ(ui::build_label("", ""), std::string(""));
  CHECK_EQ(ui::build_label("", "12"), std::string("(12)"));
}

TEST(surumyazi_label_has_no_translatable_word) {
  // digits, dots, one space and brackets only: nothing for the TR / EN text tables
  const std::string s = ui::build_label("3.5", "1234");
  for (char ch : s) CHECK((ch >= '0' && ch <= '9') || ch == '.' || ch == ' ' || ch == '(' || ch == ')');
}
