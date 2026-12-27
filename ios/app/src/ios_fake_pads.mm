// ios/app/src/ios_fake_pads.mm -- [3.7 Q-KOL] H-474, TEST channel only: controllers without hardware for ios/tools/sim_gate_kol.py. The debug port's
// `gcpad` verb (host_loop.cpp, input_kind.h g_gcpad_command); BLT2_IOS_FAKE_PADS=<kind>,<kind> connects them before the app's start.
//
//   gcpad add <kind>                      a fake GCController of pad_kinds.h; answers its number n
//   gcpad down|up <n> <element name>      "Button A", "Direction Pad Up", ...
//   gcpad axis <n> <-1..1> <element name> "Left Thumbstick X Axis"
//   gcpad remove <n> | gcpad list         `list`: the numbers, the names and the elements whose system gesture SDL turned off
//   gcpad virtual on|off                  Apple's own GCVirtualController (iOS 17), a controller of the framework itself, not a fake
//   gcpad virtual down|up <element name>
//   gcpad uipress <UIPressType> [down|up] | gcpad uikey <HID usage> [down|up]   the UIKit press a controller / a hardware keyboard makes, given to
//                                         SDL's view (down and up at once without the last word); answers the key SDL reads in it (an SDL scancode; 0 = none)
//   gcpad keyboard off|on                 the simulator has this Mac's keyboard, and beside one SDL ignores UIKit presses; `off` tells SDL that it was
//                                         unplugged, so a press goes the way it goes on a phone without a keyboard
#include "ios_host.h"

#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)

#include "fake_gc_pads.h"
#include "host/common/input_kind.h"

#import <UIKit/UIKit.h>

#include <cstdio>
#include <cstdlib>
#include <string>

@interface OctoFakeKey : UIKey
@property(nonatomic) UIKeyboardHIDUsage octoCode;
@end
@implementation OctoFakeKey
- (UIKeyboardHIDUsage)keyCode { return self.octoCode; }
@end
@interface OctoFakePress : UIPress
@property(nonatomic) UIPressType octoType;
@property(nonatomic, strong) UIKey* octoKey;
@end
@implementation OctoFakePress
- (UIPressType)type { return self.octoType; }
- (UIKey*)key { return self.octoKey; }
@end

namespace {

NSMutableDictionary<NSNumber*, OctoFakePad*>* g_pads;   // n -> pad
int g_next = 0;
id g_virtual;   // GCVirtualController (iOS 15; its values from outside: iOS 17)

std::string fail(const char* why) { return std::string("{\"ok\":false,\"error\":\"") + why + "\"}"; }

int add(const octo_ios::PadKind& k) {
  OctoFakePad* c = octo_ios::fake_pad_make(k);
  g_pads[@(g_next)] = c;
  octo_ios::fake_pad_connect(c);
  return g_next++;
}

std::string press(OctoFakePress* p, NSString* how) {
  UIView* v = octo_ios::sdl_view();
  if (v == nil) return fail("no view");
  const SEL sel = NSSelectorFromString(@"scancodeFromPress:");
  if (![v respondsToSelector:sel]) return fail("not SDL's view");
  const int code = reinterpret_cast<int (*)(id, SEL, UIPress*)>([v methodForSelector:sel])(v, sel, p);
  if (![how isEqualToString:@"up"]) [v pressesBegan:[NSSet setWithObject:p] withEvent:nil];
  if (![how isEqualToString:@"down"]) [v pressesEnded:[NSSet setWithObject:p] withEvent:nil];
  return "{\"ok\":true,\"scancode\":" + std::to_string(code) + ",\"gc_keyboard\":" + (GCKeyboard.coalescedKeyboard != nil ? "true" : "false") + "}";
}

std::string command(const std::string& line) {
  NSArray<NSString*>* w = [@(line.c_str()) componentsSeparatedByString:@" "];
  NSString* op = w.count > 1 ? w[1] : @"";
  auto rest = [&](NSUInteger from) -> NSString* { return w.count > from ? [[w subarrayWithRange:NSMakeRange(from, w.count - from)] componentsJoinedByString:@" "] : @""; };
  if ([op isEqualToString:@"add"]) {
    const octo_ios::PadKind* k = octo_ios::pad_kind(rest(2));
    return k == nullptr ? fail("no such kind") : "{\"ok\":true,\"n\":" + std::to_string(add(*k)) + "}";
  }
  if ([op isEqualToString:@"list"]) {
    std::string o = "{\"ok\":true,\"pads\":[";
    for (NSNumber* n in [g_pads.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
      NSMutableArray* off = [NSMutableArray new];
      for (NSString* e in g_pads[n].octoProfile.octoButtons)
        if ([g_pads[n].octoProfile.octoButtons[e] octoGesture] == GCSystemGestureStateDisabled) [off addObject:e];
      o += (o.back() == '[' ? "" : ",") + std::string("{\"n\":") + n.stringValue.UTF8String + ",\"name\":\"" + g_pads[n].vendorName.UTF8String + "\",\"gestures_off\":\"" +
           [[off sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@"|"].UTF8String + "\"}";
    }
    return o + "]}";
  }
  if ([op isEqualToString:@"uipress"] || [op isEqualToString:@"uikey"]) {
    OctoFakePress* p = [OctoFakePress new];
    if ([op isEqualToString:@"uipress"]) {
      p.octoType = UIPressType(w.count > 2 ? w[2].integerValue : 0);
    } else {
      OctoFakeKey* k = [OctoFakeKey new];
      k.octoCode = UIKeyboardHIDUsage(w.count > 2 ? w[2].integerValue : 0);
      p.octoKey = k;
    }
    return press(p, rest(3));
  }
  if ([op isEqualToString:@"keyboard"]) {
    if (GCKeyboard.coalescedKeyboard == nil) return fail("no keyboard here");
    [NSNotificationCenter.defaultCenter postNotificationName:[rest(2) isEqualToString:@"off"] ? GCKeyboardDidDisconnectNotification : GCKeyboardDidConnectNotification
                                                      object:GCKeyboard.coalescedKeyboard];
    return "{\"ok\":true}";
  }
  if ([op isEqualToString:@"virtual"]) {
    if (@available(iOS 17.0, *)) {
      GCVirtualController* v = g_virtual;
      NSString* what = w.count > 2 ? w[2] : @"";
      if ([what isEqualToString:@"on"] && v == nil) {
        GCVirtualControllerConfiguration* cfg = [GCVirtualControllerConfiguration new];
        cfg.elements = [NSSet setWithArray:@[ GCInputButtonA, GCInputButtonB, GCInputButtonX, GCInputButtonY, GCInputLeftShoulder, GCInputRightShoulder, GCInputLeftTrigger,
                                              GCInputRightTrigger, GCInputDirectionPad, GCInputLeftThumbstick ]];
        cfg.hidden = YES;   // no buttons of Apple's on the picture: the gate sets the values
        g_virtual = v = [[GCVirtualController alloc] initWithConfiguration:cfg];
        [v connectWithReplyHandler:^(NSError* e) { std::fprintf(stderr, "[ios] pads: virtual controller %s\n", e == nil ? "connected" : e.description.UTF8String); }];
        return "{\"ok\":true}";
      }
      if (v == nil) return fail("no virtual controller");
      if ([what isEqualToString:@"off"]) {
        [v disconnect];
        g_virtual = nil;
        return "{\"ok\":true}";
      }
      [v setValue:[what isEqualToString:@"down"] ? 1.0 : 0.0 forButtonElement:rest(3)];
      return "{\"ok\":true}";
    }
    return fail("iOS 17");
  }
  OctoFakePad* c = w.count > 2 ? g_pads[@(w[2].integerValue)] : nil;
  if (c == nil) return fail("no such pad or verb");
  if ([op isEqualToString:@"remove"]) {
    octo_ios::fake_pad_disconnect(c);
    [g_pads removeObjectForKey:@(w[2].integerValue)];
    return "{\"ok\":true}";
  }
  const bool axis = [op isEqualToString:@"axis"];
  const float v = axis ? (w.count > 3 ? w[3].floatValue : 0.0f) : [op isEqualToString:@"down"] ? 1.0f : 0.0f;
  return octo_ios::fake_pad_set(c, rest(axis ? 4 : 3), v) ? "{\"ok\":true}" : fail("no such element");
}

}  // namespace

namespace octo_ios {

void fake_pads_start() {
  g_pads = [NSMutableDictionary new];
  blt2::host::g_gcpad_command.store(&command);
  const char* e = std::getenv("BLT2_IOS_FAKE_PADS");
  if (e == nullptr) return;
  for (NSString* id in [@(e) componentsSeparatedByString:@","])
    if (const PadKind* k = pad_kind(id)) add(*k);
}

}  // namespace octo_ios

#endif
