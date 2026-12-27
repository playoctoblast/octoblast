// ios/app/src/ios_keyboard.mm -- Q-IOS1: the soft keyboard's height for the UI (UiWindow::kb_inset_px), as android_keyboard.cpp gives it.
//
// UIKit says where the keyboard will be, in screen points; the UI wants framebuffer pixels over its picture's bottom edge (ios_screen.mm). The UI
// itself lifts the edited field (ui.cpp, AND-KB), so SDL's own shift of the whole view must never happen as well: the app's
// SDL_SetTextInputRect calls go to octo_ignore_text_input_rect (ios/app/CMakeLists.txt), and SDL's rectangle stays empty at the top.
// A keyboard that does not touch the bottom edge (an iPad's floating or split one) covers no fixed strip: 0.
#include <SDL.h>
#include <SDL_syswm.h>

#include "host/desktop/touch_pad_input.h"   // g_keyboard_inset_px
#include "ios_host.h"

#import <UIKit/UIKit.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

extern "C" void octo_ignore_text_input_rect(const SDL_Rect*) {}

namespace {
void set_inset(CGRect screen_rect) {
  SDL_Window* w = SDL_GetWindowFromID(1);
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (w == nullptr || !SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_UIKIT) return;
  UIWindow* win = info.info.uikit.window;
  UIView* view = octo_ios::sdl_view();
  if (view == nil) return;
  const CGRect r = [view convertRect:screen_rect fromCoordinateSpace:win.screen.coordinateSpace];
  const CGRect b = view.bounds;
  int px = 0;
  if (!CGRectIsEmpty(r) && CGRectGetMinY(r) < CGRectGetMaxY(b) && CGRectGetMaxY(r) >= CGRectGetMaxY(b) - 1 && CGRectGetWidth(r) > CGRectGetWidth(b) * 0.6) {
    int ww = 0, wh = 0, dw = 0, dh = 0;
    SDL_GetWindowSize(w, &ww, &wh);
    SDL_Metal_GetDrawableSize(w, &dw, &dh);
    if (dh <= 0) SDL_GetWindowSizeInPixels(w, &dw, &dh);
    const double scale = wh > 0 && dh > 0 ? double(dh) / wh : double(win.screen.nativeScale);
    px = int(std::lround((CGRectGetMaxY(b) - CGRectGetMinY(r)) * scale));
  }
  px = std::max(0, px);
  if (blt2::host::g_keyboard_inset_px.exchange(px) != px) std::fprintf(stderr, "[ios] keyboard: %d px over the bottom edge\n", px);
}
}  // namespace

namespace octo_ios {
void keyboard_start() {
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  [nc addObserverForName:UIKeyboardWillChangeFrameNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
    set_inset([n.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue]);
  }];
  [nc addObserverForName:UIKeyboardWillHideNotification object:nil queue:nil usingBlock:^(NSNotification*) { set_inset(CGRectZero); }];
}
}  // namespace octo_ios
