// ios/app/src/ios_files.mm -- Q-IOS1: Kurulum's "Dosya seç" on iOS.
//
// app20/host/desktop/file_dialog.h is the desktop host's one dialog seam; its .cpp answers "no dialog" on iOS. This file defines the same
// two functions in the app's own sources, so the linker takes these and never pulls file_dialog.cpp's object out of the
// blt2_host_desktop archive (as android/src/android_file_dialog.cpp does). No app20 file is edited: no room identity input changes.
//
// pick_open_file() does not block: it presents the system's document picker (Files, iCloud Drive, what AirDrop saved) and returns
// "nothing chosen" at once. What the player picked is copied on a worker queue into <Library/Application Support>/setup/ (setup_stage.h;
// a file coordinator read, so an iCloud file is downloaded first); each copy becomes an SDL_DROPFILE event, which the host loop turns
// into AppMachine::on_files: the Kurulum sorts it by content and checks it with the shared app/setup.cpp. Closing the picker changes
// nothing. A copy that fails (a full device) leaves the board and the file accepted before as they are, and says so in a system alert.
// [3.7 Q-CILA1 ICLOUD] A file that is still only in iCloud (or another provider) is downloaded inside the coordinated read: while that takes
// longer than a moment a system alert says so, with a spinner and «İptal», which cancels the download (NSFileCoordinator cancel); the board
// and the file accepted before stay as they are. iOS gives an app no percentage for a file outside its own iCloud container, so the
// sign is a spinner, not a bar.
#include <SDL.h>
#include <SDL_syswm.h>

#include "app/app_api.h"   // [3.7 Q-IOS6] read_settings_text
#include "app/device_lang.h"   // [3.7 S-DIL]
#include "host/common/device_language.h"
#include "host/desktop/file_dialog.h"
#include "ios_host.h"
#include "pick_wait.h"
#include "setup_stage.h"

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

std::unique_ptr<octo_setup::Stage> g_stage;   // used on g_queue only (after setup_files_start)
std::string g_settings;
dispatch_queue_t g_queue;

UIViewController* top_controller(SDL_Window* w) {
  UIViewController* vc = nil;
  if (w == nullptr) w = SDL_GetWindowFromID(1);
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (w != nullptr && SDL_GetWindowWMInfo(w, &info) && info.subsystem == SDL_SYSWM_UIKIT) vc = info.info.uikit.window.rootViewController;
  while (vc.presentedViewController != nil) vc = vc.presentedViewController;
  return vc;
}

bool english() {   // the app's own language setting ("en"; anything else = Turkish); [3.7 S-DIL] no settings file yet: the first start's rule
  // [3.7 Q-IOS6] the settings file is in the Files-visible Documents: read through the shared reader, at most kSettingsFileMax = 1 MiB (was read whole)
  std::string t, err, v;
  const int got = blt2::app::read_settings_text(g_settings, &t, &err);
  if (got == 0) return blt2::app::first_language(blt2::host::common::device_language()) == "en";
  return got > 0 && octo_setup::json_string(t, "language", &v) && (v == "en" || v == "EN");
}

void say_copy_failed(bool no_space) {   // main queue. texts: ruling 424 (Q-IOS1)
  UIViewController* vc = top_controller(nullptr);
  if (vc == nil) return;
  if (vc.isBeingDismissed) {   // [3.7 Q-CILA2] the picker is still closing: the system would refuse the alert and the message would be lost
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ say_copy_failed(no_space); });
    return;
  }
  const bool en = english();
  NSString* t = en ? @"The file could not be copied" : @"Dosya kopyalanamadı";
  NSString* m = no_space ? (en ? @"There is not enough free space on this device. Free some space and choose the file again."
                               : @"Bu cihazda yeterli boş yer yok. Biraz yer açıp dosyayı yeniden seç.")
                         : (en ? @"The file could not be read. Choose it again." : @"Dosya okunamadı. Yeniden seç.");
  UIAlertController* a = [UIAlertController alertControllerWithTitle:t message:m preferredStyle:UIAlertControllerStyleAlert];
  [a addAction:[UIAlertAction actionWithTitle:(en ? @"OK" : @"Tamam") style:UIAlertActionStyleDefault handler:nil]];
  [vc presentViewController:a animated:YES completion:nil];
}

// [3.7 Q-CILA1 ICLOUD] the "getting the file" alert; [3.7 Q-CILA2 H-466] when it is up: pick_wait.h. Main queue only
struct Batch {   // one pick
  int id = 0;
  std::atomic<bool> cancel{false};   // «İptal»
  std::atomic<bool> over{false};     // the worker is through; batch_ended() follows on the main queue
  NSFileCoordinator* fc = nil;       // set before the batch is shared with a queue
};
std::map<int, std::shared_ptr<Batch>> g_running;
octo_setup::PickWait g_wait;
UIAlertController* g_wait_alert = nil;

void cancel_copy(const char* why) {   // «İptal»: everything that is still coming
  for (auto& [id, b] : g_running) {
    if (b->cancel.exchange(true)) continue;
    std::fprintf(stderr, "[ios] setup: the download was cancelled (%s)\n", why);
    [b->fc cancel];
  }
}

bool open_wait(uint64_t alert) {
  UIViewController* vc = top_controller(nullptr);
  if (vc == nil || vc.isBeingDismissed || vc.isBeingPresented) {   // the picker is still closing: a moment later, if it is still wanted
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ g_wait.retry(); });
    return false;
  }
  const bool en = english();   // texts: ruling 424 (Q-CILA1)
  UIAlertController* a = [UIAlertController alertControllerWithTitle:(en ? @"Getting the file" : @"Dosya alınıyor")
                                                             message:(en ? @"The file is being downloaded from iCloud or another place. This may take a while.\n\n\n"
                                                                         : @"Dosya iCloud'dan ya da başka bir yerden indiriliyor. Biraz sürebilir.\n\n\n")
                                                      preferredStyle:UIAlertControllerStyleAlert];
  [a addAction:[UIAlertAction actionWithTitle:(en ? @"Cancel" : @"İptal") style:UIAlertActionStyleCancel handler:^(UIAlertAction*) {
    cancel_copy("the player");
    for (auto& [id, b] : g_running) g_wait.ended(id);   // the sign is not wanted any more, also before the worker has stopped
    g_wait.closed(alert);   // the system has closed the alert
  }]];
  UIActivityIndicatorView* spin = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
  spin.translatesAutoresizingMaskIntoConstraints = NO;
  [spin startAnimating];
  [a.view addSubview:spin];
  [spin.centerXAnchor constraintEqualToAnchor:a.view.centerXAnchor].active = YES;
  [spin.bottomAnchor constraintEqualToAnchor:a.view.bottomAnchor constant:-62].active = YES;
  bool coming = false;   // the worker can be through while its batch_ended() still waits behind this call: looked at last, the alert is made
  for (const auto& [id, b] : g_running) coming = coming || !b->over.load();
  if (!coming) return false;
  g_wait_alert = a;
  std::fprintf(stderr, "[ios] setup: the file is still coming: the download sign is shown\n");
  [vc presentViewController:a animated:YES completion:^{ g_wait.opened(alert); }];
  if (vc.presentedViewController != a) {   // refused by the system: no completion will come
    g_wait_alert = nil;
    std::fprintf(stderr, "[ios] setup: ... not taken by the system, asked again\n");
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ g_wait.retry(); });
    return false;
  }
  return true;
}

void close_wait(uint64_t alert) {
  UIAlertController* a = g_wait_alert;
  g_wait_alert = nil;
  std::fprintf(stderr, "[ios] setup: the download sign is closed\n");
  if (a == nil || a.presentingViewController == nil) {   // gone already
    dispatch_async(dispatch_get_main_queue(), ^{ g_wait.closed(alert); });
    return;
  }
  [a.presentingViewController dismissViewControllerAnimated:YES completion:^{ g_wait.closed(alert); }];
}

void batch_ended(int id) {
  g_running.erase(id);
  g_wait.ended(id);
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  // TEST channel, sim_gate pick-fast: what is really on the screen 2 s after a pick has ended (nothing else is picked then)
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    UIViewController* top = top_controller(nullptr);
    std::fprintf(stderr, "[ios] setup: 2 s after pick %d: %s on the screen, sign %s\n", id,
                 [top isKindOfClass:[UIAlertController class]] ? "an alert" : "no alert", g_wait.up() ? "up" : "down");
  });
#endif
}

void deliver(const octo_setup::Result& r) {   // any thread: SDL_PushEvent is thread safe
  std::fprintf(stderr, "[ios] setup: %zu picked file(s) copied, %d failed%s\n", r.paths.size(), r.failed, r.no_space ? " (the device is full)" : "");
  for (const std::string& p : r.paths) {
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_DROPFILE;
    e.drop.file = SDL_strdup(p.c_str());   // the host loop SDL_free()s it
    if (e.drop.file == nullptr || SDL_PushEvent(&e) < 0) {
      std::fprintf(stderr, "[ios] setup: could not queue a picked file\n");
      SDL_free(e.drop.file);
    }
  }
  if (r.failed > 0) {
    const bool full = r.no_space;
    dispatch_async(dispatch_get_main_queue(), ^{ g_wait.when_clear([full] { say_copy_failed(full); }); });   // never over a closing sign
  }
}

// what the picker answered: copied on the worker queue (a 64 MB file takes a moment, an iCloud one longer), each under its own
// security scope and file coordination
void take_urls(NSArray<NSURL*>* urls) {   // main queue (the picker's delegate; SDL's main loop for the TEST pick)
  static int last = 0;
  const auto batch = std::make_shared<Batch>();
  const int id = batch->id = ++last;
  batch->fc = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
  g_running[id] = batch;
  g_wait.open = open_wait;
  g_wait.close = close_wait;
  g_wait.picked(id);
  // [3.7 Q-CILA1 ICLOUD] still coming after 0.8 s: the download sign (a file already on the device is copied before that)
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.8 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ g_wait.due(id); });
  dispatch_async(g_queue, ^{
    NSMutableArray<NSURL*>* scoped = [NSMutableArray array];
    for (NSURL* u in urls) {
      if ([u startAccessingSecurityScopedResource]) [scoped addObject:u];
    }
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
    // TEST channel: BLT2_IOS_TEST_SLOW_PICK=<s> stands for a download of s seconds (the simulator has no iCloud account);
    // BLT2_IOS_TEST_PICK_CANCEL=<s> presses the alert's «İptal» after s seconds through the same handler
    if (const char* v = std::getenv("BLT2_IOS_TEST_PICK_CANCEL"); v != nullptr && *v != '\0') {
      const double at = std::atof(v);
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(at * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (g_running.count(id) == 0 || !g_wait.up()) return;
        cancel_copy("the player (test)");
        g_wait.ended(id);
      });
    }
    if (const char* v = std::getenv("BLT2_IOS_TEST_SLOW_PICK"); v != nullptr && *v != '\0') {
      const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(int64_t(std::atof(v) * 1000));
      while (std::chrono::steady_clock::now() < until && !batch->cancel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
    // one coordinated read around the whole batch: the stage prunes once and names the copies apart
    NSError* err = nil;
    __block bool ran = false;
    __block octo_setup::Result got;
    if (!batch->cancel.load())
    [batch->fc prepareForReadingItemsAtURLs:urls options:0 writingItemsAtURLs:@[] options:0 error:&err byAccessor:^(void (^done)(void)) {
      std::vector<octo_setup::Source> list;
      int unread = 0;
      for (NSURL* u in urls) {
        if (batch->cancel.load()) break;
        NSError* e1 = nil;
        __block std::string path;
        [batch->fc coordinateReadingItemAtURL:u options:0 error:&e1 byAccessor:^(NSURL* now) { path = now.path.UTF8String ?: ""; }];
        if (path.empty()) {
          std::fprintf(stderr, "[ios] setup: the system could not hand over a picked file (code %ld)\n", long(e1.code));
          ++unread;
          continue;
        }
        octo_setup::Source s;
        s.path = path;
        s.name = u.lastPathComponent.UTF8String ?: "";
        list.push_back(s);
      }
      got = g_stage->stage(list);
      got.failed += unread;
      ran = true;
      done();
    }];
    const bool cancelled = batch->cancel.load() || (err != nil && err.code == NSUserCancelledError);
    if (cancelled) {   // [3.7 Q-CILA1 ICLOUD] «İptal»: nothing changes, no alert about it
      std::fprintf(stderr, "[ios] setup: nothing taken (the download was cancelled)\n");
      got = octo_setup::Result{};
    } else if (!ran) {
      std::fprintf(stderr, "[ios] setup: the picked files are not readable (code %ld)\n", long(err.code));
      got.failed = int(urls.count);
    }
    for (NSURL* u in scoped) [u stopAccessingSecurityScopedResource];
    batch->over.store(true);
    dispatch_async(dispatch_get_main_queue(), ^{ batch_ended(id); });
    if (!cancelled || !got.paths.empty()) deliver(got);
  });
}

}  // namespace

@interface OctoSetupPicker : NSObject <UIDocumentPickerDelegate>
@end

@implementation OctoSetupPicker
- (void)documentPicker:(UIDocumentPickerViewController*)c didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  std::fprintf(stderr, "[ios] setup: %lu file(s) picked\n", (unsigned long)urls.count);
  if (urls.count > 0) take_urls(urls);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)c {
  std::fprintf(stderr, "[ios] setup: the picker was closed without a file\n");
}
@end

namespace octo_ios {

void setup_files_start(const std::string& support_dir, const std::string& settings_file) {
  g_settings = settings_file;
  g_queue = dispatch_queue_create("octoblast-setup-copy", DISPATCH_QUEUE_SERIAL);
  g_stage = std::make_unique<octo_setup::Stage>(support_dir + "/setup", settings_file);
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  if (const char* v = std::getenv("BLT2_IOS_TEST_COPY_FULL"); v != nullptr && *v != '\0') g_stage->set_test_fail_after(std::atoll(v));
#endif
  g_stage->at_start();   // before the host reads the settings
}

}  // namespace octo_ios

namespace blt2::host {

bool file_dialog_available() { return true; }

std::optional<std::string> pick_open_file(const std::string& title, SDL_Window* parent) {
  (void)title;   // the system's picker has its own title
  static OctoSetupPicker* delegate = [OctoSetupPicker new];
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  // TEST channel: BLT2_IOS_TEST_PICK=<path>[|<path>...] answers in the player's place, through the same delegate call and copy
  // ("cancel" = closed without a file); the system's own window cannot be driven by the app
  if (const char* t = std::getenv("BLT2_IOS_TEST_PICK"); t != nullptr && *t != '\0') {
    NSMutableArray<NSURL*>* urls = [NSMutableArray array];
    for (NSString* p in [[NSString stringWithUTF8String:t] componentsSeparatedByString:@"|"])
      if (p.length > 0 && ![p isEqualToString:@"cancel"]) [urls addObject:[NSURL fileURLWithPath:p]];
    UIDocumentPickerViewController* none = nil;
    if (urls.count > 0) [delegate documentPicker:none didPickDocumentsAtURLs:urls];
    else [delegate documentPickerWasCancelled:none];
    return std::nullopt;
  }
#endif
  UIViewController* vc = top_controller(parent);
  if (vc == nil || [vc isKindOfClass:[UIDocumentPickerViewController class]] ||
      [vc isKindOfClass:[UIAlertController class]]) return std::nullopt;   // already up, or an alert of ours is (a gamepad reaches the board behind it)
  // any type: the Kurulum recognises the file by content (a .nds has no registered type)
  UIDocumentPickerViewController* p = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[ UTTypeItem ] asCopy:NO];
  p.delegate = delegate;
  p.allowsMultipleSelection = YES;
  p.shouldShowFileExtensions = YES;
  [vc presentViewController:p animated:YES completion:nil];
  std::fprintf(stderr, "[ios] setup: the system's file picker is open\n");
  return std::nullopt;   // the answer comes later, as dropped files
}

}  // namespace blt2::host
