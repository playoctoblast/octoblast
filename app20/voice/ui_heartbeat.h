// app20/voice/ui_heartbeat.h -- [v3-voice2] the heartbeat gate (the main session's invariant after review round 4;
// PLAN 8.1 ruling 75 "a clear mark while the microphone is open"; docs/V3_VOICE2.md 2.2 "The heartbeat"). Pure, header
// only, std only; the engine (voice/engine.h Engine::ui_frame_drawn) holds one and asks it before every voice frame.
//
// The invariant: voice frames are sent only while the UI has, within the last kWindowUs, finished drawing a frame that
// showed this device's microphone mark:
//   * "Hep açık" (the engine's always_on): a frame that showed the "Mikrofon açık" mark (ui::last_open_mic_mark(): the
//     one mark painted last on every screen, the Tab menu, a card, the replay, the narrow strips; a party device too);
//   * push-to-talk: a finished frame, any. The key is held by the player; its mark is the held key itself and, where
//     the screen has one, the own seat's talking microphone (which lights only once frames go out, so it cannot be the
//     condition). What the heartbeat proves there is that the loop that reads the key is running: a stale press (a loop
//     blocked by a session start, a system dialog, a keyboard applet) stops within the window (RV2-P7).
// The hosts report every frame right after its present. Anything that keeps the main loop from drawing (a system
// dialog, the Switch's keyboard applet or HOME, a session construct, a debugger, a hung frame) therefore stops the
// sending within kWindowUs without anyone having to know about it; capture and the echo canceller go on. When frames
// come again, sending starts again only after one of them was drawn (with the mark, for "Hep açık").
//
// No bypass: a heartbeat time ahead of the clock counts as the moment it was reported, so freshness can never be paid
// in advance; tests that drive an engine without a UI report frames themselves (an explicit pump), as a host does.
#pragma once

#include <atomic>
#include <cstdint>

namespace blt2::voice {

class UiHeartbeat {
 public:
  static constexpr uint64_t kWindowUs = 250'000;   // ~250 ms: 15 frames at 60 Hz, 5 at 20 Hz (a slow machine)

  // main thread: a frame finished drawing at t_us (the engine's steady clock, Engine::now_us); mark: it showed this
  // device's "Mikrofon açık" mark. now_us: the clock at the call (t_us beyond it counts as now_us).
  void drawn(bool mark, uint64_t t_us, uint64_t now_us) {
    const uint64_t t = t_us > now_us ? now_us : t_us;
    if (t == 0) return;
    frame_us_.store(t, std::memory_order_release);
    if (mark) mark_us_.store(t, std::memory_order_release);
  }

  // net thread: may a voice frame go out at now_us? always_on: a frame with the mark within the window; push-to-talk:
  // any frame within the window.
  bool open(bool always_on, uint64_t now_us) const { return fresh(always_on ? mark_us() : frame_us(), now_us); }

  uint64_t frame_us() const { return frame_us_.load(std::memory_order_acquire); }
  uint64_t mark_us() const { return mark_us_.load(std::memory_order_acquire); }

  // a heartbeat at hb is fresh at now_us (one reported after the reader took its clock is fresh too)
  static bool fresh(uint64_t hb, uint64_t now_us) { return hb != 0 && (hb >= now_us || now_us - hb <= kWindowUs); }

 private:
  std::atomic<uint64_t> frame_us_{0}, mark_us_{0};
};

}  // namespace blt2::voice
