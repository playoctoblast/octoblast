// app20/host/switch/gpu_policy.h -- [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98): the Switch's GPU
// clock while HQx or xBRZ is on screen. Pure decisions, host-tested (tests/test_gpu_policy.cpp); main_switch.cpp feeds them
// and ClockHold (clock_hold.h) applies the result next to the CPU hold. host/switch only: no room identity input (the GPU
// clock never changes the image or the emulation state).
//
// Why: HQx and xBRZ are GPU-bound in the hand. The second console run (6 Nov 2026) showed HQx in a room at ~57 FPS with
// the extra cost in the draw / present wait (~8-10 ms, not shortened by a CPU step from 1428 to 1785 MHz), and the xBRZ
// check at 30 FPS (two display periods per frame); the 8 Nov run's xBRZ check sat 7 display periods per frame (ACIK_ISLER
// V31-ROUND2, docs/v31/w1_FILTCHK2.md). Ruling 98 keeps the CPU at 1428 MHz for them; ruling 91 (1) is the GPU raise,
// measured on the console first.
//
// Policy (knob Boost768 or Test921; Off = nothing is ever set, the 3.1 behaviour):
//   handheld, HQx or xBRZ on screen (or being checked), in game or in the filter check outside a session -> the knob's
//            clock: 768 MHz (the docked GPU clock; the system's handheld clock is 384 MHz); "gpu921" 921.6 MHz (the
//            official maximum, TEST ONLY, never a default);
//   Standart, CRT, menus, the console construct and boot, no session  -> 0 = the system's GPU clock (the hold ends and
//            ClockHold gives the start clock back);
//   docked   -> 0 always: the system's docked GPU clock stays (768 MHz by the plan; the console logs what it reads).
// Never above 921.6 MHz: kGpuMaxHz in clock_hold.h caps every target and every set, whoever asks.
//
// The knob: the NRO name tokens "nogpu" (wins: the way back), "gpu768", "gpu921" (test only); without a token the build
// default BLT2_SWITCH_GPU_BOOST (CMake; ON = gpu768 since ruling 127, 9 Nov 2026: the console's handheld HQx check went
// 59.12 -> 60.00 FPS at 768 MHz and played at 60; OFF = the 3.1 behaviour).
//
// [v3.1 XBRZPERF] (docs/v31/w1_XBRZPERF.md, ruling 127: "docked stays at the system clock unless the xBRZ work shows 921.6
// docked helps"): the separate TEST token "gpu921dock" raises the GPU to 921.6 MHz while docked, for HQx / xBRZ in game or
// in their check (the hand keeps the knob's clock); "nogpu" wins over it too. Never a default.
#pragma once

#include <cstdint>
#include <string>

#include "ui/ui_input.h"   // DisplayFilter

namespace blt2::switch_host::gpu {

inline constexpr uint32_t kBoostHz = 768000000u;   // "gpu768": the docked GPU clock, in the hand (owner, ruling 91)
inline constexpr uint32_t kTestHz = 921600000u;    // "gpu921": the official maximum (test only)
inline constexpr uint32_t kDockTestHz = 921600000u;  // [v3.1 XBRZPERF] "gpu921dock": docked HQx / xBRZ (test only)

enum class Knob : uint8_t { Off, Boost768, Test921 };
// nogpu > gpu768 > gpu921 (the lower clock wins, as the clk tokens); none: build_default_on ? Boost768 : Off
Knob knob(bool build_default_on, const char* nro_path);
const char* to_string(Knob k);   // "off", "gpu768", "gpu921 (test)"
uint32_t knob_hz(Knob k);        // 0 for Off
// [v3.1 XBRZPERF] the docked TEST boost: the whole word "gpu921dock" in the NRO name and no "nogpu"
bool dock_boost(const char* nro_path);

struct Inputs {
  Knob knob = Knob::Off;
  bool docked = false;                              // the operation mode of the last present (as the CPU policy's)
  DisplayFilter filter = DisplayFilter::Standard;   // the filter on screen; a filter being checked is on screen
  bool in_game = false;   // SessionPhase::InGame, or the 3 s check outside a session (it is judged as play)
  bool dock921 = false;   // [v3.1 XBRZPERF] dock_boost(): docked HQx / xBRZ at kDockTestHz (whatever the knob)
};

// the GPU target: the knob's clock, or 0 = the system's GPU clock (no GPU hold)
uint32_t choose_hz(const Inputs& in);
// why choose_hz() chose what it chose (a few words, for the log)
const char* reason(const Inputs& in);
// the GPU clock a display filter's 3 s check runs at OUTSIDE a session: the clock that filter will play at
uint32_t check_hz(Knob k, DisplayFilter f, bool docked, bool dock921 = false);

// "768", "921.6", "384", "?" (0): a clock for the log
std::string mhz(uint32_t hz);

}  // namespace blt2::switch_host::gpu
