// ios/app/src/ios_lifecycle.mm -- Q-IOS1 (I1-4): the app hidden or interrupted; the iOS twin of android/src/android_lifecycle.cpp.
//
//   inactive (UIApplicationWillResignActive: a call, Siri, the app switcher, Control Center, the first moment of HOME or the lock): the
//     app is still on screen and still runs. A single-player or party match pauses (ui/bg_policy.h, level 2); the pending save goes to the
//     file; a room goes on.
//   background (DidEnterBackground: HOME, the lock, another app): the save; the session marker (<data>/blt2-session.marker) is moved
//     aside, so a process that the system ends while it is hidden does not say "Oyun beklenmedik şekilde kapandı" at the next start; the
//     sound output is held. iOS would freeze the process at once; a background task (up to ~30 s, the system's limit) keeps the app's loop
//     running as Android does, so that a room match is left after its 4 s and the Room screen's seat after its 20 s (bg_policy.h) instead
//     of dying with a frozen process. Without a room the task ends after a second (the pause and the save are done).
//   back: the marker comes back if a session is still on screen; the sound output opens afresh; the app is active again.
#include "ios_host.h"

#include "session/save_file.h"
#include "ui/app_lifecycle.h"

#import <UIKit/UIKit.h>

#include <sys/stat.h>

#include <cstdio>
#include <string>

namespace {

constexpr double kTaskMaxS = 26.0;   // beyond the Room screen's 20 s grace and its leave; the system allows ~30
constexpr double kTaskMinS = 1.0;

std::string g_marker, g_aside;
UIBackgroundTaskIdentifier g_task;   // main thread only
unsigned g_task_gen = 0;
CFTimeInterval g_hidden_at = 0;
bool g_hidden = false;

bool exists(const std::string& p) {
  struct stat sb {};
  return stat(p.c_str(), &sb) == 0;
}

void end_task(const char* why) {
  if (g_task == UIBackgroundTaskInvalid) return;
  std::fprintf(stderr, "[ios] lifecycle: background time given back after %.1f s (%s)\n", CACurrentMediaTime() - g_hidden_at, why);
  const UIBackgroundTaskIdentifier t = g_task;
  g_task = UIBackgroundTaskInvalid;
  ++g_task_gen;
  [UIApplication.sharedApplication endBackgroundTask:t];
}

void watch_task(unsigned gen) {
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    if (gen != g_task_gen || g_task == UIBackgroundTaskInvalid) return;
    const double away = CACurrentMediaTime() - g_hidden_at;
    const bool room = blt2::ui::ui_room_held().load();
    if (away >= kTaskMaxS || (away >= kTaskMinS && !room)) end_task(room ? "the limit" : "no room is held");
    else watch_task(gen);
  });
}

const char* flush() { return blt2_save_flush_sync() ? "in the file" : "write failed, retried later"; }

const char* marker_aside() {
  if (g_marker.empty() || !exists(g_marker)) return "none";
  return std::rename(g_marker.c_str(), g_aside.c_str()) == 0 ? "moved aside" : "move failed";
}

const char* marker_back() {
  if (g_aside.empty() || !exists(g_aside)) return "none";
  if (blt2::ui::ui_session_shown().load() && !exists(g_marker))
    return std::rename(g_aside.c_str(), g_marker.c_str()) == 0 ? "restored (a session is on screen)" : "restore failed";
  return std::remove(g_aside.c_str()) == 0 ? "dropped (no session on screen)" : "drop failed";
}

void on_inactive() {
  if (g_hidden) return;
  blt2::ui::ui_app_background().store(blt2::ui::kAppInactive);
  std::fprintf(stderr, "[ios] lifecycle: interrupted (save %s)\n", flush());
}

void on_background() {
  if (g_hidden) return;
  g_hidden = true;
  g_hidden_at = CACurrentMediaTime();
  blt2::ui::ui_app_background_seq().fetch_add(1);
  blt2::ui::ui_app_background().store(1);
  g_task = [UIApplication.sharedApplication beginBackgroundTaskWithName:@"octoblast-room" expirationHandler:^{ end_task("the system's limit"); }];
  watch_task(++g_task_gen);
  octo_ios::audio_hold(true);
  octo_ios::voice_hidden(true);   // [Q-IOS3] the microphone is given back, as on Android
  const char* s = flush();
  std::fprintf(stderr, "[ios] lifecycle: background (save %s, session marker %s)\n", s, marker_aside());
}

void on_active() {
  const bool was = g_hidden;
  if (was) {
    g_hidden = false;
    std::fprintf(stderr, "[ios] lifecycle: on screen again after %.1f s (session marker %s)\n", CACurrentMediaTime() - g_hidden_at, marker_back());
    end_task("back on screen");
    octo_ios::audio_hold(false);
  } else if (blt2::ui::ui_app_background().load() == blt2::ui::kAppInactive) {
    std::fprintf(stderr, "[ios] lifecycle: active again\n");
  }
  octo_ios::voice_hidden(false);
  blt2::ui::ui_app_background().store(0);
}

}  // namespace

namespace octo_ios {

void lifecycle_start(const std::string& data_dir) {
  g_task = UIBackgroundTaskInvalid;
  if (!data_dir.empty()) {
    g_marker = data_dir + "/blt2-session.marker";
    g_aside = g_marker + ".bg";
  }
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  [nc addObserverForName:UIApplicationWillResignActiveNotification object:nil queue:nil usingBlock:^(NSNotification*) { on_inactive(); }];
  [nc addObserverForName:UIApplicationDidEnterBackgroundNotification object:nil queue:nil usingBlock:^(NSNotification*) { on_background(); }];
  [nc addObserverForName:UIApplicationDidBecomeActiveNotification object:nil queue:nil usingBlock:^(NSNotification*) { on_active(); }];
  [nc addObserverForName:UIApplicationWillTerminateNotification object:nil queue:nil usingBlock:^(NSNotification*) {   // swiped away, or the system
    const char* s = flush();
    std::fprintf(stderr, "[ios] lifecycle: the system ends the app (save %s, session marker %s)\n", s, marker_aside());
  }];
}

}  // namespace octo_ios
