// app20/voice/codec.cpp -- see codec.h.
#include "voice/codec.h"

#include <opus.h>

#include "voice/wire.h"

namespace blt2::voice {

std::unique_ptr<Encoder> Encoder::create(int bitrate, int complexity) {
  int err = 0;
  OpusEncoder* e = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
  if (e == nullptr || err != OPUS_OK) return nullptr;
  opus_encoder_ctl(e, OPUS_SET_BITRATE(bitrate));
  opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(complexity));
  opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
  opus_encoder_ctl(e, OPUS_SET_VBR(1));
  opus_encoder_ctl(e, OPUS_SET_DTX(0));
  std::unique_ptr<Encoder> p(new Encoder());
  p->st_ = e;
  return p;
}

Encoder::~Encoder() {
  if (st_) opus_encoder_destroy(static_cast<OpusEncoder*>(st_));
}

int Encoder::encode(const int16_t* pcm960, uint8_t* out, int cap) {
  return opus_encode(static_cast<OpusEncoder*>(st_), pcm960, kFrameSamples, out, cap);
}

void Encoder::reset() { opus_encoder_ctl(static_cast<OpusEncoder*>(st_), OPUS_RESET_STATE); }

std::unique_ptr<Decoder> Decoder::create() {
  int err = 0;
  OpusDecoder* d = opus_decoder_create(kRate, 1, &err);
  if (d == nullptr || err != OPUS_OK) return nullptr;
  std::unique_ptr<Decoder> p(new Decoder());
  p->st_ = d;
  return p;
}

Decoder::~Decoder() {
  if (st_) opus_decoder_destroy(static_cast<OpusDecoder*>(st_));
}

int Decoder::decode(const uint8_t* data, int len, float* out960) {
  return opus_decode_float(static_cast<OpusDecoder*>(st_), data, data ? len : 0, out960, kFrameSamples, 0);
}

void Decoder::reset() { opus_decoder_ctl(static_cast<OpusDecoder*>(st_), OPUS_RESET_STATE); }

const char* opus_version() { return opus_get_version_string(); }

}  // namespace blt2::voice
