// ios/app/src/fake_gc_pads.h -- [3.7 Q-KOL] H-474, TEST only: a GCController that no hardware is behind, made from pad_kinds.h. It enters where a real one
// does ([GCController controllers] at the start, GCControllerDidConnectNotification later), so SDL's own MFi driver opens it, maps it and polls it.
// Used by the TEST app on iOS (ios_fake_pads.mm) and by the Mac program ios/tests/q_kol_pads_test.mm. Main thread only. Objective-C++ with ARC.
#pragma once

#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <objc/runtime.h>

#include "pad_kinds.h"

@interface OctoFakeButton : GCControllerButtonInput
@property(nonatomic) float octoValue;
@property(nonatomic) BOOL octoAnalog;
@property(nonatomic) GCSystemGestureState octoGesture;
@end
@implementation OctoFakeButton
- (float)value { return self.octoValue; }
- (BOOL)isPressed { return self.octoValue > 0.25f; }
- (BOOL)isAnalog { return self.octoAnalog; }
- (BOOL)isBoundToSystemGesture { return NO; }
- (GCSystemGestureState)preferredSystemGestureState { return self.octoGesture; }
- (void)setPreferredSystemGestureState:(GCSystemGestureState)s { self.octoGesture = s; }
@end

@interface OctoFakeMenuButton : OctoFakeButton   // Options, Share, Home, Menu: the system's gestures sit on these
@end
@implementation OctoFakeMenuButton
- (BOOL)isBoundToSystemGesture { return YES; }
@end

@interface OctoFakeAxis : GCControllerAxisInput
@property(nonatomic) float octoValue;
@end
@implementation OctoFakeAxis
- (float)value { return self.octoValue; }
- (BOOL)isAnalog { return YES; }
@end

@interface OctoFakeProfile : GCPhysicalInputProfile
@property(nonatomic, strong) NSDictionary* octoElements;
@property(nonatomic, strong) NSDictionary* octoButtons;
@property(nonatomic, strong) NSDictionary* octoAxes;
@end
@implementation OctoFakeProfile
- (NSDictionary*)elements { return self.octoElements; }
- (NSDictionary*)buttons { return self.octoButtons; }
- (NSDictionary*)axes { return self.octoAxes; }
- (NSDictionary*)dpads { return @{}; }
@end

@interface OctoFakePad : GCController
@property(nonatomic, strong) OctoFakeProfile* octoProfile;
@property(nonatomic, copy) NSString* octoVendor;
@property(nonatomic, copy) NSString* octoCategory;
@property(nonatomic) GCControllerPlayerIndex octoIndex;
@end
@implementation OctoFakePad
- (NSString*)vendorName { return self.octoVendor; }
- (NSString*)productCategory { return self.octoCategory; }
- (GCPhysicalInputProfile*)physicalInputProfile { return self.octoProfile; }
- (GCExtendedGamepad*)extendedGamepad { return nil; }
- (GCMicroGamepad*)microGamepad { return nil; }
- (GCMotion*)motion { return nil; }
- (GCDeviceLight*)light { return nil; }
- (GCDeviceHaptics*)haptics { return nil; }
- (GCDeviceBattery*)battery { return nil; }
- (GCControllerPlayerIndex)playerIndex { return self.octoIndex; }
- (void)setPlayerIndex:(GCControllerPlayerIndex)i { self.octoIndex = i; }
- (void)setControllerPausedHandler:(void (^)(GCController*))h { (void)h; }
@end

namespace octo_ios {

inline NSMutableArray<OctoFakePad*>* fake_pads() {   // the connected ones
  static NSMutableArray<OctoFakePad*>* a = [NSMutableArray new];
  return a;
}

inline OctoFakePad* fake_pad_make(const PadKind& k) {
  NSMutableDictionary *el = [NSMutableDictionary new], *bt = [NSMutableDictionary new], *ax = [NSMutableDictionary new];
  NSString* all = [NSString stringWithFormat:@"%s%s%s", kPadCommon, k.extra[0] ? "|" : "", k.extra];
  for (NSString* n in [all componentsSeparatedByString:@"|"]) {
    if ([n hasSuffix:@"Axis"]) {
      el[n] = ax[n] = [OctoFakeAxis new];
      continue;
    }
    const bool menu = [n isEqualToString:@"Button Menu"] || [n isEqualToString:@"Button Options"] || [n isEqualToString:@"Button Home"] || [n isEqualToString:@"Button Share"];
    OctoFakeButton* b = menu ? [OctoFakeMenuButton new] : [OctoFakeButton new];
    b.octoAnalog = !menu && ![n hasSuffix:@"Button"];
    el[n] = bt[n] = b;
  }
  OctoFakeProfile* p = [OctoFakeProfile new];
  p.octoElements = el, p.octoButtons = bt, p.octoAxes = ax;
  OctoFakePad* c = [OctoFakePad new];
  c.octoProfile = p, c.octoVendor = @(k.vendor_name), c.octoCategory = @(k.category);
  return c;
}

inline const PadKind* pad_kind(NSString* id) {
  for (const PadKind& k : kPadKinds)
    if ([id isEqualToString:@(k.id)]) return &k;
  return nullptr;
}

// the fakes among [GCController controllers], as a pad paired before the app started is
inline void fake_pads_in_the_list() {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    Method m = class_getClassMethod(GCController.class, @selector(controllers));
    const IMP real = method_getImplementation(m);
    method_setImplementation(m, imp_implementationWithBlock(^NSArray*(id cls) {
      return [reinterpret_cast<NSArray* (*)(id, SEL)>(real)(cls, @selector(controllers)) arrayByAddingObjectsFromArray:fake_pads()];
    }));
  });
}

inline void fake_pad_connect(OctoFakePad* c) {
  fake_pads_in_the_list();
  [fake_pads() addObject:c];
  [NSNotificationCenter.defaultCenter postNotificationName:GCControllerDidConnectNotification object:c];
}
inline void fake_pad_disconnect(OctoFakePad* c) {
  [fake_pads() removeObject:c];
  [NSNotificationCenter.defaultCenter postNotificationName:GCControllerDidDisconnectNotification object:c];
}
inline bool fake_pad_set(OctoFakePad* c, NSString* element, float v) {
  id e = c.octoProfile.octoElements[element];
  if (e == nil) return false;
  [e setOctoValue:v];
  return true;
}

}  // namespace octo_ios
