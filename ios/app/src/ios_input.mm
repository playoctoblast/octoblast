// ios/app/src/ios_input.mm -- Q-IOS3: two small facts of the device for the shared host (app20/host/common/input_kind.h).
//
//   the touch buttons' tick: UIKit's light impact (SDL has no haptic driver for iOS). iPads have no vibration motor: the row in Kontroller goes.
//   a hardware keyboard: the GameController framework says whether one is attached, so the keyboard page and words follow it, as on Android.
#include "host/common/input_kind.h"
#include "ios_host.h"

#import <GameController/GameController.h>
#import <UIKit/UIKit.h>

#include <cstdio>
#include <cstdlib>

namespace {

UIImpactFeedbackGenerator* g_impact;   // main thread, as the host's loop

void tick() {
  [g_impact impactOccurred];
  [g_impact prepare];
}

void keyboard_report() {
  int on = GCKeyboard.coalescedKeyboard != nil ? 1 : 0;
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  if (const char* t = std::getenv("BLT2_IOS_HW_KEYBOARD"); t != nullptr && *t != '\0') on = *t == '1' ? 1 : 0;   // a gate's answer (the simulator has this Mac's keyboard)
#endif
  if (blt2::host::g_hw_keyboard_state.exchange(on) != on) std::fprintf(stderr, "[ios] input: hardware keyboard %s\n", on ? "attached" : "none");
}

}  // namespace

namespace octo_ios {

void input_start() {
  if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPhone) {
    g_impact = [[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight];
    blt2::host::g_touch_tick.store(&tick);
  } else {
    blt2::host::g_no_vibrator.store(true);
  }
  std::fprintf(stderr, "[ios] input: touch tick %s\n", g_impact != nil ? "on" : "not on this device");
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  for (NSNotificationName n in @[ GCKeyboardDidConnectNotification, GCKeyboardDidDisconnectNotification ])
    [nc addObserverForName:n object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification*) { keyboard_report(); }];
  keyboard_report();
}

}  // namespace octo_ios
