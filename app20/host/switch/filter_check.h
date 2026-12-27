// app20/host/switch/filter_check.h -- [v3.1 FILTCHK] an honest display-filter check on the Switch (docs/v31/w1_FILTCHK.md).
//
// Why: the 3 s check of a display filter (present/filter_guard.h) used to run in the Ayarlar menu with a benign pixel-art
// picture and nothing else running. A filter that costs 6 ms there passes at the display's 60 FPS, while in play the same
// filter shares the frame with the emulation (session step 10-13 ms on the same thread, memory traffic of the 2D workers)
// and busy DS pictures; the console run of 6 Nov 2026 (live 3.0, docked, xBRZ) passed the check at 60.01 FPS and then lost
// the filter to the 10 s watchdog on the DS's own menu and room screens (25 and 21 FPS, present 20-38 ms per frame; in the
// party session the same check passed and the watchdog fired at 47.82 FPS).
//
// What the check does now when no session plays (Ayarlar): it presents a DS picture that is busy enough (the last frame of
// an earlier session of this run when it has enough edges, else a deterministic synthetic one) through the same present
// path, uploaded every frame as a session does, and burns the emulation's share of the frame on the loop's thread before
// every present (the reference session step scaled to the clock the check runs at, or the last session's measured p90).
// The 59.5 FPS rule of the guard then judges emulation + present together. Inside a session (a match screen) the frames and
// the emulation are real already and nothing is added. The watchdog stays as the safety net.
//
// [v3.1 FILTCHK2] (docs/v31/w1_FILTCHK2.md) the console run of 8 Nov 2026 (TEST set 31a, handheld) refused CRT at 1224 MHz
// (53.7 FPS) although CRT held 60 in the two room sessions before: the load came from the p90 of a REPLAY played at 2x/4x
// (several DS frames per present, step p90 26.3 ms, clamped to 14 ms) and stayed for every later check. Now:
//   * the load comes only from normal 1x play of this run (PlayLoad: room, single player or party; in game on the match
//     screen, not paused, the relay not waiting; never a replay), each frame normalised by its clock, and the TYPICAL value
//     (the mean after the frames over twice the median are left out), because the 59.5 rule compares the mean frame rate;
//   * the measured value is capped at the model, and the model is the typical room step (10.4 ms at 1224 MHz with one 2D
//     worker: the heaviest room of the 6 Nov console run, R2-CRT; the old 12.7 ms was a p90);
//   * the default burn is a dependent pointer chase over 4 MB (latency-bound, like the emulation's own dependent loads, a
//     few hundred MB/s); FILTCHK's read-modify-write burn made several GB/s of DRAM traffic on the memory the GPU shares
//     and is kept behind the NRO token "fchkmem" for the console A/B.
//
// Pure arithmetic and a few buffers: no SDL, no GL, no libnx (host tests: tests/test_filter_check.cpp,
// tests/test_filtchk2_replay.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace blt2::switch_host::fcheck {

enum class FrameSource : uint8_t {
  SessionLive,     // the match screen: the session's real frames, stepped every frame (no load added)
  SessionFrame,    // a session exists: its real frame behind another screen; the load is added only if it does not step
  LastSession,     // the last frame of an earlier session of this run (RAM only), the load is added
  SyntheticBusy,   // deterministic busy picture (fill_busy_frame), the load is added
  Benign,          // the 3.0 check: the pixel-art test picture, nothing added (NRO token "fchkoff")
};
const char* to_string(FrameSource s);

inline constexpr int kDsW = 256, kDsH = 192;
inline constexpr size_t kDsPixels = size_t(kDsW) * size_t(kDsH);   // one screen
inline constexpr size_t kBothPixels = kDsPixels * 2;               // top then bottom

// The emulation's share of a frame in wall milliseconds: the MODEL, and the cap of every measured value. [FILTCHK2] The
// typical session step of a room at 1224 MHz with one 2D worker: the heaviest room session of the 6 Nov 2026 console run
// (R2-CRT, CRT, Mac hosts, the Switch joins: step mean 10.38 ms after the frames over twice the median are left out, p50
// 10.65, p90 11.88); the other 1224 rooms of 5-6 Nov: 9.4-10.3 ms, the 8 Nov rooms (31a, CRT): p50 8.0 / 8.6 ms. Single
// player with two workers is lighter (5 Nov: 6.9 / 7.5 ms). Scaled inversely with the clock the check runs at (the clock
// the filter plays at). FILTCHK's 12.7 ms was the rooms' p90, but the 59.5 FPS rule compares the mean frame rate.
inline constexpr double kRefEmuMs = 10.4;
inline constexpr uint32_t kRefEmuMhz = 1224;
inline constexpr double kLoadMinMs = 5.0;
inline constexpr double kLoadMaxMs = 14.0;
double reference_emu_ms(uint32_t check_hz);   // kRefEmuMs * 1224 / MHz, clamped; 0 hz -> kRefEmuMs
// [FILTCHK2] a step measured at `measured_hz` as it would cost at `check_hz` (ms x clock_measured / clock_check); either
// clock 0 = unknown: unchanged
double normalise_ms(double ms, uint32_t measured_hz, uint32_t check_hz);

// A captured frame is used only when it is at least this busy (edge_density), else the synthetic one is.
inline constexpr double kMinCapturedEdge = 0.20;

// [FILTCHK2] the burn: kChase (default) = a dependent pointer chase over the buffer (latency-bound: one DRAM access in
// flight, like the emulation's own dependent loads); kTraffic ("fchkmem") = FILTCHK's pseudo-random read-modify-write
// over the buffer (bandwidth-bound: many accesses in flight)
enum class BurnKind : uint8_t { Chase, Traffic };
const char* to_string(BurnKind k);
// the NRO token that selects FILTCHK's traffic burn (A/B on the console)
bool burn_traffic_token(const char* nro_path);

struct PlanInput {
  bool session_exists = false;     // an EngineSession exists (its frame can be read)
  bool session_stepping = false;   // the host steps it every frame (real emulation load on this thread)
  bool frame_shown = false;        // its frames are the picture behind the check (match screen)
  bool captured_ok = false;        // a frame of an earlier session is kept and passed frame_is_busy_enough()
  // [FILTCHK2] PlayLoad::ms_at_ref(): the typical 1x play step of this run at kRefEmuMhz (< 0 = none yet) and the frames
  // it came from (the log)
  double play_ms_ref = -1;
  long play_frames = 0;
  uint32_t check_hz = 0;           // the clock the check runs at (0 = unknown)
  bool load_enabled = true;        // false: the NRO token "fchkoff" (the 3.0 check: benign picture, no load)
  BurnKind burn = BurnKind::Chase; // [FILTCHK2] "fchkmem": BurnKind::Traffic
};

struct CheckPlan {
  FrameSource source = FrameSource::SyntheticBusy;
  double load_ms = 0;              // burned on the loop's thread before every present (0 = none)
  std::string load_why;            // where the load came from and how it was normalised (the log)
  BurnKind burn = BurnKind::Chase; // how it is burned (meaningful when load_ms > 0)
  bool load_from_play = false;     // [FILTCHK2] the load is a measured 1x play step of this run (else the model / none)
};
CheckPlan plan_check(const PlanInput& in);

// One line for the log: "frame source synthetic-busy, emulation load 8.9 ms (model ...), burn chase"
std::string describe(const CheckPlan& p);

// the NRO token that turns the added load and the busy picture off (the way back to the 3.0 check)
bool check_load_off_token(const char* nro_path);

// ── [FILTCHK2] the load source: the emulation's share of a frame in normal 1x play of this run ──
// main_switch.cpp feeds add() once per frame of normal 1x play: a room (host or client), single-player or party session, in
// game on the match screen (or its Tab menu), not paused, the relay not stalled or connecting; never a replay (it steps 2
// or 4 DS frames per present at 2x/4x and up to a 12 ms budget while seeking, and its own pacing), never the boot
// fast-forward. Each step is normalised to kRefEmuMhz by the clock it ran at (ms x MHz / 1224), so a session played at
// another clock (a ladder step, docked 1785) still says what a step costs at the check's clock. end_session() turns the
// session's frames into its typical value: the mean of the frames after the ones over twice the median are left out
// (battery-save writes, hitches; the 59.5 FPS rule compares the mean rate, so a mean, not a p90). A session with fewer than
// kMinPlayFrames such frames (a replay, a short visit) leaves the run's value as it was. RAM only, never stored: per run.
class PlayLoad {
 public:
  static constexpr long kMinPlayFrames = 600;   // 10 s of play
  static constexpr int kBins = 800;             // 0.1 ms bins at kRefEmuMhz: 0..80 ms (the last bin holds the rest)
  static constexpr double kBinMs = 0.1;
  void add(double step_ms, uint32_t clock_hz);  // one frame of 1x play; ignored when ms < 0 or the clock is 0
  // the session ended: true when its typical value became the run's (>= kMinPlayFrames frames). Clears the session.
  bool end_session();
  bool known() const { return run_ms_ref_ > 0; }
  double ms_at_ref() const { return run_ms_ref_; }   // the run's typical step at kRefEmuMhz; -1 = none yet
  long run_frames() const { return run_frames_; }    // the frames it came from
  // the last end_session()'s numbers (the log line)
  long last_frames() const { return last_n_; }        // 1x play frames of that session
  long last_dropped() const { return last_dropped_; } // ... over twice the median, left out
  double last_median_ms() const { return last_median_; }
  double last_mean_ms() const { return last_mean_; }  // the session's typical value (-1 = no frame)
  uint32_t last_min_mhz() const { return last_min_mhz_; }
  uint32_t last_max_mhz() const { return last_max_mhz_; }
  long session_frames() const { return n_; }          // frames fed since the last end_session()

 private:
  uint32_t count_[kBins] = {};
  double sum_[kBins] = {};
  long n_ = 0;
  uint32_t min_mhz_ = 0, max_mhz_ = 0;
  double run_ms_ref_ = -1;
  long run_frames_ = 0;
  long last_n_ = 0, last_dropped_ = 0;
  double last_median_ = -1, last_mean_ = -1;
  uint32_t last_min_mhz_ = 0, last_max_mhz_ = 0;
};
// one line for the log at a session's end, e.g. "play load of this session: 9.62 ms at 1224 MHz over 8123 1x play frames
// (median 9.40, 35 frames over twice the median left out; clock 1224 MHz) -> the next checks use it"
std::string describe_session_end(const PlayLoad& pl, bool taken);

// ── pictures ──
// fraction of pixels (over both screens, RGBA8 words) whose right or lower neighbour differs; 0..1
double edge_density(const uint32_t* top, const uint32_t* bottom);
bool frame_is_busy_enough(const uint32_t* top, const uint32_t* bottom);   // edge_density >= kMinCapturedEdge
// deterministic busy picture for both screens (kBothPixels words: top, then bottom): dithered gradients, hashed colour
// tiles split by diagonals, outlined discs and text-like bands. Generated, not derived from any game.
void fill_busy_frame(uint32_t* both);
// the 3.0 check's benign picture (the pixel-art test pattern), for "fchkoff"
void fill_benign_frame(uint32_t* both);

// ── the load ──
// Burns `ms` of wall time on the calling thread over a buffer larger than the Cortex-A57 L2. `now` is the host's monotonic
// clock in seconds. [FILTCHK2] Chase (default): the buffer holds one random cycle through all its words (Sattolo, a fixed
// seed) and each step loads the next index from the current one, so one access is in flight at a time (the emulation's own
// dependent loads; a few hundred MB/s). Traffic ("fchkmem", FILTCHK): pseudo-random read-modify-write, independent
// addresses, many accesses in flight (several GB/s on the Switch's shared LPDDR4, which the GPU's filter passes read too).
class LoadBurner {
 public:
  explicit LoadBurner(BurnKind kind = BurnKind::Chase, size_t bytes = size_t(4) << 20);
  void burn(double ms, double (*now)());
  BurnKind kind() const { return kind_; }
  uint64_t sink() const { return sink_; }   // keeps the work observable
  uint64_t steps() const { return steps_; } // memory steps done so far (tests)
  // the chase's cycle visits every word once (tests: a single cycle)
  bool chase_is_one_cycle() const;
 private:
  BurnKind kind_;
  std::vector<uint32_t> buf_;
  uint64_t sink_ = 0;
  uint64_t steps_ = 0;
  uint32_t idx_ = 1;
};

// ── the check's own numbers (what the log says) ──
// the host's cost of each presented frame in the guard's measured window
class CostStats {
 public:
  void reset() { *this = CostStats(); }
  void add(double local_ms);
  int frames() const { return n_; }
  double mean_ms() const { return n_ ? sum_ / n_ : -1; }
  double max_ms() const { return n_ ? max_ : -1; }
  int over() const { return over_; }   // frames whose cost was over the budget given to set_budget
  void set_budget(double budget_ms) { budget_ = budget_ms; }
 private:
  int n_ = 0, over_ = 0;
  double sum_ = 0, max_ = 0, budget_ = 1e9;
};

// the verdict line: "check verdict xbrz FAIL 47.82 FPS (rule >= 59.50): frame source ..., own cost mean 17.1 max 31.0 ms
// over 180 frames (budget 16.81 ms, 90 over); [FILTCHK2] of which load 8.9 + the rest 8.2 ms (filter, UI, upload, GPU waits;
// compare with the present of the same filter in play)"
std::string verdict_line(const char* filter, const char* verdict, double fps, double min_fps, const CheckPlan& plan,
                         const CostStats& cost, double budget_ms);

}  // namespace blt2::switch_host::fcheck
