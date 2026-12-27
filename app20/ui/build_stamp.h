// app20/ui/build_stamp.h -- [3.5 SURUM-YAZI] the build number beside the version on the main screen (std only; no ImGui).
//
// build_stamp_number() / build_stamp_hash() are the values cmake/blt2_build_stamp.cmake wrote into the generated header at configure
// time (commit count and short hash of the checked-out commit; "" when the tree has no git and no app20/BUILD_STAMP). They are defined
// in build_stamp.cpp, part of blt2_ui; the header itself is std only so app_tests can check build_label() without linking the UI.
// The version text is NOT kept here: it is UiIdentity::version (AppConfig::version), the single source. Nothing in this file is an
// identity input (ui/ is outside both identity lists) and the label has no translatable word: digits and punctuation only.
#pragma once

#include <string>

namespace blt2::ui {

std::string build_stamp_number();   // "1234" or ""
std::string build_stamp_hash();     // "abc1234" or ""

// "3.5 (1234)"; the version alone when there is no build number (a tree without git and without BUILD_STAMP)
inline std::string build_label(const std::string& version, const std::string& build) {
  if (build.empty()) return version;
  if (version.empty()) return "(" + build + ")";
  return version + " (" + build + ")";
}

}  // namespace blt2::ui
