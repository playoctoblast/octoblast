// ios/app/src/ios_pads.mm -- [3.7 Q-KOL] H-474: game controllers (Backbone, PlayStation, Xbox, Nintendo, MFi) on the iPhone and the iPad.
//
//   the driver: SDL reads controllers on iOS through one driver only, the GameController framework's ("MFi"). The shared pad hints (session/emu_session.cpp
//     sdl_hints_before_init, party.cpp kPadSdlHints) turn it off, for the Mac, where HIDAPI reads the pads; here that left no driver at all, and no
//     controller ever reached the app. It is turned on here with SDL's highest priority, so the shared list's later "0" does not count.
//   one press, one effect: iOS also sends a controller's D-pad, A and menu button as UIKit presses, and SDL makes the arrow keys, Return and Escape of the
//     KEYBOARD out of them (its Apple TV remote's rule). A press without a key object is no keyboard's: it is dropped. A real keyboard's has one.
//   the log: what the framework says about each controller at connect (kind, element names, the letter on "Button A"), no serial number, no address.
#include "ios_host.h"

#include <SDL.h>

#import <GameController/GameController.h>
#import <UIKit/UIKit.h>
#import <objc/runtime.h>

#include <cstdio>
#include <cstdlib>

namespace {

const char* str(NSString* s) { return s != nil ? s.UTF8String : "-"; }

void connected(GCController* c) {
  GCPhysicalInputProfile* p = c.physicalInputProfile;
  std::fprintf(stderr, "[ios] pads: connected: %s, category %s, elements: %s\n", str(c.vendorName), str(c.productCategory),
               str([[p.buttons.allKeys sortedArrayUsingSelector:@selector(caseInsensitiveCompare:)] componentsJoinedByString:@", "]));
  for (NSString* n in @[ GCInputButtonA, GCInputButtonB, GCInputButtonMenu, GCInputButtonOptions ])   // which letter Apple's "Button A" carries on this pad
    if (GCControllerButtonInput* b = p.buttons[n]; b != nil)
      std::fprintf(stderr, "[ios] pads:   %s is \"%s\", symbol %s\n", str(n), str(b.unmappedLocalizedName), str(b.unmappedSfSymbolsName));
}

void drop_uikit_presses() {
  Method m = class_getInstanceMethod(NSClassFromString(@"SDL_uikitview"), NSSelectorFromString(@"scancodeFromPress:"));
  if (m == nullptr) {
    std::fprintf(stderr, "[ios] pads: SDL's view has no scancodeFromPress: (another SDL?)\n");
    return;
  }
  const IMP real = method_getImplementation(m);
  const SEL sel = method_getName(m);
  method_setImplementation(m, imp_implementationWithBlock(^SDL_Scancode(id view, UIPress* press) {
    if (press.key == nil) {
      // each type once, and once more with the buttons that are down: which button of the owner's pad was "select" (Return, the game's START)?
      static unsigned said = 0, named = 0;
      const unsigned bit = 1u << (unsigned(press.type) & 31);
      if ((named & bit) == 0) {
        NSMutableArray* down = [NSMutableArray new];
        for (GCController* c in GCController.controllers)
          for (NSString* n in c.physicalInputProfile.buttons)
            if (c.physicalInputProfile.buttons[n].pressed) [down addObject:n];
        if (down.count != 0 || (said & bit) == 0)
          std::fprintf(stderr, "[ios] pads: a UIKit press of a controller dropped (type %ld), down on the pad: %s\n", long(press.type), down.count != 0 ? str([down componentsJoinedByString:@", "]) : "-");
        said |= bit;
        if (down.count != 0) named |= bit;
      }
      return SDL_SCANCODE_UNKNOWN;
    }
    return reinterpret_cast<SDL_Scancode (*)(id, SEL, UIPress*)>(real)(view, sel, press);
  }));
}

#if TARGET_OS_SIMULATOR
// every simulator has an idle controller of its own ("Gamepad", category MFi; Xcode's "Send Game Controller to Device"). It would put the touch
// buttons away in every gate: SDL is told it is an Apple TV remote, and those are left out here. No such code in the app of a device.
void leave_out_the_simulators_pad() {
  SDL_SetHint(SDL_HINT_TV_REMOTE_AS_JOYSTICK, "0");
  Method m = class_getInstanceMethod(GCController.class, @selector(productCategory));
  const IMP real = method_getImplementation(m);
  method_setImplementation(m, imp_implementationWithBlock(^NSString*(GCController* c) {
    NSString* cat = reinterpret_cast<NSString* (*)(id, SEL)>(real)(c, @selector(productCategory));
    return [cat isEqualToString:GCProductCategoryMFi] && [c.vendorName isEqualToString:@"Gamepad"] ? @"Siri Remote (the simulator's own pad)" : cat;
  }));
}
#endif

}  // namespace

namespace octo_ios {

void pads_start() {
#if TARGET_OS_SIMULATOR
  leave_out_the_simulators_pad();
#endif
  const char* on = "1";
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  if (const char* t = std::getenv("BLT2_IOS_PAD_DRIVER"); t != nullptr && *t == '0') on = "0";   // a gate shows what the app did before H-474
  fake_pads_start();
#endif
  SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_MFI, on, SDL_HINT_OVERRIDE);
  if (*on == '1') drop_uikit_presses();
  std::fprintf(stderr, "[ios] pads: driver %s\n", *on == '1' ? "on" : "off");
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  for (GCController* c in GCController.controllers) connected(c);
  [nc addObserverForName:GCControllerDidConnectNotification object:nil queue:nil usingBlock:^(NSNotification* n) { connected(n.object); }];
  [nc addObserverForName:GCControllerDidDisconnectNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
    std::fprintf(stderr, "[ios] pads: disconnected: %s\n", str([n.object vendorName]));
  }];
}

}  // namespace octo_ios
