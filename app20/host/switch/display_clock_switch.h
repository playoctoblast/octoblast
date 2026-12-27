// app20/host/switch/display_clock_switch.h -- [3.7 X-60HZ] the display clock of the Switch: the display service signals an event at every
// refresh; a small thread hands its times to session/xd_lock.h while a session wants them (an NRO named with "xdlock" or "xdwatch").
// Compiled only so far: not run on a console (docs/v37/X-60HZ.md has the trial).
#pragma once

#include <atomic>
#include <cstdio>

#include <switch.h>

#include "session/xd_lock.h"

namespace blt2::switch_host {

class DisplayClock {
 public:
  ~DisplayClock() { stop(); }
  void start() {
    if (running_ || failed_) return;
    Result rc = viOpenDefaultDisplay(&display_);
    if (R_SUCCEEDED(rc)) {
      rc = viGetDisplayVsyncEvent(&display_, &vsync_);
      if (R_SUCCEEDED(rc)) {
        stop_.store(false);
        rc = threadCreate(&thread_, &DisplayClock::entry, this, nullptr, 0x4000, 0x2B, -2);
        if (R_SUCCEEDED(rc)) {
          rc = threadStart(&thread_);
          if (R_SUCCEEDED(rc)) {
            running_ = true;
            return;
          }
          threadClose(&thread_);
        }
        eventClose(&vsync_);
      }
      viCloseDisplay(&display_);
    }
    failed_ = true;   // once is enough: the game keeps today's pace
    std::fprintf(stderr, "[xd] no display clock (0x%x)\n", rc);
  }
  void stop() {
    if (!running_) return;
    stop_.store(true);
    threadWaitForExit(&thread_);
    threadClose(&thread_);
    eventClose(&vsync_);
    viCloseDisplay(&display_);
    running_ = false;
    session::xd::g_hub.display_changed();
  }

 private:
  static void entry(void* self) {
    auto* c = static_cast<DisplayClock*>(self);
    while (!c->stop_.load()) {
      if (R_SUCCEEDED(eventWait(&c->vsync_, 100'000'000ULL))) session::xd::g_hub.refresh(session::xd::now_s());
    }
  }

  ViDisplay display_{};
  Event vsync_{};
  Thread thread_{};
  std::atomic<bool> stop_{false};
  bool running_ = false, failed_ = false;
};

}  // namespace blt2::switch_host
