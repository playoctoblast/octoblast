// ios/app/src/setup_stage.h -- Q-IOS1: the game file the player picked for Kurulum, copied into the app's own folder
// (<Library/Application Support>/setup/). The iOS twin of android's SetupFiles.java, in plain C++ so that a test on the Mac runs it
// (ios/tests/setup_stage_test.cpp); no Foundation, no SDL.
//
// Nothing is judged here: the copies go to the app's shared Kurulum (app/setup.cpp: by content, the same cards as a drop or a pick on
// the desktop). A copy is written to a temporary name and renamed into place, so a cancelled, failed or disk-full copy never leaves half
// a file under a real name, and never harms the file accepted before. Copies the settings no longer name are removed at the next pick,
// except the previous pick's (a wrong file can still be on show on its row). A file above the largest DS card (512 MiB) is not copied: a
// sparse placeholder of its size with only the first megabyte keeps the right card ("too big") without filling the device.
//
// relocate: iOS gives the app's container a new path with every install (the weekly re-sign included), and the settings hold the
// accepted file's absolute path. relocate_setup_path() turns a path into .../setup/<name> of an older container into this container's.
// [3.7 Q-CILA2 H-464] The same for a file the player put into the app's own folders by hand (Documents/blt2.nds through the Files app): a
// missing path of the shape .../Containers/Data/Application/<UUID>/{Documents,Library}/<rest> is looked up at <rest> under this container.
// Any other path is left alone. Only the path changes: the shared Kurulum checks the file (size, time, SHA-1) as before.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace octo_setup {

constexpr int64_t kCopyMax = int64_t(512) << 20;   // app/app_api.h kRomMaxSize
constexpr int64_t kHead = 1 << 20;

struct Source {
  std::string path;   // readable now
  std::string name;   // the name the player saw ("" = the path's last part)
};

struct Result {
  std::vector<std::string> paths;   // the copies, in the order given
  int failed = 0;
  bool no_space = false;            // at least one failed because the device is full
};

// letters, digits, dot, dash, underscore only; never a leading dot; at most 64 characters (the tail kept)
std::string safe_name(const std::string& n);

// the string value of `key` in a flat JSON object's text; false: no such key, not a string, or not readable
bool json_string(const std::string& text, const std::string& key, std::string* value, size_t* begin = nullptr, size_t* end = nullptr);

// "Documents/..." or "Library/..." of a path inside some app data container; "" = not such a path (or one with "", "." or ".." parts)
std::string container_tail(const std::string& path);

// the settings text with a stale container path of rom_path replaced ("" = nothing to change)
std::string relocate_setup_path(const std::string& settings_text, const std::string& setup_dir);

class Stage {
 public:
  Stage(std::string setup_dir, std::string settings_file) : dir_(std::move(setup_dir)), settings_(std::move(settings_file)) {}
  // at every start: the settings' path follows the container; the copies the settings do not name are removed
  void at_start();
  Result stage(const std::vector<Source>& files);
  void set_test_fail_after(int64_t bytes) { test_fail_after_ = bytes; }   // tests: the copy fails as a full disk after so many bytes (-1 = off)

 private:
  std::set<std::string> referenced(bool* unreadable) const;
  void prune(const std::set<std::string>& keep);
  std::string target(const std::string& name, const std::set<std::string>& keep, const std::set<std::string>& now) const;
  int copy_one(const Source& s, const std::set<std::string>& keep, const std::set<std::string>& now, std::string* out);   // 0 or errno

  std::string dir_, settings_;
  std::set<std::string> last_;
  int64_t test_fail_after_ = -1;
  unsigned tmp_seq_ = 0;
};

}  // namespace octo_setup
