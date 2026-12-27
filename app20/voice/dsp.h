// app20/voice/dsp.h -- [v3-voice2] the signal processing of voice chat (docs/V3_VOICE2.md; PLAN 8.1 rulings 72, 75, 76):
//
//   what this device plays (game + others' voices) --EchoRef::tap (audio thread)--> [48 kHz mono ring]
//   microphone frame (48 kHz, 20 ms) + EchoRef::take (the reference that played around it) --CaptureDsp::process-->
//       echo canceller (SpeexDSP MDF, 10 ms sub-frames, 250 ms tail) -> preprocessor (noise suppression, automatic gain,
//       residual echo suppression) -> the player's microphone gain -> peak limiter --> Opus
//
// The reference is the exact buffer the device plays (session/voice_mix_hook.h: the game's callback after voice was
// added in a match; the voice's own output device in the room), downmixed and resampled to 48 kHz by a band-limited
// resampler. EchoRef pairs each microphone frame with reference samples one for one (so the echo path the canceller
// learns is a fixed delay) and only moves that pairing when the ring would run dry or has grown by more than 10 ms
// (clock drift, a stalled device): RefAligner, pure and unit-tested.
//
// std + SpeexDSP only (the voice layer: no SDL, no UI, no host). Threads: EchoRef::tap on the audio threads (one at a
// time: a busy tap is dropped and restarts the alignment), everything else on the engine's net thread.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "voice/ring.h"

struct SpeexEchoState_;
struct SpeexPreprocessState_;

namespace blt2::voice {

// The voices' and the microphone's level: 0..kMaxGainPercent %, on the perceptual curve of the game volume
// ((p / 100)^2): 100 % = unchanged, 200 % = x4 (+12 dB), 50 % = x0.25.
constexpr int kMaxGainPercent = 200;
float percent_gain(int percent);
double rms_dbfs(const int16_t* s, size_t n);   // -180 for silence
double rms_dbfs(const float* s, size_t n);     // samples in [-1, 1]

// A streaming band-limited resampler for one channel: windowed sinc (Kaiser), 20 taps, 256 phases with linear
// interpolation between them, cutoff 0.9 of the lower Nyquist. Equal rates pass through untouched. No allocation after
// construction; process() takes any number of input samples.
class Resampler {
 public:
  static constexpr int kHalf = 10;
  static constexpr int kTaps = 2 * kHalf;
  static constexpr int kPhases = 256;
  static constexpr size_t kChunk = 4096;
  Resampler();
  void reset(int in_rate, int out_rate);
  int in_rate() const { return in_rate_; }
  int out_rate() const { return out_rate_; }
  // writes at most max_out outputs; outputs beyond that are counted in dropped() (callers size max_out generously)
  size_t process(const float* in, size_t n, float* out, size_t max_out);
  uint64_t dropped() const { return dropped_; }

 private:
  void build_table(double rho);
  int in_rate_ = 0, out_rate_ = 0;
  bool pass_ = true;
  // the next output's position in input samples from buf_[0]: ip_ + fn_ / out_rate_ (exact integer arithmetic, so the
  // output does not depend on how the input is chunked)
  long ip_ = 0;
  int64_t fn_ = 0;
  std::vector<float> tbl_;
  std::vector<float> buf_;
  size_t len_ = 0;
  uint64_t dropped_ = 0;
};

// The peak limiter (no look-ahead, so no added delay): |y| never exceeds `ceiling`; the gain drops at once on a peak and
// recovers with the release time constant.
class Limiter {
 public:
  explicit Limiter(float ceiling = 0.97f, float release_ms = 80.0f, int rate = 48000);
  void process(float* x, size_t n);
  float gain() const { return g_; }
  uint64_t engaged() const { return engaged_; }
  void reset() { g_ = 1.0f; }

 private:
  float ceiling_, rel_, g_ = 1.0f;
  uint64_t engaged_ = 0;
};

// Pure alignment rule of EchoRef (unit-tested with simulated device timing). Each call plans one capture frame of
// `frame` reference samples from the ring level (what the audio threads wrote and nobody took yet): how many to skip
// first (`drop`, the ring grew: drift or a late start), how many to re-read from the samples already used (`back`, the
// ring ran dry: the pairing moves one step earlier), how many to take, how many zeros (nothing to pair with yet).
// The slack (ring level after the take) is kept with its minimum over a window near `mid`: a minimum above `hi` drops
// down to `mid`; a dry ring re-reads up to `mid`. A start (first frame, or after reset) keeps one producer burst more
// so the first window cannot run dry; the first window is short (10 frames), the next ones 50 (1 s at 20 ms).
struct RefPlan {
  size_t drop = 0, back = 0, take = 0, zeros = 0;
  bool started = false;   // this frame (re)started the alignment
  bool live = false;      // the reference pairs with this frame (false: zeros, the canceller sees no far end)
};
class RefAligner {
 public:
  RefAligner(size_t frame, size_t mid, size_t hi) : frame_(frame), mid_(mid), hi_(hi) {}
  void reset() { started_ = false; dry_ = 0; }
  // level: samples in the ring; burst: the largest producer write seen lately; hist: samples that can be re-read
  RefPlan plan(size_t level, size_t burst, size_t hist);
  uint64_t starts = 0, drops = 0, backs = 0, stalls = 0;

 private:
  size_t frame_, mid_, hi_;
  bool started_ = false;
  int dry_ = 0;
  size_t win_min_ = SIZE_MAX;
  int win_n_ = 0, win_len_ = 10;
};

// The rate of a sample stream against the steady clock: least squares of (count, time) stamps within continuous
// segments (a gap of 300 ms or a break starts a new one; each segment's own intercept drops out), segments of at
// most 120 s, older ones weighed by 0.8 each time one closes. Pure (unit-tested). Used for the clock drift
// between the device that plays and the microphone (a USB microphone with the built-in speakers: tens of ppm).
class RateFit {
 public:
  static constexpr uint64_t kGapUs = 300'000;
  static constexpr double kSegmentS = 120.0;
  void reset() { *this = RateFit(); }
  void brk() { close(); }                      // the stream restarted (a new device, a lost buffer)
  void add(uint64_t count, uint64_t us);       // the stream's cumulative count at that time
  double span_s() const;                       // seconds of data behind the estimate
  double rate() const;                         // samples per second (0 when unknown)

 private:
  void close();
  bool open_ = false;
  uint64_t t0_ = 0, n0_ = 0, last_us_ = 0, last_n_ = 0;
  double k_ = 0, st_ = 0, sn_ = 0, stt_ = 0, stn_ = 0, span_ = 0;   // the open segment (t in s from t0_, n from n0_)
  double p_sxx_ = 0, p_sxy_ = 0, p_span_ = 0;                        // closed segments, centred
};

// What this device plays, for the echo canceller. tap() from the audio thread(s), take() / idle() from the net thread.
// The reference is read at `ratio` reference samples per microphone sample (the two clocks' rates, RateFit, once 20 s
// of both are known; 1.0 before and when the estimate is implausible), through a 20-tap windowed-sinc fractional
// reader that is exact at ratio 1: the echo path the canceller learns then stays put however far the clocks drift.
class EchoRef {
 public:
  static constexpr int kRate = 48000;
  static constexpr uint64_t kStaleUs = 200'000;   // nothing tapped for this long: nothing plays, no reference
  explicit EchoRef(size_t frame = 960);   // the capture frame: mid = frame / 2 (10 ms), hi = frame (drop past 20 ms)
  // audio thread: the device buffer as it will play (stereo int16 interleaved, `frames` at `rate`). `source` names the
  // device (0 the game's callback, 1 the voice's own output): a new source or rate, or a gap, restarts the alignment.
  void tap(const int16_t* stereo, uint32_t frames, int rate, int source, uint64_t now_us);
  // net thread: the reference for one capture frame (n = the frame). False: no reference (zeros in out).
  bool take(int16_t* out, size_t n, uint64_t now_us);
  // net thread, while no capture frame is processed: keep the ring empty so the next start pairs with fresh samples
  void idle();
  // net thread: true once after the reference's source changed (the echo path is new: reset the canceller)
  bool source_changed() { return epoch_seen_changed_ ? (epoch_seen_changed_ = false, true) : false; }
  // capture thread: the microphone's cumulative sample count as it arrives (the drift estimate's other clock)
  void capture_stamp(uint64_t total, uint64_t now_us);
  double ratio() const { return ratio_.load(std::memory_order_relaxed); }   // reference samples per microphone sample
  static constexpr double kMinFitS = 20.0;     // both clocks known this long before the ratio moves off 1
  static constexpr double kMaxDrift = 1e-3;    // a larger estimate is not a clock drift: ignored

  // counters (any thread)
  std::atomic<uint64_t> taps{0}, tap_busy{0}, overflow{0}, restarts{0};
  std::atomic<uint64_t> n_drops{0}, n_backs{0}, n_starts{0}, n_stalls{0};   // RefAligner's, mirrored after each take
  size_t level() const { return ring_.size(); }

 private:
  // producer (audio thread; one at a time through busy_)
  std::atomic<bool> busy_{false};
  Resampler rs_;
  int src_ = -1, rate_ = 0;
  uint64_t last_us_ = 0;
  std::vector<float> mono_, res_;
  std::vector<int16_t> pcm_;
  uint64_t pushed_ = 0;
  // shared
  struct Stamp {
    uint64_t n = 0, us = 0;   // n == UINT64_MAX: a break
  };
  SpscRing<int16_t> ring_{1u << 15};
  SpscRing<Stamp> ref_stamps_{1u << 9}, cap_stamps_{1u << 9};
  std::atomic<uint32_t> epoch_{0};
  std::atomic<uint64_t> last_tap_us_{0};
  std::atomic<uint32_t> burst_{0};
  std::atomic<double> ratio_{1.0};
  // consumer (net thread)
  void reset_reader();
  void drain_stamps();
  bool pull(size_t upto);   // make lb_ hold samples up to index `upto` (from the ring; false: the ring ran short)
  float at(double pos) const;
  size_t frame_;
  RefAligner al_;
  uint32_t epoch_seen_ = 0;
  bool epoch_seen_changed_ = false;
  bool was_live_ = false;
  RateFit fit_ref_, fit_cap_;
  double r_ = 1.0;
  std::vector<float> lb_;       // stream samples taken from the ring: history (re-read by a `back`), then what is ahead
  size_t lb_len_ = 0;
  double pos_ = 0;              // the next output's position in lb_
  std::vector<float> tbl_;      // the fractional reader's kernel: (Resampler::kPhases + 1) rows of kTaps
  std::vector<int16_t> scratch_;
};

struct DspConfig {
  bool aec = true;          // echo cancellation (+ residual echo suppression)
  bool ns = true;           // noise suppression
  bool agc = true;          // automatic gain
  int mic_gain = 100;       // the player's microphone level, 0..kMaxGainPercent %
  bool operator==(const DspConfig& o) const { return aec == o.aec && ns == o.ns && agc == o.agc && mic_gain == o.mic_gain; }
  bool operator!=(const DspConfig& o) const { return !(*this == o); }
};

// The capture chain for 20 ms frames at 48 kHz (two SpeexDSP sub-frames of 10 ms). With aec, ns and agc off and the
// gain at 100 % a frame passes untouched.
class CaptureDsp {
 public:
  static constexpr int kSub = 480;          // SpeexDSP frame: 10 ms at 48 kHz
  static constexpr int kTailMs = 250;       // the echo path the canceller covers (Switch docked + TV: 50-150 ms, plan 4.4.4)
  static constexpr int kAgcLevel = 20000;   // AGC target (SpeexDSP's loudness units): speech near -20 dBFS RMS, peaks -6
  static constexpr int kAgcMaxGainDb = 30;  // a quiet headset-jack microphone (Switch console session 1) needs up to this
  static constexpr int kAgcIncrementDb = 12, kAgcDecrementDb = -40;   // per second (SpeexDSP's defaults)
  static constexpr int kNoiseSuppressDb = -20;
  explicit CaptureDsp(int tail_ms = kTailMs);
  ~CaptureDsp();
  CaptureDsp(const CaptureDsp&) = delete;
  CaptureDsp& operator=(const CaptureDsp&) = delete;
  void configure(const DspConfig& c);
  const DspConfig& config() const { return cfg_; }
  // the "Hep açık" speech gate (engine: kVadHoldUs hang-over on top)
  static constexpr double kGateDb = -45.0;            // the cleaned level without the AGC's boost (the v3-voice gate)
  static constexpr double kGateMinDb = -60.0;         // a quiet microphone: never below this ...
  static constexpr double kGateOverFloorDb = 15.0;    // ... but 15 dB over the input's own noise floor
  static constexpr double kFloorRiseDb = 0.05;        // the floor follows the quietest input, rising 2.5 dB/s
  static constexpr double kFloorMinDb = -90.0;        // (digital silence does not drag it down for minutes)
  static constexpr double kEchoReturnDb = 12.0;       // far end playing and the canceller took >= 12 dB off: echo
                                                      // (and while it plays, two speech-like frames in a row open it)
  struct Out {
    double in_db = -180;     // the microphone frame as it came
    double gate_db = -180;   // after echo cancellation and preprocessing, without the AGC's gain and the player's
    double level_db = -180;  // what is sent (after the AGC, the player's gain and the limiter)
    bool echo_dominated = false;   // the far end plays and the frame was mostly its echo
    bool speech = false;     // the gate: the player speaks (see kGate*)
  };
  // one frame in place (n a multiple of kSub, at most 1920); ref: the paired reference (n samples) or nullptr
  Out process(int16_t* frame, size_t n, const int16_t* ref);
  void reset_echo();   // a new echo path (the reference's source changed)
  // echo return loss enhancement (dB) over the recent frames whose reference carried sound; -1 when unknown
  double erle_db() const { return erle_db_; }
  int agc_gain_db() const;
  uint64_t frames = 0, aec_frames = 0, limited = 0;

 private:
  void free_states();
  int tail_;
  DspConfig cfg_;
  bool have_cfg_ = false;
  SpeexEchoState_* echo_ = nullptr;
  SpeexPreprocessState_* pre_ = nullptr;
  Limiter lim_;
  std::array<int16_t, 1920> tmp_{};
  std::array<float, 1920> f_{};
  double e_in_ = 0, e_out_ = 0;
  int e_n_ = 0;
  double erle_db_ = -1;
  double floor_db_ = 0;   // the input's noise floor (minimum tracker)
  bool speech_like_prev_ = false;
};

}  // namespace blt2::voice
