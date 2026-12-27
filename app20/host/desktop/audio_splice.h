// app20/host/desktop/audio_splice.h -- [3.7 P-VIDEO1] the sound of a video made of several pieces of a match (host/desktop/
// video_export.cpp): no click at a cut, and the sound never drifts from the picture.
//   * every piece fades in over its first kFade pairs and out over its last kFade ones, so a cut joins silence to silence;
//   * at the end of a piece the sound written so far is exactly as long as the frames written so far (the last pairs are held back until
//     then: a few pairs too many are dropped, too few are filled with silence).
// Pure arithmetic over interleaved 16-bit stereo; the pairs inside a piece are untouched.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace blt2::host {

class AudioSplice {
 public:
  static constexpr uint32_t kFade = 262;    // 8 ms at 32 728 Hz
  static constexpr uint32_t kHold = 1310;   // 40 ms: what a piece's end can correct
  using Out = std::function<bool(const int16_t*, uint32_t)>;   // false = the writer failed
  AudioSplice(double audio_hz, double frame_hz, Out out) : per_frame_(audio_hz / frame_hz), out_(std::move(out)) {}

  bool push(const int16_t* stereo, uint32_t pairs) {
    const size_t at = held_.size();
    held_.insert(held_.end(), stereo, stereo + size_t(pairs) * 2);
    for (size_t i = at; i < held_.size() && in_ < kFade; i += 2, ++in_) scale(i, float(in_) / float(kFade));
    const size_t n = held_.size() / 2;
    return n <= kHold || emit(n - kHold);
  }
  // the piece ends; `frames` = all the video's frames so far, this piece's included
  bool cut(uint64_t frames) {
    const uint64_t want = uint64_t(double(frames) * per_frame_ + 0.5);
    const size_t pairs = want > written_ ? size_t(want - written_) : 0;
    const size_t have = std::min(held_.size() / 2, pairs);
    const size_t fade = std::min<size_t>(kFade, have);   // (a piece with far too much sound: what is left of it still ends in silence)
    for (size_t k = 0; k < fade; ++k) scale((have - 1 - k) * 2, float(k) / float(fade));
    held_.resize(pairs * 2, 0);
    const bool ok = emit(pairs);
    held_.clear();
    in_ = 0;
    return ok;
  }
  uint64_t written() const { return written_; }

 private:
  void scale(size_t i, float g) {
    held_[i] = int16_t(float(held_[i]) * g);
    held_[i + 1] = int16_t(float(held_[i + 1]) * g);
  }
  bool emit(size_t pairs) {
    if (pairs == 0) return true;
    const bool ok = out_(held_.data(), uint32_t(pairs));
    held_.erase(held_.begin(), held_.begin() + std::ptrdiff_t(pairs * 2));
    written_ += pairs;
    return ok;
  }
  double per_frame_;
  Out out_;
  std::vector<int16_t> held_;
  uint32_t in_ = 0;         // pairs of this piece already faded in
  uint64_t written_ = 0;
};

}  // namespace blt2::host
