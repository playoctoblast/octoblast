// app20/host/switch/sw1200_policy.h -- v3.1 SW-1200 (docs/V31_SW1200.md): how many worker threads draw the soft 2D
// renderer on the Switch (core patch wp2/patches/0005, melonDS::SetDefaultSoft2DThreads) and which CPU clock a session
// holds (ClockHold). Pure decisions, host-tested (tests/test_sw1200_policy.cpp, tests/test_sw1200_gov2_replay.cpp);
// main_switch.cpp feeds them and applies the result. host/switch only: no room identity input (the thread count never
// changes the image or the emulation state, docs/V31_SW1200.md gates).
//
// Workers (fixed per session, chosen before the console is built):
//   * NRO name tokens t2d0 / t2d1 / t2d2 / t2dinline force a count (tests, the way back); with several, t2d0 wins, then
//     t2dinline, t2d1, t2d2.
//   * gl renderer builds: 0 (the GL 2D renderer replaces the soft one; the threaded renderer would consume the GL
//     renderer's PaletteDirty/OAMDirty bookkeeping).
//   * outside rooms (single player, Parti Modu, replays): 2, one worker per DS engine (owner, 5 Nov 2026: 2 workers at
//     1224 MHz, emu p90 10.28 ms, 0.05 % of frames over budget).
//   * in rooms (client or parent, LAN or İnternet): 1. Worker n runs on core 1 + n at priority 0x2C, so a second worker
//     takes core 2, which v3 gives to voice chat (voice_nx.h kVoiceCore, 0x3A/0x3B) and the in-process LAN server
//     (lan_host_switch.h, 0x2C). Console room run 5 Nov 2026 (docs/V31_SW1200.md §8): 2 workers in a room gave no emu
//     gain (p90 12.0 vs 12.4 ms) and stalled voice (dsp p90 1.7 -> 5.75 ms, max 106 ms): kRoomWorkers stays 1.
//
// Clock (re-evaluated every frame while a session holds the clock; PLAN 8.1 owner rulings 96/97, 5 Nov 2026):
//   knob     clk1785 > clk1428 > clk1224 (the way back wins): the forced clock everywhere (docked, boot, filters too);
//            forced = no fallback (measurement).
//   docked   1785 MHz always (5 Nov 2026). The operation mode is read every
//            frame (main_switch.cpp: display_mode.h FilterState's docked state), so docking or undocking in a match moves
//            the clock on the next frame; the worker count does not follow it.
//   handheld 1785 MHz for the console construct and the boot fast-forward, and with no worker running; in game with at
//            least one worker the display mode picks the play clock (5 Nov 2026: a
//            mild overclock for HQx and xBRZ, the normal game clock for the others):
//              Standart, CRT  -> 1224 MHz      HQx, xBRZ -> 1428 MHz
//            Standart/CRT are raised by the fallback ladder below (never lowered by it within a session). HQx/xBRZ hold
//            1428 MHz FIXED, with no ladder (owner ruling 98, 6 Nov 2026: a step to 1785 gave no gain, the extra cost of
//            those filters is GPU-side): a ladder floor learned in Standart/CRT is ignored while HQx/xBRZ are on screen
//            and applies again when Standart/CRT return.
//   filter check  the display filter's 3 s check (present/filter_guard.h) runs at the clock the filter will play at:
//            in a session the table above sees the filter being checked (it is the one on screen); outside a session
//            main_switch.cpp holds check_hz() for the check's duration (menus otherwise hold no clock, as 3.0). So a
//            filter that cannot hold 59.5 FPS at its clock fails its check, or its 59.5 watchdog turns it off in play,
//            exactly as in 3.0 (display_mode.* is unchanged).
//   fallback ladder (ClockGovernor): while the policy itself holds 1224 or 1428 MHz (Auto knob, handheld, in game, Standart
//            or CRT on screen: ladder_applies()), the
//            59.5 FPS rule (the session's DS frame rate under 59.5 AND this console's own frame cost over the 16.8 ms
//            budget, held kGovernorWatchS seconds) raises the clock ONE step: 1224 -> 1428 -> 1785. The session never
//            goes below a raised step again (floor_hz), so each step fires at most once per session.
//   spectator (3.5 SEY-10): a spectator's catch-up (the match so far replayed unpaced) holds 1785 MHz whatever the filter
//            (an Auto knob; a forced knob still wins); the ladder does not judge it (it is not 1x play). Once live, the
//            spectator is an ordinary game: docked 1785, handheld Standart/CRT 1224 (ladder), HQx/xBRZ 1428 (ruling 98).
//   GOV-2 (console room run 5 Nov 2026, A-1: "53.72 FPS, own frame cost -1.00 ms at 1224 MHz -> 1785" ~13 s into a room
//            match): the match-start battery-save storm (~100 atomic 8 KB writes on the SD card inside ~32 frames of
//            60-140 ms, session/switch/save_file_switch.cpp write-through) was judged as load. The governor now judges
//            only this console's own frame cost (own_cost_ms: the session step + the host's present, without the time
//            the present spent blocked waiting for the display), requires that cost (unknown = not judged), and does not
//            judge frames with a save write, kGovernorSaveHoldS after one, or the first kGovernorStartSettleS seconds of
//            a session's first watch (booting -> match). The -1.00 in that log line was the log itself: the old governor
//            stopped its guard (clearing the cost) before the host printed it; the fired step's numbers are kept now.
//   FILTCHK2 (console run of 8 Nov 2026, TEST set 31a: a replay at 2x/4x with CRT stepped 1224 -> 1428 -> 1785 and its
//            watchdog turned CRT off): a replay that does not play at 1x is not judged (GovernorFrame::replay_not_1x).
#pragma once

#include <cstdint>

#include "present/filter_guard.h"
#include "ui/ui_input.h"   // DisplayFilter

namespace blt2::switch_host::sw1200 {

inline constexpr uint32_t kPlayHz1785 = 1785000000u;   // == clock_hold.h kTargetPlayHz (the 3.0 hold)
inline constexpr uint32_t kPlayHz1428 = 1428000000u;   // Erista CPU step: HQx / xBRZ (owner ruling 97)
inline constexpr uint32_t kPlayHz1224 = 1224000000u;   // Erista CPU step: Standart / CRT (SW-1200, owner ruling 96)

inline constexpr int kNoToken = -2;     // workers_token(): no t2d token in the NRO name
inline constexpr int kSoloWorkers = 2;  // single player, Parti Modu, replays
inline constexpr int kRoomWorkers = 1;  // rooms (console room run 5 Nov 2026: 2 workers stall voice, no emu gain)

inline constexpr double kGovernorWatchS = 3.0;        // seconds in a row of the 59.5 rule before one step up
inline constexpr double kGovernorGraceS = 3.0;        // no judgement after the watched clock changed (undock, filter, step)
inline constexpr double kGovernorStartSettleS = 5.0;  // ... after a session's first watch (booting -> match)
inline constexpr double kGovernorSaveHoldS = 1.0;     // ... after a frame with a battery-save write (GOV-2)
// [v3.1 FILTCHK2] ... after a frame of a replay that does not play at 1x (2x / 4x, seeking, paused, ended): the pacer re-arms
inline constexpr double kGovernorReplayHoldS = 3.0;
inline constexpr int32_t kSwapWorkCapUs = 4000;       // a present's swap counts at most this much as work (GOV-2)

// t2d0 / t2d1 / t2d2 / t2dinline (-1) as whole words of the NRO file name: the forced count, else kNoToken
int workers_token(const char* nro_path);

// the worker count of the next session: token (if any) > gl renderer (0) > room (kRoomWorkers) > kSoloWorkers
int choose_workers(int token, bool gl_renderer, bool room);
const char* workers_reason(int token, bool gl_renderer, bool room);

enum class ClockKnob : uint8_t { Auto, Force1224, Force1428, Force1785 };
// clk1785 wins over clk1428, clk1428 over clk1224 (the way back)
ClockKnob clock_knob(const char* nro_path);
const char* to_string(ClockKnob k);
// the forced clock (0 for Auto)
uint32_t knob_hz(ClockKnob k);

struct ClockInputs {
  ClockKnob knob = ClockKnob::Auto;
  int workers = 0;               // worker threads the live session's renderer runs (melonDS::ActiveSoft2DWorkers)
  DisplayFilter filter = DisplayFilter::Standard;   // the filter on screen (a filter being checked is on screen)
  bool in_game = false;          // SessionPhase::InGame
  uint32_t floor_hz = 0;         // the fallback ladder's floor in this session (ClockGovernor::floor_hz), 0 = none
  bool docked = false;           // operation mode Console (TV dock): 1785 MHz whatever else holds (Auto knob)
  // [3.5 SEY-10] a spectator's fast replay of the match so far runs (UiMatch::Spect::catching_up): 1785 MHz with the
  // ladder off, any filter, until it has caught up; then the table above applies again (live watching = a normal game)
  bool catching_up = false;
};

// the handheld play clock of a display mode with workers, before the ladder: Standart/CRT 1224, HQx/xBRZ 1428
uint32_t base_play_hz(DisplayFilter f);
uint32_t choose_play_hz(const ClockInputs& in);
// owner ruling 98: does the over-budget fallback ladder watch this situation? Only the policy's own 1224 / 1428 MHz of
// Standart and CRT in game, handheld, with a worker, Auto knob. HQx/xBRZ (1428 fixed), docked, boot, no worker and every
// forced knob: no ladder.
bool ladder_applies(const ClockInputs& in);
// why choose_play_hz() chose what it chose (a few words, for the log)
const char* clock_reason(const ClockInputs& in);
// the clock a session construct starts with (a forced knob: its clock, else 1785)
uint32_t construct_hz(ClockKnob k);
// the clock a display filter's 3 s check runs at OUTSIDE a session: the clock that filter will play at (the table above
// in game, no ladder step yet); `workers` = the worker count the next session would get (choose_workers outside rooms)
uint32_t check_hz(ClockKnob k, DisplayFilter f, bool docked, int workers);
// the ladder: 1224 -> 1428 -> 1785 (anything at or above 1428 goes to 1785)
uint32_t next_step_hz(uint32_t hz);

// GOV-2: this console's own cost of one frame from the perf CSV's timings (microseconds; sw2d_perf.h): the session step
// (emu_us) plus the host's present (present_us: frame input, UI, draw, swap), without the part of the swap that waited
// for the display (anything over kSwapWorkCapUs: the console's swap normally takes 0.5-3.6 ms; ~34-frame blocks of
// 8-21 ms are a buffer wait, docs/V31_SW1200.md SW-PRES34). Milliseconds; -1 when emu_us or present_us is unknown.
double own_cost_ms(int32_t emu_us, int32_t present_us, int32_t swap_us);

// one presented frame, as the governor judges it
struct GovernorFrame {
  double now_s = 0;              // the present's time
  bool visible = true;           // the console is in focus
  bool session_live = false;     // in game, not paused, relay not stalled/connecting (main_switch.cpp)
  uint64_t session_frames = 0;   // SessionStats::frames
  double own_ms = -1;            // own_cost_ms() of this frame; < 0 = unknown: the frame is not judged
  bool save_write = false;       // the battery save was written since the last frame (blt2_save_writes/errors moved)
  // [v3.1 FILTCHK2] a replay plays, but not at 1x: 2x / 4x (2 or 4 DS frames per present), seeking ("Sonraki tur": up to a
  // 12 ms budget of frames per present, unpaced), paused or ended. SessionStats::frames counts presents, so such a replay
  // reads as a slow room with a large own cost (the console run of 8 Nov 2026: CRT at 1224, "40.15 FPS, own frame cost
  // 24.17 ms" -> 1428, then 1785 for the rest of the replay). Not judged, nor kGovernorReplayHoldS after it.
  bool replay_not_1x = false;
};

// The over-budget fallback ladder. follow() once per frame with the knob and the clock choose_play_hz() chose (with
// in.floor_hz = floor_hz()); on_frame() once per presented frame. Returns true once per step when it fires: floor_hz()
// rose to the next step (the host logs it and the next frame's choose_play_hz holds it). reset() for the next session.
class ClockGovernor {
 public:
  ClockGovernor();
  // knob Auto, `ladder` (ladder_applies(): Standart/CRT) and 0 < hz < 1785 (1224 or 1428, the policy's own clock): watch hz
  // (a fresh watch with its grace whenever the watched clock changes: the first watch of a session settles
  // kGovernorStartSettleS, later ones kGovernorGraceS); anything else (1785 MHz: docked, boot, no worker, the top step;
  // HQx/xBRZ at 1428; a forced knob): stop(). The floor stays (a later Standart/CRT frame uses it again).
  void follow(ClockKnob knob, uint32_t hz, double now_s, bool ladder);
  void stop();
  void reset();
  bool on_frame(const GovernorFrame& f);

  bool watching() const { return guard_.watching(); }
  uint32_t watched_hz() const { return watching() ? watched_hz_ : 0u; }
  uint32_t floor_hz() const { return floor_hz_; }
  bool raised() const { return floor_hz_ != 0; }
  int steps() const { return steps_; }
  // the last step's numbers (the log line): the rate, the mean own cost over the rate window, the clock it left
  double fired_fps() const { return fired_fps_; }
  double fired_cost_ms() const { return fired_cost_ms_; }
  uint32_t fired_from_hz() const { return fired_from_hz_; }
  // the live judgement (harness, tests)
  double measured_fps() const { return guard_.measured_fps(); }
  double own_cost_window_ms() const { return guard_.local_cost_ms(); }
  double budget_ms() const { return guard_.frame_budget_ms(); }
  bool judging() const { return judging_; }   // the last on_frame sample was judged (live, settled, no save hold)
  // [v3.1 FILTCHK2] frames of a replay not at 1x seen since reset() (the session-end log)
  long replay_not_1x_frames() const { return not_1x_frames_; }
  // [3.5 CILA-SWPERF SR-3] seconds (since reset()) of judged play in which the room ran under 59.5 FPS while this console's own
  // cost was inside the budget: the room (or this console's own in-process server / network threads, whose time is not in the
  // own cost) was the slow part, so the ladder could not step. The rule is unchanged (no clock step for it: stepping up
  // for a slowness the clock does not cure would cost battery for nothing); the number goes into the session-end log so the
  // console round can see whether a Switch that hosts the room shows it (docs/v35/CILA-SWPERF.md SR-3).
  double room_slow_s() const { return room_slow_s_; }
  static constexpr double kRoomSlowFps = 58.0;   // counted only at this rate or lower (the rule's own line is 59.5)

 private:
  present::FilterGuard guard_;
  uint32_t watched_hz_ = 0;
  uint32_t floor_hz_ = 0;
  int steps_ = 0;
  bool first_watch_done_ = false;
  double hold_until_ = 0;       // not judged before (grace / settle)
  double last_save_s_ = -1e9;   // the last frame with a save write
  double last_not_1x_s_ = -1e9; // [v3.1 FILTCHK2] the last frame of a replay not at 1x
  long not_1x_frames_ = 0;
  double room_slow_s_ = 0;       // [3.5 CILA-SWPERF SR-3]
  double last_judged_s_ = -1;    // the previous judged frame's time (-1 = none since the windows restarted)
  double judged_from_s_ = 0;     // the first judged frame of this stretch
  bool judging_ = false;
  double fired_fps_ = 0, fired_cost_ms_ = -1;
  uint32_t fired_from_hz_ = 0;
};

}  // namespace blt2::switch_host::sw1200
