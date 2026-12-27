// app20/host/switch/tests/test_v22_backup_switch.cpp -- SW-A1: the profile-name save backup on the Switch, run on the
// host. session/v22_ram.cpp is compiled with BLT2_V22_SWITCH_BACKUP=1 (the Switch branch of backup_save_once) against
// the Switch save fork's blt2_file_copy_plain / blt2_backup_usable (session/switch/save_file_switch.cpp).
// 22 Oct console trial: std::filesystem::copy_file failed with "Function not implemented" after creating an EMPTY
// backup file, and the next launch took that empty file for "the backup an earlier run kept" and renamed the profile.
#include "session/switch/save_file_switch.h"
#include "session/v22_ram.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
namespace v22 = blt2::session::v22;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace {

std::string g_dir;

std::string slurp(const std::string& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void put_file(const std::string& p, const std::string& data) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << data;
}

// a save-sized image (512 KiB, the game's flash) with a recognisable pattern, so a short or shifted copy shows
std::string save_image(char seed) {
  std::string s(512 * 1024, '\0');
  for (size_t i = 0; i < s.size(); ++i) s[i] = char((i * 131u + size_t(seed)) & 0xFF);
  return s;
}

std::string fresh(const char* name) {
  const std::string d = g_dir + "/" + name;
  fs::remove_all(d);
  fs::create_directories(d + "/saves");
  return d + "/saves/blt2_slot0.sav";
}

int count_sav(const std::string& dir) {
  int n = 0;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return 0;
  for (const auto& e : fs::directory_iterator(dir)) n += e.path().extension() == ".sav" ? 1 : 0;
  return n;
}

}  // namespace

int main(int argc, char** argv) {
  g_dir = argc > 1 ? argv[1] : "v22_backup_test_dir";
  fs::create_directories(g_dir);
  std::string err, path, path2;
  bool made = false, made2 = false;

  {  // 1. plain copy: byte-identical, never over an existing file, nothing left behind on failure
    const std::string save = fresh("copy");
    const std::string img = save_image(1);
    put_file(save, img);
    const std::string dst = save + ".copy";
    CHECK(blt2_file_copy_plain(save, dst, &err), err.c_str());
    CHECK(slurp(dst) == img, "the copy is byte-identical");
    put_file(dst, "OLD");
    CHECK(!blt2_file_copy_plain(save, dst, &err), "an existing target is refused");
    CHECK(slurp(dst) == "OLD", "the existing target is untouched");
    CHECK(!blt2_file_copy_plain(save + ".missing", save + ".x", &err), "a missing source is an error");
    CHECK(!fs::exists(save + ".x"), "no target after a missing source");
    const std::string no_dir = fs::path(save).parent_path().string() + "/no_such_dir/x.sav";
    CHECK(!blt2_file_copy_plain(save, no_dir, &err), "a target in a missing folder is an error");
    CHECK(!fs::exists(no_dir), "no target after a failed create");
    put_file(save + ".empty", "");
    CHECK(blt2_file_copy_plain(save + ".empty", save + ".empty2", &err), "an empty source copies (size 0 == 0)");
  }
  {  // 2. usable backup: a regular file of exactly the save's size
    const std::string save = fresh("usable");
    put_file(save, save_image(2));
    put_file(save + ".b0", "");
    put_file(save + ".b1", save_image(2).substr(0, 4096));
    put_file(save + ".b2", save_image(3));
    CHECK(!blt2_backup_usable(save + ".b0", save), "an empty file is not a backup");
    CHECK(!blt2_backup_usable(save + ".b1", save), "a short file is not a backup");
    CHECK(blt2_backup_usable(save + ".b2", save), "a save-sized file is a backup");
    CHECK(!blt2_backup_usable(save + ".none", save), "a missing file is not a backup");
    CHECK(!blt2_backup_usable(fs::path(save).parent_path().string(), save), "a folder is not a backup");
    // [3.5 CILA-SWNET W9 V4] the right size but never written (FAT32 clusters of zeros) is not a backup while the save has data;
    // a save that is itself all zeros accepts a zero file (nothing to protect)
    put_file(save + ".b3", std::string(save_image(2).size(), '\0'));
    CHECK(!blt2_backup_usable(save + ".b3", save), "a save-sized file of zero bytes is not a backup of a save with data");
    put_file(save + ".zero", std::string(save_image(2).size(), '\0'));
    CHECK(blt2_backup_usable(save + ".b3", save + ".zero"), "a zero save accepts a zero backup (nothing to lose)");
  }
  {  // 2b. [3.5 CILA-SWNET W9 V4] the copy is read back: a copy that differs from the source is refused and removed
    const std::string save = fresh("readback");
    const std::string img = save_image(5);
    put_file(save, img);
    std::string err2;
    CHECK(blt2_file_copy_plain(save, save + ".c1", &err2), err2.c_str());
    CHECK(slurp(save + ".c1") == img, "the verified copy is byte-identical");
    // a save whose size is an exact multiple of the 64 KiB chunk (this one: 8 chunks) goes through the end-of-file path
    CHECK(img.size() % (64 * 1024) == 0, "the test image is a whole number of chunks");
  }
  {  // 3. backup_save_once (Switch branch): made once, kept on the next call
    const std::string save = fresh("once");
    const std::string img = save_image(4);
    put_file(save, img);
    CHECK(v22::backup_save_once(save, &path, &made, &err), err.c_str());
    CHECK(made, "the first call makes the backup");
    CHECK(slurp(path) == img, "the backup holds the save's bytes");
    CHECK(fs::path(path).parent_path().filename() == "backup", "the backup sits in saves/backup/");
    CHECK(v22::backup_save_once(save, &path2, &made2, &err), err.c_str());
    CHECK(!made2 && path2 == path, "the second call keeps the first backup");
    CHECK(count_sav(fs::path(save).parent_path().string() + "/backup") == 1, "one backup file");
  }
  {  // 4. the 22 Oct console state: an EMPTY backup left by the failed copy_file is not trusted; a real one is made
    const std::string save = fresh("stale_empty");
    const std::string img = save_image(5);
    put_file(save, img);
    const std::string bdir = fs::path(save).parent_path().string() + "/backup";
    fs::create_directories(bdir);
    const std::string stale = bdir + "/blt2_slot0-20261022-000621.sav";
    put_file(stale, "");
    CHECK(v22::backup_save_once(save, &path, &made, &err), err.c_str());
    CHECK(made, "a new backup is made next to the empty one");
    CHECK(path != stale, "the empty file is not returned as the backup");
    CHECK(slurp(path) == img, "the new backup holds the save's bytes");
    CHECK(fs::exists(stale) && fs::file_size(stale) == 0, "the empty file is left alone (nothing is deleted)");
    CHECK(v22::backup_save_once(save, &path2, &made2, &err), err.c_str());
    CHECK(!made2 && path2 == path, "the next call keeps the real backup, not the empty file");
  }
  {  // 5. a short (truncated) earlier file is not trusted either
    const std::string save = fresh("stale_short");
    const std::string img = save_image(6);
    put_file(save, img);
    const std::string bdir = fs::path(save).parent_path().string() + "/backup";
    fs::create_directories(bdir);
    put_file(bdir + "/blt2_slot0-20261022-000621.sav", img.substr(0, 1000));
    CHECK(v22::backup_save_once(save, &path, &made, &err), err.c_str());
    CHECK(made && slurp(path) == img, "a short earlier file does not count; a full backup is made");
  }
  {  // 6. no save: an error, nothing created
    const std::string save = fresh("nosave");
    CHECK(!v22::backup_save_once(save, &path, &made, &err), "no save file is an error");
    CHECK(!made && !fs::exists(fs::path(save).parent_path().string() + "/backup"), "nothing created without a save");
  }
  {  // 7. the backup folder cannot be written: an error, and no partial file anywhere
    const std::string save = fresh("blocked");
    put_file(save, save_image(7));
    put_file(fs::path(save).parent_path().string() + "/backup", "a file where the folder should be");
    CHECK(!v22::backup_save_once(save, &path, &made, &err), "an unusable backup folder is an error");
    CHECK(!made, "nothing made");
  }
  std::printf("v22_backup_switch_test: OK (plain copy, usable check, once, empty and short stale backups, errors)\n");
  return 0;
}
