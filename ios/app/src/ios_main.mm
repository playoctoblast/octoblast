// ios/app/src/ios_main.mm -- IOS-1 (docs/v35/IOS-1.md): SDL_main of the Octoblast iPad/iPhone app. Mirrors android/src/android_main.cpp.
//
// SDL's UIKit entry (SDL2main: main() -> SDL_UIKitRunApp) calls SDL_main below on the main thread. This entry
//   1. sends the app's stdout / stderr (the desktop host's and the session's log lines) to the console AND to <Documents>/octoblast.log
//      (the last start only, capped), through a pipe;
//   2. TEST channel only: reads <Documents>/octoblast_test_env.txt (KEY=VALUE lines; put there with `devicectl device copy to`) into the
//      environment, so the host's automation (BLT2_AUTO_CMD, BLT2_UI_SHOT_DIR, BLT2_APP_DEBUG_PORT, ...) works on the device as on the desktop.
//      The live channel never reads it;
//   3. makes the app's Documents folder the data folder (BLT2_CONFIG_DIR unless the test environment set it): saves/, settings and
//      the log are there, and the Files app shows it (UIFileSharingEnabled, owner answer s64). The assets are the bundle's own files;
//   4. sets the SDL hints of a touch device and runs the desktop host's main (app20/host/desktop/main_desktop.cpp, built as
//      blt2_desktop_main) with --assets.
// Q-IOS1 (docs/v37/Q-IOS1.md): 5. starts the iOS halves of the phone host's seams (ios_host.h): Kurulum's file picker, the app hidden or
// interrupted, the soft keyboard's height, the sound output.
#include <SDL.h>
#include <SDL_syswm.h>   // EVT-2: the UIWindow of the SDL window, for the share sheet

#include "app/app_api.h"
#include "ics_share.h"                      // EVT-2: which path may be handed to the share sheet
#include "clip_share.h"                     // [3.7 Q-IOS4] which video may be handed to the share sheet
#include "expiry_notice.h"                  // [3.7 Q-IOS4] the expiry card of a free-account copy
#include "ios_host.h"
#include "host/desktop/platform_desktop.h" // EVT-2: DesktopPlatform::set_share_file_hook
#include "ui/text_input_gate.h"   // the soft keyboard follows the edited field (AND-KB)

#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <ctime>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

int blt2_desktop_main(int argc, char** argv);

namespace {

constexpr long kLogFileCap = 32L * 1024 * 1024;   // the file copy of the log stops here (the console keeps going)

// ---- 1. stdout / stderr -> console + file -----------------------------------------------------------------------------------
int g_log_pipe[2] = {-1, -1};
int g_console_fd = -1;   // the original stderr (devicectl --console, Xcode)
FILE* g_log_file = nullptr;
std::atomic<long> g_log_bytes{0};

void* log_pump(void*) {
  char buf[2048];
  for (;;) {
    const ssize_t n = read(g_log_pipe[0], buf, sizeof buf);
    if (n <= 0) break;
    if (g_console_fd >= 0) {
      ssize_t off = 0;
      while (off < n) {
        const ssize_t w = write(g_console_fd, buf + off, size_t(n - off));
        if (w <= 0) break;
        off += w;
      }
    }
    if (g_log_file != nullptr && g_log_bytes.load() < kLogFileCap) {
      std::fwrite(buf, 1, size_t(n), g_log_file);
      std::fflush(g_log_file);
      g_log_bytes += long(n);
    }
  }
  return nullptr;
}

void redirect_logs(const std::string& docs) {
  if (!docs.empty()) {
    // [3.6 H-GUNLUK-YUKLE A-039] the previous start's log is kept as octoblast.prev.log (one generation): the file is opened "w" at every
    // start, so a crash's log was gone as soon as the app was opened again, and the log upload could send nothing of it
    std::rename((docs + "/octoblast.log").c_str(), (docs + "/octoblast.prev.log").c_str());
    g_log_file = std::fopen((docs + "/octoblast.log").c_str(), "w");
  }
  if (pipe(g_log_pipe) != 0) return;
  g_console_fd = dup(2);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IOLBF, 0);
  dup2(g_log_pipe[1], 1);
  dup2(g_log_pipe[1], 2);
  pthread_t t;
  if (pthread_create(&t, nullptr, log_pump, nullptr) == 0) pthread_detach(t);
}

// ---- 2. the TEST channel's test environment ---------------------------------------------------------------------------------
void read_test_env(const std::string& docs) {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  (void)docs;
  // no automation in the live app (as android_main.cpp, AND-12): whatever a debugger or a launcher left in the environment is cleared
  std::vector<std::string> names;
  for (NSString* k in NSProcessInfo.processInfo.environment)
    if ([k hasPrefix:@"BLT2_"] || [k hasPrefix:@"NDS_"]) names.push_back(k.UTF8String);
  for (const std::string& n : names) unsetenv(n.c_str());
#else
  if (docs.empty()) return;
  FILE* f = std::fopen((docs + "/octoblast_test_env.txt").c_str(), "r");
  if (f == nullptr) return;
  char buf[4096];
  int n = 0;
  while (std::fgets(buf, sizeof buf, f) != nullptr) {
    std::string l = buf;
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
    if (l.empty() || l[0] == '#') continue;
    const size_t eq = l.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    const std::string k = l.substr(0, eq);
    if (k.rfind("BLT2_", 0) != 0 && k.rfind("NDS_", 0) != 0 && k.rfind("SDL_", 0) != 0) continue;   // ours and SDL's only
    std::string v = l.substr(eq + 1);
    if (v.rfind("@DOCS", 0) == 0) v = docs + v.substr(5);   // the container's folder changes with every install: "@DOCS/x" is <Documents>/x
    setenv(k.c_str(), v.c_str(), 1);
    std::fprintf(stderr, "[ios] test env %s\n", k.c_str());
    ++n;
  }
  std::fclose(f);
  std::fprintf(stderr, "[ios] %d test environment entries\n", n);
#endif
}

bool is_dir(const std::string& p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// ---- EVT-2: "Takvime ekle" opens the share sheet with the event's .ics file (Add to Calendar is one of its actions) --------------------
// The app (app/app_state.cpp) writes <Documents>/events/octoblast-<8 hex>.ics and asks PlatformServices::share_file; DesktopPlatform
// forwards it here. Only that exact file of that folder is offered (ics_share.h). The sheet is presented on the main queue
// from the SDL window's root view controller (a popover on the iPad, centred: it has no source button of its own: the UI is drawn by
// SDL). The answer is only "queued": the system's own sheet reports nothing back. Not tried on a device here (docs/v35/EVT-2.md).
// [3.7 Q-IOS4] the replay player's videos (the clip, «Video oluştur», «Maç özeti»: "video/mp4") go the same way, with their own rule
// (clip_share.h: a finished <data>/clips/<name>.mp4 only). [3.7 P-GALERI] the app moves the video into Photos itself once the sheet is
// closed (ios_photos.mm), so the sheet's own "Save Video" is left out (it would make a second one) and the file is kept until then.
struct Sheet : blt2::host::SheetWatch {                  // up: from the call until the sheet is closed; done: its completion handler ran. Main thread only
  UIViewController* __weak from = nil;
  UIActivityViewController* __weak sheet = nil;
} g_sheet;

bool share_file(const std::string& docs, const std::string& path, const std::string& mime) {
  const bool video = mime == "video/mp4";
  const char* what = video ? "video" : "calendar";
  if (video ? !blt2::host::clip_share_file_ok(path, docs) && !blt2::host::clip_share_file_ok(path, octo_ios::share_twins_root()) : !blt2::host::calendar_share_path_ok(path, docs)) {
    std::fprintf(stderr, "[ios] %s: refused a path outside <data>/%s\n", what, video ? "clips" : "events");
    return false;
  }
  NSString* p = [NSString stringWithUTF8String:path.c_str()];
  if (p == nil || ![[NSFileManager defaultManager] fileExistsAtPath:p]) return false;
  std::fprintf(stderr, "[ios] %s: share sheet queued\n", what);
  if (video) g_sheet = Sheet{}, g_sheet.up = true, g_sheet.asked_at = CACurrentMediaTime();
  dispatch_async(dispatch_get_main_queue(), ^{
    if (video && !g_sheet.up) {   // [3.7 P-GALERI2] given up meanwhile: the file may be on its way to Photos
      std::fprintf(stderr, "[ios] %s: share sheet too late, not shown\n", what);
      return;
    }
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
    if (const char* nv = std::getenv("BLT2_SHARE_SHEET_NEVER"); video && nv != nullptr && nv[0] == '1') {   // TEST, sim_gate_gal.py: a sheet iOS never shows
      std::fprintf(stderr, "[ios] %s: share sheet left out by the test\n", what);
      return;
    }
#endif
    UIViewController* vc = nil;
    SDL_Window* w = SDL_GetWindowFromID(1);
    if (w != nullptr) {
      SDL_SysWMinfo info;
      SDL_VERSION(&info.version);
      if (SDL_GetWindowWMInfo(w, &info) && info.subsystem == SDL_SYSWM_UIKIT) vc = info.info.uikit.window.rootViewController;
    }
    while (vc.presentedViewController != nil) vc = vc.presentedViewController;
    if (vc == nil) {
      std::fprintf(stderr, "[ios] %s: no view controller to present the share sheet\n", what);
      if (video) g_sheet.up = false;
      return;
    }
    UIActivityViewController* sheet = [[UIActivityViewController alloc] initWithActivityItems:@[ [NSURL fileURLWithPath:p] ]
                                                                         applicationActivities:nil];
    if (video) {
      sheet.excludedActivityTypes = @[ UIActivityTypeSaveToCameraRoll ];
      g_sheet.from = vc;
      g_sheet.sheet = sheet;
    }
    if (sheet.popoverPresentationController != nil) {   // iPad: a popover needs an anchor; the middle of the screen, no arrow
      sheet.popoverPresentationController.sourceView = vc.view;
      sheet.popoverPresentationController.sourceRect = CGRectMake(CGRectGetMidX(vc.view.bounds), CGRectGetMidY(vc.view.bounds), 1, 1);
      sheet.popoverPresentationController.permittedArrowDirections = 0;
    }
    sheet.completionWithItemsHandler = ^(UIActivityType type, BOOL completed, NSArray*, NSError* e) {   // the log only: nothing goes back
      std::fprintf(stderr, "[ios] %s: share sheet closed (%s%s%s)\n", what, completed ? "done: " : "not done", completed && type ? type.UTF8String : "",
                   e != nil ? ", error" : "");
      if (video) g_sheet.done = true;
    };
    [vc presentViewController:sheet animated:YES completion:^{
      std::fprintf(stderr, "[ios] %s: share sheet shown\n", what);
      if (video) g_sheet.shown = true;
    }];
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
    // TEST channel, the simulator's gates (ios/tools/sim_gate_q4.py): the app closes its own sheet after N s (nobody taps the system's UI)
    if (const char* ac = std::getenv("BLT2_SHARE_SHEET_AUTOCLOSE"); ac != nullptr && std::atof(ac) > 0) {
      UIActivityViewController* __weak weak = sheet;
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(std::atof(ac) * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        UIActivityViewController* sh = weak;
        if (sh != nil && sh.presentingViewController != nil) {
          [sh dismissViewControllerAnimated:NO completion:nil];
          std::fprintf(stderr, "[ios] %s: share sheet closed by the test\n", what);
        }
      });
    }
#endif
  });
  return true;
}

}  // namespace

// [3.7 P-GALERI] the rule is clip_share.h SheetWatch
bool octo_ios::share_sheet_up() {
  if (!g_sheet.up) return false;
  UIViewController* from = g_sheet.from;
  const bool busy = g_sheet.busy(g_sheet.sheet.presentingViewController != nil, from != nil && from.presentedViewController != nil, CACurrentMediaTime());
  if (!busy && !g_sheet.shown && !g_sheet.done) std::fprintf(stderr, "[ios] video: the share sheet never appeared, going on\n");
  return busy;
}

namespace {

// ---- [3.7 Q-IOS4] the expiry card: the app's own embedded.mobileprovision, once a day at most, 2 days before the end ---------------------
// The number goes to the app as BLT2_EXPIRY_DAYS (main_desktop.cpp -> AppConfig::expiry_days; the app shows the card on the home screen).
// <data>/expiry_notice_day.txt keeps the local date of the last card. TEST channel only, for the simulator's pictures and the gates:
// BLT2_EXPIRY_PROFILE (a fake profile file instead of the bundle's) and BLT2_EXPIRY_NOW (Unix seconds instead of the clock).
std::string read_all(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

void expiry_start(const std::string& data_root) {
  std::string profile;
  @autoreleasepool {
    NSString* p = [[NSBundle mainBundle] pathForResource:@"embedded" ofType:@"mobileprovision"];
    if (p != nil) profile = p.UTF8String;
  }
  int64_t now = int64_t(std::time(nullptr));
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  if (const char* t = std::getenv("BLT2_EXPIRY_PROFILE"); t != nullptr && *t != '\0') profile = t;
  if (const char* t = std::getenv("BLT2_EXPIRY_NOW"); t != nullptr && *t != '\0') now = std::atoll(t);
#endif
  const std::string bytes = profile.empty() ? std::string() : read_all(profile);
  char today[16] = {0};
  const std::time_t tt = std::time_t(now);
  struct tm lt {};
  if (localtime_r(&tt, &lt) != nullptr) std::strftime(today, sizeof today, "%Y-%m-%d", &lt);
  const std::string stamp = data_root.empty() ? std::string() : data_root + "/expiry_notice_day.txt";
  const std::string last = stamp.empty() ? std::string() : blt2::host::expiry_read_stamp(stamp);   // [3.7 Q-IOS6] at most 32 bytes (Files-visible)
  const std::optional<int64_t> exp = blt2::host::expiry_of_profile(bytes);
  const int days = blt2::host::expiry_notice_today(bytes, now, today, last);
  std::fprintf(stderr, "[ios] expiry: %s, %d day(s) left, card %s\n", bytes.empty() ? "no profile" : exp ? "profile read" : "no date in the profile",
               exp ? blt2::host::expiry_days_left(*exp, now) : -1, days > 0 ? "today" : "no");
  if (days <= 0) return;
  setenv("BLT2_EXPIRY_DAYS", std::to_string(days).c_str(), 1);
  if (!stamp.empty())
    if (FILE* f = std::fopen(stamp.c_str(), "w")) {
      std::fprintf(f, "%s\n", today);
      std::fclose(f);
    }
}

}  // namespace

int main(int, char**) {   // SDL.h renames it SDL_main (extern "C", declared by SDL_main.h)
  std::string docs;
  std::string assets;
  std::string os_version;
  std::string support;   // Library/Application Support: the copy of the game file (not in the Files app)
  @autoreleasepool {
    NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    if (dirs.count > 0) docs = dirs[0].UTF8String;
    NSString* res = [[NSBundle mainBundle] resourcePath];
    if (res != nil) assets = std::string(res.UTF8String) + "/assets";
    os_version = [[NSProcessInfo processInfo] operatingSystemVersionString].UTF8String;
    NSArray<NSString*>* sup = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    if (sup.count > 0) support = sup[0].UTF8String;
  }
  redirect_logs(docs);
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  const char* channel = "live";
#else
  const char* channel = "test";
#endif
  std::fprintf(stderr, "[ios] octoblast: channel %s, lobby port %d (live line %d), documents %s, %s\n", channel,
               blt2::app::kDefaultLobbyPort, blt2::app::kLiveLobbyPort, docs.c_str(), os_version.c_str());
  read_test_env(docs);
  // the data folder: the app's Documents (saves/, settings); BLT2_CONFIG_DIR from the test environment wins
  if (!docs.empty()) setenv("BLT2_CONFIG_DIR", docs.c_str(), 0);

  // the UI has portrait and landscape layouts (MUI-1); Info.plist limits the iPhone to the three it supports
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "Portrait PortraitUpsideDown LandscapeLeft LandscapeRight");
  // a finger is a finger: no synthetic mouse from touches is lost, no touch from the mouse (as on Android)
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");   // SDL would list the accelerometer as a joystick and keep it running
  // the indicator is dimmed and the first swipe from an edge belongs to the app: a thumb on the touch buttons does not leave a match
  SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");

  {   // the UI starts the soft keyboard when a text field opens and stops it when it closes (ui/text_input_gate.h), as on Android
    blt2::ui::TextInputSink sink;
    sink.start = [](int x, int y, int w, int h) {   // no SDL_SetTextInputRect: the UI lifts the field itself (ios_keyboard.mm)
      SDL_StartTextInput();
      std::fprintf(stderr, "[ios] text input start (field %d,%d %dx%d)\n", x, y, w, h);
    };
    sink.stop = []() {
      SDL_StopTextInput();
      std::fprintf(stderr, "[ios] text input stop\n");
    };
    blt2::ui::set_text_input_sink(std::move(sink));
  }

  {   // EVT-2: the calendar file hand-off (the data folder is Documents unless the test environment moved it)
    const char* cd = std::getenv("BLT2_CONFIG_DIR");
    const std::string data_root = cd != nullptr && *cd != '\0' ? std::string(cd) : docs;
    expiry_start(data_root);   // [3.7 Q-IOS4]
    octo_ios::setup_files_start(support, data_root + "/launcher_settings.json");
    octo_ios::lifecycle_start(data_root);
    octo_ios::screen_start();
    octo_ios::keyboard_start();
    octo_ios::audio_start();
    octo_ios::voice_start();
    octo_ios::input_start();
    octo_ios::pads_start();   // [3.7 Q-KOL] H-474: before the host's SDL_Init
    octo_ios::net_start();
    octo_ios::photos_start(data_root);   // [3.7 P-GALERI]
    blt2::host::DesktopPlatform::set_share_file_hook(
        [data_root](const std::string& path, const std::string& mime) { return share_file(data_root, path, mime); });
  }

  std::vector<std::string> args = {"octoblast"};
  if (is_dir(assets + "/fonts")) {
    args.push_back("--assets");
    args.push_back(assets);
  } else {
    std::fprintf(stderr, "[ios] assets missing in the bundle (%s)\n", assets.c_str());
  }
  std::vector<char*> argv;
  for (std::string& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  const int rc = blt2_desktop_main(int(args.size()), argv.data());
  std::fprintf(stderr, "[ios] main returned %d\n", rc);
  return rc;
}
