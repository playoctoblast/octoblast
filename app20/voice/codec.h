// app20/voice/codec.h -- Opus at 48 kHz mono, 20 ms frames (V3-VOICE). The only voice file that includes opus.h
// (libopus 1.6.1, vendored: third_party/opus/PIN.txt).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace blt2::voice {

class Encoder {
 public:
  // bitrate in bit/s (voice default 24000), complexity 0..10
  static std::unique_ptr<Encoder> create(int bitrate, int complexity);
  ~Encoder();
  // 960 mono samples -> packet bytes (<= cap); < 0 on error
  int encode(const int16_t* pcm960, uint8_t* out, int cap);
  void reset();

 private:
  Encoder() = default;
  void* st_ = nullptr;
};

class Decoder {
 public:
  static std::unique_ptr<Decoder> create();
  ~Decoder();
  // packet -> 960 float samples; data == nullptr: packet loss concealment. Returns samples or < 0.
  int decode(const uint8_t* data, int len, float* out960);
  void reset();

 private:
  Decoder() = default;
  void* st_ = nullptr;
};

const char* opus_version();

}  // namespace blt2::voice
