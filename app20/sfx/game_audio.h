// app20/sfx/game_audio.h -- [3.7 X-AKIS] what the game's audio callback (session/sdl_io.cpp, the Switch fork) tells the host, and
// the rule that takes late sound out of the queue again (docs/v37/X-AKIS.md). std only, header only.
//
// Why late sound. A session without a room (single player, Parti Modu, a 1x replay, watching, a returned player) is paced by the
// frame timer. After a stall the timer makes up to 8 frames up at once, and while a device is away for a moment (headphones, a quick
// app switch) the timer keeps the game running. Both leave more sound in the queue than belongs there: up to 0.13 s after a stall,
// as long as the gap after a device change. The timer's own trim takes that back by 2 ms per second only, so the sound would stay
// behind the picture for a minute and more. LateCut finds it (sound that was never needed for half a second) and skips it once.
// A session paced by the queue itself never collects any, so the rule does nothing there. Rooms: off (the host leaves cut_late off).
// The queue is host sound only: the emulation, the sets and every digest never see it.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace blt2::sfx {

class LateCut {
 public:
  static constexpr uint32_t kWindowFrames = 16364;   // half a second at 32,728 Hz
  static constexpr uint32_t kFade = 128;             // the crossfade over a cut, 3.9 ms

  // After every pull of the device: `left` frames remain in the queue, `asked` were asked for, `target` = the queue's normal depth.
  // Returns how many of the oldest frames to skip now (0 nearly always).
  uint32_t after_pull(uint32_t left, uint32_t asked, uint32_t target) {
    low_ = seen_ == 0 ? left : std::min(low_, left);
    seen_ += asked;
    if (seen_ < kWindowFrames) return 0;
    seen_ = 0;
    // In even play the lowest point of a window lies far under the target: by a device block (the usual 1024), with small blocks by one
    // game frame's sound (547). The limit is some 1000 frames (30 ms) above that point in both cases.
    return low_ > target + 512 - std::min(asked, 1024u) / 2 ? low_ - target / 2 : 0;
  }
  void reset() { seen_ = low_ = 0; }

 private:
  uint32_t seen_ = 0, low_ = 0;
};

// One per process (one session at a time). Relaxed atomics: numbers for a log line, and one switch.
struct GameAudio {
  std::atomic<bool> cut_late{false};       // the host, at a session's start: true for sessions without a room
  std::atomic<uint32_t> queued{0};         // frames in the queue now
  std::atomic<uint32_t> block{0};          // frames the device asks for at once
  std::atomic<uint64_t> cuts{0}, cut_frames{0};
};
inline GameAudio g_game_audio;

}  // namespace blt2::sfx
