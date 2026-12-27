// app20/host/desktop/window_presence_macos.mm -- see window_presence.h ([v3-voice2] review V5R-P1): the macOS part.
// NSWindow occlusionState (main thread) and the Quartz session dictionary.
#include "host/desktop/window_presence.h"

#include <SDL_syswm.h>

#import <AppKit/AppKit.h>
#include <CoreGraphics/CoreGraphics.h>

namespace blt2::host::presence_detail {

bool window_hidden_by_os(SDL_Window* w, const char** why) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_COCOA) return false;
  @autoreleasepool {
    NSWindow* nw = info.info.cocoa.window;
    if (nw == nil) return false;
    // not a single point of the window is on a screen: covered by opaque windows, off the screen (Show Desktop), on
    // another Space, the display asleep or behind the lock screen
    if ((nw.occlusionState & NSWindowOcclusionStateVisible) == 0) {
      *why = "occluded";
      return true;
    }
  }
  return false;
}

void window_order_front(SDL_Window* w) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_COCOA) return;
  @autoreleasepool {
    if (NSWindow* nw = info.info.cocoa.window) [nw orderFrontRegardless];
  }
}

int session_state() {
  // NULL outside a Quartz GUI session (a process started over ssh): cannot tell
  CFDictionaryRef d = CGSessionCopyCurrentDictionary();
  if (d == nullptr) return 0;
  int r = 0;
  // the lock screen (Ctrl+Cmd+Q, the screen saver's lock, a lid opened to the login window); the key is undocumented
  // but stable since 10.x: absent while unlocked
  const void* lk = CFDictionaryGetValue(d, CFSTR("CGSSessionScreenIsLocked"));
  if (lk != nullptr && CFGetTypeID(lk) == CFBooleanGetTypeID() && CFBooleanGetValue(static_cast<CFBooleanRef>(lk))) r = 1;
  // fast user switching: this session is not the one on the screen
  const void* oc = CFDictionaryGetValue(d, kCGSessionOnConsoleKey);
  if (r == 0 && oc != nullptr && CFGetTypeID(oc) == CFBooleanGetTypeID() && !CFBooleanGetValue(static_cast<CFBooleanRef>(oc))) r = 2;
  CFRelease(d);
  return r;
}

}  // namespace blt2::host::presence_detail
