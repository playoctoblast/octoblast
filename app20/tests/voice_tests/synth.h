// app20/tests/voice_tests/synth.h -- [v3-voice2] a repeatable speech-like talker for the voice tests (dsp_tests.cpp and
// the e2e "Hep açık" echo check in main.cpp). Synthetic only: no recording, no file.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace blt2::voice::testsynth {

constexpr double kSynthPi = 3.14159265358979323846;

// A repeatable speech-like talker: a glottal pulse train (f0 gliding around `f0`) through three formant resonators that
// move per syllable, syllables of 120-280 ms with short gaps and a pause every few syllables. Peak-normalised, then
// scaled so the active parts sit near `active_dbfs` RMS.
inline std::vector<float> talker(double seconds, double f0, uint32_t seed, double active_dbfs, int rate = 48000) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> u(0.0, 1.0);
  const size_t n = size_t(seconds * rate);
  std::vector<float> out(n, 0.0f);
  struct Res {
    double y1 = 0, y2 = 0;
    double run(double x, double f, double bw, int fs) {
      const double r = std::exp(-kSynthPi * bw / fs);
      const double a1 = 2 * r * std::cos(2 * kSynthPi * f / fs), a2 = -r * r;
      const double y = (1 - r) * x + a1 * y1 + a2 * y2;
      y2 = y1;
      y1 = y;
      return y;
    }
  } r1, r2, r3;
  size_t i = 0;
  double phase = 0;
  int syl = 0;
  while (i < n) {
    const bool pause = (syl % 5) == 4;
    const size_t len = size_t((pause ? 0.25 + 0.2 * u(rng) : 0.12 + 0.16 * u(rng)) * rate);
    const double F1 = 300 + 500 * u(rng), F2 = 900 + 1400 * u(rng), F3 = 2300 + 900 * u(rng);
    const double ff0 = f0 * (0.85 + 0.3 * u(rng));
    for (size_t k = 0; k < len && i < n; ++k, ++i) {
      double env = 0;
      if (!pause) {
        const double x = double(k) / double(len);
        env = std::sin(kSynthPi * x);
        env *= env;
      }
      phase += ff0 * (1.0 + 0.05 * std::sin(2 * kSynthPi * 3.0 * double(i) / rate)) / rate;
      double src = 0;
      if (phase >= 1.0) {
        phase -= 1.0;
        src = 1.0;
      }
      src += 0.02 * (u(rng) - 0.5);   // a little breath
      const double y = r1.run(src, F1, 90, rate) + 0.6 * r2.run(src, F2, 120, rate) + 0.3 * r3.run(src, F3, 180, rate);
      out[i] = float(y * env);
    }
    ++syl;
  }
  // scale: RMS over the samples whose envelope is active (> 1 % of the peak)
  float peak = 0;
  for (float v : out) peak = std::max(peak, std::fabs(v));
  double acc = 0;
  size_t cnt = 0;
  for (float v : out) {
    if (std::fabs(v) > 0.01f * peak) {
      acc += double(v) * v;
      ++cnt;
    }
  }
  const double rms = std::sqrt(acc / double(std::max<size_t>(cnt, 1)));
  const double g = std::pow(10.0, active_dbfs / 20.0) / std::max(rms, 1e-12);
  for (float& v : out) v = float(v * g);
  return out;
}

}  // namespace blt2::voice::testsynth
