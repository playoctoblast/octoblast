// app20/voice/stream_pick.h -- [v3.1 VOICE8] which talking streams the playout decodes when more people talk than this
// device may decode (EngineOptions::max_decode: 7 on the desktop = every other seat of a room of 8; the Switch's NRO
// tokens voice4 / voice7, docs/v31/w1_VOICE8.md). Pure logic (no codec, no clock), so tests drive it tick by tick.
//
// Once per 20 ms playout tick the engine pops every jitter buffer and hands over the streams that have audio this tick
// (a frame, a concealment or a slip) and, for the ones that brought a frame, the level its sender put in it (the frame's
// level byte, 0..255 ~ (dBFS + 60) / 60 of the microphone after the capture chain). pick() returns the streams to
// decode:
//   * at most `cap`; the others are popped all the same (their jitter buffers keep time) but not decoded or mixed;
//   * a decoded stream keeps its place while it has audio (no switching between the words of one spurt);
//   * a free place goes to the loudest waiting stream;
//   * a waiting stream that stays louder than the quietest decoded one by kSwapLevel (~7.5 dB) for kSwapTicks (500 ms)
//     takes its place, so a loud new talker is not locked out by quiet ones until they stop;
//   * "louder" is the talker's speaking level: a smoothed level of its voiced frames only (level >= kVoiced, ~-45 dBFS),
//     so the pauses between words neither drag a talker down nor let a quieter one in; a stream whose frames have been
//     silent for kSilentTicks (1 s: push-to-talk held, nobody speaking) counts as level 0 until it speaks again;
//   * a stream that was skipped and is decoded again starts from a reset decoder (need_reset: its Opus state is stale).
// With at most `cap` streams talking, every one is decoded every tick: the engine of 3.0.
// [3.6 J-SESLI] (VOICE8-5) cut(): the streams decoded last tick that still have audio but lost their place this tick (a
// swap, a lowered cap); the engine decodes them once more and fades them out instead of cutting them (no click).
#pragma once

#include <array>
#include <cstdint>

namespace blt2::voice {

class StreamPicker {
 public:
  static constexpr int kStreams = 8;
  static constexpr int kMaxCap = 7;          // a room of 8: nobody hears himself
  static constexpr int kSwapLevel = 32;      // level units (255 = 60 dB): ~7.5 dB louder than the quietest decoded one
  static constexpr int kSwapTicks = 25;      // ... for 500 ms (a decoded talker's pause between words keeps its place)
  static constexpr int kSmooth = 16;         // smoothed level = 15/16 old + 1/16 new frame level (~320 ms of speech)
  static constexpr int kVoiced = 64;         // a frame at or above this level (~-45 dBFS) is speech
  static constexpr int kSilentTicks = 50;    // 1 s of frames below kVoiced: the stream's level counts as 0

  explicit StreamPicker(int cap = kMaxCap) { set_cap(cap); }
  void set_cap(int cap) { cap_ = cap < 1 ? 1 : (cap > kMaxCap ? kMaxCap : cap); }
  int cap() const { return cap_; }

  // One tick. present: bit s = stream s has audio this tick; with_level: bit s = it brought a frame with level[s].
  // Returns the bits to decode (a subset of present, at most cap bits).
  uint8_t pick(uint8_t present, uint8_t with_level, const std::array<uint8_t, kStreams>& level) {
    for (int s = 0; s < kStreams; ++s) {
      const uint8_t b = uint8_t(1u << s);
      if (!(present & b)) {
        absent_[size_t(s)] = true;
        continue;
      }
      int& l = lvl_[size_t(s)];
      if (absent_[size_t(s)]) {   // a spurt that starts after a gap starts from its own first voiced level
        absent_[size_t(s)] = false;
        fresh_[size_t(s)] = true;
        l = 0;
        quiet_[size_t(s)] = 0;
      }
      if (with_level & b) {
        const int v = int(level[size_t(s)]);
        if (v >= kVoiced) {
          l = fresh_[size_t(s)] ? v * kSmooth : l - l / kSmooth + v;
          fresh_[size_t(s)] = false;
          quiet_[size_t(s)] = 0;
        } else if (quiet_[size_t(s)] < kSilentTicks) {
          ++quiet_[size_t(s)];
        }
      }
    }
    int np = popcount(present);
    if (np > most) most = np;
    uint8_t sel = uint8_t(sel_ & present);
    while (popcount(sel) > cap_) sel = uint8_t(sel & ~bit(quietest(sel)));   // the cap was lowered
    for (uint8_t wait = uint8_t(present & ~sel); popcount(sel) < cap_ && wait; wait = uint8_t(present & ~sel)) {
      sel = uint8_t(sel | bit(loudest(wait)));
    }
    const uint8_t wait = uint8_t(present & ~sel);
    if (wait && sel) {
      const int w = loudest(wait), q = quietest(sel);
      if (w != over_s_) {
        over_s_ = w;
        over_n_ = 0;
      }
      if (eff(w) >= eff(q) + kSwapLevel * kSmooth) {
        if (++over_n_ >= kSwapTicks) {
          sel = uint8_t((sel & ~bit(q)) | bit(w));
          ++swaps;
          over_s_ = -1;
          over_n_ = 0;
        }
      } else {
        over_n_ = 0;
      }
    } else {
      over_s_ = -1;
      over_n_ = 0;
    }
    cut_ = uint8_t(sel_ & present & ~sel);   // [3.6 J-SESLI]
    reset_ = uint8_t(sel & dirty_);
    dirty_ = uint8_t((dirty_ | (present & ~sel)) & ~sel);
    skipped += uint64_t(popcount(uint8_t(present & ~sel)));
    sel_ = sel;
    return sel;
  }
  // after pick(): stream s is decoded this tick after it had been skipped: reset its decoder first
  bool need_reset(int s) const { return s >= 0 && s < kStreams && (reset_ >> s) & 1u; }
  // [3.6 J-SESLI] after pick(): the streams that were decoded last tick, have audio now and were not picked (fade them out)
  uint8_t cut() const { return cut_; }
  int level(int s) const { return s >= 0 && s < kStreams ? eff(s) / kSmooth : 0; }   // the speaking level, 0..255

  uint64_t skipped = 0;   // stream-ticks that had audio but were not decoded
  uint64_t swaps = 0;     // places a louder waiting stream took
  int most = 0;           // the most streams with audio in one tick

 private:
  static uint8_t bit(int s) { return uint8_t(1u << s); }
  static int popcount(uint8_t v) {
    int n = 0;
    for (; v; v = uint8_t(v & (v - 1))) ++n;
    return n;
  }
  // the speaking level x kSmooth: 0 after kSilentTicks of silence
  int eff(int s) const { return quiet_[size_t(s)] >= kSilentTicks ? 0 : lvl_[size_t(s)]; }
  // the loudest / quietest stream of a non-empty set (ties: the lower slot is louder, so the choice is stable)
  int loudest(uint8_t set) const {
    int best = -1;
    for (int s = 0; s < kStreams; ++s) {
      if ((set >> s) & 1u && (best < 0 || eff(s) > eff(best))) best = s;
    }
    return best;
  }
  int quietest(uint8_t set) const {
    int best = -1;
    for (int s = 0; s < kStreams; ++s) {
      if ((set >> s) & 1u && (best < 0 || eff(s) <= eff(best))) best = s;
    }
    return best;
  }

  int cap_ = kMaxCap;
  std::array<int, kStreams> lvl_{};          // smoothed level of the voiced frames x kSmooth
  std::array<int, kStreams> quiet_{};        // frames below kVoiced in a row (capped at kSilentTicks)
  std::array<bool, kStreams> absent_{true, true, true, true, true, true, true, true};
  std::array<bool, kStreams> fresh_{};       // no voiced frame yet in this spurt: the first one sets the level
  uint8_t sel_ = 0, dirty_ = 0, reset_ = 0, cut_ = 0;
  int over_s_ = -1, over_n_ = 0;
};

}  // namespace blt2::voice
