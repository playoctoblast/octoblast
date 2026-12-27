// app20/present/filter_guard.h -- the 59.5 FPS rule of the display filters (V3-UPSCALE, PLAN 8.1 ruling 48 addendum).
//
// Two jobs, both pure arithmetic over per-frame samples (no SDL, no GL, no clock of its own), shared by the desktop
// host (host/desktop/host_loop.cpp) and the Switch host (host/switch/main_switch.cpp), unit-tested in
// tests/present_tests:
//
//   check     the player turned a filter on: the host draws it every frame from now on (into the DS rect, behind the
//             UI when no match is on screen) and feeds one sample per presented frame. After a warm-up (shader
//             compile, a new window) the presents of the next `check_s` seconds are measured: the frame rate is the
//             inverse of the least-squares slope of present time over present number, so the session's paced bursts
//             (a late frame followed by an early one) and the window's two ends do not move it, while a filter that
//             makes every frame late, or every tenth, does. Below `min_fps` the filter is not turned on. Outside a
//             match the loop is paced by vsync, inside one by the session (59.83 Hz). A window that is hidden or
//             minimised during the check cannot be measured (vsync is not real there): the result is NotMeasured.
//             [3.7 Y-OYUNFILTRE, ruling 379] the filter can be chosen from the in-game menu. While a game's session exists
//             (FrameSample::session) the check measures only its real played frames: a frame that is not live (paused behind the
//             menu of a single / Parti game, booting, the relay stalled) or not normal play (round end, catch-up, a replay not
//             at 1x) restarts the warm-up and the window, so the check waits (check_held) and ends 3.5 s after the game plays
//             again. No host adds load of its own meanwhile (a late frame would make every other player wait). And as for the
//             watchdog below (V3U-2), a room slowed by ANOTHER station does not refuse the filter: in a session a rate under
//             min_fps still passes when this device's own mean frame cost over the window is inside the frame budget.
//   watchdog  a filter is on and a session plays: the session's DS frame counter is sampled every frame and its rate
//             estimated over the last `rate_window_s` seconds (the same least-squares slope, so a paced 59.83 Hz reads
//             59.83, not 59 or 60). When that rate stays under `min_fps` for `watchdog_s` seconds in a row, the filter
//             goes off; a short stutter (a few seconds) does not do it. Samples that are not live restart everything:
//             no session, the session is not in game yet (boot fast-forward) or paused behind the Tab menu, the relay
//             link is stalled (the room waits for the network, not for this device), and the first `grace_s` seconds
//             after the filter came on.
//             [V3U-2, v3 polish 1] The rate alone cannot say whose fault a slow room is: in a lockstep room every station
//             runs at the slowest one's rate, so a slow station (a 2015 Air) would turn the filters of everybody else
//             off. The watchdog therefore also judges THIS device: the host reports its own cost of every frame
//             (`local_ms`: input, the session step, UI, draw and present up to the end of the swap, without the
//             pacer's waits; `gpu_ms`: the filter passes on the GPU). A second counts as bad only when the room rate is
//             under `min_fps` AND this device's frame cost (the mean over the rate window of max(local_ms, gpu_ms))
//             is over the frame budget 1000 / min_fps ms (16.8 ms at 59.5), i.e. this device could not hold 59.5 by
//             itself. A room slowed by another station leaves the local cost well inside the budget: no fire. A host
//             that reports no cost (local_ms < 0) keeps the rate-only rule.
//             [3.5 KUCUK-4, ruling 261] Only PLAYED frames count, on every platform: a live sample that is not normal play
//             (FrameSample::not_play != 0: the round's end sequence, the round-end screen with the Son An clips, a replay not
//             at 1x or a spectator's catch-up, a window nobody sees) restarts the watchdog exactly like a sample that is not
//             live, so a slow round end can no longer turn a filter off that holds the frame budget in play (AND-TUR-1 T1-1:
//             xBRZ on a Mali-G57 at every round end). The thresholds are unchanged. Such a run is tallied and handed to the
//             host once it ends (take_skipped), so the log shows what the round end cost without judging it.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace blt2::present {

struct GuardConfig {
  double warmup_s = 0.5;     // frames before the measured window (programs, textures, a new window's first swaps)
  double check_s = 3.0;      // the measured window of the check
  double min_fps = 59.5;     // the rule (21 Oct: below 59.5 fps the filter goes back to the old setting)
  double watchdog_s = 10.0;  // seconds in a row under min_fps in play
  double rate_window_s = 2.0;  // the watchdog's rate window
  double grace_s = 3.0;      // no watchdog right after the filter came on (window rebuilt, the pacer settles)
};

// [3.5 KUCUK-4, ruling 261] why a live frame is not normal play (FrameSample::not_play, a mask; 0 = normal play)
enum NotPlay : uint8_t {
  kNotPlayRoundEnd = 1,     // the round is decided: the game's end-of-round sequence (victory pose, banners, slow motion)
  kNotPlayRoundScreen = 2,  // the round-end waiting screen (the Son An clips play there)
  kNotPlayFast = 4,         // a replay not at 1x (2x / 4x, seeking, paused, ended) or a spectator's catch-up (fast-forward)
  kNotPlayHidden = 8,       // the window / app is not seen (minimised, covered, in the background)
};
// The host's view of the frame, in plain booleans (filled from UiFrameInput by the desktop and Switch hosts)
struct PlayPhase {
  bool round_decided = false;      // UiRamSnapshot::valid && decided
  bool round_end_screen = false;   // UiOkWait::active
  bool fast = false;               // replay not at 1x, UiMatch::Spect::catching_up
  bool hidden = false;             // nobody sees the window (headless runs count as seen)
};
uint8_t not_play_of(const PlayPhase& p);
std::string not_play_text(uint8_t mask);   // "round end, round-end screen" ("play" for 0)

struct FrameSample {
  double now_s = 0;              // the host's monotonic clock at this present
  bool visible = true;           // the window is shown and not minimised
  bool session = false;          // [Y-OYUNFILTRE] a game's session is on (its frames on screen), live or not: a check measures only its played frames
  bool session_live = false;     // a session plays and its frames count (in game, not paused, relay not stalled)
  uint8_t not_play = 0;          // [KUCUK-4] NotPlay mask of a live frame that is not normal play (0 = play: the watchdog judges it)
  uint64_t session_frames = 0;   // SessionStats::frames (meaningful while session_live)
  // [V3U-2] this device's own cost of the frame (see the watchdog above); < 0 = unknown
  double local_ms = -1;          // wall ms from the frame's start to the end of its present, without the pacer's waits
  double gpu_ms = -1;            // GPU ms of the filter passes (timer queries; a few frames late)
};

enum class GuardEvent : uint8_t {
  None,
  CheckPassed,      // measured_fps() >= min_fps over the window
  CheckFailed,      // below: the host turns the filter off again and tells the app
  CheckNotMeasured, // the window was not visible during the check
  WatchdogFired,    // watchdog_s in a row under min_fps in play: the host goes back to Standard
};

const char* to_string(GuardEvent e);

class FilterGuard {
 public:
  explicit FilterGuard(GuardConfig c = GuardConfig()) : cfg_(c) {}

  const GuardConfig& config() const { return cfg_; }
  void begin_check(double now_s);   // the filter is drawn from this frame on, a check runs
  void watch(double now_s);         // a filter is on without a check (startup, a passed check): the watchdog only
  void stop();                      // Standard: nothing to check or watch

  GuardEvent on_frame(const FrameSample& s);   // once per presented frame

  bool checking() const { return mode_ == Mode::Checking; }
  bool watching() const { return mode_ == Mode::Watching; }
  double check_left_s(double now_s) const;     // seconds until the check ends (0 when not checking)
  bool check_held() const { return mode_ == Mode::Checking && held_; }   // [Y-OYUNFILTRE] the check waits for the game to play
  // [Y-OYUNFILTRE] the last passed check: the room was under min_fps, this device's own cost inside the budget
  bool check_room_slow() const { return check_room_slow_; }
  double check_cost_ms() const { return chk_n_ > 0 ? chk_cost_ / double(chk_n_) : -1; }   // own mean cost over the check's window (-1 unknown)
  double measured_fps() const { return fps_; } // the check's result, or the watchdog's last rate
  double bad_run_s(double now_s) const;        // how long the watchdog has seen a bad rate (0 = none)
  // [V3U-2] the watchdog's view of this device: the mean frame cost over the rate window and the rate it allows
  // (1000 / cost); -1 while unknown (no cost reported, not watching, not live)
  double local_cost_ms() const { return cost_ms_; }
  double local_fps() const { return cost_ms_ > 0 ? 1000.0 / cost_ms_ : -1.0; }
  double frame_budget_ms() const { return 1000.0 / cfg_.min_fps; }
  bool room_slow_not_local() const { return remote_slow_; }   // the last live second: room under min_fps, device fine

  // [KUCUK-4] a run of live frames that were not normal play while the watchdog watched (not judged): what it cost
  struct SkippedRun {
    uint8_t why = 0;               // the NotPlay bits seen during the run (OR)
    double from_s = 0, to_s = 0;   // first and last sample of the run
    uint64_t presents = 0;         // samples in the run
    uint64_t ds_frames = 0;        // DS frames the session ran during it
    int cost_n = 0;                // samples with a cost
    double cost_mean_ms = -1, cost_max_ms = -1;   // max(local_ms, gpu_ms); -1 = none reported
    double seconds() const { return to_s - from_s; }
    double room_fps() const { return to_s > from_s ? double(ds_frames) / (to_s - from_s) : 0; }
  };
  // true once when such a run just ended (the next played or not-live sample); the host logs it
  bool take_skipped(SkippedRun* out);

 private:
  enum class Mode : uint8_t { Off, Checking, Watching };
  GuardConfig cfg_;
  Mode mode_ = Mode::Off;
  double t0_ = 0;            // check start / watch start
  double win_first_ = -1;    // first present inside the measured window
  uint64_t win_n_ = 0;       // presents in the window (the first one is number 0)
  double sum_i_ = 0, sum_ii_ = 0, sum_t_ = 0, sum_it_ = 0;   // least-squares sums (t relative to win_first_)
  bool hidden_ = false;      // a sample in the check was not visible
  // [Y-OYUNFILTRE] the check inside a session
  bool held_ = false;            // the last sample was a session frame that is not normal play: the window has not started
  int chk_session_ = -1;         // FrameSample::session of the check's last sample (-1 none yet): a change starts the window again
  bool chk_live_ = false;        // every sample of the window was a played session frame
  bool check_room_slow_ = false;
  double chk_cost_ = 0;          // sum of max(local_ms, gpu_ms) over the window's samples
  uint64_t chk_n_ = 0;
  void restart_window(double now_s);
  std::deque<std::pair<double, uint64_t>> live_;   // watchdog: (time, DS frames) of the rate window, oldest first
  double bad_since_ = -1;    // watchdog: the first sample of the current run under min_fps
  double fps_ = 0;
  std::deque<std::pair<double, double>> cost_;   // [V3U-2] (time, max(local_ms, gpu_ms)) of the rate window
  double cost_ms_ = -1;      // their mean (-1 = unknown)
  bool remote_slow_ = false;
  // [KUCUK-4] the run of not-play samples under way / ended and not yet taken
  bool skip_on_ = false, skip_ready_ = false;
  SkippedRun skip_{}, skip_done_{};
  uint64_t skip_ds0_ = 0;
  double skip_cost_sum_ = 0;
  void skip_tally(const FrameSample& s);
  void skip_end();
  void clear_watch();
};

}  // namespace blt2::present
