// app20/ui/test_pill.h -- the version text of the TEST pill on the main screen (std only; no ImGui, so app_tests can include it).
#pragma once

#include <string>

namespace blt2::ui {

// [CILA-UI, VERS-R1] the version the TEST pill on the main screen shows: "3.1" -> "3.1", "2.2.0" -> "2.2" (a third, patch part is dropped;
// the old code cut at the LAST dot, so a two-part version "3.1" read "TEST 3")
inline std::string test_pill_version(const std::string& v) {
  const size_t d1 = v.find('.');
  if (d1 == std::string::npos) return v;
  const size_t d2 = v.find('.', d1 + 1);
  return d2 == std::string::npos ? v : v.substr(0, d2);
}

}  // namespace blt2::ui
