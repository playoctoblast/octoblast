// app20/session/audio_gain.h -- the game volume (V21-SES, task E): a host-side gain on the samples the SDL audio
// callback hands to the device. std only, header only, no allocation and no locks (it runs on the audio thread).
// [3.5 SES-AYRI-1] also the music / effects split's data (end of the file); those two gains act in the core's mixer.
//
// The emulated SPU, the queue (depth, pacing) and the audio stats (audio_peak / RMS, underruns) are computed before
// this gain and never see it, so a volume change cannot touch the game, lockstep or pacing.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace blt2::session {

constexpr uint32_t kGainUnity = 32768;   // Q15 1.0

// Percent 0..100 (clamped) -> Q15 gain on a perceptual curve, (p/100)^2: 0 -> 0 (silent), 50 -> 8192 (about -12 dB),
// 100 -> 32768 exactly (unity: apply_gain_q15 leaves the samples bit for bit).
constexpr uint32_t volume_to_q15(int percent) {
  const uint32_t p = percent < 0 ? 0u : (percent > 100 ? 100u : uint32_t(percent));
  return (p * p * kGainUnity + 5000u) / 10000u;
}

// Scales `n` int16 samples in place by q15 / 32768, rounded to nearest. q15 >= 32768 is a bit-exact pass-through (no
// amplification), 0 writes silence.
inline void apply_gain_q15(int16_t* s, size_t n, uint32_t q15) {
  if (q15 >= kGainUnity || s == nullptr) return;
  if (q15 == 0) {
    for (size_t i = 0; i < n; ++i) s[i] = 0;
    return;
  }
  const int32_t g = int32_t(q15);
  for (size_t i = 0; i < n; ++i) {
    // |s * g| < 2^30: no overflow; the result stays within [-32768, 32767] because g < 32768
    s[i] = int16_t((int32_t(s[i]) * g + 16384) >> 15);
  }
}

// ── [3.5 SES-AYRI-1] the music / effects split (wp2/patches/0006, SPU::SetMixGains) ──
// The two sliders use the same curve (volume_to_q15). Their gains are applied in the core's mixer, BEFORE the SPU output
// this file's game volume scales: the heard level of the music is volume_to_q15(volume) x volume_to_q15(music) (and the
// same for the effects); "Ses" off is silence whatever the two say. Host state only: the session hands them to the SPU,
// which keeps them out of savestates and never lets an emulated path read them.
//
// The classification DATA (SES-AYRI-0 record SA-1): a sound is MUSIC when the sequence player that owns its channel has a
// priority in this list (the game's sound archive gives its BGM and jingles 64, its effects 96 / 98 / 99). It is data,
// not code: BLT2_MIX_MUSIC_PRIO="64,..." replaces it in a test run without a rebuild.
inline constexpr uint8_t kMixMusicPriorities[] = {64};

// "64, 70,80" -> {64, 70, 80}; tokens outside 0..255 and junk are skipped. nullptr / "" -> the default list.
inline std::vector<uint8_t> mix_music_priorities(const char* text) {
  std::vector<uint8_t> out;
  if (text == nullptr || *text == '\0') return std::vector<uint8_t>(std::begin(kMixMusicPriorities), std::end(kMixMusicPriorities));
  for (const char* c = text; *c;) {
    char* e = nullptr;
    const long v = std::strtol(c, &e, 10);
    if (e == c) {
      ++c;
      continue;
    }
    if (v >= 0 && v <= 255) out.push_back(uint8_t(v));
    c = e;
  }
  return out;
}

}  // namespace blt2::session
