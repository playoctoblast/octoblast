// app20/host/switch/voice_out_owner.h -- [v3-switch-voice] the room's voice output on the Switch (PLAN 8.1 ruling 71;
// docs/V3_SWITCH_VOICE.md; plan docs/V3_SWITCH_VOICE_PLAN.md 4.4.2, way A).
//
// Outside a match there is no game audio device; voice needs an output of its own there. Never a second SDL audio
// device on the Switch: devkitPro's SDL plays through one process-wide audren renderer (plan finding F4), so a second
// SDL device would share it with the game's. The room output therefore uses libnx's audout service (a separate service
// from audren) from one owner thread, the only caller of every audout function (audout is process-global state in
// libnx). It runs while a voice link exists and no session (match) runs; the match's voice goes through the game's own
// SDL callback (session/voice_mix_hook.h), and the host's mix keeps one consumer of the playout ring at a time.
//
// Buffers: kSlots x 20 ms of 48 kHz stereo int16 from the static pool (voice_host_switch.cpp), never freed. A slot is
// filled and re-appended only after audout released it, or after audoutStopAudioOut + audoutExit (the session lets go
// of every buffer).
//
// Portable (no libnx): AudoutApi is the libnx side (voice_host_switch.cpp); the host tests fake it.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace blt2::switch_host::voice_out {

constexpr int kSlots = 4;                    // 4 x 20 ms queued (~60-80 ms): margin for a thread on the shared core 2
constexpr uint32_t kFrames = 960;            // 20 ms at 48 kHz
constexpr size_t kSlotBytes = 0x1000;        // 4 KB, 0x1000-aligned: 960 stereo int16 frames are 3,840 B
constexpr uint64_t kWaitPlayUs = 20'000;     // the owner's wait for a released buffer (it serves wishes within one)
constexpr uint64_t kWaitIdleUs = 100'000;
constexpr uint64_t kRetryUs = 3'000'000;

class AudoutApi {
 public:
  virtual ~AudoutApi() = default;
  // audout calls (only the owner thread)
  virtual uint32_t init(uint32_t* rate, uint32_t* channels) = 0;   // audoutInitialize + its rate / channel count
  virtual uint32_t start() = 0;
  virtual uint32_t append(int slot, size_t data_bytes) = 0;
  virtual uint32_t wait_released(int* slots, int max, int* n, uint64_t timeout_us) = 0;
  virtual uint32_t stop() = 0;
  virtual void exit() = 0;   // audoutExit: the session lets go of every buffer
  virtual int16_t* slot_mem(int slot) = 0;
  // not audout calls: the idle wait (a wish or the timeout), the wake-up any thread may call, the clock
  virtual void wait_wish(uint64_t timeout_us) = 0;
  virtual void wake() = 0;
  virtual uint64_t now_us() const = 0;
};

struct OutState {
  bool open = false;
  uint32_t rate = 0, channels = 0;
  uint32_t last_rc = 0;
  std::string last_op;
  uint64_t opens = 0, closes = 0, buffers = 0, errors = 0, open_us = 0;   // open_us: init + start + first appends
};

class OutputOwner {
 public:
  // fill: writes `frames` stereo int16 frames at `rate` into the buffer (zeroed before; the host mixes voice into it);
  // called on the owner thread
  OutputOwner(AudoutApi& api, std::function<void(int16_t* stereo, uint32_t frames, int rate)> fill);

  void set_want_open(bool on);   // any thread
  void request_shutdown();
  OutState state() const;
  bool shut_down() const { return done_.load(); }

  void run();    // the owner thread
  bool step();
  std::array<bool, kSlots> slots_with_service() const { return with_service_; }

 private:
  bool do_open();
  void do_close(const char* why);
  void fill_and_append(int slot);

  AudoutApi& api_;
  std::function<void(int16_t*, uint32_t, int)> fill_;
  std::atomic<bool> want_open_{false};
  std::atomic<bool> want_shutdown_{false};
  std::atomic<bool> done_{false};
  bool open_ = false;
  uint32_t rate_ = 48000, ch_ = 2;
  std::array<bool, kSlots> with_service_{};
  bool have_failed_ = false;
  uint64_t fail_us_ = 0;
  mutable std::mutex mu_;
  OutState st_;
};

}  // namespace blt2::switch_host::voice_out
