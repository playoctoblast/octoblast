// ios/app/src/ios_screen.mm -- Q-IOS1: the app's picture inside the screen's safe area, no status bar.
//
// SDL's view fills the whole screen; its window is not "fullscreen" (the shared host's choice), so iOS also keeps the clock and the battery
// over it. On Android the surface's parent is padded by the camera cutout (OctoblastActivity.applySafeArea); here SDL's view controller
// becomes the child of a plain one that hides the status bar and lays SDL's view out in the safe area: beside the Dynamic Island, above the
// home indicator, at every rotation. SDL reads its size from that view, so the window, the drawable and the touches agree by themselves.
// SDL puts its own controller back at the root when it makes a new view (a new renderer): screen_check() then wraps it again.
#include <SDL.h>
#include <SDL_syswm.h>

#include "host/common/input_kind.h"   // g_match_on_screen
#include "ios_host.h"
#include "ui/ui_input.h"   // ui_mobile_state

#import <UIKit/UIKit.h>
#import <notify.h>
#import <objc/runtime.h>

#include <sys/utsname.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

@interface OctoSafeAreaController : UIViewController
@property(nonatomic, strong) UIViewController* inner;
@end

@implementation OctoSafeAreaController
- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = UIColor.blackColor;
}
- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  UIEdgeInsets in = self.view.safeAreaInsets;
  // Q-IOS3: iPadOS 26 draws its window buttons over an app's top left corner: the picture starts under them (no change where there are none)
  if (@available(iOS 26.0, *)) {
    if (self.traitCollection.userInterfaceIdiom == UIUserInterfaceIdiomPad)
      in = [self.view edgeInsetsForLayoutRegion:[UIViewLayoutRegion safeAreaLayoutRegionWithCornerAdaptation:UIViewLayoutRegionAdaptivityAxisVertical]];
  }
  const CGRect r = UIEdgeInsetsInsetRect(self.view.bounds, in);
  if (CGRectEqualToRect(self.inner.view.frame, r)) return;
  self.inner.view.frame = r;
  std::fprintf(stderr, "[ios] screen: %.0fx%.0f points at %.0f,%.0f of %.0fx%.0f\n", r.size.width, r.size.height, r.origin.x, r.origin.y,
               self.view.bounds.size.width, self.view.bounds.size.height);
}
- (void)viewSafeAreaInsetsDidChange {
  [super viewSafeAreaInsetsDidChange];
  [self.view setNeedsLayout];
}
- (BOOL)prefersStatusBarHidden { return YES; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return self.inner.supportedInterfaceOrientations; }
- (UIViewController*)childViewControllerForHomeIndicatorAutoHidden { return self.inner; }
- (UIViewController*)childViewControllerForScreenEdgesDeferringSystemGestures { return self.inner; }
@end

namespace {
UIWindow* sdl_uiwindow() {
  SDL_Window* w = SDL_GetWindowFromID(1);
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (w == nullptr || !SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_UIKIT) return nil;
  return info.info.uikit.window;
}

void screen_check() {
  UIWindow* win = sdl_uiwindow();
  UIViewController* root = win.rootViewController;
  if (root == nil || [root isKindOfClass:[OctoSafeAreaController class]]) return;
  // SDL moves its whole view for the soft keyboard; the UI lifts its own field (ios_keyboard.mm) and this controller owns the frame
  if (Method m = class_getInstanceMethod(object_getClass(root), NSSelectorFromString(@"updateKeyboard")))
    method_setImplementation(m, imp_implementationWithBlock(^(id) {}));
  OctoSafeAreaController* c = [OctoSafeAreaController new];
  win.rootViewController = nil;
  c.inner = root;
  [c addChildViewController:root];
  root.view.autoresizingMask = UIViewAutoresizingNone;
  [c.view addSubview:root.view];
  [root didMoveToParentViewController:c];
  win.rootViewController = c;
  [win layoutIfNeeded];
}

// Q-IOS3: in a match the home indicator is dimmed and a swipe from an edge needs a second one (SDL's hint 2); in the menus iOS's own way
void home_indicator() {
  const char* want = blt2::host::g_match_on_screen.load() ? "2" : "0";
  const char* now = SDL_GetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR);
  if (now != nullptr && std::strcmp(now, want) == 0) return;
  SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, want);
  std::fprintf(stderr, "[ios] screen: edge swipes %s\n", want[0] == '2' ? "deferred, home indicator dimmed (a match)" : "as usual");
}

void check_later(double s) {
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(s * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    screen_check();
    home_indicator();
    check_later([sdl_uiwindow().rootViewController isKindOfClass:[OctoSafeAreaController class]] ? 1.0 : 0.02);
  });
}
}  // namespace

namespace octo_ios {

UIView* sdl_view() {
  UIViewController* root = sdl_uiwindow().rootViewController;
  return [root isKindOfClass:[OctoSafeAreaController class]] ? static_cast<OctoSafeAreaController*>(root).inner.view : root.view;
}

// [3.7 Q-CUBUK] points per real millimetre of this device's own screen (the touch controller's sizes, ui/touch_pad.h). iOS does not tell the
// density: it follows from the model's family and the panel's own pixels (an iPad is 264 ppi, an iPad mini 326, an iPhone 326 at 2x, 401 to 476 at 3x).
double pt_per_mm() {
  UIScreen* scr = UIScreen.mainScreen;
  const double scale = scr.nativeScale, w = std::min(scr.nativeBounds.size.width, scr.nativeBounds.size.height),
               h = std::max(scr.nativeBounds.size.width, scr.nativeBounds.size.height);
  if (scale <= 0) return 0;
  double ppi = 0;
  if (UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad) {
    struct utsname u {};
    uname(&u);
    const char* sim = std::getenv("SIMULATOR_MODEL_IDENTIFIER");
    const std::string m = sim != nullptr ? sim : u.machine;
    bool mini = w == 1488;   // the mini's own panel since 2021 (also of a later model that is not listed)
    for (const char* x : {"iPad4,4", "iPad4,5", "iPad4,6", "iPad4,7", "iPad4,8", "iPad4,9", "iPad5,1", "iPad5,2", "iPad11,1", "iPad11,2", "iPad14,1", "iPad14,2",
                          "iPad16,1", "iPad16,2"})
      mini = mini || m == x;
    ppi = mini ? 326 : 264;
  } else {
    ppi = w < 1000 ? 326 : w == 1080 ? (h <= 1920 ? 401 : 476) : (w == 1125 || w == 1242 || w == 1284) ? 458 : 460;
  }
  return ppi / scale / 25.4;
}

void screen_start() {
  check_later(0.0);
  blt2::ui_mobile_state().pt_per_mm = float(pt_per_mm());
  std::fprintf(stderr, "[ios] screen: %.3f points per millimetre\n", double(blt2::ui_mobile_state().pt_per_mm));
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  // gates turn the simulated device in a match (ios/tools/sim_gate.py rotate): `notifyutil -p octoblast.test.turn.<mask>` asks UIKit for the
  // orientation, which then lays the app out as for a real turn. TEST channel only.
  const std::pair<const char*, UIInterfaceOrientationMask> turns[] = {{"octoblast.test.turn.portrait", UIInterfaceOrientationMaskPortrait},
                                                                      {"octoblast.test.turn.left", UIInterfaceOrientationMaskLandscapeLeft},
                                                                      {"octoblast.test.turn.right", UIInterfaceOrientationMaskLandscapeRight}};
  for (const auto& [name, mask] : turns) {
    int token = 0;
    const UIInterfaceOrientationMask m = mask;
    notify_register_dispatch(name, &token, dispatch_get_main_queue(), ^(int) {
      if (@available(iOS 16.0, *))
        [sdl_uiwindow().windowScene requestGeometryUpdateWithPreferences:[[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:m]
                                                            errorHandler:^(NSError* e) { std::fprintf(stderr, "[ios] screen: turn refused (%ld)\n", long(e.code)); }];
    });
  }
#endif
}

}  // namespace octo_ios

// Q-IOS5 (sdl_host.cpp): SDL gives its controller another view and makes it the root again, which UIKit refuses for the child of another one:
// it leaves the safe area's controller first.
void octo_ios_view_changes() {
  UIWindow* win = sdl_uiwindow();
  if (![win.rootViewController isKindOfClass:[OctoSafeAreaController class]]) return;
  UIViewController* inner = static_cast<OctoSafeAreaController*>(win.rootViewController).inner;
  [inner willMoveToParentViewController:nil];
  [inner.view removeFromSuperview];
  [inner removeFromParentViewController];
  win.rootViewController = nil;
  win.rootViewController = inner;
}

// Q-IOS5 (sdl_host.cpp): the present mode changed, SDL put a new view and its own controller at the root. Now, not at the next check, so that
// the first frame already has the right size and place.
void octo_ios_view_changed() { screen_check(); }

// Q-IOS5 (sdl_host.cpp suspend_gl): the system lays a hidden app out for its pictures in the app switcher (an iPad in both directions), and
// SDL's OpenGL ES view would make its buffers new there. While hidden its layout waits; the first one after the return does the work.
void octo_ios_gl_hidden(bool hidden) {
  static bool g_hidden = false;
  static UIView* __weak g_waiting = nil;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    Class c = NSClassFromString(@"SDL_uikitopenglview");
    Method m = c == nil ? nullptr : class_getInstanceMethod(c, @selector(layoutSubviews));
    if (m == nullptr) return;
    const IMP real = method_getImplementation(m);
    class_replaceMethod(c, @selector(layoutSubviews), imp_implementationWithBlock(^(UIView* v) {
      if (g_hidden) g_waiting = v;
      else reinterpret_cast<void (*)(id, SEL)>(real)(v, @selector(layoutSubviews));
    }), method_getTypeEncoding(m));
  });
  g_hidden = hidden;
  if (UIView* v = g_waiting; !hidden && v != nil) {
    [v setNeedsLayout];
    [v layoutIfNeeded];
    g_waiting = nil;
  }
}
