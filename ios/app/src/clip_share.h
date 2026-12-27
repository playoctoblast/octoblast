// ios/app/src/clip_share.h -- [3.7 Q-IOS4] which video file the iPhone / iPad may hand to the share sheet (the twin of ics_share.h) or move into
// Photos (ios_photos.mm). ios_main.mm uses it before it builds a URL. Header only, std + POSIX.
//
// A path is handed over only when it is <data root>/clips/<name> exactly, <name> being what the app itself gives a finished video
// (app/replay/clip_window.h file_name_ok: [A-Za-z0-9_-]{1,120} + ".mp4"), directly inside the app's own clips folder; and, for the file
// itself (clip_share_file_ok), a regular file that is not a symbolic link, inside a clips folder that is not a link either. No ".." part, no
// second slash, no other name or folder: a hostile or confused caller cannot make the share sheet offer any other file of the app (the save,
// the game file, a recording, the settings). A video still being written is never offered: the app asks only for a finished one.
#pragma once

#include <sys/stat.h>

#include <string>

namespace blt2::host {

inline bool clip_share_name_ok(const std::string& name) {
  constexpr size_t kExt = 4;   // ".mp4"
  if (name.size() < 1 + kExt || name.size() > 120 + kExt || name.compare(name.size() - kExt, kExt, ".mp4") != 0) return false;
  for (size_t i = 0; i + kExt < name.size(); ++i) {
    const char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  }
  return true;
}

// the path rule alone (no file system)
inline bool clip_share_path_ok(const std::string& path, const std::string& data_root) {
  if (data_root.empty() || path.empty()) return false;
  std::string root = data_root;
  while (root.size() > 1 && root.back() == '/') root.pop_back();
  const std::string dir = root + "/clips/";
  if (path.size() <= dir.size() || path.compare(0, dir.size(), dir) != 0) return false;
  return clip_share_name_ok(path.substr(dir.size()));
}

// the path rule, then the file system: the clips folder and the file are what they look like (no link), the file is a finished regular file
inline bool clip_share_file_ok(const std::string& path, const std::string& data_root) {
  if (!clip_share_path_ok(path, data_root)) return false;
  struct stat st {};
  const std::string dir = path.substr(0, path.rfind('/'));
  if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
  if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
  return true;
}

// [3.7 P-GALERI2] is the share sheet of a video still up (the file may not go yet)? The owner of the sheet (ios_main.mm) sets `up` and asked_at
// when it asks for one, `shown` and `done` from the system's two answers; busy() reads the screen. It never stays true by itself: a sheet that
// did not appear within kNever is given up (no system answer comes for it), and one closed by code, which calls no handler, after kGone.
struct SheetWatch {
  static constexpr double kNever = 8.0, kGone = 2.0;   // seconds
  bool up = false, shown = false, done = false;
  double asked_at = 0, gone_at = 0;
  // on = the sheet is on the screen; over = something is where it was (an activity's own page: a cancelled one returns to the sheet)
  bool busy(bool on, bool over, double now) {
    if (!up) return false;
    if (on) {
      shown = true;
      gone_at = 0;
      return true;
    }
    if (done) return up = false;
    if (!shown) return up = now - asked_at <= kNever;
    if (over) {
      gone_at = 0;
      return true;
    }
    if (gone_at == 0) gone_at = now;
    return up = now - gone_at <= kGone;
  }
};

}  // namespace blt2::host
