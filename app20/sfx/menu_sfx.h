// app20/sfx/menu_sfx.h -- [B1] the app's menu sounds: a tiny lock-free mixer for three short clips (focus, confirm, back) in
// one of three candidate sets (menu_sfx_bank.h). std only, header only, no allocation after construction.
//
// Threads. The main thread calls trigger() (the UI raised an event); an audio callback calls mix() and ADDS the sounds to
// the stereo int16 buffer it is about to hand to the device. mix() never blocks, never allocates and takes no lock: the
// events travel in a single-producer / single-consumer ring of plain slots, the settings in atomics, and a second
// callback arriving while one is mixing (the game's device and the own device at a hand-over) simply returns false.
//
// Where it runs. While the game's audio device runs (a match, or any session) the game's SDL callback adds the sounds after
// the game's samples and the voice chat (session/sdl_io.cpp, session/switch/sdl_io_switch.cpp: one call, `Sink::Game`).
// Outside a session there is no game device: the host's own small device (menu_sfx_sdl.h) calls mix() with `Sink::Own`,
// which stays silent while the game's callback has mixed in the last 120 ms. The emulated SPU, the audio queue, its depth,
// pacing and statistics are computed before and never see the sounds, so the game, lockstep and the identity's guest
// part are untouched.
//
// Volume. The sounds follow the game sound setting: gain = volume_to_q15(volume) while "Ses" is on, silence while it is
// off (set_gain_q15 / set_muted; session/audio_gain.h has the curve). The setting "Menu sesleri" is the UI's and the
// host's gate: with it off nothing is raised and trigger() refuses.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

#include "sfx/menu_sfx_bank.h"

namespace blt2::sfx {

enum class MenuSfxKind : uint8_t { Focus = 0, Confirm = 1, Back = 2 };

enum class Sink : uint8_t { Game, Own };

class MenuSfx {
 public:
  static constexpr int kMaxVoices = 4;
  static constexpr uint32_t kQ15One = 32768;
  static constexpr uint32_t kStaleMs = 250;        // an event that waited longer than this for a callback is dropped
  static constexpr uint32_t kGameRecentMs = 120;   // Own stays silent this long after the game's callback mixed
  static constexpr uint32_t kMinGapFocusMs = 35;   // a held direction key moves the focus every ~50 ms: no machine gun
  static constexpr uint32_t kMinGapOtherMs = 60;

  MenuSfx() = default;
  MenuSfx(const MenuSfx&) = delete;
  MenuSfx& operator=(const MenuSfx&) = delete;

  // ---- main thread ----
  void set_enabled(bool on) { enabled_.store(on, std::memory_order_relaxed); }
  bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
  // 1..kSetCount (anything else = 1)
  void set_set(int one_based) { set_.store(one_based >= 1 && one_based <= kSetCount ? one_based - 1 : 0, std::memory_order_relaxed); }
  int set_index() const { return set_.load(std::memory_order_relaxed) + 1; }
  void set_gain_q15(uint32_t q15) { gain_q15_.store(q15 > kQ15One ? kQ15One : q15, std::memory_order_relaxed); }
  uint32_t gain_q15() const { return gain_q15_.load(std::memory_order_relaxed); }

  // true = queued for the next callback. false: disabled, silent (gain 0), too soon after the last one of that kind, or the
  // ring is full. `now_ms` is a monotonic millisecond clock (now_ms() below; tests pass their own).
  bool trigger(MenuSfxKind k, uint32_t now_ms) {
    if (!enabled_.load(std::memory_order_relaxed) || gain_q15_.load(std::memory_order_relaxed) == 0) return refuse(false);
    const uint32_t gap = k == MenuSfxKind::Focus ? kMinGapFocusMs : kMinGapOtherMs;
    uint32_t& last = last_ms_[size_t(k)];
    if (have_last_[size_t(k)] && uint32_t(now_ms - last) < gap) return refuse(false);
    const uint32_t head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) >= kRing) return refuse(true);
    Slot& s = ring_[head % kRing];
    s.kind = uint8_t(k);
    s.set = uint8_t(set_.load(std::memory_order_relaxed));
    s.ms = now_ms;
    head_.store(head + 1, std::memory_order_release);
    last = now_ms;
    have_last_[size_t(k)] = true;
    triggered_.fetch_add(1, std::memory_order_relaxed);
    return true;
  }

  // ---- audio thread ----
  // Adds the sounds to `stereo` (frames x 2 int16, interleaved) at device rate `rate`. True when anything was added.
  bool mix(int16_t* stereo, uint32_t frames, int rate, Sink sink, uint32_t now_ms_value) {
    if (stereo == nullptr || frames == 0 || rate <= 0) return false;
    if (sink == Sink::Own) {
      const uint32_t g = game_ms_.load(std::memory_order_relaxed);
      if (g != 0 && uint32_t(now_ms_value - g) < kGameRecentMs) return false;   // the game's device carries the sounds now
    } else {
      game_ms_.store(now_ms_value | 1u, std::memory_order_relaxed);   // |1: 0 means "never" (a 1 ms error is harmless)
    }
    if (busy_.test_and_set(std::memory_order_acquire)) return false;
    const bool did = mix_locked(stereo, frames, rate, now_ms_value);
    busy_.clear(std::memory_order_release);
    return did;
  }

  // ---- any thread ----
  bool active() const { return voices_live_.load(std::memory_order_relaxed) != 0 || head_.load(std::memory_order_relaxed) != tail_.load(std::memory_order_relaxed); }
  uint64_t triggered() const { return triggered_.load(std::memory_order_relaxed); }
  uint64_t refused() const { return refused_.load(std::memory_order_relaxed); }
  uint64_t full_drops() const { return full_.load(std::memory_order_relaxed); }
  uint64_t stale_drops() const { return stale_.load(std::memory_order_relaxed); }
  uint64_t started() const { return started_.load(std::memory_order_relaxed); }

  static uint32_t now_ms() {
    return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }

 private:
  static constexpr uint32_t kRing = 16;
  struct Slot {
    uint8_t kind = 0, set = 0;
    uint32_t ms = 0;
  };
  struct Voice {
    const BankClip* clip = nullptr;
    uint64_t pos = 0;    // source position in Q32 fixed point (frames << 32)
    uint64_t step = 0;   // source frames per device frame, Q32
  };

  bool refuse(bool full) {
    (full ? full_ : refused_).fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  void start_voice(const Slot& s, int rate) {
    int free_i = -1, oldest = 0;
    uint64_t oldest_pos = 0;
    for (int i = 0; i < kMaxVoices; ++i) {
      if (voices_[size_t(i)].clip == nullptr) {
        free_i = i;
        break;
      }
      if (voices_[size_t(i)].pos >= oldest_pos) oldest_pos = voices_[size_t(i)].pos, oldest = i;
    }
    const int i = free_i >= 0 ? free_i : oldest;   // all busy: the most advanced (nearly finished) voice makes way
    Voice& v = voices_[size_t(i)];
    v.clip = &kBank[s.set < kSetCount ? s.set : 0][s.kind < 3 ? s.kind : 0];
    v.pos = 0;
    v.step = (uint64_t(kBankRate) << 32) / uint64_t(rate);
    started_.fetch_add(1, std::memory_order_relaxed);
  }

  bool mix_locked(int16_t* out, uint32_t frames, int rate, uint32_t now_ms_value) {
    // new events (a stale one waited too long for a callback: the device was not running; skip it)
    uint32_t tail = tail_.load(std::memory_order_relaxed);
    const uint32_t head = head_.load(std::memory_order_acquire);
    while (tail != head) {
      const Slot s = ring_[tail % kRing];
      ++tail;
      if (uint32_t(now_ms_value - s.ms) > kStaleMs) {
        stale_.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      start_voice(s, rate);
    }
    tail_.store(tail, std::memory_order_release);
    const int32_t g = int32_t(gain_q15_.load(std::memory_order_relaxed));
    bool any = false;
    int live = 0;
    for (Voice& v : voices_) {
      if (v.clip == nullptr) continue;
      const uint32_t n = v.clip->frames;
      for (uint32_t f = 0; f < frames; ++f) {
        const uint32_t i0 = uint32_t(v.pos >> 32);
        if (i0 + 1 >= n) {
          v.clip = nullptr;
          break;
        }
        const int32_t frac = int32_t((v.pos >> 17) & 0x7fff);   // Q15
        const int32_t a = v.clip->data[i0], b = v.clip->data[i0 + 1];
        const int32_t smp = a + (((b - a) * frac) >> 15);
        const int32_t add = (smp * g) >> 15;
        int32_t l = out[size_t(f) * 2u] + add, r = out[size_t(f) * 2u + 1u] + add;
        out[size_t(f) * 2u] = int16_t(l > 32767 ? 32767 : (l < -32768 ? -32768 : l));
        out[size_t(f) * 2u + 1u] = int16_t(r > 32767 ? 32767 : (r < -32768 ? -32768 : r));
        v.pos += v.step;
        any = true;
      }
      if (v.clip != nullptr) ++live;
    }
    voices_live_.store(live, std::memory_order_relaxed);
    return any;
  }

  std::atomic<bool> enabled_{true};
  std::atomic<int> set_{0};
  std::atomic<uint32_t> gain_q15_{kQ15One};
  // main-thread-only state of trigger()
  std::array<uint32_t, 3> last_ms_{};
  std::array<bool, 3> have_last_{};
  // the ring (producer: trigger, consumer: mix)
  std::array<Slot, kRing> ring_{};
  std::atomic<uint32_t> head_{0}, tail_{0};
  // audio-thread-only state (guarded by busy_)
  std::array<Voice, kMaxVoices> voices_{};
  std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
  std::atomic<int> voices_live_{0};
  std::atomic<uint32_t> game_ms_{0};
  std::atomic<uint64_t> triggered_{0}, refused_{0}, full_{0}, stale_{0}, started_{0};
};

// The one instance of the app (the hosts and the session callbacks share it; tests build their own).
inline MenuSfx& g_menu_sfx() {
  static MenuSfx inst;
  return inst;
}

}  // namespace blt2::sfx
