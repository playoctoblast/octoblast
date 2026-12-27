// app20/host/switch/voice_pcm.h -- [v3-switch-voice] the Switch capture's PCM conversion (PLAN 8.1 ruling 71;
// docs/V3_SWITCH_VOICE.md). Moved from the voice spike (tools/voice_spike/spike_convert.*, branch exp/v3-switch-voice-spike,
// console session 1 ran it): device PCM -> the engine's 48 kHz mono int16 (voice/engine.h push_capture).
//
// The audin:u service gives whatever the device was opened with (the headset jack: 48 kHz, 2 channels, Int16 on the
// console, 3 Nov). CaptureConverter takes the mean of the channels (what SDL's downmix does for the desktop's mono
// capture), reads any int / float PCM format and resamples a device that is not 48 kHz linearly (integer phase, so the
// output does not depend on how the input is split into buffers).
// Portable (no libnx): the host tests run it (tests/test_voice_switch_core.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace blt2::switch_host::voice_pcm {

constexpr uint32_t kRate = 48000;     // = voice::kRate
constexpr size_t kFrame = 960;        // = voice::kFrameSamples (20 ms at 48 kHz)

enum class Fmt : uint8_t { Unknown, S8, S16, S24, S32, F32 };
Fmt fmt_from_pcm(uint32_t pcm_format);   // libnx PcmFormat numbering: Int8 1, Int16 2, Int24 3, Int32 4, Float 5
size_t fmt_bytes(Fmt f);                 // bytes per sample (0 = unknown)
const char* fmt_name(Fmt f);

// one sample at p in [-1, 1]
float sample_at(const uint8_t* p, Fmt f);
// [-1, 1] -> int16, rounded, clipped
int16_t to_s16(float v);

class CaptureConverter {
 public:
  // false for a format or a channel count it cannot read
  bool configure(uint32_t rate, uint32_t channels, Fmt fmt);
  // `frames` interleaved device frames at data -> 48 kHz mono int16 appended to out (at most cap). Returns the samples
  // written. Streaming: the resampler carries its phase over calls.
  size_t convert(const void* data, size_t frames, int16_t* out, size_t cap);
  // upper bound of convert()'s output for `frames` input frames
  size_t max_out(size_t frames) const;
  // RMS level (dBFS) of channels 0 and 1 of the last convert() input (channel 1 = channel 0 for mono)
  double channel_dbfs(int ch) const { return ch_db_[ch == 0 ? 0 : 1]; }
  // the last convert() input held only exact zeros (the console's empty headset jack delivers those)
  bool last_all_zero() const { return all_zero_; }
  uint32_t rate() const { return rate_; }
  uint32_t channels() const { return ch_; }
  Fmt fmt() const { return fmt_; }

 private:
  uint32_t rate_ = 0, ch_ = 0;
  Fmt fmt_ = Fmt::Unknown;
  size_t bps_ = 0;
  // next output position in 1/48000 input samples, relative to the current block (-48000 = the last sample before it);
  // integer, so the output does not depend on how the input is split into calls
  int64_t pos_ = 0;
  float prev_ = 0.0f;
  std::vector<float> mono_;
  double ch_db_[2] = {-180.0, -180.0};
  bool all_zero_ = true;
};

}  // namespace blt2::switch_host::voice_pcm
