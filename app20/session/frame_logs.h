// app20/session copy of wp2/src/frame_logs.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// frame_logs.h -- WP2: the 1.0 runner's per-frame investigation logs, ported
// from ndsrecomp/runner/src/frontend.cpp (host-side only, never touch guest
// state; times are steady-clock microseconds, the clock of frontend_stats'
// now_ticks, so logs of several processes on one host line up):
//
// NDS_FRAME_LOG=<path> ("%i" instance, "%p" pid): one line per presented frame
//   F <frame> <vblank9> <t_us> <emu_us> <drain_us> [P <probe hex> ...]
// NDS_FRAME_LOG_PROBE=[*]ADDR[+OFF]:LEN,... (hex; main RAM only, '-' else).
//
// NDS_HITCH_LOG=<path>|stderr|off (default stderr): net relay session frames
// only (the frames net_pace_frame paced); over-budget frames (busy > one DS
// frame period) and underrun events, tied to the last over-budget frame
// (PLAN §8.1 M5-close ruling 2):
//   H <frame> <t_us> int= busy= emu= pres= push= svc= sleep= late= q= loop= logs=
//   (WP2: loop = the frame loop's debug-command and SDL-event pass, so the
//   rest of busy is time the loop did not run at all; [3.6 W2-6] logs = the
//   time the previous net frame spent writing these logs, hitch lines and the
//   NDS_FRAME_LOG line, each with its fflush, in microseconds)
//   U <frame> <t_us> n= total= q= since_over= excess500=
//   # hitch summary frames= over= max_busy_us= underrun_events= tied= max_logs_us=
#pragma once
#include <cstdint>

void blt2_frame_log_write(uint32_t instance, uint64_t frame, uint64_t vblank9, uint64_t t_us,
                          uint64_t emu_us, uint64_t drain_us);

// the frame's pacing wait (net_pace_frame); valid only for net-paced frames
struct Blt2HitchWait {
    bool valid = false;
    double wait_s = 0.0, svc_s = 0.0, over_s = 0.0;
};
void blt2_hitch_note(uint32_t instance, uint64_t frame, uint64_t end_us, uint64_t emu_us,
                     uint64_t present_us, uint64_t drain_us, const Blt2HitchWait& w,
                     uint64_t underruns, uint32_t queued, uint64_t loop_us);
void blt2_hitch_summary();
// U3 A1 (R1): close the logs and forget their state (the next session reopens them from the environment)
void blt2_frame_logs_reset();
