// app20/host/switch/sw2d_perf.h -- test-only per-frame timing of the Switch host (SW-2D S3 measurement; docs/SW2D_S2_SWITCH.md).
//
// Off by default and never user-facing: the host turns it on only when the NRO's file name carries the token "perf"
// (E10 style: one ELF packed into NROs named and titled per knob). Like switch20's play CSV,
// the frames are kept in memory (no SD card I/O per frame) and written when the session stops:
//   <dir>/sw2d_perf_<renderer>[_<tag>]_<launch time>_<n>.csv   one line per host frame while a session exists (n = the
//                                                     session; v3.1: tag = the session's 2D workers and clock, e.g. t2d2_1224)
//   one summary line per session in app20.log ("[sw2d-perf] ..."; v3.1 PRES34: + the swap hitches and the present /
//   loop histograms of the match frames)
// Columns (microseconds; -1 = not measured):
//   i         host frame index within the session
//   emu_us    EngineSession::step() (emulation of one DS frame; under gl this includes the GL 2D renderer's CPU side)
//   ui_us     ImGui new frame + ui::draw + ImGui::Render (CPU)
//   draw_us   GL/SDL_Renderer submission of the DS screens and the UI draw data
//   swap_us   SDL_GL_SwapWindow / SDL_RenderPresent (does swap interval 0 block on Horizon? design note 8)
//   present_us = ui_us + draw_us + swap_us + the rest of the host's frame after step() (what the session calls present)
//   gpu_us    GPU time of the frame's GL work (timer query: GL_TIME_ELAPSED; gl builds only), from frame start to swap
//   probe_us  GPU time of the upscale-cost probe pass alone (probe NROs only), else -1
//   loop_us   the whole host frame (tick_frame)
//   match     1 while the DS screens are shown (Match / MatchMenu), 0 in menus and while booting
//   clk_mhz   v3.1: the CPU clock ClockHold held for the frame (target MHz; 0 = not holding)
//   gpu_mhz   [v3.1 GPU]: the GPU clock ClockHold held for the frame (target MHz, 921.6 as 921; 0 = the system's clock)
//   aud_cb, aud_us, aud_c0_us, aud_c1_us, aud_c2_us   [3.5 SWFREEZE-2] (sdl_audio_guard.h) since the previous record: the SDL
//             audio callbacks that ran, and the CPU microseconds the SDL audio thread(s) used in all and on core 0, 1, 2
//             (Horizon thread tick counts, firmware 13+; -1 = not measured). The audio thread outranks the emulation and
//             the 2D workers (priority 0x2A), so aud_c2_us is the most the second 2D worker (core 2) can have lost to it
//   und, tmr_pm, rd_cpu_mhz, rd_gpu_mhz   [3.5 CILA-SWPERF SR-1, SR-2, GPU-CSV] session numbers, refreshed about once a second
//             (the value of the last refresh is repeated; -1 / 0 = not measured):
//             und        the game audio's underruns since the session began (SessionStats::audio_underruns, cumulative)
//             tmr_pm     the match timer against the wall clock in thousandths (1000 = real time; SessionStats::match_timer_ratio,
//                        a window of at least 5 s, rooms and Parti only; -1 until the first window closes)
//             rd_cpu_mhz the CPU clock READ BACK from the system (clk_mhz is the target); 0 = not read yet
//             rd_gpu_mhz the GPU clock read back (gpu_mhz is the target); 0 = not read yet
//             The clock summary of a session (app20.log) counts only in-game reads, not the boot's 1785 MHz.
// No libnx here (host tests can run it).
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace blt2::switch_host::perf {

struct FrameRec {
  int32_t emu_us = -1, ui_us = -1, draw_us = -1, swap_us = -1, present_us = -1, gpu_us = -1, probe_us = -1,
          loop_us = -1;
  uint8_t match = 0;
  uint16_t clk_mhz = 0;   // v3.1 SW-1200: the held clock's target (the policy moves it within a session)
  uint16_t gpu_mhz = 0;   // [v3.1 GPU] the GPU hold's target (gpu_policy.h), 0 = the system's GPU clock
  // [3.5 SWFREEZE-2] the SDL audio thread since the previous record (-1 = not measured)
  int32_t aud_cb = -1, aud_us = -1, aud_c0_us = -1, aud_c1_us = -1, aud_c2_us = -1;
  // [3.5 CILA-SWPERF SR-1 / SR-2 / GPU-CSV] see the column notes above
  int32_t und = -1, tmr_pm = -1;
  uint16_t rd_cpu_mhz = 0, rd_gpu_mhz = 0;
};

class FrameLog {
 public:
  static constexpr size_t kCap = 120000;   // ~33 min at 60 Hz, then frames are counted but not kept

  // dir = the log folder; renderer = "soft" | "gl" (+ a probe suffix) for the file name and the summary
  void enable(const std::string& dir, const std::string& renderer);
  bool enabled() const { return enabled_; }

  // A frame's record; returns its index (for set_gpu) or UINT64_MAX when not kept.
  uint64_t push(const FrameRec& r);
  void set_gpu(uint64_t index, int64_t ns, bool probe);
  // Writes the CSV and the summary of the frames since the last flush; nothing when there are none.
  // Returns the CSV path ("" when nothing was written). tag (v3.1): a file-name part for this session ("" = none).
  std::string flush(const char* why, const std::string& tag = std::string());

  // "n mean p50 p90 p99 max" of one column over the kept frames with match == 1 (tests, summary)
  static std::string stats(const std::vector<FrameRec>& v, int32_t FrameRec::*col);
  // [v3.1 PRES34] the console A/B of Standart's present path (SDL_Renderer vs "glstd"), over the match frames:
  //   hitches(): "swap hitches >= T ms: N of M (x.xx %), median spacing S frames, max X ms" (SW-PRES34: on the
  //              SDL_Renderer path a swap blocks 8-21 ms about every 34 frames; the GL present mode: none, max 3.6 ms)
  //   histogram(): "<4 a | 4-8 b | 8-12 c | 12-16.7 d | 16.7-20 e | 20-25 f | 25-33 g | >=33 h; over 16.7 ms x.xx %"
  //              of one column (flush prints it for present_us and loop_us)
  static std::string hitches(const std::vector<FrameRec>& v, int32_t threshold_us = 8000);
  static std::string histogram(const std::vector<FrameRec>& v, int32_t FrameRec::*col);
  // [3.5 CILA-SWPERF SR-1 / SR-2 / GPU-CSV] the session numbers of the match frames in one line: the game audio's underruns
  // at the last match frame, the match timer ratio (min / max of the windows read, in thousandths) and the clocks read back
  // (CPU / GPU min..max in MHz, counting only match frames: the boot's 1785 MHz is not in it)
  static std::string session_numbers(const std::vector<FrameRec>& v);
  const std::vector<FrameRec>& frames() const { return recs_; }

 private:
  bool enabled_ = false;
  std::string dir_, renderer_, stamp_;
  std::vector<FrameRec> recs_;
  uint64_t dropped_ = 0;
  int seq_ = 0;
};

// True when the NRO path (argv[0]) names the token, e.g. "sdmc:/switch/blt2_20/b1_2_clk1224_perf.nro" has "perf".
// The token must be a whole '_'/'-'/'.'-separated word of the file name.
bool name_has_token(const char* argv0, const char* token);

}  // namespace blt2::switch_host::perf
