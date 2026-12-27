// app20/host/desktop/display_clock.h -- [3.7 X-60HZ, X-60HZ2] tells session/xd_lock.h when the display takes its next picture and how long after
// a present the picture is there. Runs only while a session wants it. No present ever waits for it (docs/v37/X-60HZ2.md).
//   macOS    display_clock_macos.mm: full screen with the Standard renderer on a built-in screen that is dark long enough between two
//            pictures (its own timing); the refresh from CVDisplayLink, the way to the glass measured from each picture's presentedTime
//   Windows  display_clock.cpp: the desktop compositor's refresh (DwmGetCompositionTimingInfo)       } built, not measured on a device:
//   Android  display_clock.cpp: the compositor's own deadline (eglGetCompositorTimingANDROID)        } only with BLT2_XD_LOCK=1
//   iOS      display_clock_ios.mm: CADisplayLink                                                     }
#pragma once

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

struct SDL_Window;
struct SDL_Renderer;

namespace blt2::host {

class DisplayClock {
 public:
  struct Frame {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;   // the Standard renderer without vsync; nullptr: OpenGL (a filter), or vsync asked for
    bool full = false;                  // full screen
    bool shown = false;                 // this pass presented a picture
    double gpu_s = 0;                   // the graphics card's part, where the host knows it
  };
  ~DisplayClock() { stop(); }
  // main thread, after every present: starts the clock, or moves it to the screen the window is on now, or stops it where it is of no use.
  // Returns how long after the present the picture is there.
  double frame(const Frame& f);
  void stop();

  // Pictures wait in a queue for the display, one a refresh (iOS: Metal never replaces one). At exactly the display's rate a picture too many
  // would stay in it for good, so a second one for the same refresh is left out.
#if defined(__APPLE__) && !TARGET_OS_OSX
  static constexpr bool kQueues = true;
#else
  static constexpr bool kQueues = false;
#endif

 private:
  void* link_ = nullptr;
  unsigned display_ = 0;
#if !defined(__APPLE__)
  bool failed_ = false;
#endif
};

}  // namespace blt2::host
