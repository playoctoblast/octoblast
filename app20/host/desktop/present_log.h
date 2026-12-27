// app20/host/desktop/present_log.h -- [MAC-60SLOW] test knob BLT2_PRESENT_LOG=<path> (docs/v35/MAC-60SLOW.md): one line per
// host frame that shows the DS picture, for the presented-frames-against-display-refreshes measurement (tools/m60/). Off
// (one getenv per process, nothing else) when the variable is unset. Times are steady-clock microseconds, the clock of
// NDS_FRAME_LOG (session/frame_logs.h); on macOS that is CLOCK_MONOTONIC_RAW, onto which tools/m60/vsynclog moves the
// CVDisplayLink host times, so one run's present, emulation and display-refresh logs line up:
//   P <host_frame> <ds_frames> <frame_start_us> <swap_start_us> <swap_end_us> <ui_us> <vsync 0|1>
// ui_us = ui::draw of that frame (the Son An recorder's encode runs in it, sonan::frame). Buffered (1 MB); flushed when
// a session ends.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace blt2::host::present_log {

struct State {
  bool tried = false;
  std::FILE* f = nullptr;
};
inline State& state() {
  static State s;
  return s;
}
inline bool on() {
  State& s = state();
  if (!s.tried) {
    s.tried = true;
    if (const char* p = std::getenv("BLT2_PRESENT_LOG"); p != nullptr && *p != '\0') {
      s.f = std::fopen(p, "w");
      if (s.f) {
        std::setvbuf(s.f, nullptr, _IOFBF, 1 << 20);
        std::fputs("# P host_frame ds_frames frame_start_us swap_start_us swap_end_us ui_us vsync\n", s.f);
      }
    }
  }
  return s.f != nullptr;
}
inline uint64_t now_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
inline void line(uint64_t host_frame, uint64_t ds_frames, uint64_t t0, uint64_t sw0, uint64_t sw1, uint64_t sonan_us, bool vsync) {
  if (!on()) return;
  std::fprintf(state().f, "P %llu %llu %llu %llu %llu %llu %d\n", (unsigned long long)host_frame, (unsigned long long)ds_frames,
               (unsigned long long)t0, (unsigned long long)sw0, (unsigned long long)sw1, (unsigned long long)sonan_us, vsync ? 1 : 0);
}
inline void flush() {
  if (state().f) std::fflush(state().f);
}

}  // namespace blt2::host::present_log
