// app20/host/desktop/pcm_resample.h -- [3.7 P-KLIP] the game's audio (signed 16-bit stereo at the SPU's 32,728 Hz) to the AAC
// encoders' 48 kHz: Media Foundation's AAC encoder (Windows) and most MediaCodec AAC encoders (Android) take only 44.1 / 48 kHz.
// (AVFoundation converts by itself on macOS.) Linear interpolation, stateful across calls (no seam at a chunk border); for a
// 15 s clip of DS audio (its own output is already band-limited) it is inaudible next to the AAC step. Header only: the writers
// and app_tests (p_klip_resample) use it.
#pragma once

#include <cstdint>
#include <vector>

namespace blt2::host {

class PcmResampler {
 public:
  PcmResampler(int in_hz, int out_hz) : in_hz_(in_hz > 0 ? in_hz : 1), out_hz_(out_hz > 0 ? out_hz : 1) {}
  // appends the output pairs that `frames` new input pairs complete (interleaved stereo)
  void push(const int16_t* stereo, uint32_t frames, std::vector<int16_t>* out) {
    for (uint32_t i = 0; i < frames; ++i) {
      const int16_t l = stereo[2 * i], r = stereo[2 * i + 1];
      if (!have_prev_) {   // the first sample: nothing to interpolate from
        prev_l_ = l;
        prev_r_ = r;
        have_prev_ = true;
        continue;
      }
      // output sample k sits at input time k * in / out; emit every one in [n - 1, n) (prev = n - 1, cur = n)
      while (pos_num_ < uint64_t(out_hz_)) {
        const int64_t t = int64_t(pos_num_);   // fraction (t / out_hz) of the way from prev to cur
        out->push_back(int16_t(prev_l_ + (int64_t(l) - prev_l_) * t / out_hz_));
        out->push_back(int16_t(prev_r_ + (int64_t(r) - prev_r_) * t / out_hz_));
        pos_num_ += uint64_t(in_hz_);
        ++out_frames_;
      }
      pos_num_ -= uint64_t(out_hz_);
      prev_l_ = l;
      prev_r_ = r;
      ++in_frames_;
    }
  }
  uint64_t in_frames() const { return in_frames_; }     // input pairs consumed past the first
  uint64_t out_frames() const { return out_frames_; }   // output pairs made

 private:
  int in_hz_, out_hz_;
  bool have_prev_ = false;
  int32_t prev_l_ = 0, prev_r_ = 0;
  uint64_t pos_num_ = 0;   // the next output's position past `prev`, in units of 1 / out_hz input samples
  uint64_t in_frames_ = 0, out_frames_ = 0;
};

}  // namespace blt2::host
