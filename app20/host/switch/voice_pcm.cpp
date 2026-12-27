// app20/host/switch/voice_pcm.cpp -- see voice_pcm.h (moved from the voice spike's spike_convert.cpp).
#include "voice_pcm.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace blt2::switch_host::voice_pcm {

Fmt fmt_from_pcm(uint32_t pcm_format) {
  switch (pcm_format) {
    case 1: return Fmt::S8;
    case 2: return Fmt::S16;
    case 3: return Fmt::S24;
    case 4: return Fmt::S32;
    case 5: return Fmt::F32;
    default: return Fmt::Unknown;
  }
}

size_t fmt_bytes(Fmt f) {
  switch (f) {
    case Fmt::S8: return 1;
    case Fmt::S16: return 2;
    case Fmt::S24: return 3;
    case Fmt::S32: return 4;
    case Fmt::F32: return 4;
    case Fmt::Unknown: break;
  }
  return 0;
}

const char* fmt_name(Fmt f) {
  switch (f) {
    case Fmt::S8: return "Int8";
    case Fmt::S16: return "Int16";
    case Fmt::S24: return "Int24";
    case Fmt::S32: return "Int32";
    case Fmt::F32: return "Float";
    case Fmt::Unknown: break;
  }
  return "?";
}

float sample_at(const uint8_t* p, Fmt f) {
  switch (f) {
    case Fmt::S8: return float(int8_t(p[0])) / 128.0f;
    case Fmt::S16: {
      int16_t v;
      std::memcpy(&v, p, 2);
      return float(v) / 32768.0f;
    }
    case Fmt::S24: {
      // little endian, sign-extended from bit 23
      int32_t v = int32_t(uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16));
      if (v & 0x800000) v -= 0x1000000;
      return float(v) / 8388608.0f;
    }
    case Fmt::S32: {
      int32_t v;
      std::memcpy(&v, p, 4);
      return float(double(v) / 2147483648.0);
    }
    case Fmt::F32: {
      float v;
      std::memcpy(&v, p, 4);
      if (!(v == v)) return 0.0f;   // NaN
      return v;
    }
    case Fmt::Unknown: break;
  }
  return 0.0f;
}

int16_t to_s16(float v) {
  const float x = v * 32767.0f;
  if (x >= 32767.0f) return 32767;
  if (x <= -32768.0f) return -32768;
  return int16_t(std::lrintf(x));
}

bool CaptureConverter::configure(uint32_t rate, uint32_t channels, Fmt fmt) {
  if (rate < 8000 || rate > 192000 || channels < 1 || channels > 8 || fmt_bytes(fmt) == 0) return false;
  rate_ = rate;
  ch_ = channels;
  fmt_ = fmt;
  bps_ = fmt_bytes(fmt);
  pos_ = 0;
  prev_ = 0.0f;
  mono_.assign(4096, 0.0f);
  ch_db_[0] = ch_db_[1] = -180.0;
  return true;
}

size_t CaptureConverter::max_out(size_t frames) const {
  if (rate_ == 0) return 0;
  return size_t((uint64_t(frames) * kRate + rate_ - 1) / rate_) + 2;
}

size_t CaptureConverter::convert(const void* data, size_t frames, int16_t* out, size_t cap) {
  if (rate_ == 0 || frames == 0) return 0;
  const uint8_t* p = static_cast<const uint8_t*>(data);
  const size_t frame_bytes = bps_ * ch_;
  double acc[2] = {0.0, 0.0};
  bool nonzero = false;
  size_t written = 0;
  size_t done = 0;
  while (done < frames) {
    const size_t n = std::min(frames - done, mono_.size());
    // channel mean (and the per-channel energy for the meter)
    for (size_t i = 0; i < n; ++i) {
      const uint8_t* f = p + (done + i) * frame_bytes;
      float sum = 0.0f;
      for (uint32_t c = 0; c < ch_; ++c) {
        const float v = sample_at(f + c * bps_, fmt_);
        if (v != 0.0f) nonzero = true;
        sum += v;
        if (c < 2) acc[c] += double(v) * double(v);
      }
      mono_[i] = sum / float(ch_);
    }
    if (rate_ == kRate) {
      for (size_t i = 0; i < n && written < cap; ++i) out[written++] = to_s16(mono_[i]);
    } else {
      // linear interpolation between x[i0] and x[i0 + 1]; x[-1] = prev_ (the last sample of the block before)
      const int64_t one = int64_t(kRate);
      while (pos_ < (int64_t(n) - 1) * one && written < cap) {
        const int64_t i0 = pos_ >= 0 ? pos_ / one : -1;
        const float a = i0 < 0 ? prev_ : mono_[size_t(i0)];
        const float b = mono_[size_t(i0 + 1)];
        const float t = float(double(pos_ - i0 * one) / double(one));
        out[written++] = to_s16(a + (b - a) * t);
        pos_ += int64_t(rate_);
      }
      pos_ -= int64_t(n) * one;
      prev_ = mono_[n - 1];
    }
    done += n;
  }
  for (int c = 0; c < 2; ++c) {
    const uint32_t src = (c == 1 && ch_ < 2) ? 0 : uint32_t(c);
    const double e = src == uint32_t(c) ? acc[c] : acc[0];
    const double rms = std::sqrt(e / double(frames));
    ch_db_[c] = rms > 1e-9 ? 20.0 * std::log10(rms) : -180.0;
  }
  all_zero_ = !nonzero;
  return written;
}

}  // namespace blt2::switch_host::voice_pcm
