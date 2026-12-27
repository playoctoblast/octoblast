// app20/tests/app_tests/test_storage.cpp -- launcher/src/storage.rs tests, ported one-to-one (names kept).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "app/internal.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using blt2::test::entries;
using blt2::test::S;
using blt2::test::Scratch;
using blt2::test::write_file;
namespace fs = std::filesystem;

namespace {

// an app layout: <root>/<..>/Contents/Resources with rom/
fs::path fake_resources(const fs::path& root) {
  const fs::path r = root / "Bomberman Land Touch! 2.app" / "Contents" / "Resources";
  fs::create_directories(r / "rom");
  return r;
}

Facts f(bool translocated, bool bundle_has_saves, bool bundle_writable, bool user_has_saves) {
  Facts x;
  x.translocated = translocated;
  x.bundle_has_saves = bundle_has_saves;
  x.bundle_writable = bundle_writable;
  x.user_has_saves = user_has_saves;
  return x;
}

bool is(const std::pair<Location, Reason>& got, Location l, Reason r) { return got.first == l && got.second == r; }

// [PKG-10] the tests ported from storage.rs pin the 2.x rule F10, so they hold in both builds; the v3 rule's own tests
// are below ("v3_...")
constexpr BundleRule K2 = BundleRule::KeepSaves;
constexpr BundleRule K3 = BundleRule::Never;

[[maybe_unused]] bool running_as_root() {
#if defined(_WIN32)
  return false;
#else
  return geteuid() == 0;
#endif
}

}  // namespace

TEST(decision_table) {
  // F10: a bundle without saves -> user folder, writable or not
  CHECK(is(decide(f(false, false, true, false), K2), Location::UserData, Reason::BundleHasNoSaves));
  CHECK(is(decide(f(false, false, false, false), K2), Location::UserData, Reason::BundleHasNoSaves));
  // translocated -> user folder, whatever else holds
  for (bool a : {false, true}) {
    for (bool b : {false, true}) {
      for (bool c : {false, true}) CHECK(is(decide(f(true, a, b, c), K2), Location::UserData, Reason::Translocated));
    }
  }
  // the user's own install: saves in a writable bundle stay there, even when the user folder has saves too
  CHECK(is(decide(f(false, true, true, false), K2), Location::Bundle, Reason::BundleHasSaves));
  CHECK(is(decide(f(false, true, true, true), K2), Location::Bundle, Reason::BundleHasSaves));
  // a friend who moved the app after a translocated first run
  CHECK(is(decide(f(false, false, true, true), K2), Location::UserData, Reason::UserDataHasSaves));
  // saves in a bundle that cannot be written: the game must be able to save, so the user folder (nothing is copied)
  CHECK(is(decide(f(false, true, false, false), K2), Location::UserData, Reason::NotWritable));
}

TEST(translocation_is_recognised_by_path) {
  CHECK(is_translocated("/private/var/folders/x1/abc/T/AppTranslocation/0F1E2D3C/d/Bomberman Land Touch! 2.app/Contents/Resources"));
  CHECK(!is_translocated("/Applications/Bomberman Land Touch! 2.app/Contents/Resources"));
  CHECK(!is_translocated("/Users/a/NotAppTranslocation/x"));
}

TEST(writable_bundle_without_saves_uses_the_user_folder) {
  // F10: the shared build moved to Applications before its first launch: writable, no saves -> nothing may be
  // written into it
  Scratch s("writable");
  const fs::path base = fake_resources(s.dir);
  const fs::path user = s.dir / "user";
  DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleHasNoSaves);
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK_EQ(d.root, S(user));
  CHECK_EQ(d.logs, S(user / "logs"));
  CHECK(fs::is_directory(user / "saves"));
  // the probe leaves nothing behind in the app
  CHECK(entries(base) == std::vector<std::string>{"rom"});
  // an empty saves folder in the app (no *.sav) changes nothing
  fs::create_directories(base / "saves");
  d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleHasNoSaves);
  CHECK(entries(base / "saves").empty());
}

TEST(windows_user_folder_is_appdata) {
  const auto env = test::env_of({{"APPDATA", "C:/Users/fr/AppData/Roaming"}, {"HOME", "/home/fr"}});
  CHECK_EQ(user_data_dir_for(Os::Windows, env).value_or("<none>"),
           S(fs::u8path("C:/Users/fr/AppData/Roaming") / kAppDirName));
  // no APPDATA (or an empty one): no user folder, never HOME on Windows
  CHECK(!user_data_dir_for(Os::Windows, test::env_of({})).has_value());
  CHECK(!user_data_dir_for(Os::Windows, test::env_of({{"APPDATA", ""}, {"HOME", "/home/fr"}})).has_value());
  CHECK_EQ(user_data_dir_for(Os::MacOs, env).value_or("<none>"),
           S(fs::u8path("/home/fr") / "Library" / "Application Support" / kAppDirName));
}

TEST(windows_zip_folder_without_saves_stays_untouched) {
  // W1: the zip extracted to Downloads is writable and holds no save (the exe folder is the "bundle"): saves,
  // settings and logs go to the user folder and nothing is written next to the exe
  Scratch s("winzip");
  const fs::path base = s.dir / "Downloads" / "BLT2-windows-x64";
  fs::create_directories(base / "rom");
  for (const char* name : {"Bomberman Land Touch 2.exe", "nds_runner.exe", "blt2-server.exe", "SDL2.dll"}) write_file(base / name, "x");
  const auto before = entries(base);
  const fs::path user = s.dir / "AppData" / "Roaming" / kAppDirName;
  DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleHasNoSaves);
  CHECK_EQ(d.root, S(user));
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK_EQ(d.logs, S(user / "logs"));
  CHECK(entries(base) == before);
  // a friend who put saves next to the exe keeps them there
  fs::create_directories(base / "saves");
  write_file(base / "saves" / "blt2_slot0.sav", "SAVE");
  d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::Bundle && d.reason == Reason::BundleHasSaves);
  CHECK_EQ(d.saves, S(base / "saves"));
}

TEST(existing_saves_in_the_bundle_stay_in_the_bundle) {
  Scratch s("bundle-saves");
  const fs::path base = fake_resources(s.dir);
  fs::create_directories(base / "saves");
  write_file(base / "saves" / "blt2_slot0.sav", "SAVE");
  const fs::path user = s.dir / "user";
  fs::create_directories(user / "saves");
  write_file(user / "saves" / "blt2_slot0.sav", "OTHER");
  const DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::Bundle && d.reason == Reason::BundleHasSaves);
  CHECK_EQ(d.saves, S(base / "saves"));
  // nothing moved or copied, no probe left behind
  CHECK_EQ(test::read_file(base / "saves" / "blt2_slot0.sav"), std::string("SAVE"));
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("OTHER"));
  CHECK(entries(base / "saves") == std::vector<std::string>{"blt2_slot0.sav"});
}

TEST(read_only_bundle_uses_the_user_folder) {
#if defined(_WIN32)
  return;   // #[cfg(unix)] in the Rust test
#else
  Scratch s("readonly");
  const fs::path base = fake_resources(s.dir);
  fs::permissions(base, fs::perms::owner_read | fs::perms::owner_exec | fs::perms::group_read | fs::perms::group_exec |
                            fs::perms::others_read | fs::perms::others_exec);
  if (probe_writable(S(base)) || running_as_root()) {
    // running as root: permissions do not apply, nothing to test (as the Rust test)
    std::fprintf(stderr, "  (read_only_bundle_uses_the_user_folder: running as root, permissions do not apply)\n");
    return;
  }
  const fs::path user = s.dir / "user";
  DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleHasNoSaves);
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK_EQ(d.logs, S(user / "logs"));
  CHECK_EQ(d.root, S(user));
  CHECK(fs::is_directory(user / "saves"));
  CHECK(!fs::exists(base / "saves"));
  // a read-only saves folder that already holds saves: same answer, and the bundle's saves are left alone
  fs::permissions(base, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
  fs::create_directories(base / "saves");
  write_file(base / "saves" / "blt2_slot0.sav", "SAVE");
  fs::permissions(base / "saves", fs::perms::owner_read | fs::perms::owner_exec);
  d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData);
  CHECK(!fs::exists(user / "saves" / "blt2_slot0.sav"));
#endif
}

TEST(translocated_bundle_uses_the_user_folder) {
  Scratch s("transloc");
  // writable here, but the path says translocated
  const fs::path base = fake_resources(s.dir / "AppTranslocation" / "0F1E2D3C" / "d");
  const fs::path user = s.dir / "user";
  const DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::Translocated);
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK(!fs::exists(base / "saves"));
}

TEST(saves_already_in_the_user_folder_are_kept_there) {
  Scratch s("sticky");
  const fs::path base = fake_resources(s.dir);
  const fs::path user = s.dir / "user";
  fs::create_directories(user / "saves");
  write_file(user / "saves" / "blt2_slot0.sav", "SAVE");
  const DataDirs d = resolve_data_dirs(S(base), S(user), K2);
  CHECK(d.location == Location::UserData && d.reason == Reason::UserDataHasSaves);
  CHECK(!fs::exists(base / "saves"));
}

TEST(no_user_folder_keeps_the_bundle) {
  Scratch s("nouser");
  const fs::path base = fake_resources(s.dir / "AppTranslocation" / "1" / "d");
  const DataDirs d = resolve_data_dirs(S(base), std::nullopt, K2);
  CHECK(d.location == Location::Bundle && d.reason == Reason::NoUserFolder);
}

TEST(has_saves_wants_a_sav_file) {
  Scratch s("hassaves");
  CHECK(!has_saves(S(s.dir / "missing")));
  CHECK(!has_saves(S(s.dir)));
  write_file(s.dir / "notes.txt", "x");
  CHECK(!has_saves(S(s.dir)));
  fs::create_directories(s.dir / "dir.sav");
  CHECK(!has_saves(S(s.dir)));
  write_file(s.dir / "BLT2_SLOT0.SAV", "x");
  CHECK(has_saves(S(s.dir)));
  // [R1-CR-2] "cannot be listed" is told apart from "no saves": a missing folder or a file is just no saves
  bool cannot = true;
  CHECK(!has_saves(S(s.dir / "missing"), &cannot));
  CHECK(!cannot);
  CHECK(!has_saves(S(s.dir / "notes.txt"), &cannot));
  CHECK(!cannot);
  CHECK(has_saves(S(s.dir), &cannot));
  CHECK(!cannot);
#if !defined(_WIN32)
  if (running_as_root()) return;
  fs::create_directories(s.dir / "locked");
  write_file(s.dir / "locked" / "blt2_slot0.sav", "x");
  fs::permissions(s.dir / "locked", fs::perms::none);
  CHECK(!has_saves(S(s.dir / "locked"), &cannot));
  CHECK(cannot);
  fs::permissions(s.dir / "locked", fs::perms::owner_all);
#endif
}

// ---- U3 additions (not in the Rust suite) ----

TEST(u3_reason_codes_and_config_dir) {
  CHECK_EQ(std::string(reason_code(Reason::NotWritable)), std::string("bundle_not_writable"));
  CHECK_EQ(std::string(reason_code(Reason::Override)), std::string("BLT2_CONFIG_DIR"));
  const DataDirs d = DataDirs::config_dir("/tmp/x");
  CHECK(d.location == Location::ConfigDir && d.reason == Reason::Override);
  CHECK_EQ(d.settings, S(fs::u8path("/tmp/x") / "launcher_settings.json"));
  CHECK_EQ(user_data_dir_for(Os::Switch, test::env_of({})).value_or(""), std::string("sdmc:/switch/blt2"));
  CHECK_EQ(user_data_dir_for(Os::Linux, test::env_of({{"HOME", "/home/a"}})).value_or(""),
           S(fs::u8path("/home/a") / ".local" / "share" / kAppDirName));
  CHECK_EQ(display_path_for("/home/a/x/y", test::env_of({{"HOME", "/home/a"}}), false), std::string("~/x/y"));
  CHECK_EQ(display_path_for("/home/ab/x", test::env_of({{"HOME", "/home/a"}}), false), std::string("/home/ab/x"));
  CHECK_EQ(display_path_for("/home/a/x", test::env_of({{"HOME", "/home/a"}}), true), std::string("/home/a/x"));
}

// ---- [v3 polish round 1, PKG-10] the v3 rule: never the app's own folder; its saves are copied out once ----

namespace {

// every regular file under `d` (relative path -> content), for "nothing in the app changed"
std::vector<std::pair<std::string, std::string>> tree(const fs::path& d) {
  std::vector<std::pair<std::string, std::string>> v;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file()) continue;
    // W3-2: the import lock file is held with LockFileEx while an import runs, which is mandatory on Windows: its content
    // (always empty) is not read, only its presence is recorded
    const bool lock_file = S(it->path().filename()) == kImportLockName;
    v.emplace_back(it->path().lexically_relative(d).generic_u8string(), lock_file ? std::string() : test::read_file(it->path()));
  }
  std::sort(v.begin(), v.end());
  return v;
}

bool ends_with(const std::string& n, const std::string& suffix) {
  return n.size() > suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// a temporary file of the import ([R1-CR-3] complete, or a "-part" being written), or [RV-PL1-1] an earlier build's marker
bool has_import_temp(const fs::path& d) {
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    const std::string n = S(it->path().filename());
    if (ends_with(n, ".blt2-import") || ends_with(n, ".blt2-import-part")) return true;
    if (n == kImportPendingName) return true;
  }
  return false;
}

// [R1-CR-3] the import's files under `d` whose names end with `suffix`, with their content
std::vector<std::pair<std::string, std::string>> import_files_of(const fs::path& d, const std::string& suffix) {
  std::vector<std::pair<std::string, std::string>> v;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(d, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (it->is_regular_file() && ends_with(S(it->path().filename()), suffix)) {
      v.emplace_back(it->path().lexically_relative(d).generic_u8string(), test::read_file(it->path()));
    }
  }
  std::sort(v.begin(), v.end());
  return v;
}

// a Windows v3 folder (the exe folder is the base dir) that a player filled by hand: saves, a backup, settings files
fs::path v3_folder_with_saves(const fs::path& root) {
  const fs::path base = root / "Downloads" / "Octoblast";
  fs::create_directories(base / "saves" / "backup");
  for (const char* name : {"Octoblast.exe", "SDL2.dll"}) write_file(base / name, "x");
  write_file(base / "saves" / "blt2_slot0.sav", std::string("SAVE\0\x01\xFF", 7));   // binary, with a NUL
  write_file(base / "saves" / "backup" / "blt2_slot0-20261101-120000.sav", "OLD");
  write_file(base / "launcher_settings.json", "{\"player_name\": \"Ayşe\"}");
  write_file(base / "input_config.json", "{}");
  return base;
}

}  // namespace

TEST(v3_bundle_rule_is_the_build_option) {
  CHECK(kBundleRule == (kV3Setup ? BundleRule::Never : BundleRule::KeepSaves));
  CHECK_EQ(std::string(reason_code(Reason::BundleSavesCopied)), std::string("bundle_saves_copied"));
  CHECK_EQ(std::string(reason_code(Reason::BundleSavesNotCopied)), std::string("bundle_saves_not_copied"));
}

TEST(v3_decision_table_never_the_bundle) {
  for (bool t : {false, true}) {
    for (bool bs : {false, true}) {
      for (bool bw : {false, true}) {
        for (bool us : {false, true}) {
          const auto got = decide(f(t, bs, bw, us), K3);
          CHECK(got.first == Location::UserData);
          // saves in the app and none in the user folder: copied out (translocated, read-only or writable alike)
          if (bs && !us) CHECK(got.second == Reason::BundleSavesCopied);
          else if (t) CHECK(got.second == Reason::Translocated);
          else if (us) CHECK(got.second == Reason::UserDataHasSaves);
          else CHECK(got.second == Reason::BundleHasNoSaves);
          // [RV-PL1-1] an import that was cut off is finished, whatever else holds; the 2.x rule ignores it
          Facts x = f(t, bs, bw, us);
          x.import_unfinished = true;
          CHECK(is(decide(x, K3), Location::UserData, Reason::BundleSavesCopied));
          CHECK(decide(x, K2) == decide(f(t, bs, bw, us), K2));
        }
      }
    }
  }
  // the 2.x rule of the same facts is unchanged (the F10 table above): a writable app with saves keeps them
  CHECK(is(decide(f(false, true, true, false), K2), Location::Bundle, Reason::BundleHasSaves));
}

TEST(v3_saves_in_the_app_folder_are_copied_once) {
  Scratch s("v3copy");
  const fs::path base = v3_folder_with_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "AppData" / "Roaming" / kAppDirName;
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.root, S(user));
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK(!d.note.empty());
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("SAVE\0\x01\xFF", 7));
  CHECK_EQ(test::read_file(user / "saves" / "backup" / "blt2_slot0-20261101-120000.sav"), std::string("OLD"));
  CHECK_EQ(test::read_file(user / "launcher_settings.json"), std::string("{\"player_name\": \"Ayşe\"}"));
  CHECK_EQ(test::read_file(user / "input_config.json"), std::string("{}"));
  CHECK(!has_import_temp(user));
  // the originals: every file of the app's folder still there, byte for byte, and nothing new in it
  CHECK(tree(base) == app_before);
  // the next start: the user folder holds saves now, nothing is copied again (a newer save there is kept)
  write_file(user / "saves" / "blt2_slot0.sav", "NEWER");
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::UserDataHasSaves);
  CHECK(d.note.empty());
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("NEWER"));
  CHECK(tree(base) == app_before);
  // the same folder under the 2.x rule: the old F10 answer (the app keeps its saves)
  const DataDirs d2 = resolve_data_dirs(S(base), S(s.dir / "other"), K2);
  CHECK(d2.location == Location::Bundle && d2.reason == Reason::BundleHasSaves);
}

TEST(v3_copy_never_overwrites_the_user_folder) {
  Scratch s("v3noover");
  const fs::path base = v3_folder_with_saves(s.dir);
  const fs::path user = s.dir / "user";
  // a user folder with no save yet, but its own settings and a backup of the same name
  fs::create_directories(user / "saves" / "backup");
  write_file(user / "launcher_settings.json", "MINE");
  write_file(user / "saves" / "backup" / "blt2_slot0-20261101-120000.sav", "MINE-BACKUP");
  const DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(test::read_file(user / "launcher_settings.json"), std::string("MINE"));
  CHECK_EQ(test::read_file(user / "saves" / "backup" / "blt2_slot0-20261101-120000.sav"), std::string("MINE-BACKUP"));
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("SAVE\0\x01\xFF", 7));
  CHECK_EQ(test::read_file(user / "input_config.json"), std::string("{}"));
}

TEST(v3_user_saves_win_and_the_app_saves_stay_untouched) {
  Scratch s("v3both");
  const fs::path base = v3_folder_with_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  fs::create_directories(user / "saves");
  write_file(user / "saves" / "blt2_slot0.sav", "OTHER");
  const DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::UserDataHasSaves);
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("OTHER"));
  CHECK(!fs::exists(user / "launcher_settings.json"));
  CHECK(tree(base) == app_before);
}

TEST(v3_never_writes_into_the_app_not_even_the_probe) {
  Scratch s("v3probe");
  const fs::path base = fake_resources(s.dir);   // a v3 .app without saves
  fs::create_directories(base / "saves");
#if !defined(_WIN32)
  // W3-1: MinGW's libstdc++ cannot set a directory's time (_wutime: EACCES) and the uncaught filesystem_error ended app_tests
  // at this test on Windows; the time part runs where the standard library can do it, the rest of the test everywhere
  fs::last_write_time(base / "saves", fs::file_time_type::clock::now() - std::chrono::hours(48));
  const auto old = fs::last_write_time(base / "saves");   // as the file system stores it
#endif
  const DataDirs d = resolve_data_dirs(S(base), S(s.dir / "user"), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleHasNoSaves);
#if !defined(_WIN32)
  // the probe file of the 2.x rule (created and deleted) would have moved the folder's time
  CHECK(fs::last_write_time(base / "saves") == old);
#endif
  const DataDirs d2 = resolve_data_dirs(S(base), S(s.dir / "user"), K2);
  CHECK(d2.location == Location::UserData);
#if !defined(_WIN32)
  CHECK(fs::last_write_time(base / "saves") != old);
#endif
}

TEST(v3_translocated_or_read_only_app_saves_are_copied_too) {
  Scratch s("v3ro");
  const fs::path base = fake_resources(s.dir / "AppTranslocation" / "0F1E2D3C" / "d");
  fs::create_directories(base / "saves");
  write_file(base / "saves" / "blt2_slot0.sav", "SAVE");
  DataDirs d = resolve_data_dirs(S(base), S(s.dir / "user"), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(test::read_file(s.dir / "user" / "saves" / "blt2_slot0.sav"), std::string("SAVE"));
#if !defined(_WIN32)
  if (running_as_root()) return;
  const fs::path base2 = fake_resources(s.dir / "ro");
  fs::create_directories(base2 / "saves");
  write_file(base2 / "saves" / "blt2_slot0.sav", "RO-SAVE");
  fs::permissions(base2 / "saves", fs::perms::owner_read | fs::perms::owner_exec);
  d = resolve_data_dirs(S(base2), S(s.dir / "user2"), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(test::read_file(s.dir / "user2" / "saves" / "blt2_slot0.sav"), std::string("RO-SAVE"));
  fs::permissions(base2 / "saves", fs::perms::owner_all);
#endif
}

TEST(v3_a_failed_copy_puts_nothing_in_place) {
#if defined(_WIN32)
  return;   // an unreadable file needs POSIX permissions
#else
  if (running_as_root()) return;
  Scratch s("v3fail");
  const fs::path base = v3_folder_with_saves(s.dir);
  const fs::path bad = base / "saves" / "backup" / "blt2_slot0-20261101-120000.sav";
  fs::permissions(bad, fs::perms::none);
  const fs::path user = s.dir / "user";
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesNotCopied);
  CHECK_EQ(d.root, S(user));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK(d.saves.empty());   // no save is written until the copy works: a new one would end the retries
  CHECK(d.note.find("could not be copied") != std::string::npos);
  // nothing in place: no save, no settings; [R1-CR-3] at most complete temporary copies (never a "-part"), and the
  // [RV2-3] marker that keeps the import unfinished
  CHECK(!has_saves(S(user / "saves")));
  CHECK(!fs::exists(user / "launcher_settings.json"));
  CHECK(import_files_of(user, ".blt2-import-part").empty());
  CHECK(fs::exists(user / "saves" / kImportUnfinishedName));
  // the originals untouched
  fs::permissions(bad, fs::perms::owner_read | fs::perms::owner_write);
  CHECK_EQ(test::read_file(bad), std::string("OLD"));
  CHECK_EQ(test::read_file(base / "saves" / "blt2_slot0.sav"), std::string("SAVE\0\x01\xFF", 7));
  // the next start tries again and succeeds
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK_EQ(test::read_file(user / "saves" / "backup" / "blt2_slot0-20261101-120000.sav"), std::string("OLD"));
  CHECK(!has_import_temp(user));
  CHECK(!import_unfinished(S(user)));
#endif
}

// ---- [RV-PL1-1] an import stopped between two renames (a refused rename, a crash) is finished at the next start ----

namespace {

// three top-level saves (a player who sat at several room seats), a backup, the settings files
fs::path v3_folder_with_three_saves(const fs::path& root) {
  const fs::path base = v3_folder_with_saves(root);
  write_file(base / "saves" / "blt2_slot1.sav", "SAVE-1");
  write_file(base / "saves" / "blt2_slot3.sav", std::string("SAVE\0-3", 6));
  return base;
}

// the user folder holds every file of the app's folder, byte for byte, and nothing of the import is left
void check_all_copied(const fs::path& base, const fs::path& user) {
  for (const char* n : {"blt2_slot0.sav", "blt2_slot1.sav", "blt2_slot3.sav"}) {
    CHECK_EQ(test::read_file(user / "saves" / n), test::read_file(base / "saves" / n));
  }
  CHECK_EQ(test::read_file(user / "saves" / "backup" / "blt2_slot0-20261101-120000.sav"), std::string("OLD"));
  CHECK_EQ(test::read_file(user / "launcher_settings.json"), std::string("{\"player_name\": \"Ayşe\"}"));
  CHECK_EQ(test::read_file(user / "input_config.json"), std::string("{}"));
  CHECK(!has_import_temp(user));
  CHECK(!import_unfinished(S(user)));
}

size_t count_top_level_saves(const fs::path& saves) {
  size_t n = 0;
  std::error_code ec;
  for (auto it = fs::directory_iterator(saves, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const std::string name = S(it->path().filename());
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".sav") == 0) ++n;
  }
  return n;
}

struct CutOff {};   // thrown by the hook: the import stops there, as by a crash
enum class HookDo { Refuse, CutOff };
HookDo g_do = HookDo::Refuse;
int g_at = 0;         // the N-th rename of a top-level .sav
int g_sav_renames = 0;

void hook(const std::string&, const std::string& to, std::error_code& ec) {
  const fs::path p = fs::u8path(to);
  if (p.parent_path().filename() != "saves" || p.extension() != ".sav") return;   // not a top-level .sav
  if (++g_sav_renames != g_at) return;
  if (g_do == HookDo::CutOff) throw CutOff{};
  ec = std::make_error_code(std::errc::io_error);
}

struct HookOn {
  HookOn(HookDo d, int at) {
    g_do = d;
    g_at = at;
    g_sav_renames = 0;
    app::g_import_rename_for_tests = &hook;
  }
  ~HookOn() { app::g_import_rename_for_tests = nullptr; }
};

}  // namespace

// an update replaces the app's folder (the old one is kept aside at `keep` for the comparison)
void replace_app_folder(const fs::path& base, const fs::path& keep) {
  fs::rename(base, keep);
  fs::create_directories(base);
  write_file(base / "Octoblast.exe", "x");
}

TEST(v3_a_refused_rename_keeps_its_files_for_the_next_start_even_if_the_app_folder_goes) {
  // [RV2-2] fd76ee8 took back what this run had put in place and dropped the complete temporary files: the next start had
  // to copy again from the app's folder, and an update that replaced the folder first lost every save (0 of 3)
  for (int at = 1; at <= 3; ++at) {
    Scratch s("v3refuse" + std::to_string(at));
    const fs::path base = v3_folder_with_three_saves(s.dir);
    const auto app_before = tree(base);
    const fs::path user = s.dir / "user";
    DataDirs d;
    {
      HookOn h(HookDo::Refuse, at);   // the at-th top-level .sav rename is refused
      d = resolve_data_dirs(S(base), S(user), K3);
      CHECK_EQ(g_sav_renames, at);
    }
    CHECK(d.reason == Reason::BundleSavesNotCopied);
    CHECK(d.saves.empty());   // still no save path: a new save must not end the import
    CHECK(d.note.find("the next start puts the rest in place") != std::string::npos);
    // nothing taken back: what came before the refused rename is in place (the settings and the backup are renamed before
    // the top-level saves), the rest are complete temporary files, and the import is unfinished
    CHECK_EQ(count_top_level_saves(user / "saves"), size_t(at - 1));
    CHECK_EQ(test::read_file(user / "launcher_settings.json"), std::string("{\"player_name\": \"Ayşe\"}"));
    CHECK(fs::exists(user / "saves" / kImportUnfinishedName));
    CHECK_EQ(import_files_of(user, ".blt2-import").size(), size_t(4 - at));   // [R1-CR-3] the refused one and the rest
    CHECK(import_files_of(user, ".blt2-import-part").empty());
    CHECK(!fs::exists(user / "saves" / kImportPendingName));   // [R1-CR-3] not written any more
    CHECK(import_unfinished(S(user)));
    CHECK(tree(base) == app_before);
    // an update replaces the app's folder before the next start: the temporary files are the only copies left
    const fs::path keep = s.dir / "old-app";
    replace_app_folder(base, keep);
    d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(d.saves, S(user / "saves"));
    CHECK(d.note.find("cut off earlier is finished") != std::string::npos);
    check_all_copied(keep, user);
    CHECK(tree(keep) == app_before);
    d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::UserDataHasSaves && d.note.empty());
  }
}

TEST(v3_an_import_cut_off_in_its_renames_is_finished) {
  Scratch s("v3cutoff");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  bool cut = false;
  try {
    HookOn h(HookDo::CutOff, 2);
    (void)resolve_data_dirs(S(base), S(user), K3);
  } catch (const CutOff&) {
    cut = true;
  }
  CHECK(cut);
  // what a crash there leaves: one top-level save in place (so user_has_saves), two temporary files, the marker
  CHECK_EQ(count_top_level_saves(user / "saves"), size_t(1));
  CHECK_EQ(import_files_of(user, ".blt2-import").size(), size_t(2));
  CHECK(fs::exists(user / "saves" / kImportUnfinishedName));
  CHECK(import_unfinished(S(user)));
  // the save in place is never overwritten by the finish (here a newer one stands in for it)
  std::string placed;
  for (const char* n : {"blt2_slot0.sav", "blt2_slot1.sav", "blt2_slot3.sav"}) {
    if (fs::exists(user / "saves" / n)) placed = n;
  }
  CHECK(!placed.empty());
  write_file(user / "saves" / placed, "NEWER");
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);   // before the fix: user_data_has_saves, never resumed
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK(d.note.find("cut off earlier is finished") != std::string::npos);
  CHECK_EQ(test::read_file(user / "saves" / placed), std::string("NEWER"));
  write_file(user / "saves" / placed, test::read_file(base / "saves" / placed));
  check_all_copied(base, user);
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::UserDataHasSaves && d.note.empty());
  CHECK(tree(base) == app_before);
}

TEST(v3_a_cut_off_import_is_finished_after_the_app_folder_was_replaced) {
  Scratch s("v3cutrepl");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  try {
    HookOn h(HookDo::CutOff, 1);   // no top-level save in place yet: all three are temporary files
    (void)resolve_data_dirs(S(base), S(user), K3);
  } catch (const CutOff&) {
  }
  CHECK_EQ(count_top_level_saves(user / "saves"), size_t(0));
  CHECK(import_unfinished(S(user)));
  // an update replaces the app's folder before the next start: the complete temporary files are the only copies
  const fs::path keep = s.dir / "old-app";
  fs::rename(base, keep);
  fs::create_directories(base);
  write_file(base / "Octoblast.exe", "x");
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user / "saves"));
  check_all_copied(keep, user);
  CHECK(tree(keep) == app_before);
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::UserDataHasSaves && d.note.empty());
}

TEST(v3_an_import_stays_unfinished_until_every_file_is_in_place) {
#if defined(_WIN32)
  return;   // an unreadable file needs POSIX permissions
#else
  if (running_as_root()) return;
  // [RV2-3] fd76ee8 removed the pending marker as soon as the earlier run's files were placed, before what was still
  // missing was copied: a failure there left a top-level save without a marker, and every later start said
  // user_data_has_saves while the other files stayed only in the app's folder
  Scratch s("v3unfinished");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const fs::path user = s.dir / "user";
  // (a) what fd76ee8 left after an undo that could not remove one save: the pending marker and that save, no temporary file
  fs::create_directories(user / "saves");
  write_file(user / "saves" / "blt2_slot1.sav", test::read_file(base / "saves" / "blt2_slot1.sav"));
  write_file(user / "saves" / kImportPendingName, "x\n");
  const fs::path bad = base / "saves" / "backup" / "blt2_slot0-20261101-120000.sav";
  fs::permissions(bad, fs::perms::none);   // copying what is still missing fails
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK(has_saves(S(user / "saves")));
  CHECK(import_unfinished(S(user)));   // fd76ee8: false, so every later start said user_data_has_saves
  fs::permissions(bad, fs::perms::owner_read | fs::perms::owner_write);
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  check_all_copied(base, user);
  // (b) two failed starts in a row: a refused rename, then a file that the app's folder gained meanwhile (a 2.x build next
  // to the v3 one saved there) cannot be read. The third start still ends with every file
  Scratch s2("v3unfinished2");
  const fs::path base2 = v3_folder_with_three_saves(s2.dir);
  const fs::path user2 = s2.dir / "user";
  {
    HookOn h(HookDo::Refuse, 2);
    d = resolve_data_dirs(S(base2), S(user2), K3);
  }
  CHECK(d.reason == Reason::BundleSavesNotCopied);
  const fs::path added = base2 / "saves" / "backup" / "blt2_slot1-20261102-090000.sav";
  write_file(added, "NEW-BACKUP");
  fs::permissions(added, fs::perms::none);
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK_EQ(count_top_level_saves(user2 / "saves"), size_t(3));   // the first run's files are all in place now
  CHECK(!fs::exists(user2 / "saves" / kImportPendingName));       // [R1-CR-3] no pending marker is written any more
  CHECK(import_unfinished(S(user2)));                              // but the import is not done
  fs::permissions(added, fs::perms::owner_read | fs::perms::owner_write);
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  check_all_copied(base2, user2);
  CHECK_EQ(test::read_file(user2 / "saves" / "backup" / "blt2_slot1-20261102-090000.sav"), std::string("NEW-BACKUP"));
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::UserDataHasSaves && d.note.empty());
#endif
}

// ---- [RV2-1] two starts of the same first import (a double launch): one import at a time ----

namespace {

// the second start, run from inside the first one's import at its 2nd top-level .sav rename (the first holds the lock)
struct SecondStart {
  fs::path base, user;
  bool ran = false;
  DataDirs got;
  std::vector<std::pair<std::string, std::string>> before, after;   // the user folder around it
};
SecondStart* g_second = nullptr;

void second_start_hook(const std::string&, const std::string& to, std::error_code&) {
  const fs::path p = fs::u8path(to);
  if (!g_second || g_second->ran) return;   // the second start's own renames (if it gets that far) pass
  if (p.parent_path().filename() != "saves" || p.extension() != ".sav") return;
  if (++g_sav_renames != 2) return;
  g_second->ran = true;
  g_second->before = tree(g_second->user);
  g_second->got = resolve_data_dirs(S(g_second->base), S(g_second->user), K3);
  g_second->after = tree(g_second->user);
}

// the same, but the second start runs on its own thread and waits for the lock as the app does
struct WaitingStart {
  fs::path base, user;
  std::thread::id first;
  std::thread thread;
  std::atomic<bool> done{false};
  bool done_while_first_paused = true;
  DataDirs got;
};
WaitingStart* g_waiting = nullptr;

void waiting_start_hook(const std::string&, const std::string& to, std::error_code&) {
  const fs::path p = fs::u8path(to);
  if (!g_waiting || std::this_thread::get_id() != g_waiting->first) return;
  if (p.parent_path().filename() != "saves" || p.extension() != ".sav") return;
  if (++g_sav_renames != 2) return;
  WaitingStart* w = g_waiting;
  w->thread = std::thread([w]() {
    w->got = resolve_data_dirs(S(w->base), S(w->user), K3);
    w->done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));   // ample for a start that is not held back
  w->done_while_first_paused = w->done;
}

}  // namespace

TEST(v3_a_second_start_never_imports_while_the_first_one_does) {
  // fd76ee8 had no lock: the second start finished the first one's import from its temporary files, the first one's
  // next rename failed, and its undo deleted the files the second start had put in place and was using
  Scratch s("v3twice");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  SecondStart b;
  b.base = base;
  b.user = user;
  const int wait_before = app::g_import_lock_wait_ms;
  app::g_import_lock_wait_ms = 0;   // the second start sees the held lock at once (the app waits up to 10 s)
  g_second = &b;
  g_sav_renames = 0;
  app::g_import_rename_for_tests = &second_start_hook;
  const DataDirs a = resolve_data_dirs(S(base), S(user), K3);
  app::g_import_rename_for_tests = nullptr;
  g_second = nullptr;
  app::g_import_lock_wait_ms = wait_before;
  CHECK(b.ran);
  // the second start, while the first held the lock: no save path, and it changed nothing in the user folder
  CHECK(b.got.reason == Reason::BundleSavesNotCopied && b.got.saves.empty());
  CHECK(b.got.note.find("another start of the app is importing them") != std::string::npos);
  CHECK(b.after == b.before);
  // the first one finished its import
  CHECK(a.reason == Reason::BundleSavesCopied);
  CHECK_EQ(a.saves, S(user / "saves"));
  check_all_copied(base, user);
  CHECK(tree(base) == app_before);
  const DataDirs next = resolve_data_dirs(S(base), S(user), K3);
  CHECK(next.reason == Reason::UserDataHasSaves && next.note.empty());
  // a lock that cannot be taken at all (here a folder in the lock file's place; on a disk: a file system without locks)
  // never lets the import run unlocked: no save path, nothing written, the app's saves stay where they are
  Scratch s2("v3nolock");
  const fs::path base2 = v3_folder_with_three_saves(s2.dir);
  const fs::path user2 = s2.dir / "user";
  fs::create_directories(user2 / "saves" / kImportLockName);
  const DataDirs n = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(n.reason == Reason::BundleSavesNotCopied && n.saves.empty());
  CHECK(n.note.find("cannot open") != std::string::npos);
  CHECK(!has_saves(S(user2 / "saves")));
  CHECK(!has_import_temp(user2));
  CHECK(!fs::exists(user2 / "launcher_settings.json"));
}

TEST(v3_a_second_start_waits_for_the_first_import_and_then_uses_it) {
  Scratch s("v3waits");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const fs::path user = s.dir / "user";
  WaitingStart w;
  w.base = base;
  w.user = user;
  w.first = std::this_thread::get_id();
  const int wait_before = app::g_import_lock_wait_ms;
  app::g_import_lock_wait_ms = 20000;   // far longer than the first import's pause
  g_waiting = &w;
  g_sav_renames = 0;
  app::g_import_rename_for_tests = &waiting_start_hook;
  const DataDirs a = resolve_data_dirs(S(base), S(user), K3);
  if (w.thread.joinable()) w.thread.join();
  app::g_import_rename_for_tests = nullptr;
  g_waiting = nullptr;
  app::g_import_lock_wait_ms = wait_before;
  CHECK(!w.done_while_first_paused);   // held back by the lock while the first import was paused in its renames
  CHECK(w.done);
  CHECK(a.reason == Reason::BundleSavesCopied);
  // then it found the import finished: the user folder, with every file the first start put there
  CHECK(w.got.reason == Reason::BundleSavesCopied);
  CHECK_EQ(w.got.saves, S(user / "saves"));
  check_all_copied(base, user);
}

TEST(v3_cut_short_copies_are_dropped_and_copied_anew) {
  // a crash while a copy was written leaves it as "<name>.blt2-import-part", maybe cut short: never used, it goes and the
  // file is copied anew; a temporary file where a file is goes too (never over it). Here one save is in place already
  Scratch s("v3nomarker");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const fs::path user = s.dir / "user";
  fs::create_directories(user / "saves" / "backup");
  write_file(user / "saves" / kImportUnfinishedName, "x\n");
  write_file(user / "saves" / "blt2_slot0.sav", "MINE");
  write_file(user / "saves" / "blt2_slot0.sav.blt2-import", "STALE");        // a file is there: dropped, never over it
  write_file(user / "saves" / "blt2_slot1.sav.blt2-import-part", "SAV");     // cut short
  write_file(user / "saves" / "blt2_slot3.sav.blt2-import-part", "");
  write_file(user / "launcher_settings.json.blt2-import-part", "{");
  CHECK(has_saves(S(user / "saves")));
  CHECK(import_unfinished(S(user)));
  const DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);   // before RV-PL1-1: user_data_has_saves, two slots never copied
  CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("MINE"));
  write_file(user / "saves" / "blt2_slot0.sav", test::read_file(base / "saves" / "blt2_slot0.sav"));
  check_all_copied(base, user);
}

// ---- [R1-CR-3] a start cut off while it wrote the copies: every copy already written is complete and is kept ----

namespace {

int g_copy_renames = 0;   // renames "<name>.blt2-import-part" -> "<name>.blt2-import" (a copy is complete)
int g_cut_at_copy = 0;

void cut_at_copy_hook(const std::string&, const std::string& to, std::error_code&) {
  if (!ends_with(S(fs::u8path(to).filename()), ".blt2-import")) return;
  if (++g_copy_renames == g_cut_at_copy) throw CutOff{};
}

void refuse_at_copy_hook(const std::string&, const std::string& to, std::error_code& ec) {
  if (!ends_with(S(fs::u8path(to).filename()), ".blt2-import")) return;
  if (++g_copy_renames == g_cut_at_copy) ec = std::make_error_code(std::errc::permission_denied);
}

}  // namespace

TEST(v3_complete_copies_of_a_start_cut_off_while_copying_are_kept) {
  // ba5c8d6 trusted a temporary file only under the pending marker, written once every copy was complete: a crash (or a
  // power loss) while the copies were written left complete ones without it, the next start dropped them all, and an
  // app folder replaced in between lost every save. Now each copy is renamed to "<name>.blt2-import" only once it is on
  // the disk, so the next start keeps every one of them; only the copy being written may be lost
  for (bool replaced : {true, false}) {
    Scratch s(replaced ? "v3cutcopy1" : "v3cutcopy0");
    const fs::path base = v3_folder_with_three_saves(s.dir);
    const auto app_before = tree(base);
    const fs::path user = s.dir / "user";
    bool cut = false;
    g_copy_renames = 0;
    g_cut_at_copy = 4;   // three of the six copies are complete, the 4th is still "-part"
    app::g_import_rename_for_tests = &cut_at_copy_hook;
    try {
      (void)resolve_data_dirs(S(base), S(user), K3);
    } catch (const CutOff&) {
      cut = true;
    }
    app::g_import_rename_for_tests = nullptr;
    CHECK(cut);
    const auto complete = import_files_of(user, ".blt2-import");
    const auto parts = import_files_of(user, ".blt2-import-part");
    CHECK_EQ(complete.size(), size_t(3));
    CHECK_EQ(parts.size(), size_t(1));
    CHECK_EQ(count_top_level_saves(user / "saves"), size_t(0));
    CHECK(fs::exists(user / "saves" / kImportUnfinishedName));
    CHECK(import_unfinished(S(user)));
    // the copy being written when it stopped may be cut short
    if (!parts.empty()) write_file(user / parts[0].first, parts[0].second.substr(0, parts[0].second.size() / 2));
    // an update, or the package unpacked again, before the next start; `orig`: the old app folder
    const fs::path orig = replaced ? s.dir / "old-app" : base;
    if (replaced) replace_app_folder(base, orig);
    const DataDirs d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(d.saves, S(user / "saves"));
    CHECK(!has_import_temp(user));
    CHECK(!import_unfinished(S(user)));
    // every complete copy is in place, byte for byte the original (ba5c8d6: none of them when the folder was replaced)
    for (const auto& [rel, content] : complete) {
      const std::string name = rel.substr(0, rel.size() - std::string(".blt2-import").size());
      CHECK_EQ(test::read_file(user / fs::u8path(name)), test::read_file(orig / fs::u8path(name)));
      CHECK_EQ(content, test::read_file(orig / fs::u8path(name)));
    }
    if (!replaced) check_all_copied(base, user);   // with the app folder there, the rest is copied as well
    CHECK(tree(orig) == app_before);
  }
}

TEST(v3_a_failed_copy_keeps_its_complete_copies_for_the_next_start_even_if_the_app_folder_goes) {
  // [R1-CR-3, the same loss through a failure] up to 4ff9a8b a failure while the copies were written (a full disk, a
  // refused rename, a file that cannot be read) dropped the copies already complete: with the app folder replaced before
  // the next start, they were gone. Here the 4th copy's rename is refused: the three complete ones stay
  Scratch s("v3failkeep");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  g_copy_renames = 0;
  g_cut_at_copy = 4;
  app::g_import_rename_for_tests = &refuse_at_copy_hook;
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  app::g_import_rename_for_tests = nullptr;
  CHECK_EQ(g_copy_renames, 4);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK(d.note.find("cannot rename") != std::string::npos);
  const auto complete = import_files_of(user, ".blt2-import");
  CHECK_EQ(complete.size(), size_t(3));
  CHECK(import_files_of(user, ".blt2-import-part").empty());
  CHECK_EQ(count_top_level_saves(user / "saves"), size_t(0));
  CHECK(import_unfinished(S(user)));
  const fs::path orig = s.dir / "old-app";
  replace_app_folder(base, orig);
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user / "saves"));
  CHECK(!has_import_temp(user));
  CHECK(!import_unfinished(S(user)));
  for (const auto& [rel, content] : complete) {
    const std::string name = rel.substr(0, rel.size() - std::string(".blt2-import").size());
    CHECK_EQ(test::read_file(user / fs::u8path(name)), test::read_file(orig / fs::u8path(name)));
  }
  CHECK(tree(orig) == app_before);
}

// ---- [R1-CR-1] an import is due and the user folder fails its probe: no save path, as after a failed copy ----

TEST(v3_a_user_folder_that_fails_its_probe_gets_no_save_path_while_an_import_is_due) {
  // the probe could not make its file (here a folder takes its name; on a disk: a full disk, a stale probe file of the same
  // process id, a probe file a scanner keeps from being removed). ba5c8d6 then answered no_user_folder with a save path in
  // that folder and ran no import: the game's first save there made every later start say user_data_has_saves, and the
  // app folder's saves were never copied (an update deleted them), or a temporary copy was dropped for it
  const std::string probe = ".blt2-write-probe-" + std::to_string(test::test_pid());
  // (a) the first import
  Scratch s("v3probefail");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const auto app_before = tree(base);
  const fs::path user = s.dir / "user";
  fs::create_directories(user / "saves" / probe / "x");
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesNotCopied);
  CHECK(d.saves.empty());
  CHECK_EQ(d.root, S(user));
  CHECK(d.note.find("cannot be written now") != std::string::npos);
  CHECK(!has_saves(S(user / "saves")));
  CHECK(!has_import_temp(user));
  CHECK(tree(base) == app_before);
  fs::remove_all(user / "saves" / probe);
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user / "saves"));
  check_all_copied(base, user);
  // (b) an import left unfinished (RV2-2: a refused rename keeps the complete temporary files) and the app folder replaced:
  // the temporary files are the only copies left, and no save may take their place
  Scratch s2("v3probefail2");
  const fs::path base2 = v3_folder_with_three_saves(s2.dir);
  const fs::path user2 = s2.dir / "user";
  {
    HookOn h(HookDo::Refuse, 2);
    d = resolve_data_dirs(S(base2), S(user2), K3);
  }
  CHECK(d.reason == Reason::BundleSavesNotCopied);
  const fs::path keep2 = s2.dir / "old-app";
  replace_app_folder(base2, keep2);
  fs::create_directories(user2 / "saves" / probe / "x");
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK(import_unfinished(S(user2)));
  CHECK_EQ(import_files_of(user2, ".blt2-import").size(), size_t(2));
  fs::remove_all(user2 / "saves" / probe);
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user2 / "saves"));
  check_all_copied(keep2, user2);
  // (c) nothing to import: the folder is used as before (no_user_folder, its save path), the app's folder never
  Scratch s3("v3probefail3");
  const fs::path base3 = fake_resources(s3.dir);
  const fs::path user3 = s3.dir / "user";
  fs::create_directories(user3 / "saves" / probe / "x");
  d = resolve_data_dirs(S(base3), S(user3), K3);
  CHECK(d.reason == Reason::NoUserFolder);
  CHECK_EQ(d.saves, S(user3 / "saves"));
}

// ---- [R1-CR-2] an app saves folder that cannot be listed: no save path, the import is tried again ----

TEST(v3_an_app_saves_folder_that_cannot_be_listed_gets_no_save_path) {
#if defined(_WIN32)
  return;   // an unlistable folder needs POSIX permissions
#else
  if (running_as_root()) return;
  // ba5c8d6 read a listing error as "no saves": bundle_has_no_saves with a save path, the game's first save made every
  // later start say user_data_has_saves, and the app folder's saves were never copied
  Scratch s("v3unlisted");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const fs::path user = s.dir / "user";
  fs::permissions(base / "saves", fs::perms::none);
  bool cannot = false;
  CHECK(!has_saves(S(base / "saves"), &cannot));
  CHECK(cannot);
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  fs::permissions(base / "saves", fs::perms::owner_all);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesNotCopied);
  CHECK(d.saves.empty());
  CHECK(d.note.find("cannot list") != std::string::npos);
  CHECK(!has_saves(S(user / "saves")));
  CHECK(!has_import_temp(user));
  // the next start, the folder readable again: every file
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user / "saves"));
  check_all_copied(base, user);
  // the app's folder itself cannot be searched (stands in for an error reading the saves folder's state): the import
  // fails as well, never "nothing to copy" with a save path
  Scratch s3("v3unlisted3");
  const fs::path base3 = v3_folder_with_three_saves(s3.dir);
  const fs::path user3 = s3.dir / "user";
  fs::permissions(base3, fs::perms::none);
  d = resolve_data_dirs(S(base3), S(user3), K3);
  fs::permissions(base3, fs::perms::owner_all);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK(import_unfinished(S(user3)));
  d = resolve_data_dirs(S(base3), S(user3), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  check_all_copied(base3, user3);
  // the 2.x rule is unchanged: it reads the same listing error as "no saves"
  Scratch s2("v3unlisted2");
  const fs::path base2 = v3_folder_with_three_saves(s2.dir);
  fs::permissions(base2 / "saves", fs::perms::none);
  d = resolve_data_dirs(S(base2), S(s2.dir / "user"), K2);
  fs::permissions(base2 / "saves", fs::perms::owner_all);
  CHECK(d.reason == Reason::BundleHasNoSaves);
#endif
}

// ---- [R2-CR-1, R2-CR-2] a state the import cannot read is never "nothing there" ----

namespace {

[[maybe_unused]] void cut_at_place_hook(const std::string&, const std::string& to, std::error_code&) {   // POSIX-only tests
  if (!ends_with(S(fs::u8path(to).filename()), ".blt2-import")) throw CutOff{};   // the first rename into place
}

fs::path g_status_fails;   // the path whose status query fails (import_status_fails below)
bool import_status_fails(const std::string& p) { return fs::u8path(p) == g_status_fails; }

struct StatusFails {
  explicit StatusFails(const fs::path& p) {
    g_status_fails = p;
    app::g_import_status_fails_for_tests = &import_status_fails;
  }
  ~StatusFails() { app::g_import_status_fails_for_tests = nullptr; }
};

}  // namespace

TEST(v3_complete_copies_hidden_by_an_unreadable_user_folder_are_kept) {
#if defined(_WIN32)
  return;   // needs POSIX permissions
#else
  if (running_as_root()) return;
  // 5a875e7's step 1 ignored a listing error in <user>/saves: the complete copies behind it were not seen, the import
  // "finished" without them, and with the app folder replaced that start got a save path. The game then saved a new
  // game at such a seat, and the next start dropped the copy (a file was there): the only copy of that 2.x save.
  // (0) a folder in <user>/saves that cannot be listed; (1) a folder holding a copy that can be listed, but whose
  // entries' state cannot be read
  for (int mode : {0, 1}) {
    Scratch s(mode == 0 ? "v3hidden0" : "v3hidden1");
    const fs::path base = v3_folder_with_three_saves(s.dir);
    const auto app_before = tree(base);
    const fs::path user = s.dir / "user";
    bool cut = false;
    app::g_import_rename_for_tests = &cut_at_place_hook;
    try {
      (void)resolve_data_dirs(S(base), S(user), K3);
    } catch (const CutOff&) {
      cut = true;
    }
    app::g_import_rename_for_tests = nullptr;
    CHECK(cut);
    const auto complete = import_files_of(user, ".blt2-import");
    CHECK_EQ(complete.size(), size_t(6));   // every copy complete, none in place
    const fs::path orig = s.dir / "old-app";
    replace_app_folder(base, orig);
    const fs::path blocked = user / "saves" / (mode == 0 ? "blocked" : "backup");
    fs::create_directories(blocked);
    fs::permissions(blocked, mode == 0 ? fs::perms::none : (fs::perms::owner_read | fs::perms::owner_write));
    DataDirs d = resolve_data_dirs(S(base), S(user), K3);
    fs::permissions(blocked, fs::perms::owner_all);
    CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
    CHECK(d.note.find(mode == 0 ? "cannot list" : "cannot read the state of") != std::string::npos);
    CHECK(import_files_of(user, ".blt2-import") == complete);   // nothing dropped, nothing placed
    CHECK(import_unfinished(S(user)));
    // readable again: every copy in place, byte for byte
    d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(d.saves, S(user / "saves"));
    check_all_copied(orig, user);
    CHECK(tree(orig) == app_before);
  }
  // (2) the unfinished marker's state cannot be read and a listing error hides the copy as well (two faults at one
  // start): 5a875e7 saw no import, so the start got a save path next to the copy
  Scratch s2("v3hidden2");
  const fs::path base2 = s2.dir / "Octoblast";
  fs::create_directories(base2);
  write_file(base2 / "Octoblast.exe", "x");   // the app folder after an update: its saves are gone
  const fs::path user2 = s2.dir / "user";
  fs::create_directories(user2 / "saves" / "backup");
  write_file(user2 / "saves" / kImportUnfinishedName, "x");   // a start cut off when only this copy was complete
  write_file(user2 / "saves" / "backup" / "blt2_slot0-20261101-120000.sav.blt2-import", "OLD");
  fs::permissions(user2 / "saves" / "backup", fs::perms::none);
  DataDirs d;
  {
    StatusFails sf(user2 / "saves" / kImportUnfinishedName);
    CHECK(import_unfinished(S(user2)));
    d = resolve_data_dirs(S(base2), S(user2), K3);
  }
  fs::permissions(user2 / "saves" / "backup", fs::perms::owner_all);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  d = resolve_data_dirs(S(base2), S(user2), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(test::read_file(user2 / "saves" / "backup" / "blt2_slot0-20261101-120000.sav"), std::string("OLD"));
  CHECK(!has_import_temp(user2) && !import_unfinished(S(user2)));
#endif
}

TEST(v3_an_app_save_whose_state_cannot_be_read_gets_no_save_path) {
#if defined(_WIN32)
  return;   // needs POSIX permissions
#else
  if (running_as_root()) return;
  // 5a875e7 read a status error of a file in the app's saves/ as "not a save": (0) has_saves() found none, so the start
  // said bundle_has_no_saves with a save path and imported nothing; (1) step 2 skipped that file and the import
  // "succeeded" without it. Either way the game's first save ended the import for good and an update deleted the 2.x
  // save. Here the folder holding the saves can be listed but not searched
  for (int where : {0, 1}) {
    Scratch s(where == 0 ? "v3appunread0" : "v3appunread1");
    const fs::path base = v3_folder_with_three_saves(s.dir);
    const auto app_before = tree(base);
    const fs::path user = s.dir / "user";
    const fs::path blocked = where == 0 ? base / "saves" : base / "saves" / "backup";
    fs::permissions(blocked, fs::perms::owner_read | fs::perms::owner_write);
    bool cannot = false;
    CHECK_EQ(has_saves(S(base / "saves"), &cannot), where == 1);
    CHECK_EQ(cannot, where == 0);
    DataDirs d = resolve_data_dirs(S(base), S(user), K3);
    fs::permissions(blocked, fs::perms::owner_all);
    CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
    CHECK(d.note.find("cannot read the state of") != std::string::npos);
    CHECK(!has_saves(S(user / "saves")));
    d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(d.saves, S(user / "saves"));
    check_all_copied(base, user);
    CHECK(tree(base) == app_before);
  }
  // the 2.x rule is unchanged: the same folder is "no saves"
  Scratch s2("v3appunread2");
  const fs::path base2 = v3_folder_with_three_saves(s2.dir);
  fs::permissions(base2 / "saves", fs::perms::owner_read | fs::perms::owner_write);
  const DataDirs d = resolve_data_dirs(S(base2), S(s2.dir / "user"), K2);
  fs::permissions(base2 / "saves", fs::perms::owner_all);
  CHECK(d.reason == Reason::BundleHasNoSaves);
#endif
}

TEST(v3_a_destination_whose_state_cannot_be_read_is_never_written_over) {
  // 5a875e7's "never over a file of the user folder" read a failed status query as "nothing there" and renamed the copy
  // over the player's file. Here the import runs again over a finished one (its last step, removing the unfinished
  // marker, failed), and the player has played since: (0) a save copied anew from the app folder (step 2), (1) a
  // complete copy an earlier start left (step 1), (2) the settings
  for (int which : {0, 1, 2}) {
    Scratch s("v3statover" + std::to_string(which));
    const fs::path base = v3_folder_with_three_saves(s.dir);
    const fs::path user = s.dir / "user";
    DataDirs d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    const fs::path mine = which == 2 ? user / "launcher_settings.json" : user / "saves" / "blt2_slot1.sav";
    write_file(mine, "PLAYED SINCE");
    write_file(user / "saves" / kImportUnfinishedName, "x");
    if (which == 1) write_file(user / "saves" / "blt2_slot1.sav.blt2-import", "SAVE-1");
    if (which != 0) fs::remove(base / "saves" / "blt2_slot1.sav");   // (1), (2): only step 1 / the settings check
    {
      StatusFails sf(mine);
      d = resolve_data_dirs(S(base), S(user), K3);
    }
    CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
    CHECK(d.note.find("cannot read the state of") != std::string::npos);
    CHECK_EQ(test::read_file(mine), std::string("PLAYED SINCE"));
    if (which == 1) CHECK_EQ(test::read_file(user / "saves" / "blt2_slot1.sav.blt2-import"), std::string("SAVE-1"));
    d = resolve_data_dirs(S(base), S(user), K3);
    CHECK(d.reason == Reason::BundleSavesCopied);
    CHECK_EQ(d.saves, S(user / "saves"));
    CHECK_EQ(test::read_file(mine), std::string("PLAYED SINCE"));
    CHECK(!has_import_temp(user) && !import_unfinished(S(user)));
  }
}

TEST(v3_no_user_folder_still_never_uses_the_app) {
  Scratch s("v3nouser");
  const fs::path base = v3_folder_with_saves(s.dir);
  const auto app_before = tree(base);
  DataDirs d = resolve_data_dirs(S(base), std::nullopt, K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::NoUserFolder);
  CHECK(d.root.empty() && d.saves.empty() && d.settings.empty() && d.logs.empty());   // nothing is kept
  CHECK(!d.note.empty());
  // a user folder that cannot be made (a file in its place): that folder anyway, never the app. [R1-CR-1] The app's saves
  // are due to be copied there, so no save path (as after a failed copy); without saves in the app: its save path
  write_file(s.dir / "blocked", "x");
  d = resolve_data_dirs(S(base), S(s.dir / "blocked" / "Octoblast"), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesNotCopied);
  CHECK_EQ(d.root, S(s.dir / "blocked" / "Octoblast"));
  CHECK(d.saves.empty());
  CHECK(tree(base) == app_before);
  const fs::path empty_app = fake_resources(s.dir / "empty");
  d = resolve_data_dirs(S(empty_app), S(s.dir / "blocked" / "Octoblast"), K3);
  CHECK(d.location == Location::UserData && d.reason == Reason::NoUserFolder);
  CHECK_EQ(d.saves, S(s.dir / "blocked" / "Octoblast" / "saves"));
  // the 2.x rule for the same folder: the app (its saves; without saves, no_user_folder_keeps_the_bundle above)
  d = resolve_data_dirs(S(base), std::nullopt, K2);
  CHECK(d.location == Location::Bundle && d.reason == Reason::BundleHasSaves);
}

TEST(v3_machine_takes_the_rule_of_its_build) {
  // the app itself: AppMachine resolves with kBundleRule (compile time), never with a runtime switch (cfg.v3_setup off here)
  Scratch s("v3machine");
  const fs::path base = v3_folder_with_saves(s.dir);
  const fs::path home = s.dir / "home";
  fs::create_directories(home);
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::MacOs;
  cfg.base_dir = S(base);
  cfg.env = test::env_of({{"HOME", S(home)}});
  AppServices svc;
  {
    AppMachine m(cfg, svc);
    const DataDirs& d = m.data_dirs();
    const fs::path user = home / "Library" / "Application Support" / kAppDirName;
    if (kV3Setup) {
      CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesCopied);
      CHECK_EQ(d.root, S(user));
      CHECK_EQ(test::read_file(user / "saves" / "blt2_slot0.sav"), std::string("SAVE\0\x01\xFF", 7));
    } else {
      CHECK(d.location == Location::Bundle && d.reason == Reason::BundleHasSaves);
      CHECK_EQ(d.root, S(base));
      CHECK(!fs::exists(user / "saves" / "blt2_slot0.sav"));
    }
  }
  CHECK_EQ(test::read_file(base / "saves" / "blt2_slot0.sav"), std::string("SAVE\0\x01\xFF", 7));
}

// ---- [R2P-4] a file name that cannot be turned into text never ends the start ----

namespace {

// MinGW's path::u8string() throws filesystem_error on a Windows name that is not valid UTF-16 (an unpaired surrogate,
// which NTFS allows); APFS and ext4 cannot hold such a name, so the seam makes every name holding this mark fail the same way
bool unreadable_name(const std::string& p) { return p.find("bad-name") != std::string::npos; }

struct NameFails {
  NameFails() { app::g_path_text_fails_for_tests = &unreadable_name; }
  ~NameFails() { app::g_path_text_fails_for_tests = nullptr; }
};

// resolve_data_dirs, and whether a filesystem_error escaped it (before the guard it ended the app: nothing caught it)
DataDirs resolve_catching(const fs::path& base, const fs::path& user, BundleRule rule, bool* threw) {
  *threw = false;
  try {
    return resolve_data_dirs(S(base), S(user), rule);
  } catch (const fs::filesystem_error&) {
    *threw = true;
  }
  return DataDirs{};
}

}  // namespace

TEST(v3_a_file_name_that_cannot_be_read_never_ends_the_start) {
  // (0) a finished import (no import due) and such a name in <user>/saves/backup, which every v3 start walks
  // (import_unfinished): the start runs without a save path, the note names the file, nothing is changed
  Scratch s("v3badname0");
  const fs::path base = v3_folder_with_three_saves(s.dir);
  const fs::path user = s.dir / "user";
  DataDirs d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  const fs::path bad = user / "saves" / "backup" / "blt2_slot0-bad-name.sav";
  write_file(bad, "ODD");
  const auto user_before = tree(user);
  bool threw = false;
  {
    NameFails nf;
    d = resolve_catching(base, user, K3, &threw);
  }
  CHECK(!threw);
  CHECK(d.location == Location::UserData && d.reason == Reason::BundleSavesNotCopied);
  CHECK(d.saves.empty());
  CHECK_EQ(d.root, S(user));
  CHECK_EQ(d.settings, S(user / "launcher_settings.json"));
  CHECK(d.note.find(S(bad)) != std::string::npos);
  CHECK(d.note.find("cannot be read") != std::string::npos);
  CHECK(tree(user) == user_before);
  // renamed: the next start is as before
  fs::rename(bad, user / "saves" / "backup" / "blt2_slot0-odd.sav");
  d = resolve_data_dirs(S(base), S(user), K3);
  CHECK(d.reason == Reason::UserDataHasSaves);
  CHECK_EQ(d.saves, S(user / "saves"));

  // (1) an import due (a first start) and such a name in the app's saves/backup: no save path, the app folder untouched,
  // nothing placed in the user folder; once the name is gone, the next start copies every file
  Scratch s1("v3badname1");
  const fs::path base1 = v3_folder_with_three_saves(s1.dir);
  const fs::path bad1 = base1 / "saves" / "backup" / "blt2_slot1-bad-name.sav";
  write_file(bad1, "ODD");
  const auto app_before = tree(base1);
  const fs::path user1 = s1.dir / "user";
  {
    NameFails nf;
    d = resolve_catching(base1, user1, K3, &threw);
  }
  CHECK(!threw);
  CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
  CHECK(d.note.find(S(bad1)) != std::string::npos);
  CHECK(tree(base1) == app_before);
  CHECK(!has_saves(S(user1 / "saves")));
  fs::remove(bad1);
  d = resolve_data_dirs(S(base1), S(user1), K3);
  CHECK(d.reason == Reason::BundleSavesCopied);
  CHECK_EQ(d.saves, S(user1 / "saves"));
  check_all_copied(base1, user1);

  // (2) such a name at the top of <user>/saves (has_saves of the user folder, which the 2.x rule reads too): v3 as (0);
  // the 2.x rule is unchanged, the error is not caught there (the live 2.x ends the same way)
  Scratch s2("v3badname2");
  const fs::path base2 = s2.dir / "Octoblast";
  fs::create_directories(base2);
  const fs::path user2 = s2.dir / "user";
  fs::create_directories(user2 / "saves");
  write_file(user2 / "saves" / "bad-name.sav", "ODD");   // alone, so has_saves() must read its name
  {
    NameFails nf;
    d = resolve_catching(base2, user2, K3, &threw);
    CHECK(!threw);
    CHECK(d.reason == Reason::BundleSavesNotCopied && d.saves.empty());
    resolve_catching(base2, user2, K2, &threw);
    CHECK(threw);
  }
}

// ---- [v3 win, RV3W-1] the desktop start's ROM-folder scan (main_desktop.cpp -> rom_file_in) ----

TEST(rom_folder_scan_picks_the_first_nds_file) {
  // the rule main_desktop.cpp had inline since acf5e3b: a regular file, the extension .nds in any case, the path that
  // sorts first; anything else, a missing folder or no folder name at all: ""
  Scratch s("romscan");
  const fs::path rom = s.dir / "rom";
  CHECK_EQ(rom_file_in(S(rom)), std::string());
  CHECK_EQ(rom_file_in(""), std::string());
  fs::create_directories(rom / "a.nds");   // a folder
  write_file(rom / "a.sav", "S");
  write_file(rom / "readme.txt", "T");
  CHECK_EQ(rom_file_in(S(rom)), std::string());
  write_file(rom / "z.nds", "N");
  CHECK_EQ(rom_file_in(S(rom)), S(rom / "z.nds"));
  write_file(rom / "m.NDS", "N");
  CHECK_EQ(rom_file_in(S(rom)), S(rom / "m.NDS"));
}

TEST(rom_folder_scan_skips_a_name_that_cannot_be_read) {
  // RV3W-1: the scan turned every name into UTF-8 with no guard; a .nds name that is not valid UTF-16 (MinGW's
  // u8string() throws) ended every start of a real build before the window opened (rc 3 in the VM). Such a name is
  // skipped; the other files are read as before
  Scratch s("romscan_bad");
  const fs::path rom = s.dir / "rom";
  fs::create_directories(rom);
  write_file(rom / "a-bad-name.nds", "N");   // sorts first
  write_file(rom / "blt2.nds", "N");
  CHECK_EQ(rom_file_in(S(rom)), S(rom / "a-bad-name.nds"));   // control: without the seam the name reads
  bool threw = false;
  std::string got;
  {
    NameFails nf;
    try {
      got = rom_file_in(S(rom));
    } catch (const fs::filesystem_error&) {
      threw = true;
    }
  }
  CHECK(!threw);
  CHECK_EQ(got, S(rom / "blt2.nds"));
  fs::remove(rom / "blt2.nds");
  threw = false;
  {
    NameFails nf;
    try {
      got = rom_file_in(S(rom));
    } catch (const fs::filesystem_error&) {
      threw = true;
    }
  }
  CHECK(!threw);
  CHECK_EQ(got, std::string());   // only the unreadable one: no ROM file, as with an empty folder
#if defined(_WIN32)
  // the real names (made through the wide API, as only an unusual tool can): the surrogate in the stem and in the
  // extension, next to a ROM that sorts after both
  Scratch w("romscan_w");
  const fs::path wrom = w.dir / "rom";
  fs::create_directories(wrom);
  for (const wchar_t* tail : {L"\\a\xD800.nds", L"\\a.n\xD800s"}) {
    const std::wstring p = wrom.wstring() + tail;
    std::FILE* f = _wfopen(p.c_str(), L"wb");
    CHECK(f != nullptr);
    if (f != nullptr) {
      std::fputs("x", f);
      std::fclose(f);
    }
  }
  write_file(wrom / "blt2.nds", "N");
  threw = false;
  try {
    got = rom_file_in(S(wrom));
  } catch (const fs::filesystem_error&) {
    threw = true;
  }
  CHECK(!threw);
  CHECK_EQ(got, S(wrom / "blt2.nds"));
#endif
}
