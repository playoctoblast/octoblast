// app20/tests/app_tests/test_launcher.cpp -- launcher/src/main.rs tests, ported one-to-one (names kept).
// Deviation (U3, one binary): there is no separate runner executable, so the runner half of
// runner_and_server_are_found_next_to_the_windows_exe checks that no candidate names a runner at all.
#include <regex>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {
// Paths compare component-wise (Rust's Path ==), so "/" and "\\" separators are equal on Windows.
bool same_path(const std::string& a, const std::string& b) { return fs::u8path(a) == fs::u8path(b); }
std::function<bool(const std::string&)> rom_in(std::vector<std::string> want) {
  return [want](const std::string& p) {
    return std::any_of(want.begin(), want.end(), [&](const std::string& w) { return same_path(p, w); });
  };
}
std::string J(const std::string& a, const std::string& b) { return (fs::u8path(a) / b).u8string(); }
}  // namespace

// W1 (Windows package): the zip's folder layout, checked on any host.
TEST(windows_zip_folder_is_the_base_dir) {
  const std::string dir = "/Users/x/Downloads/BLT2-windows-x64";
  const std::string exe = J(dir, "Bomberman Land Touch 2.exe");
  // rom/ next to the exe: that folder, even when an ancestor or a "Resources" sibling also has a rom/ folder
  auto f = rom_in({"/Users/x/Downloads/BLT2-windows-x64", "/Users/x/Downloads/Resources", "/Users/x"});
  CHECK(same_path(base_dir_from_exe(exe, true, f).value_or("<none>"), dir));
  // a Windows development tree: the first ancestor with rom/
  const std::string dev = "/c/blt2/src/bomberman-lt2/launcher/target/release/bomberman-lt2-launcher.exe";
  CHECK(same_path(base_dir_from_exe(dev, true, rom_in({"/c/blt2/src/bomberman-lt2"})).value_or("<none>"), "/c/blt2/src/bomberman-lt2"));
  // no rom anywhere: None (the caller then uses the exe folder on Windows)
  CHECK(!base_dir_from_exe(exe, true, [](const std::string&) { return false; }).has_value());
}

TEST(macos_bundle_layout_is_unchanged) {
  const std::string exe = "/Applications/Bomberman Land Touch! 2.app/Contents/MacOS/bomberman-lt2-launcher";
  const std::string res = "/Applications/Bomberman Land Touch! 2.app/Contents/Resources";
  CHECK(same_path(base_dir_from_exe(exe, false, rom_in({res})).value_or("<none>"), res));
  // the app next to a rom/ folder (old M6 layout)
  CHECK(same_path(base_dir_from_exe(exe, false, rom_in({"/Applications"})).value_or("<none>"), "/Applications"));
  // the Windows rule (exe folder first) is not applied on macOS
  const std::string macos_dir = "/Applications/Bomberman Land Touch! 2.app/Contents/MacOS";
  CHECK(same_path(base_dir_from_exe(exe, false, rom_in({macos_dir, res})).value_or("<none>"), res));
}

TEST(runner_and_server_are_found_next_to_the_windows_exe) {
  const std::string dir = "/Users/x/Downloads/BLT2-windows-x64";
  const auto sv = server_bin_candidates(dir, dir, true);
  CHECK_EQ(sv[0], J(dir, "blt2-server.exe"));
  CHECK(std::all_of(sv.begin(), sv.end(), [](const std::string& p) { return p.size() >= 15 && p.compare(p.size() - 15, 15, "blt2-server.exe") == 0; }));
  // macOS: the server next to the exe (Contents/MacOS) first
  const std::string res = "/A.app/Contents/Resources";
  const std::string macos = "/A.app/Contents/MacOS";
  const auto sm = server_bin_candidates(res, macos, false);
  CHECK_EQ(sm[0], J(macos, "blt2-server"));
  // U3: the app is its own runner -- no candidate names a runner, never a 1.0 runner or a 1.0 tree
  for (const auto& p : sv) CHECK(p.find("runner") == std::string::npos && p.find("ndsrecomp") == std::string::npos);
  for (const auto& p : sm) CHECK(p.find("runner") == std::string::npos && p.find("ndsrecomp") == std::string::npos);
  CHECK(same_path(server_bin_candidates(res, std::nullopt, false)[0], J(J(J(J(J(res, "net"), "blt2-net"), "target"), "release"), "blt2-server")));
}

TEST(v3_packaged_assets_are_found_from_the_exe_not_the_base_dir) {
  // [R3P-3] A v3 package ships no rom/. The macOS bundle's base dir is then Contents/MacOS, and the host looked for
  // assets only in <base>/assets: it never found Contents/Resources/assets and fell back to the build machine's source
  // tree, which no other Mac has (missing fonts, no background)
  const std::string app = "/Applications/Octoblast TEST.app";
  const std::string macos = J(J(app, "Contents"), "MacOS"), res = J(J(app, "Contents"), "Resources");
  const std::string exe = J(macos, "blt2");
  const auto none = [](const std::string&) { return false; };
  const std::string base = base_dir_from_exe(exe, false, none).value_or(macos);
  CHECK(same_path(base, macos));
  CHECK(same_path(assets_dir_from_exe(exe, base, false, rom_in({J(res, "assets")})).value_or("<none>"), J(res, "assets")));
  // nothing packaged (a broken bundle): none here, the host then uses the source tree as before
  CHECK(!assets_dir_from_exe(exe, base, false, none).has_value());
  // a 2.x bundle (rom/ in Resources): the same folder as before, its base dir's assets
  const std::string exe2 = "/Applications/Bomberman Land Touch! 2.app/Contents/MacOS/blt2";
  const std::string res2 = "/Applications/Bomberman Land Touch! 2.app/Contents/Resources";
  const std::string base2 = base_dir_from_exe(exe2, false, rom_in({res2})).value_or("<none>");
  CHECK(same_path(base2, res2));
  CHECK(same_path(assets_dir_from_exe(exe2, base2, false, rom_in({J(res2, "assets")})).value_or("<none>"), J(res2, "assets")));
  // Windows v3: a rom/ folder in an ancestor (the ROM picked in the Kurulum kept in C:\Oyunlar\rom) moves the base dir
  // above the package; the assets stay the exe folder's
  const std::string dir = "/c/Oyunlar/Octoblast TEST";
  const std::string wexe = J(dir, "blt2.exe");
  const std::string wbase = base_dir_from_exe(wexe, true, rom_in({"/c/Oyunlar"})).value_or(dir);
  CHECK(same_path(wbase, "/c/Oyunlar"));
  CHECK(same_path(assets_dir_from_exe(wexe, wbase, true, rom_in({J(dir, "assets"), J(wbase, "assets")})).value_or("<none>"),
                  J(dir, "assets")));
  // a 2.x Windows zip (rom/ next to the exe): its base dir is the exe folder, the same assets as before
  CHECK(same_path(assets_dir_from_exe(wexe, dir, true, rom_in({J(dir, "assets")})).value_or("<none>"), J(dir, "assets")));
  // a tree with rom/ and no assets next to the exe: <base>/assets, as before
  const std::string dev = "/c/src/blt2/build/blt2.exe";
  CHECK(same_path(assets_dir_from_exe(dev, "/c/src/blt2", true, rom_in({"/c/src/blt2/assets"})).value_or("<none>"),
                  "/c/src/blt2/assets"));
  // the macOS rule is not applied on Windows, nor to a macOS exe outside a bundle
  CHECK(!assets_dir_from_exe(J(J(J(app, "Contents"), "MacOS"), "blt2.exe"), macos, true, rom_in({J(res, "assets")})).has_value());
  CHECK(!assets_dir_from_exe("/Users/x/build/blt2", "/Users/x/build", false, rom_in({"/Users/x/Resources/assets"})).has_value());
}

TEST(relay_address_follows_the_lobby) {
  CHECK_EQ(relay_from_lobby("10.0.0.83:26700", "10.0.0.83", 26700), std::string("127.0.0.1:26700"));
  CHECK_EQ(relay_from_lobby("127.0.0.1:26700", "10.0.0.83", 26700), std::string("127.0.0.1:26700"));
  CHECK_EQ(relay_from_lobby("10.0.0.149:26700", "10.0.0.83", 26700), std::string("10.0.0.149:26700"));
  CHECK_EQ(relay_from_lobby("10.0.0.149", "10.0.0.83", 26700), std::string("10.0.0.149:26700"));
}

TEST(config_defaults_keep_the_new_stack_and_old_files_parse) {
  Settings c;
  CHECK_EQ(c.net_backend, std::string("wm"));
  // a launcher_settings.json written by the 1.1 launcher (no new fields)
  Settings o;
  std::string err;
  CHECK(settings_from_json(R"({"player_name":"Ali","mode":"LobbyServer","internal_resolution":1})", o, &err));
  CHECK_EQ(o.player_name, std::string("Ali"));
  CHECK_EQ(o.net_backend, std::string("wm"));
  CHECK(o.net_mac.empty());
  // U1: new fields default, the old default room name means "automatic"
  CHECK_EQ(o.language, std::string("tr"));
  CHECK_EQ(o.lobby_port, 0);
  Settings o12;
  CHECK(settings_from_json(R"({"player_name":"Ali","new_room_name":"Bomberman Battle Oda #1"})", o12, &err));
  CHECK_EQ(room_name_for(o12), std::string("Ali'nin odası"));
  Settings m;
  m.player_name = "Mert";
  CHECK_EQ(room_name_for(m), std::string("Mert'in odası"));
  m.language = "en";
  CHECK_EQ(room_name_for(m), std::string("Mert's room"));
  m.new_room_name = "Cuma Turnuvası";
  CHECK_EQ(room_name_for(m), std::string("Cuma Turnuvası"));
}

TEST(internet_address_defaults_and_override) {
  const auto no_env = test::env_of({});
  Settings c;
  // PLAN 8.1: no address ships with the app
  CHECK_EQ(internet_addr(c, no_env, kDefaultLobbyPort), std::string(""));
  c.internet_server = " 203.0.113.5 ";
  // WP3: the build's default port (TEST channel 26790, the TEST server instance; live channel 26700)
  CHECK_EQ(internet_addr(c, no_env, kDefaultLobbyPort), "203.0.113.5:" + std::to_string(kDefaultLobbyPort));
  c.internet_server = "blt2.example.net:26805";
  CHECK_EQ(internet_addr(c, no_env, kDefaultLobbyPort), std::string("blt2.example.net:26805"));
  // a 1.2 settings file has no internet_server field
  Settings old;
  std::string err;
  CHECK(settings_from_json(R"({"player_name":"Ali"})", old, &err));
  CHECK(old.internet_server.empty());
  CHECK_EQ(internet_addr(old, no_env, kDefaultLobbyPort), std::string(""));
  // U3: BLT2_INTERNET_SERVER overrides for one run (tests); blank is ignored
  CHECK_EQ(internet_addr(old, test::env_of({{"BLT2_INTERNET_SERVER", "127.0.0.1:26792"}}), kDefaultLobbyPort), std::string("127.0.0.1:26792"));
  CHECK_EQ(internet_addr(old, test::env_of({{"BLT2_INTERNET_SERVER", "  "}}), kDefaultLobbyPort), std::string(""));
}

// WP3: the TEST channel never shares a name, folder or default port with the live app; the live channel (Canlı 2.0)
// takes the 1.0 app's name, data folder and port on purpose, so the saves, settings and server address of Canlı 1.0 carry over.
TEST(test_app_identity_is_separate) {
  if (kV3Setup) {   // [v3 polish 1] the public v3 channel: "Octoblast" on both channels, never a 2.x name or data folder (F9)
    CHECK(kPublicBrand && AppConfig{}.public_brand);
    const std::string want = kLiveChannel ? "Octoblast" : "Octoblast TEST";
    CHECK_EQ(AppConfig{}.app_title, want);
    CHECK_EQ(std::string(kAppTitle), want);
    CHECK_EQ(std::string(kAppDirName), want);
    CHECK(std::string(kAppDirName).find("Bomberman") == std::string::npos);
    CHECK_EQ(kDefaultLobbyPort, kLiveChannel ? kLiveLobbyPort : 26790);
    CHECK_EQ(AppConfig{}.test_build, !kLiveChannel);
  } else if (kLiveChannel) {
    CHECK(!kPublicBrand && !AppConfig{}.public_brand);
    CHECK_EQ(AppConfig{}.app_title, std::string("Bomberman Land Touch! 2"));
    CHECK_EQ(std::string(kAppTitle), std::string("Bomberman Land Touch! 2"));
    CHECK_EQ(std::string(kAppDirName), std::string("Bomberman Land Touch 2"));
    CHECK_EQ(kDefaultLobbyPort, kLiveLobbyPort);
    CHECK_EQ(kDefaultLobbyPort, 26700);
    CHECK(!AppConfig{}.test_build);
  } else {
    CHECK(!kPublicBrand && !AppConfig{}.public_brand);
    CHECK_EQ(AppConfig{}.app_title, std::string("Bomberman Land Touch! 2 TEST"));
    CHECK_EQ(std::string(kAppDirName), std::string("Bomberman Land Touch 2 TEST"));
    CHECK(kDefaultLobbyPort != kLiveLobbyPort);
    CHECK(kDefaultLobbyPort >= 26790 && kDefaultLobbyPort <= 26799);
    CHECK(AppConfig{}.test_build);
  }
  CHECK_EQ(AppConfig{}.default_lobby_port, kDefaultLobbyPort);
  CHECK_EQ(short_identity("16c20ed7887f9dfd"), std::string("16c20ed7"));
  CHECK_EQ(short_identity(""), std::string("?"));
}

TEST(server_address_forms) {
  CHECK_EQ(normalize_server_addr("203.0.113.7", kDefaultLobbyPort).value_or("<none>"), "203.0.113.7:" + std::to_string(kDefaultLobbyPort));
  CHECK_EQ(normalize_server_addr(" 203.0.113.7:26800 ", kDefaultLobbyPort).value_or("<none>"), std::string("203.0.113.7:26800"));
  CHECK_EQ(normalize_server_addr("oyun.example.net", kDefaultLobbyPort).value_or("<none>"), "oyun.example.net:" + std::to_string(kDefaultLobbyPort));
  CHECK_EQ(normalize_server_addr("oyun.example.net:1", kDefaultLobbyPort).value_or("<none>"), std::string("oyun.example.net:1"));
  for (const char* bad : {"", "  ", "203.0.113.7:", "203.0.113.7:0", "203.0.113.7:70000", "a b", "http://x", "x/y", ":26700", "-x",
                          "u@h", "a:b:c"}) {
    const bool rejected = !normalize_server_addr(bad, kDefaultLobbyPort).has_value();
    if (!rejected) std::fprintf(stderr, "  accepted bad address %s\n", bad);
    CHECK(rejected);
  }
}

// PLAN 8.1: no staging or delivered build may contain a server address.
TEST(no_server_address_in_the_source) {
  const std::string needle = std::string("BUILTIN") + "_INTERNET_SERVER";
  const fs::path app = test::repo_root() / "app20" / "app";
  int files = 0;
  // the only IPv4 literals app/ may contain: loopback, any, broadcast and the default-route probe target
  const std::regex quad(R"(\b(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\b)");
  // [v22-polish-1] R4: every regular file below app/ (app/replay/ too); a directory read as a file aborts on Linux
  // (libstdc++ "Is a directory") and reads as empty on macOS, so the files inside it were never checked
  for (const auto& e : fs::recursive_directory_iterator(app)) {
    if (!e.is_regular_file()) continue;
    const std::string text = test::read_file(e.path());
    ++files;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
      const auto first = line.find_first_not_of(" \t");
      const std::string t = first == std::string::npos ? std::string() : line.substr(first);
      const bool constant = t.rfind("const", 0) == 0 || t.rfind("constexpr", 0) == 0 || t.rfind("static", 0) == 0;
      CHECK(!(constant && line.find(needle) != std::string::npos));
      for (auto it = std::sregex_iterator(line.begin(), line.end(), quad); it != std::sregex_iterator(); ++it) {
        const std::string ip = it->str();
        const bool allowed = ip == "127.0.0.1" || ip == "0.0.0.0" || ip == "255.255.255.255" || ip == "8.8.8.8" ||
                             ip.rfind("2.0.0", 0) == 0;   // version strings
        if (!allowed) std::fprintf(stderr, "  %s: address literal %s\n", e.path().u8string().c_str(), ip.c_str());
        CHECK(allowed);
      }
    }
  }
  CHECK(files > 5);
  CHECK_EQ(Settings{}.internet_server, std::string(""));
}

TEST(launch_errors_are_classified) {
  CHECK(launch_problem("Oyun motoru bulunamadi: /x") == ProblemCode::FilesMissing);
  CHECK(launch_problem("Oyun baslatilamadi: denied") == ProblemCode::LaunchFailed);
}

// ---- U3 additions ----

TEST(u3_settings_round_trip_and_bad_files_fall_back) {
  Settings s;
  s.player_name = "Ayşe";
  s.internet_server = "oyun.example.net";
  s.pads.pads[2].set("A", "x");
  s.show_fps = true;
  const std::string text = settings_to_json(s);
  Settings back;
  std::string err;
  CHECK(settings_from_json(text, back, &err));
  CHECK_EQ(back.player_name, std::string("Ayşe"));
  CHECK_EQ(back.pads.pads[2].a, std::string("x"));
  CHECK(back.show_fps);
  CHECK_EQ(settings_to_json(back), text);   // stable key order
  // a wrong type anywhere: the file is invalid as a whole (serde), the caller uses the defaults
  Settings bad;
  CHECK(!settings_from_json(R"({"player_name":5})", bad, &err));
  CHECK(!settings_from_json(R"({"keybindings":{"up":"W"}})", bad, &err));   // KeyBindings needs every key
  CHECK(!settings_from_json(R"({"mode":"Bogus"})", bad, &err));
  // save + load through the file (temp + rename)
  test::Scratch sc("settings");
  const std::string path = (sc.dir / "launcher_settings.json").u8string();
  CHECK(save_settings(path, s, &err));
  Settings loaded;
  CHECK(load_settings(path, loaded, &err));
  CHECK_EQ(loaded.internet_server, std::string("oyun.example.net"));
  Settings missing;
  CHECK(load_settings((sc.dir / "nope.json").u8string(), missing, &err));
  CHECK_EQ(missing.player_name, std::string("Bomber1"));
}

TEST(u3_auto_config_from_env) {
  const AutoConfig c = AutoConfig::from_env(test::env_of({{"BLT2_AUTO", "Host"},
                                                          {"BLT2_AUTO_START", "2"},
                                                          {"BLT2_AUTO_STARTS", "3"},
                                                          {"BLT2_RUNNER_ENV", "A=1, B=x=y,=bad,C"},
                                                          {"BLT2_AUTO_STATUS", " "}}));
  CHECK_EQ(c.mode.value_or(""), std::string("host"));
  CHECK_EQ(c.start_players.value_or(-1), 2);
  CHECK_EQ(c.starts_max, 3);
  CHECK(!c.status_path.has_value());
  CHECK_EQ(c.runner_env.size(), static_cast<size_t>(2));
  CHECK_EQ(c.runner_env[1].second, std::string("x=y"));
  CHECK(c.active());
  CHECK(!AutoConfig::from_env(test::env_of({})).active());
}
