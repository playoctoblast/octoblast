// app20/voice/playout.h -- [v3/voice-fix] the engine's own playout clock (AIR30-V1, PLAN 8.1 ruling 89: voice playout
// need not follow the game's frame or audio-callback timing; docs/V3_VOICEFIX.md). Pure logic: the engine's net thread
// and the playout simulation (tests/voice_tests/playout_sim.h) drive the same code.
//
//   jitter buffers --pop() once per tick of THIS clock (20 ms, steady clock)--> decode, mix --> ring --> device pulls
//
// Before, the device's pulls drove the playout: a frame was demanded ("urgent") whenever the ring fell below the pull
// size + 5 ms, and the game's callback in a match pulls 31 ms at once, so every frame was demanded ~36 ms before the
// device played it and half of them were concealed a few ms before they arrived (then dropped as late).
//
// Now the jitter buffers decide on a schedule of their own, and the ring is only the hand-over to the device:
//   - DeviceMeter: the net thread notes where each tick's frame starts in the ring and when it was queued; the audio
//     thread reports each pull (where it reads, what it takes, what is queued, when) and so measures every frame's
//     SLACK: from its tick to the pull that reads its first sample. mix_into makes no playout decision.
//   - PlayoutClock: a 20 ms tick schedule that starts when a jitter buffer is ready to play and stops when none gives
//     anything. At the start the ring gets the silence the device's worst pull needs (its pull + the margin, less what
//     the ticks add before that pull, from the predicted time of the next pull). Every 0.5 s the tick period is trimmed
//     (at most 0.5 %) so that the smallest slack of the frames read in the last 2 s stays at the margin: the device's
//     clock against the steady clock, a late net thread, and the phase of the ticks against the pulls (a tick just
//     before a pull would make a 1 ms late tick cost a whole frame). A whole tick too much slack: one tick holds
//     (plays nothing; the frame waits in its jitter buffer, whose shrink decides whether that delay is needed). A pull
//     that ran short while voice played (a device switch, a held-up thread): the ring is padded back at once and the
//     margin (5 ms) grows by 2.5 ms, up to 20 ms; it comes back down by 0.12 ms per second without a gap (a machine
//     whose net thread was held up once is likely to be again).
// The trim never changes what is heard: it moves delay between the ring and the jitter buffers.
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "voice/wire.h"

namespace blt2::voice {

// the ring samples (48 kHz) mix_into's linear resampler takes for `frames` output frames at `rate`, from `phase`
inline uint32_t pull_need(double phase, uint32_t frames, int rate) {
  if (frames == 0 || rate <= 0) return 0;
  const double step = double(kRate) / double(rate);
  const double n = std::floor(phase + double(frames - 1) * step);
  return n > 0 ? uint32_t(n) : 0;
}

// what the device side saw since the net thread last looked
struct PullStats {
  static constexpr int32_t kNoSlack = std::numeric_limits<int32_t>::max();
  uint32_t pulls = 0;             // device pulls since the last take()
  uint32_t shorts = 0;            // of those, pulls that found less than they took while voice was playing (a gap)
  uint32_t frames = 0;            // ticks' frames whose first sample those pulls read
  int32_t slack_min_us = kNoSlack;// the smallest slack of those frames (tick -> the pull that read its first sample)
  uint32_t need = 0;              // 48 kHz samples the latest pull took (0: never pulled)
  uint64_t last_us = 0;           // steady time of the latest pull (0: never)
  uint32_t period_us = 0;         // smoothed time between pulls (0: unknown)
  uint32_t early_us = 0;          // how much earlier than that a pull came lately (peak, decaying; a third of the
                                  // period while the rhythm is young: fewer than 48 pulls seen)
};

class DeviceMeter {
 public:
  static constexpr int kMarks = 128;   // ticks noted and not yet read (2.5 s)
  // net thread: a tick's frame starts at ring position `pos` (samples ever written before it), queued at `now_us`
  void queued(uint64_t pos, uint64_t now_us);
  // audio thread (one consumer of the ring at a time), at the start of each pull: it reads from ring position `pos`
  // (samples ever read or drained before it), takes `need`, finds `have` queued; `live` = the previous pull found
  // voice queued (have < need now is then a gap, not the end of a spurt)
  void on_pull(uint64_t now_us, uint64_t pos, uint32_t need, size_t have, bool live);
  // net thread: everything since the last take()
  PullStats take();
  uint64_t marks_dropped() const { return dropped_.load(std::memory_order_relaxed); }

 private:
  struct Mark {
    uint64_t pos = 0, us = 0;
  };
  std::array<Mark, kMarks> marks_{};
  std::atomic<uint32_t> m_head_{0}, m_tail_{0};   // net thread writes head, audio thread tail
  std::atomic<uint64_t> dropped_{0};
  std::atomic<uint32_t> pulls_{0}, shorts_{0}, frames_{0}, need_{0}, period_us_{0}, early_us_{0};
  std::atomic<uint64_t> last_us_{0};
  std::atomic<int32_t> slack_min_{PullStats::kNoSlack};
  // audio thread only
  uint64_t prev_us_ = 0;
  uint32_t prev_need_ = 0, rhythm_pulls_ = 0;
  double period_ = 0, early_ = 0;
  // net thread only
  uint32_t pulls_seen_ = 0, shorts_seen_ = 0, frames_seen_ = 0;
};

class PlayoutClock {
 public:
  static constexpr int64_t kMarginUs = 5000;       // the smallest slack the trim keeps (a late tick up to this is safe)
  static constexpr int64_t kMarginMaxUs = 20000;   // ... raised by kMarginStepUs after each gap, up to this
  static constexpr int64_t kMarginStepUs = 2500;
  static constexpr int64_t kMarginDecayUs = 60;    // ... and lowered by this per trim window (0.5 s) without a gap
  static constexpr int kHistory = 4;               // the trim judges the smallest slack of the last 4 windows (2 s)
  static constexpr uint32_t kDefaultNeed = 482;    // before any pull is seen: a 10 ms device (the desktop room's)
  static constexpr uint64_t kTickUs = uint64_t(kFrameMs) * 1000;
  static constexpr int kWindowTicks = 25;          // the trim looks at the slack every 0.5 s
  static constexpr double kMaxTrim = 0.005;        // the tick period moves by at most 0.5 % (100 us per tick)
  static constexpr int kResyncTicks = 5;           // a thread held up longer than this many ticks: no catch-up burst
  static constexpr uint64_t kEarlyUs = 1000;       // a tick may run this much before its time (the net thread's
                                                   // waits are whole ms: rather early than late)
  enum class Tick : uint8_t { Play, Hold };

  // every net-loop iteration, running or not: the device's news. Returns the silence (48 kHz samples) to queue before
  // anything else: a pull ran short while the clock ran (the lead is set again).
  uint32_t update(uint64_t now_us, size_t ring, const PullStats& d);
  // start the schedule (a jitter buffer is ready): the first tick is due now. Returns the silence to queue first.
  uint32_t start(uint64_t now_us, size_t ring);
  void stop();
  bool running() const { return running_; }
  bool due(uint64_t now_us) const { return running_ && now_us + kEarlyUs >= next_us_; }
  // how long the net thread may wait (whole ms, rounded down) before the next tick is due; -1: not running
  int wait_ms(uint64_t now_us) const {
    if (!running_) return -1;
    return now_us + kEarlyUs >= next_us_ ? 0 : int((next_us_ - now_us) / 1000);
  }
  uint64_t next_us() const { return next_us_; }
  // one due tick (advances the schedule): Play = pop every jitter buffer and queue the mix; Hold = queue nothing
  Tick tick(uint64_t now_us, size_t ring);
  // [3.6 J-SESLI] (VF-R1) the latest tick held because the ring was far above any need (the device stopped pulling): the
  // frame it did not play waits in the jitter buffers, which take that delay back at their next quiet frames
  bool stalled() const { return stalled_; }

  uint32_t need() const { return need_; }
  uint32_t lead() const { return need_ + margin_samples(); }   // what the worst pull should find
  double period_us() const { return period_; }
  int64_t margin_us() const { return margin_us_; }
  uint64_t starts = 0, ticks = 0, holds = 0, repads = 0, resyncs = 0, stalls = 0;
  int64_t last_repad_ms = -1;   // the latest repad, ms after the start of its schedule (-1: none yet)
  uint64_t late2 = 0, late5 = 0, late10 = 0;   // ticks that ran > 2 / 5 / 10 ms after their time (a held-up thread)

 private:
  uint32_t margin_samples() const { return uint32_t(margin_us_ * kRate / 1000000); }
  uint32_t pad_for(uint64_t now_us, size_t ring, uint64_t first_tick_us) const;
  void reset_window();

  bool running_ = false;
  bool stalled_ = false;   // [3.6 J-SESLI]
  uint64_t start_us_ = 0;
  double next_f_ = 0, period_ = double(kTickUs);
  uint64_t next_us_ = 0;
  // the device
  uint32_t need_ = kDefaultNeed;
  uint64_t pull_us_ = 0;
  double pull_period_us_ = 0, pull_early_us_ = 0;
  int64_t margin_us_ = kMarginUs;   // kMarginUs, more for a while after a gap (a late thread, an early pull)
  // the trim window, and the last kHistory windows' smallest slack with the schedule's shift when each was taken: what
  // the trim (and holds, pads) moved since then is taken off, so an early pull seen 1.5 s ago still counts, right
  int32_t win_min_ = PullStats::kNoSlack;
  uint32_t win_frames_ = 0;
  int win_ticks_ = 0;
  std::array<double, kHistory> hist_min_{}, hist_shift_{};
  int hist_n_ = 0;
  double shift_us_ = 0;   // how much later the frames have gone into the ring than at the start (-: earlier)
};

}  // namespace blt2::voice
