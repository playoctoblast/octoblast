// app20/voice/mix_step.h -- [3.6 J-SESLI] one tick of the voice playout's mix (docs/v36/J-SESLI.md). Header-only, pure
// logic on top of voice/jitter.h and voice/stream_pick.h, with the decoder as a parameter: the engine (engine.cpp,
// net thread "playout") runs it with Opus, the tests (voice_tests unit, the playout gate) with a fake decoder, so the
// tests drive the engine's own tick, not a copy of it (VOICEFIX RV-4).
//
// Per 20 ms tick of the playout clock (voice/playout.h):
//   1. every active jitter buffer is popped once (each keeps its own time);
//   2. the picker (voice/stream_pick.h) chooses at most `cap` streams to decode;
//   3. a stream that gets a place after being skipped is rewound to the frames it kept while skipped (up to 500 ms, back
//      to its spurt's first frame when the spurt is that young) and starts from there: a new talker's first words are
//      not lost when the cap is full (VOICE8-4), nor the first 20-40 ms at a talker change (RV-VOICE8-B). The delay this
//      adds goes again at the talker's next quiet frames (JitterBuffer catch-up);
//   4. a stream that starts mid-spurt from a reset decoder fades in over the frame; a stream that loses its place fades
//      out over one more decoded frame (VOICE8-5: no click at a swap);
//   5. a frame skipped to shrink the delay is still decoded (the decoder's state), and the first 2.5 ms of the next
//      frame blend from it, so the skip leaves no step in the waveform (VF-4);
//   6. the decoded streams are mixed into `mix` (960 samples, gain applied; the caller zeroes it, limits and clips).
// unheard(): the streams that had audio at their latest tick and were not decoded: the engine does not mark them as
// speaking (VOICE8-3: the mark shows who is heard).
// With at most `cap` talkers and no shrink, the output is the engine of 3.5 sample for sample (the engine adds one change
// of its own: the first frame queued after a pad of silence ramps in over kXfade samples).
#pragma once

#include <array>
#include <cstdint>

#include "voice/jitter.h"
#include "voice/stream_pick.h"
#include "voice/wire.h"

namespace blt2::voice {

struct MixTickResult {
  bool any = false;      // something was mixed (nothing: every buffer is idle or still buffering; the clock stops)
  int mixed = 0;         // streams decoded and mixed (the fade-outs not counted)
  uint8_t present = 0;   // streams with audio this tick
  uint8_t decoded = 0;   // ... the picker's choice
  uint32_t played = 0, slips = 0, concealed = 0, dec_fail = 0;
  uint32_t resets = 0;     // decoders reset because a stream came back mid-spurt (each also fades in)
  uint32_t rewinds = 0;    // streams rewound to their kept frames
  uint32_t rewound = 0;    // ... ticks of audio brought back
  uint32_t fade_outs = 0;  // streams faded out (lost their place)
  std::array<uint8_t, 8> played_slot{};   // 1 = slot played a frame this tick
};

class MixStep {
 public:
  static constexpr int kXfade = 120;   // 2.5 ms at 48 kHz: the blend after a skipped frame, the ramp after a gap

  // get_dec(slot) -> a decoder pointer (nullptr: none) with reset() and int decode(const uint8_t*, int, float* out960)
  template <class GetDec>
  MixTickResult run(uint64_t now_us, std::array<JitterBuffer, 8>& jb, StreamPicker& picker, GetDec&& get_dec, float gain,
                    float* mix) {
    MixTickResult r;
    std::array<JitterBuffer::Pop, 8> pops{};
    std::array<uint8_t, StreamPicker::kStreams> lv{};
    uint8_t with_level = 0;
    for (int s = 0; s < 8; ++s) {
      const uint8_t b = uint8_t(1u << s);
      JitterBuffer& j = jb[size_t(s)];
      if (!j.active()) {
        unheard_ = uint8_t(unheard_ & ~b);
        continue;
      }
      pops[size_t(s)] = j.pop(now_us);
      if (pops[size_t(s)].out == JitterBuffer::Out::None) {   // still buffering a new spurt: not skipped (yet)
        unheard_ = uint8_t(unheard_ & ~b);
        continue;
      }
      r.present = uint8_t(r.present | b);
      if (pops[size_t(s)].out == JitterBuffer::Out::Frame) {
        with_level = uint8_t(with_level | b);
        lv[size_t(s)] = pops[size_t(s)].level;
      }
    }
    r.decoded = picker.pick(r.present, with_level, lv);
    const uint8_t cut = picker.cut();
    for (int s = 0; s < 8; ++s) {
      const uint8_t b = uint8_t(1u << s);
      if (!(r.present & b)) continue;
      JitterBuffer& j = jb[size_t(s)];
      const bool decode = (r.decoded & b) != 0, fade_out = (cut & b) != 0;
      if (!decode && !fade_out) {   // skipped by the cap: its frames wait in the pre-roll
        j.note_unheard();
        unheard_ = uint8_t(unheard_ | b);
        continue;
      }
      auto* dc = get_dec(s);
      if (!dc) continue;
      bool fade_in = false;
      if (decode && picker.need_reset(s)) {   // a place after it was skipped: from its kept frames, a reset decoder
        j.note_unheard();
        int added = 0;
        if (j.rewind(&added) > 0) pops[size_t(s)] = j.pop(now_us);   // the oldest kept frame (this tick's again at least)
        if (added > 0) {
          ++r.rewinds;
          r.rewound += uint32_t(added);
        }
        if (!pops[size_t(s)].reset_decoder) {   // mid-spurt (back to the spurt's start it resets by itself, from silence)
          dc->reset();
          ++r.resets;
          fade_in = true;
        }
      }
      const JitterBuffer::Pop& p = pops[size_t(s)];
      if (p.reset_decoder) dc->reset();
      const bool have_skip = p.skipped && dc->decode(p.skipped->data(), int(p.skipped->size()), skip_.data()) == kFrameSamples;
      const int n = p.out == JitterBuffer::Out::Frame ? dc->decode(p.opus->data(), int(p.opus->size()), pcm_.data())
                                                      : dc->decode(nullptr, 0, pcm_.data());
      // the pop's buffers are used: the pre-roll may take them now
      if (decode) j.note_heard();
      else j.note_unheard();
      if (n != kFrameSamples) {
        ++r.dec_fail;
        continue;
      }
      if (have_skip) {   // the skipped frame continues the last one heard: blend from it into this one
        for (int i = 0; i < kXfade; ++i) {
          const float w = (float(i) + 0.5f) / float(kXfade);
          pcm_[size_t(i)] = skip_[size_t(i)] * (1.0f - w) + pcm_[size_t(i)] * w;
        }
      }
      if (fade_in) {
        for (int i = 0; i < kFrameSamples; ++i) pcm_[size_t(i)] *= float(i + 1) / float(kFrameSamples);
      }
      if (decode) {
        if (p.out == JitterBuffer::Out::Frame) {
          ++r.played;
          r.played_slot[size_t(s)] = 1;
        } else if (p.slip) {
          ++r.slips;
        } else {
          ++r.concealed;
        }
        unheard_ = uint8_t(unheard_ & ~b);
        ++r.mixed;
      } else {   // lost its place: one more frame, fading out
        for (int i = 0; i < kFrameSamples; ++i) pcm_[size_t(i)] *= float(kFrameSamples - 1 - i) / float(kFrameSamples);
        unheard_ = uint8_t(unheard_ | b);
        ++r.fade_outs;
      }
      for (int i = 0; i < kFrameSamples; ++i) mix[i] += pcm_[size_t(i)] * gain;
      r.any = true;
    }
    return r;
  }

  // the streams that had audio at their latest tick and were not decoded (only meaningful for active buffers)
  uint8_t unheard() const { return unheard_; }
  void reset() { unheard_ = 0; }

 private:
  std::array<float, kFrameSamples> pcm_{}, skip_{};
  uint8_t unheard_ = 0;
};

}  // namespace blt2::voice
