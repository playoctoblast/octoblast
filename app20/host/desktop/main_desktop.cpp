// app20/host/desktop/main_desktop.cpp -- `blt2`, the U3 app on macOS, Windows and Linux (track A; U3_PLAN 2, 3).
//
//   blt2 [--size WxH] [--headless] [--debug-port N] [--frames N] [--shot FILE.png] [--assets DIR] [--shot-dir DIR]
//        [--no-prewarm] [--quiet]
//   blt2 --cli ... | --rom ... | --print-identity ...      CLI mode (the old blt2_runner command line)
//
//   --size WxH      open the window at exactly WxH points (default: 1280x800 shrunk to the screen)
//   --headless      SDL dummy video driver + software renderer, hidden window (CI, cloud)
//   --debug-port N  the automation port on 127.0.0.1:N (also BLT2_APP_DEBUG_PORT); verbs in host_loop.h
//   --frames N      exit after N frames; with --shot FILE the last frame is saved as PNG
//   env BLT2_WINDOW_TILE=i   place instance i beside the others (two-instance flows)
//
// The automation hook of the U2 launcher works unchanged: BLT2_AUTO / BLT2_AUTO_CMD / BLT2_AUTO_STATUS /
// BLT2_CONFIG_DIR / BLT2_UI_SHOT_DIR / BLT2_LOBBY_PORT (app/app_api.h 7).
#include <SDL.h>   // SDL_main on Windows (SDL2main, GUI subsystem: no console window)

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <TargetConditionals.h>
#if TARGET_OS_IOS
bool octo_ios_inet_host();   // [3.7 Q-IOS2] ios/app/src/ios_lan_host.mm: AppConfig::console_inet_host
#endif
#endif
#if defined(__ANDROID__)
#include <sys/system_properties.h>   // [3.7 W-LIDER] ro.product.model: the leaderboard's device label
bool blt2_android_inet_host();       // [3.7 Y-ANDKUR] android/src/android_inet_host.cpp: AppConfig::console_inet_host
#endif
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "app/app_api.h"
#include "host/common/app_config_fill.h"   // [3.6 UC-ANA-PROGRAM] the common AppConfig fill
#include "host/common/device_language.h"   // [3.7 S-DIL]
#include "host/desktop/file_dialog.h"
#include "host/desktop/host_loop.h"
#include "host/desktop/platform_desktop.h"   // [3.7 P-GALERI] video_shelf()
#include "host/desktop/own_key_host.h"       // [3.7 Z-ANAHTAR]
#include "host/desktop/speedtest_job.h"   // [3.5 HIZ-KAPI] --speedtest
#include "host/desktop/video_writer.h"   // [h265] video_export_supported
#if !BLT2_SESSION_STUB
#include "host/common/mem_probe.h"   // [3.6 DURUM-CIHAZ] the process memory of the [perf] lines
#include "app/perf_line.h"
#include "host/common/local_pace.h"   // [3.7 X-AKIS]
#include "GPU_Soft.h"   // [3.7 P-ANALIZ] melonDS::SetDefaultSoft2DThreads / SetSoft2DSkipPictures (core patch wp2 0005)
#include "session/session_api.h"   // the real session: CLI entry, SDL hints, identity (U3-3 integration)
#endif

#ifndef BLT2_DEFAULT_ASSETS_DIR
#define BLT2_DEFAULT_ASSETS_DIR ""
#endif

namespace {

namespace fs = std::filesystem;

bool parse_size(const char* s, int* w, int* h) { return std::sscanf(s, "%dx%d", w, h) == 2 && *w > 0 && *h > 0; }

#if BLT2_SESSION_STUB
bool is_cli_arg(const std::string& a) {
  return a == "--cli" || a == "--rom" || a == "--print-identity" || a == "--party" || a == "--engine" || a == "--save-path" ||
         a == "--input-config" || a == "--port";
}
#endif

#if BLT2_SESSION_STUB
int cli_mode(int argc, char** argv) {
  std::printf("CLI mode lives in the real session build\n");
  std::printf("(this binary was built with BLT2_SESSION_STUB=ON: no emulator, no ROM, no --print-identity;");
  std::printf(" arguments:");
  for (int i = 1; i < argc; ++i) std::printf(" %s", argv[i]);
  std::printf(")\n");
  return 2;
}
#else
// The real build hands the whole blt2_runner command line to session/ (CLI mode: the old runner's window and loop, so
// every wp2/m3b/y1/k1 flow tool keeps working against this binary). Two flags exist in both vocabularies, the runner's
// and the app's own (--headless, --frames N): they alone mean UI mode (CI, screenshots); a runner command line always
// carries --rom, --print-identity or --cli, or another runner flag.
bool wants_cli(int argc, char** argv) {
  std::vector<char*> rest;
  if (argc > 0) rest.push_back(argv[0]);
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--cli") return true;
    if (a == "--headless") continue;
    if (a == "--frames") {
      ++i;
      continue;
    }
    rest.push_back(argv[i]);
  }
  return blt2::session::is_cli_invocation(int(rest.size()), rest.data());
}
#endif

std::string exe_path(const char* argv0) {
#if defined(__APPLE__)
  {
    // inside a .app bundle SDL_GetBasePath() is Contents/Resources/, not the executable's folder: the LAN server
    // (Contents/MacOS/blt2-server) is looked up next to the real executable, rom/ and assets/ from Resources
    char buf[4096];
    uint32_t n = sizeof buf;
    if (_NSGetExecutablePath(buf, &n) == 0) {
      char rp[PATH_MAX];
      return realpath(buf, rp) ? std::string(rp) : std::string(buf);
    }
  }
#elif defined(__linux__)
  {
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) return std::string(buf, size_t(n));
  }
#endif
  if (char* b = SDL_GetBasePath()) {
    std::string base = b;
    SDL_free(b);
    return (fs::u8path(base) / fs::u8path(argv0).filename()).u8string();
  }
  return argv0;
}

// [3.7 X-ARAC, A-005] test apps must not read the owner's game controller. BLT2_TEST_NO_PADS=1 (set by the gates; never by
// the shipped app) turns off every SDL driver that reads a physical controller and hides any that would still show up; SDL's
// virtual controllers (`vpad attach`, the scripted pad tests) stay. Environment variables, not SDL_SetHint: they win over
// the party hints and survive SDL_Quit, so they hold in the app, in --cli and in child processes alike.
void test_without_pads() {
  const char* v = std::getenv("BLT2_TEST_NO_PADS");
  if (v == nullptr || std::strcmp(v, "1") != 0) return;
  for (const char* off : {"SDL_JOYSTICK_HIDAPI", "SDL_JOYSTICK_IOKIT", "SDL_JOYSTICK_MFI", "SDL_JOYSTICK_RAWINPUT",
                          "SDL_XINPUT_ENABLED", "SDL_DIRECTINPUT_ENABLED", "SDL_JOYSTICK_WGI"})
    SDL_setenv(off, "0", 1);
  SDL_setenv("SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT", "0x0000/0x0000", 1);   // second layer: only a virtual pad has no vendor / product
  std::fprintf(stderr, "[host] BLT2_TEST_NO_PADS=1: no game controller of this machine is opened (test run)\n");
}

}  // namespace

int main(int argc, char** argv) {
  test_without_pads();
  blt2::host::common::choose_local_pace();   // [3.7 X-AKIS] evenly spaced frames without a room on this platform too
#if BLT2_SESSION_STUB
  for (int i = 1; i < argc; ++i) {
    if (is_cli_arg(argv[i])) return cli_mode(argc, argv);
  }
#else
  if (blt2::host::wants_speedtest_cli(argc, argv)) return blt2::host::speedtest_cli(argc, argv);   // [3.5 HIZ-KAPI] the speed test without a window
  if (wants_cli(argc, argv)) return blt2::session::cli_main(argc, argv);
  blt2::session::sdl_hints_before_init();   // the party pad hints (U2-1), before the host's SDL_Init
#endif
  blt2::host::HostOptions o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--size") {
      if (!parse_size(next(), &o.window.width_pt, &o.window.height_pt)) return 2;
      o.window.exact_size = true;
    } else if (a == "--headless") {
      o.window.headless = true;
    } else if (a == "--debug-port") {
      o.debug_port = std::atoi(next());
    } else if (a == "--frames") {
      o.frames = std::atoi(next());
    } else if (a == "--shot") {
      o.shot_at_end = next();
    } else if (a == "--shot-dir") {
      o.shot_dir = next();
    } else if (a == "--assets") {
      o.assets_dir = next();
    } else if (a == "--no-prewarm") {
      o.prewarm_boards = false;
    } else if (a == "--quiet") {
      o.quiet = true;
#if defined(__APPLE__)
    } else if (a == "-AppleLanguages" || a == "-AppleLocale") {
      next();   // [3.7 S-DIL] macOS' own arguments (one run in another language): Foundation has read them already
#endif
    } else if (a == "--help" || a == "-h") {
      std::printf("blt2 [--size WxH] [--headless] [--debug-port N] [--frames N] [--shot FILE.png] [--assets DIR]\n"
                  "     [--shot-dir DIR] [--no-prewarm] [--quiet]   |   blt2 --cli <blt2_runner arguments>\n");
      return 0;
    } else {
      std::fprintf(stderr, "blt2: unknown argument %s (--help)\n", a.c_str());
      return 2;
    }
  }
  if (!o.shot_at_end.empty() && o.frames <= 0) o.frames = 3;
  if (o.debug_port == 0) {
    if (const char* p = std::getenv("BLT2_APP_DEBUG_PORT")) o.debug_port = std::atoi(p);
  }
  if (const char* t = std::getenv("BLT2_WINDOW_TILE")) o.window.tile_index = std::atoi(t);

  // where the app lives: the folder holding rom/ (Contents/Resources, the Windows zip folder, a dev tree), else the exe's
  const std::string exe = exe_path(argc > 0 ? argv[0] : "blt2");
  const bool windows = blt2::host::current_os() == blt2::app::Os::Windows;
  const auto has_rom = [](const std::string& d) {
    std::error_code ec;
    return fs::is_directory(fs::u8path(d) / "rom", ec);
  };
  const std::string exe_dir = fs::u8path(exe).parent_path().u8string();
  o.app.base_dir = blt2::app::base_dir_from_exe(exe, windows, has_rom).value_or(exe_dir);
#if defined(__ANDROID__)
  // [AND-3] the exe is the system's app_process: the app's own private folder (Context.getFilesDir()) is the base and
  // data folder (AND-OS); android/src/android_main.cpp copies the assets there and passes --assets
  if (const char* p = SDL_AndroidGetInternalStoragePath()) o.app.base_dir = p;
#endif
  if (o.assets_dir.empty()) {
    if (const char* d = std::getenv("BLT2_ASSETS_DIR")) o.assets_dir = d;
  }
  if (o.assets_dir.empty()) {
    // [R3P-3] the package's own assets, found from the exe (a v3 bundle's base dir is Contents/MacOS: it has no rom/),
    // then <base>/assets, else the build's source tree
    const auto has_fonts = [](const std::string& d) {
      std::error_code ec;
      return fs::is_directory(fs::u8path(d) / "fonts", ec);
    };
    o.assets_dir = blt2::app::assets_dir_from_exe(exe, o.app.base_dir, windows, has_fonts).value_or(BLT2_DEFAULT_ASSETS_DIR);
  }
  o.app.assets_dir = o.assets_dir;
  o.app.device_language = blt2::host::common::device_language();   // [3.7 S-DIL] the language of the very first start
  o.app.can_pick_files = blt2::host::file_dialog_available() && !o.window.headless;   // [v3-pub] Kurulum "Dosya seç"
  o.app.rom_path = (fs::u8path(o.app.base_dir) / "rom").u8string();   // the session picks the file (CLI: --rom)
  if (const char* s = std::getenv("BLT2_SERVER_BIN")) {
    o.app.server_bin = s;
  } else {
    for (const auto& c : blt2::app::server_bin_candidates(o.app.base_dir, exe_dir, windows)) {
      std::error_code ec;
      if (fs::exists(fs::u8path(c), ec)) {
        o.app.server_bin = c;
        break;
      }
    }
  }
#if BLT2_SESSION_STUB
  o.app.short_identity = "stub";
  o.app.long_identity = "stub build: no emulator, no network identity (BLT2_SESSION_STUB)";
  o.app.jit_available = false;
  o.app.static_identity = "stub";   // [v22-replay] the stub plays its synthetic replays
  o.app.replay_playback = blt2::session::replay_playback_supported();
  o.window.title = std::string(blt2::app::kAppTitle) + " (stub session)";   // [v3 polish 1] the channel's name
  // [v3 polish 1, V2-3] stub builds only (never shipped): BLT2_STUB_V3_SETUP=0|1 overrides the Kurulum flag, so the host
  // tests that drive a 2.x flow can run it in a v3 stub build after checking that the v3 first start opens on Kurulum
  if (const char* v = std::getenv("BLT2_STUB_V3_SETUP"); v != nullptr && *v != '\0') o.app.v3_setup = std::strcmp(v, "0") != 0;
#else
  o.window.title = o.app.app_title;   // release channel: "Bomberman Land Touch! 2" (Canlı) or "... TEST"
  {
    // The identity a room of this build presents, computed once without a console (session::probe_identity = the
    // path EngineSession::create takes for a room with EngineChoice::Auto). The Home pill shows its first 8 hex, the
    // REJECT 4 card says "Senin kimliğin: <it> · oda motoru JIT|yorumlayıcı", Gelişmiş/Hakkında show the long form.
    // Single-player and party sessions present the same class identity (they never meet a relay).
    // [3.6 UC-ANA-PROGRAM] the common AppConfig fill (host/common/app_config_fill.h): identity, replays, spectator link
    namespace hc = blt2::host::common;
    hc::CommonFill cf;
    cf.identity = hc::probe_once();
    cf.name_probe_error = true;   // Gelişmiş names the error, as it always did on the desktop
    cf.spectator_link = hc::spectator_link_direct();
    blt2::perf::set_mem_reader(&hc::mem_read);   // [3.6 DURUM-CIHAZ] the [perf] lines' rss_mb / peak_mb
    if (!cf.identity.ok) std::fprintf(stderr, "blt2: identity probe failed: %s\n", cf.identity.error.c_str());
    hc::fill_common(o.app, cf);
    // [E-FREEBIOS] the built-in FreeBIOS and the generated firmware: the app probes once at start through this
    o.app.identity_probe = hc::identity_probe_fn("blt2:");
    // the ROM file: a dev tree has no rom/ next to the exe, BLT2_ROM names the file there; a package has
    // Contents/Resources/rom/*.nds (the session needs a file, not the folder). [v3 win, RV3W-1] the scan is
    // app::rom_file_in: a name it cannot turn into text (Windows, not valid UTF-16) no longer ends every start
    std::string rom;
    if (const char* r = std::getenv("BLT2_ROM")) rom = r;
    if (rom.empty()) rom = blt2::app::rom_file_in(o.app.rom_path);
    if (!rom.empty()) o.app.rom_path = rom;
  }
#endif
  {
    // [h265] "Videoya çevir": offered where VideoToolbox gives an HEVC hardware encoder (macOS arm64) and the build plays
    // replays; the videos go to ~/Movies (BLT2_VIDEO_DIR for tests), else next to the replay file
    o.app.video_export = o.app.replay_playback && blt2::host::video_export_supported();
    if (const char* d = std::getenv("BLT2_VIDEO_DIR"); d != nullptr && *d != '\0') {
      o.app.video_dir = d;
    } else if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0' && blt2::host::current_os() == blt2::app::Os::MacOs) {
      o.app.video_dir = (fs::u8path(h) / "Movies").u8string();
    }
  }
  if (blt2::app::is_mobile_os(blt2::host::current_os())) {
    // [3.7 P-TELEFON] ruling 419: phones and tablets through the H.264 writer of their clips
    const char* off = std::getenv("BLT2_VIDEO_EXPORT");
    o.app.video_export = o.app.replay_playback && blt2::host::clip_export_supported() && !(off && std::string(off) == "off");
    o.app.video_dir.clear();
    o.app.video_shelf = blt2::host::DesktopPlatform::video_shelf();   // [3.7 P-GALERI] the gallery / Photos
    // MediaMuxer's MP4 has 32-bit offsets on the Android versions this app runs on (4 GB): 3.4 GB leaves room for a slowed game
    if (blt2::host::current_os() == blt2::app::Os::Android) o.app.video_max_bytes = 3400000000ull;
  }
  if (o.app.video_export || blt2::host::clip_export_supported()) o.app.own_key = blt2::host::own_key_host();   // [3.7 Z-ANAHTAR] where films are made
  // [3.7 P-ANALIZ] «Analiz» in Tekrarlar: the host's analysis job (host/desktop/analysis_job.h) wherever this build plays replays (Mac,
  // Windows, Android, iOS: no encoder is needed). BLT2_REPLAY_ANALYSIS=off hides the button (tests).
  o.app.replay_analysis = o.app.replay_playback && !(std::getenv("BLT2_REPLAY_ANALYSIS") && std::string(std::getenv("BLT2_REPLAY_ANALYSIS")) == "off");
  // [3.7 P-OZET] the analysis after a match by itself: Mac and Windows (the phones keep «Analiz» as their button: battery, heat, the slow ones).
  // BLT2_AUTO_ANALYSIS=off / on overrides it (tests)
  o.app.auto_analysis = o.app.replay_analysis && !blt2::app::is_mobile_os(blt2::host::current_os());
  if (const char* aa = std::getenv("BLT2_AUTO_ANALYSIS"); aa != nullptr && *aa != '\0')
    o.app.auto_analysis = o.app.replay_analysis && std::string(aa) == "on";
#if !BLT2_SESSION_STUB
  // nobody sees the job's frames: its console gets one 2D worker whose pictures are skipped (about twice as fast; the emulated state is
  // the same, tools/replay36_gate.py), and the next session gets the renderer it had before
  {
    auto before = std::make_shared<int>(0);
    o.analysis_hooks.create = [before](const blt2::session::SessionConfig& c, std::string* e) {
      *before = melonDS::DefaultSoft2DThreads();
      melonDS::SetDefaultSoft2DThreads(1);
      melonDS::SetSoft2DSkipPictures(true);
      return blt2::session::EngineSession::create(c, e);
    };
    o.analysis_hooks.end = [before] {
      melonDS::SetSoft2DSkipPictures(false);
      melonDS::SetDefaultSoft2DThreads(*before);
    };
    o.export_hooks.create = o.analysis_hooks.create;   // [3.7 P-VIDEO1]
    o.export_hooks.end = o.analysis_hooks.end;
    o.export_hooks.skip_pictures = [](bool skip) { melonDS::SetSoft2DSkipPictures(skip); };
  }
#endif
  {
    // [3.7 P-KLIP] the replay player's «Paylaş» (a short H.264 clip): offered where the device has an H.264 + AAC encoder (Mac on both
    // slices, Windows with Media Foundation, Android MediaCodec; video_writer.h) and the build plays replays. The clip goes to
    // ~/Movies (macOS) / the Videos folder (Windows) and its folder opens; phones hand it to the
    // share sheet and put it into the gallery / Photos (app/video_shelf.h). BLT2_CLIP_DIR for tests.
    o.app.clip_export = o.app.replay_playback && blt2::host::clip_export_supported();
    o.app.video_high = blt2::host::video_high_offer;   // [3.7 P-VIDEO2]
    // [3.7 Q-IOS4] the expiry card of a free-account iPhone / iPad copy: ios_main.mm reads the profile and sets the number on the day it shows
    if (const char* ed = std::getenv("BLT2_EXPIRY_DAYS"); ed != nullptr && *ed != '\0' && blt2::host::current_os() == blt2::app::Os::IOS)
      o.app.expiry_days = std::atoi(ed);
    const blt2::app::Os os = blt2::host::current_os();
    if (const char* d = std::getenv("BLT2_CLIP_DIR"); d != nullptr && *d != '\0') {
      o.app.clip_dir = d;
    } else if (os == blt2::app::Os::MacOs) {
      if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0') o.app.clip_dir = (fs::u8path(h) / "Movies").u8string();
    } else if (os == blt2::app::Os::Windows) {
#ifdef _WIN32
      o.app.clip_dir = blt2::host::windows_videos_dir();   // [3.7 Y-WINDOWS]
#endif
    }
  }
  {
    // [3.5 HIZ-KAPI] the device speed test and the server gate (ruling 200): this host (Mac, Windows, Android, iOS) runs the test; the Switch
    // and the PS4 have their own hosts and are exempt (fixed hardware). The fingerprint names no person and no machine: platform, cores, RAM, engine.
    using blt2::app::Os;
    o.app.speed_supported = true;
    const Os os = blt2::host::current_os();
    const char* plat = os == Os::MacOs ? "mac" : os == Os::Windows ? "windows" : os == Os::Android ? "android" : os == Os::IOS ? "ios" : "pc";
    o.app.speed_device = blt2::app::speedtest::device_key(plat, SDL_GetCPUCount(), SDL_GetSystemRAM(), o.app.jit_available ? "jit" : "interp");
#if defined(__ANDROID__)
    {   // [3.7 W-LIDER] the model for the leaderboard's device label ("Android Redmi A1"); the app cleans and cuts it
      char model[PROP_VALUE_MAX] = {0};
      if (__system_property_get("ro.product.model", model) > 0) o.app.device_model = model;
    }
#endif
    const char* sg = std::getenv("BLT2_SPEED_GATE");   // 0 / off: no speed rules for this run; 1 / on: the rules even under automation
    const bool automated = o.debug_port > 0 || std::getenv("BLT2_AUTO") != nullptr || std::getenv("BLT2_AUTO_CMD") != nullptr;
    if (sg != nullptr && *sg != '\0') o.app.speed_gate = std::strcmp(sg, "0") != 0 && std::strcmp(sg, "off") != 0;
    else o.app.speed_gate = !(o.app.test_build && automated);   // an automated TEST app (the gates) plays by no speed rules unless asked
    o.app.speed_first_run = o.app.speed_gate && !automated && !o.window.headless;
  }
#if defined(__ANDROID__)
  // [3.7 Y-ANDKUR] the phone creates internet rooms like the Switch and the PS4 (ruling 69 F3; build option BLT2_ANDROID_INET_HOST)
  o.app.console_inet_host = blt2_android_inet_host();
#elif defined(__APPLE__) && TARGET_OS_IOS
  o.app.console_inet_host = octo_ios_inet_host();   // [3.7 Q-IOS2] the iPhone and the iPad too
#endif
  blt2::host::DesktopApp app;
  return app.run(o);
}
