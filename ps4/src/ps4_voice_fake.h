// ps4/src/ps4_voice_fake.h -- [3.5 PS4-11] a fake sceAudioIn / sceAudioOut for the host tests and the Mac desk twin (never in the eboot).
// It plugs into ps4voice::SceFns as plain function pointers, so the REAL adapters (ps4_voice_dev.cpp) and the real capture / output
// owners run against it. Paced in real time like the device (one blocking grain = its duration). The microphone side makes a tone
// (continuous phase, any rate) or zeros, and can be told to fail the way a console does: busy, no permission, a code per open,
// unplugged while open (reads fail), a read that never returns (until closed), a device that only does one rate or only stereo.
// The output side records what it was given (a bounded number of frames) and can refuse to open or fail mid-stream.
// One active instance at a time (the function pointers have no user argument).
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "ps4_voice_dev.h"

namespace blt2::ps4voice {

class FakeSce {
 public:
  FakeSce();
  ~FakeSce();
  FakeSce(const FakeSce&) = delete;
  FakeSce& operator=(const FakeSce&) = delete;

  SceFns fns();          // makes this the active instance
  static FakeSce* active();

  // ---- the microphone ----
  std::atomic<double> tone_hz{440.0};
  std::atomic<double> amplitude{0.5};            // 0..1 of full scale
  std::atomic<bool> silent{false};               // exact zeros (an empty jack)
  std::atomic<bool> unplugged{false};            // in_input fails (rc kUnplugRc)
  std::atomic<bool> hang{false};                 // in_input blocks (until close, hang cleared or unplugged)
  std::atomic<bool> refuse_all_opens{false};     // every in_open fails with kBusyRc
  std::atomic<uint32_t> only_freq{0};            // 0 = any; else other rates fail
  std::atomic<bool> refuse_mono{false};          // param mono fails (a stereo-only device)
  std::atomic<int> refuse_type{-1};              // that type fails with kBusyRc (0 = VoiceChat, 1 = General)
  std::atomic<int32_t> user{7};                  // what user_id() answers (-1 = unknown)
  std::atomic<int> in_init_calls{0}, in_opens{0}, in_open_fails{0}, in_closes{0}, in_inputs{0};
  // [PS4-SES-PORT] the console of 2 Dec 2026: a closed port is not given back to the process. > 0 = after this many successful
  // opens in the fake's life every further open is refused with the console's code (kInPortFullRc / kOutPortFullRc)
  std::atomic<int> in_port_limit{0};
  std::atomic<int> in_closes_failed{0};          // in_close called with a handle that is not the open one (a wrong handle)
  // the parameters of the last successful open
  std::atomic<int32_t> last_user{0};
  std::atomic<uint32_t> last_type{99}, last_len{0}, last_freq{0}, last_param{99};

  // ---- the output ----
  std::atomic<bool> out_refuse_open{false};
  std::atomic<bool> out_fail_output{false};      // out_output fails (rc kUnplugRc)
  std::atomic<int> out_opens{0}, out_closes{0}, out_outputs{0}, out_volume_calls{0};
  std::atomic<int> out_port_limit{0};            // [PS4-SES-PORT] as in_port_limit, for sceAudioOutOpen
  std::atomic<int> out_open_fails{0};
  std::vector<int16_t> out_recorded();           // everything output so far (stereo samples), bounded
  void out_clear();

  static constexpr int32_t kBusyRc = int32_t(0x80260005);
  static constexpr int32_t kUnplugRc = int32_t(0x80260009);
  static constexpr int32_t kBadRc = int32_t(0x80260002);
  static constexpr int32_t kInPortFullRc = int32_t(0x80260107);    // the console's answer to the 9th microphone open (2 Dec 2026)
  static constexpr int32_t kOutPortFullRc = int32_t(0x80260005);   // the console's answer to the 9th output open (2 Dec 2026)

  struct Impl;          // the device's internals (ps4_voice_fake.cpp)
  Impl& impl() { return *p_; }

 private:
  Impl* p_;
};

}  // namespace blt2::ps4voice
