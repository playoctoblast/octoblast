// app20/host/desktop/display_clock_macos.mm -- see display_clock.h.
//
// A picture presented without vsync in full screen is on the glass some 3 ms later, wherever the display is in its picture: torn, if it is
// just drawing. The built-in 120 Hz screens draw a picture in 7.6 ms even when they show only 60 a second, and then wait 9 ms for the next
// one. A picture that comes in that pause is whole. So the frames are aimed at the middle of the pause: as far as can be from a torn picture
// on both sides, and a line in the middle of the screen is drawn half a refresh after the picture came, as it is on average with pictures
// that come at any moment (today's): no key is answered later. A screen without a long pause (most others: under 1 ms) keeps today's
// pace, because there the tear would only stay in one place.
#include "host/desktop/display_clock.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>

#import <AppKit/AppKit.h>
#import <IOKit/IOKitLib.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <CoreVideo/CoreVideo.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "host/desktop/to_glass.h"
#include "session/xd_lock.h"

// CVDisplayLink is deprecated from macOS 15 on, in favour of a CADisplayLink that macOS 12 to 13 does not have
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

namespace blt2::host {
namespace {

constexpr double kPauseNeededS = 0.006;   // the pictures of a minute come within about this much of each other

double tick_s() {
  static const double v = [] {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return double(tb.numer) / double(tb.denom) * 1e-9;
  }();
  return v;
}

ToGlass g_glass;
std::atomic<bool> g_measure{false};

double steady_from_ticks_s(double t) { return session::xd::now_s() + t - double(mach_absolute_time()) * tick_s(); }

std::atomic<double> g_rate{0};          // the rate the pause was looked up for
std::atomic<bool> g_other_rate{false};   // the screen has another one now (chosen in the system's settings)

CVReturn on_refresh(CVDisplayLinkRef, const CVTimeStamp*, const CVTimeStamp* out, CVOptionFlags, CVOptionFlags*, void*) {
  const double hz = out->videoRefreshPeriod > 0 ? double(out->videoTimeScale) / double(out->videoRefreshPeriod) : 0;
  if (hz > 0 && std::abs(hz - g_rate.load(std::memory_order_relaxed)) > 1.0) {
    g_other_rate.store(true);
    return kCVReturnSuccess;
  }
  if (g_glass.get(session::xd::now_s()) < 0) return kCVReturnSuccess;   // no refresh told: the lock does not take hold, or lets go
  session::xd::g_hub.refresh(steady_from_ticks_s(double(out->hostTime) * tick_s()));   // the display starts to draw
  return kCVReturnSuccess;
}

double number(CFDictionaryRef d, CFStringRef key) {
  double v = 0;
  const void* n = d != nullptr ? CFDictionaryGetValue(d, key) : nullptr;
  if (n != nullptr && CFGetTypeID(n) == CFNumberGetTypeID()) CFNumberGetValue(CFNumberRef(n), kCFNumberDoubleType, &v);
  return v;
}
CFDictionaryRef part(CFDictionaryRef d, CFStringRef key) {
  const void* p = d != nullptr ? CFDictionaryGetValue(d, key) : nullptr;
  return p != nullptr && CFGetTypeID(p) == CFDictionaryGetTypeID() ? CFDictionaryRef(p) : nullptr;
}

// How long the screen draws nothing between two pictures, from the timing its driver lists for the rate in force. 0 = not known: not the
// built-in screen, or a Mac whose driver does not list it (Intel).
double pause_of(CGDirectDisplayID id) {
  if (!CGDisplayIsBuiltin(id)) return 0;
  CGDisplayModeRef mode = CGDisplayCopyDisplayMode(id);
  const double hz = mode != nullptr ? CGDisplayModeGetRefreshRate(mode) : 0;
  if (mode != nullptr) CGDisplayModeRelease(mode);
  if (!(hz > 1)) return 0;
  g_rate.store(hz);
  io_iterator_t it = 0;
  if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching("IOMobileFramebuffer"), &it) != KERN_SUCCESS) return 0;
  double pause = 0;
  for (io_object_t e; (e = IOIteratorNext(it)) != 0; IOObjectRelease(e)) {
    CFTypeRef ext = IORegistryEntryCreateCFProperty(e, CFSTR("external"), kCFAllocatorDefault, 0);
    const bool external = ext != nullptr && CFEqual(ext, kCFBooleanTrue);
    if (ext != nullptr) CFRelease(ext);
    if (external || pause > 0) continue;
    CFTypeRef list = IORegistryEntryCreateCFProperty(e, CFSTR("TimingElements"), kCFAllocatorDefault, 0);
    if (list == nullptr) continue;
    if (CFGetTypeID(list) == CFArrayGetTypeID()) {
      for (CFIndex i = 0; i < CFArrayGetCount(CFArrayRef(list)); ++i) {
        const void* t = CFArrayGetValueAtIndex(CFArrayRef(list), i);
        if (t == nullptr || CFGetTypeID(t) != CFDictionaryGetTypeID()) continue;
        CFDictionaryRef v = part(CFDictionaryRef(t), CFSTR("VerticalAttributes")), h = part(CFDictionaryRef(t), CFSTR("HorizontalAttributes"));
        const double pictures = number(v, CFSTR("PreciseSyncRate")) / 65536.0;       // a second
        const double lines = number(h, CFSTR("PreciseSyncRate")) / 65536.0 * 1e3;    // a second
        const double active = number(v, CFSTR("Active"));
        if (std::abs(pictures - hz) > 0.02 || !(lines > 1000) || !(active > 100)) continue;
        pause = std::max(0.0, 1.0 / pictures - active / lines);
        break;
      }
    }
    CFRelease(list);
  }
  IOObjectRelease(it);
  return pause;
}

unsigned screen_of(SDL_Window* w) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (w == nullptr || !SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_COCOA) return 0;
  @autoreleasepool {
    NSScreen* sc = info.info.cocoa.window.screen;   // nil: on no screen
    return sc != nil ? [sc.deviceDescription[@"NSScreenNumber"] unsignedIntValue] : 0;
  }
}

}  // namespace
}  // namespace blt2::host

// SDL's own Metal layer, plus a note of when each of its pictures was on the glass. No members: a layer SDL made is turned into one.
@interface OctoGlassLayer : CAMetalLayer
@end
@implementation OctoGlassLayer
- (id<CAMetalDrawable>)nextDrawable {
  id<CAMetalDrawable> d = [super nextDrawable];
  if (d != nil && blt2::host::g_measure.load(std::memory_order_relaxed)) {
    const uint64_t n = blt2::host::g_glass.take();
    [d addPresentedHandler:^(id<MTLDrawable> x) {
      const double t = x.presentedTime;   // seconds of mach_absolute_time, 0 = never shown
      if (t > 0) blt2::host::g_glass.shown(n, blt2::host::steady_from_ticks_s(t));
    }];
  }
  return d;
}
@end

namespace blt2::host {

double DisplayClock::frame(const Frame& f) {
  const unsigned id = f.full && f.renderer != nullptr ? screen_of(f.window) : 0;
  if (id != display_ || g_other_rate.exchange(false)) {
    stop();
    display_ = id;
    if (id == 0) return 0;
    const double pause = pause_of(id);
    if (pause < kPauseNeededS) {
      std::fprintf(stderr, "[xd] screen %u: %.1f ms between two pictures: the game keeps its own pace\n", id, pause * 1e3);
      return 0;
    }
    CVDisplayLinkRef link = nullptr;
    if (CVDisplayLinkCreateWithCGDisplay(id, &link) != kCVReturnSuccess || link == nullptr) {
      std::fprintf(stderr, "[xd] no display clock for screen %u\n", id);
      return 0;
    }
    std::fprintf(stderr, "[xd] screen %u: %.1f ms between two pictures\n", id, pause * 1e3);
    session::xd::g_hub.set_aim(pause / 2);
    g_glass.clear();
    g_measure.store(true);
    CVDisplayLinkSetOutputCallback(link, on_refresh, nullptr);
    CVDisplayLinkStart(link);
    link_ = link;
  }
  if (link_ == nullptr) return 0;
  // a renderer made anew (a filter tried and left) brings a new layer
  CAMetalLayer* layer = (__bridge CAMetalLayer*)SDL_RenderGetMetalLayer(f.renderer);
  if (layer != nil && object_getClass(layer) == [CAMetalLayer class]) object_setClass(layer, [OctoGlassLayer class]);
  const double now = session::xd::now_s();
  if (f.shown) g_glass.presented(now);
  return std::max(0.0, g_glass.get(now));
}

void DisplayClock::stop() {
  g_measure.store(false);
  if (link_ != nullptr) {
    CVDisplayLinkRef link = static_cast<CVDisplayLinkRef>(link_);
    CVDisplayLinkStop(link);   // no callback after this
    CVDisplayLinkRelease(link);
    link_ = nullptr;
    session::xd::g_hub.display_changed();
  }
  display_ = 0;
}

}  // namespace blt2::host
