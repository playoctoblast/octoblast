// ios/app/src/ics_share.h -- [3.5 EVT-2] the one rule of the phones' calendar-file hand-off that does not need a phone: which
// path may be handed over. iOS (ios_main.mm, the share sheet) uses it before it builds a URL; the Android side applies the same rule in
// Java (OctoblastActivity.shareCalendarFile, CalendarProvider). Header only, std only.
//
// A path is handed over only when it is <data root>/events/octoblast-<8 lower-case hex>.ics exactly: the name the app itself gives the
// file (app/events/event_time.cpp `ics_file_name`), directly inside the app's own events folder. No ".." part, no second slash, no
// other name: a hostile or confused caller cannot make the share sheet offer any other file of the app.
#pragma once

#include <string>

namespace blt2::host {

inline bool calendar_share_path_ok(const std::string& path, const std::string& data_root) {
  if (data_root.empty() || path.empty()) return false;
  std::string root = data_root;
  while (root.size() > 1 && root.back() == '/') root.pop_back();
  const std::string dir = root + "/events/";
  constexpr size_t kName = 10 + 8 + 4;   // "octoblast-" + 8 hex + ".ics"
  if (path.size() != dir.size() + kName || path.compare(0, dir.size(), dir) != 0) return false;
  const std::string name = path.substr(dir.size());
  if (name.compare(0, 10, "octoblast-") != 0 || name.compare(18, 4, ".ics") != 0) return false;
  for (size_t i = 10; i < 18; ++i) {
    const char c = name[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

}  // namespace blt2::host
