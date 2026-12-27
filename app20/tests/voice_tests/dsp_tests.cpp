// app20/tests/voice_tests/dsp_tests.cpp -- [v3-voice2] `voice_tests dsp`: the capture chain of voice chat
// (voice/dsp.*; docs/V3_VOICE2.md "Tests"). Synthetic signals only (no microphone, no device, no network):
//
//   resampler   32728 -> 48000 Hz: frequency, level, images; output independent of the chunking
//   limiter     never above the ceiling, transparent below it
//   gains       the percent curve; 100 % with everything off passes a frame untouched; 200 % = +12 dB; no wrap
//   aligner     simulated device timing (the game's 31.3 ms callback, the room's 10 ms device, 20 ms capture with
//               jitter, clock drift): no dry ring after the start, few moves
//   aec         a synthetic room (50 ms delay + a 125 ms decaying tail, echo 6 dB below the far end): ERLE >= 20 dB with
//               the reference aligned by hand; the whole path (game callback taps at 32728 Hz through EchoRef, a
//               different resampler as the "device", capture in 10 ms chunks) >= 15 dB; near-end speech alone and in
//               double talk keeps its level and shape
//   agc         a quiet talker (-40 dBFS) is raised to the target; noise alone is not raised (no runaway); a loud
//               talker is not clipped
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include <vector>

#include "voice/dsp.h"
#include "synth.h"

namespace blt2::voice {
int dsp_tests();
}

namespace {

using namespace blt2::voice;

int g_fail = 0;
#define DCHECK(c)                                                                  \
  do {                                                                             \
    if (!(c)) {                                                                    \
      ++g_fail;                                                                    \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c);  \
    }                                                                              \
  } while (0)

constexpr double kPi = 3.14159265358979323846;
constexpr int kFs = 48000;

using testsynth::talker;

std::vector<int16_t> to_i16(const std::vector<float>& x) {
  std::vector<int16_t> o(x.size());
  for (size_t i = 0; i < x.size(); ++i) o[i] = int16_t(std::lround(std::clamp(x[i], -1.0f, 32767.0f / 32768.0f) * 32768.0f));
  return o;
}

double energy(const std::vector<int16_t>& x, size_t a, size_t b) {
  double e = 0;
  for (size_t i = a; i < std::min(b, x.size()); ++i) e += double(x[i]) * x[i];
  return e;
}

double db(double ratio) { return ratio > 0 ? 10.0 * std::log10(ratio) : -999.0; }

// The synthetic room: `delay` samples, then a decaying noise tail (RT60 rt60_s) of `len` samples; the echo energy
// `echo_db` relative to the far end.
std::vector<float> room_ir(size_t delay, size_t len, double rt60_s, double echo_db, uint32_t seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0.0, 1.0);
  std::vector<float> h(delay + len, 0.0f);
  const double tau = rt60_s * kFs / std::log(1000.0);
  double e = 0;
  for (size_t n = 0; n < len; ++n) {
    const double v = (n == 0 ? 3.0 : g(rng)) * std::exp(-double(n) / tau);
    h[delay + n] = float(v);
    e += v * v;
  }
  const double s = std::pow(10.0, echo_db / 20.0) / std::sqrt(e);
  for (float& v : h) v = float(v * s);
  return h;
}

std::vector<float> convolve(const std::vector<float>& x, const std::vector<float>& h) {
  std::vector<float> y(x.size(), 0.0f);
  size_t first = 0;
  while (first < h.size() && h[first] == 0.0f) ++first;
  for (size_t n = 0; n < x.size(); ++n) {
    const float xv = x[n];
    if (xv == 0.0f) continue;
    const size_t m = std::min(h.size(), x.size() - n);
    for (size_t k = first; k < m; ++k) y[n + k] += xv * h[k];
  }
  return y;
}

// "the device's" converter: a different interpolator than the engine's (32-tap Hann-windowed sinc, computed per
// sample), so the test does not hand the canceller its own resampler's output as the played signal
std::vector<float> device_resample(const std::vector<float>& x, int in_rate, int out_rate) {
  const double step = double(in_rate) / out_rate;
  const double rho = 0.92 * std::min(1.0, double(out_rate) / in_rate);
  const int H = 16;
  std::vector<float> y(size_t(double(x.size()) / step));
  for (size_t m = 0; m < y.size(); ++m) {
    const double t = double(m) * step;
    const long i = long(std::floor(t));
    double acc = 0, ws = 0;
    for (long k = i - H + 1; k <= i + H; ++k) {
      const double u = t - double(k);
      const double a = rho * u;
      const double s = std::fabs(a) < 1e-9 ? 1.0 : std::sin(kPi * a) / (kPi * a);
      const double w = 0.5 + 0.5 * std::cos(kPi * u / H);
      const double c = rho * s * w;
      ws += c;
      if (k >= 0 && k < long(x.size())) acc += double(x[size_t(k)]) * c;
    }
    y[m] = float(acc / ws);
  }
  return y;
}

// ───────────────────────────────────────────── resampler ─────────────────────────────────────────────

void test_resampler() {
  const int in_rate = 32728;
  std::vector<float> x(in_rate * 2);
  for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.5 * std::sin(2 * kPi * 1000.0 * double(i) / in_rate));
  Resampler a;
  a.reset(in_rate, kFs);
  std::vector<float> y(x.size() * 2);
  const size_t n = a.process(x.data(), x.size(), y.data(), y.size());
  DCHECK(n > size_t(kFs * 2 * 0.99) && n < size_t(kFs * 2 * 1.01));
  // fit a 1 kHz sine over the middle second: amplitude, and everything else (images, noise) far below it
  double sc = 0, cc = 0;
  const size_t a0 = size_t(kFs / 2), a1 = a0 + kFs;
  for (size_t i = a0; i < a1; ++i) {
    sc += y[i] * std::sin(2 * kPi * 1000.0 * double(i) / kFs);
    cc += y[i] * std::cos(2 * kPi * 1000.0 * double(i) / kFs);
  }
  sc *= 2.0 / kFs;
  cc *= 2.0 / kFs;
  const double amp = std::sqrt(sc * sc + cc * cc);
  double resid = 0, sig = 0;
  for (size_t i = a0; i < a1; ++i) {
    const double fit = sc * std::sin(2 * kPi * 1000.0 * double(i) / kFs) + cc * std::cos(2 * kPi * 1000.0 * double(i) / kFs);
    resid += (y[i] - fit) * (y[i] - fit);
    sig += fit * fit;
  }
  std::fprintf(stderr, "  resampler 32728->48000: 1 kHz amplitude %.4f (0.5), residual %.1f dB\n", amp, db(resid / sig));
  DCHECK(std::fabs(amp - 0.5) < 0.005);
  DCHECK(db(resid / sig) < -60.0);
  // the chunking does not change the output
  Resampler b;
  b.reset(in_rate, kFs);
  std::vector<float> z;
  std::mt19937 rng(7);
  std::vector<float> tmp(20000);
  for (size_t off = 0; off < x.size();) {
    const size_t k = std::min<size_t>(x.size() - off, 1 + rng() % 3000);
    const size_t m = b.process(x.data() + off, k, tmp.data(), tmp.size());
    z.insert(z.end(), tmp.begin(), tmp.begin() + long(m));
    off += k;
  }
  DCHECK(z.size() == n);
  bool same = z.size() == n;
  for (size_t i = 0; same && i < n; ++i) same = z[i] == y[i];
  DCHECK(same);
  // equal rates: untouched
  Resampler c;
  c.reset(kFs, kFs);
  std::vector<float> w(1000);
  DCHECK(c.process(x.data(), 1000, w.data(), w.size()) == 1000 && std::memcmp(w.data(), x.data(), 1000 * sizeof(float)) == 0);
}

// ───────────────────────────────────────────── limiter and gains ─────────────────────────────────────────────

void test_gains() {
  DCHECK(percent_gain(100) == 1.0f);
  DCHECK(percent_gain(200) == 4.0f);
  DCHECK(percent_gain(50) == 0.25f);
  DCHECK(percent_gain(0) == 0.0f);
  DCHECK(percent_gain(500) == 4.0f && percent_gain(-3) == 0.0f);
  Limiter lim(0.97f);
  std::mt19937 rng(3);
  std::normal_distribution<float> g(0.0f, 1.5f);
  std::vector<float> x(48000);
  for (float& v : x) v = g(rng);
  lim.process(x.data(), x.size());
  float peak = 0;
  bool finite = true;
  for (float v : x) {
    peak = std::max(peak, std::fabs(v));
    finite = finite && std::isfinite(v);
  }
  DCHECK(peak <= 0.97f + 1e-6f && finite);
  Limiter quiet(0.97f);
  std::vector<float> q(4800);
  for (size_t i = 0; i < q.size(); ++i) q[i] = float(0.3 * std::sin(2 * kPi * 440.0 * double(i) / kFs));
  std::vector<float> q0 = q;
  quiet.process(q.data(), q.size());
  DCHECK(quiet.engaged() == 0 && q == q0);

  // the chain with everything off at 100 %: untouched
  CaptureDsp off;
  DspConfig c;
  c.aec = c.ns = c.agc = false;
  c.mic_gain = 100;
  off.configure(c);
  std::vector<float> sp = talker(1.0, 140, 11, -20.0);
  std::vector<int16_t> s16 = to_i16(sp), s0 = s16;
  for (size_t f = 0; f + 960 <= s16.size(); f += 960) off.process(s16.data() + f, 960, nullptr);
  DCHECK(s16 == s0);
  // 200 % on a quiet tone: +12 dB; on a loud one: limited, never wrapped
  CaptureDsp up;
  c.mic_gain = 200;
  up.configure(c);
  std::vector<int16_t> t(960 * 50), t0;
  for (size_t i = 0; i < t.size(); ++i) t[i] = int16_t(std::lround(1036.0 * std::sin(2 * kPi * 440.0 * double(i) / kFs)));   // -30 dBFS peak
  t0 = t;
  for (size_t f = 0; f < t.size(); f += 960) up.process(t.data() + f, 960, nullptr);
  const double gain_db = db(energy(t, 9600, t.size()) / energy(t0, 9600, t0.size()));
  std::fprintf(stderr, "  gains: 200 %% on -30 dBFS -> %+.2f dB\n", gain_db);
  DCHECK(std::fabs(gain_db - 12.04) < 0.2);
  for (size_t i = 0; i < t.size(); ++i) t[i] = int16_t(std::lround(23000.0 * std::sin(2 * kPi * 440.0 * double(i) / kFs)));   // -3 dBFS
  t0 = t;
  for (size_t f = 0; f < t.size(); f += 960) up.process(t.data() + f, 960, nullptr);
  int16_t mx = 0;
  bool sign_ok = true;
  for (size_t i = 0; i < t.size(); ++i) {
    mx = std::max<int16_t>(mx, int16_t(std::abs(int(t[i]))));
    if ((t0[i] > 1000 && t[i] < 0) || (t0[i] < -1000 && t[i] > 0)) sign_ok = false;
  }
  DCHECK(mx <= int16_t(0.97f * 32768.0f) + 1);
  DCHECK(sign_ok);
  DCHECK(up.limited > 0);
  // 0 %: silence
  CaptureDsp mute;
  c.mic_gain = 0;
  mute.configure(c);
  std::vector<int16_t> m = s0;
  mute.process(m.data(), 960, nullptr);
  DCHECK(energy(m, 0, 960) == 0);
}

// ───────────────────────────────────────────── aligner ─────────────────────────────────────────────

struct AlignRun {
  uint64_t starts, drops, backs, stalls;
  long min_slack_after_1s;
  double mean_slack;
};

// Producer: `burst` samples every burst_ms (the device callback); consumer: 960 every 20 ms (+ jitter), its clock
// faster by `ppm`. Pure RefAligner on the ring level.
AlignRun run_aligner(double seconds, size_t burst, double burst_ms, double ppm, double jitter_ms, uint32_t seed) {
  RefAligner al(960, 480, 960);
  std::mt19937 rng(seed);
  std::uniform_real_distribution<double> j(0.0, jitter_ms);
  long level = 0;
  double next_p = 3.7, base_c = 20.0, next_c = 20.0;
  long min_slack = 1 << 30;
  double slack_sum = 0;
  long slack_n = 0;
  while (next_c < seconds * 1000.0) {
    if (next_p <= next_c) {
      level += long(burst);
      next_p += burst_ms;
    } else {
      const RefPlan p = al.plan(size_t(std::max(level, 0L)), burst, 4096);
      level -= long(p.drop + p.take);
      if (next_c > 1000.0 && p.live) {
        min_slack = std::min(min_slack, level);
        slack_sum += double(level);
        ++slack_n;
      }
      base_c += 20.0 * (1.0 - ppm * 1e-6);   // the frame cadence (the capture clock)
      next_c = base_c + j(rng);              // the net thread runs up to jitter_ms late, the next frame on time again
    }
  }
  return {al.starts, al.drops, al.backs, al.stalls, min_slack, slack_n ? slack_sum / double(slack_n) : 0};
}

void test_aligner() {
  // the game's callback: 1024 frames at 32728 Hz = 1501.8 samples at 48 kHz every 31.29 ms
  const AlignRun g = run_aligner(120, 1502, 1024.0 * 1000.0 / 32728.0, 0, 2.0, 1);
  std::fprintf(stderr, "  aligner game cb 120 s: starts %llu drops %llu backs %llu stalls %llu, slack min %ld mean %.0f\n",
               (unsigned long long)g.starts, (unsigned long long)g.drops, (unsigned long long)g.backs, (unsigned long long)g.stalls,
               g.min_slack_after_1s, g.mean_slack);
  DCHECK(g.starts == 1 && g.stalls == 0 && g.backs == 0);
  DCHECK(g.drops <= 2);
  DCHECK(g.min_slack_after_1s >= 0 && g.min_slack_after_1s <= 1440);
  // the room's own device: 480 every 10 ms
  const AlignRun r = run_aligner(120, 480, 10.0, 0, 2.0, 2);
  std::fprintf(stderr, "  aligner room dev 120 s: starts %llu drops %llu backs %llu stalls %llu, slack min %ld mean %.0f\n",
               (unsigned long long)r.starts, (unsigned long long)r.drops, (unsigned long long)r.backs, (unsigned long long)r.stalls,
               r.min_slack_after_1s, r.mean_slack);
  DCHECK(r.starts == 1 && r.stalls == 0 && r.backs == 0 && r.drops <= 2);
  DCHECK(r.min_slack_after_1s >= 0);
  // clock drift 200 ppm (a USB microphone against the built-in speakers), both directions: the pairing moves rarely
  for (double ppm : {200.0, -200.0}) {
    const AlignRun d = run_aligner(300, 1502, 1024.0 * 1000.0 / 32728.0, ppm, 2.0, 3);
    std::fprintf(stderr, "  aligner drift %+.0f ppm 300 s: drops %llu backs %llu stalls %llu, slack min %ld\n", ppm,
                 (unsigned long long)d.drops, (unsigned long long)d.backs, (unsigned long long)d.stalls, d.min_slack_after_1s);
    DCHECK(d.stalls == 0);
    DCHECK(d.drops + d.backs <= 12);   // 200 ppm x 300 s = 60 ms of drift, moved in steps of ~10 ms
  }
  // a producer that stops: the aligner gives up (stall) instead of re-reading old samples
  RefAligner al(960, 480, 960);
  (void)al.plan(4000, 1502, 0);
  for (int i = 0; i < 3; ++i) (void)al.plan(3000, 1502, 4096);
  RefPlan p1 = al.plan(100, 1502, 4096);
  DCHECK(p1.live && p1.back > 0);
  RefPlan p2 = al.plan(0, 1502, 4096);
  DCHECK(!p2.live && al.stalls == 1);
}

// ───────────────────────────────────────────── echo cancellation ─────────────────────────────────────────────

// far-end only, reference handed aligned by hand (the canceller's own quality)
void test_aec_direct() {
  const double secs = 14.0;
  std::vector<float> far = talker(secs, 120, 21, -18.0);
  const std::vector<float> h = room_ir(2400, 6000, 0.15, -6.0, 5);
  std::vector<float> echo = convolve(far, h);
  std::mt19937 rng(9);
  std::normal_distribution<float> nz(0.0f, 0.0003f);   // -70 dBFS microphone noise
  for (float& v : echo) v += nz(rng);
  std::vector<int16_t> mic = to_i16(echo), ref = to_i16(far), out = mic;
  CaptureDsp dsp;
  DspConfig c;
  c.aec = true;
  c.ns = false;
  c.agc = false;
  dsp.configure(c);
  for (size_t f = 0; f + 960 <= out.size(); f += 960) dsp.process(out.data() + f, 960, ref.data() + f);
  const size_t a = size_t(7 * kFs), b = size_t(secs * kFs);
  const double erle = db(energy(mic, a, b) / std::max(energy(out, a, b), 1.0));
  std::fprintf(stderr, "  aec direct (50 ms + 125 ms tail, echo -6 dB): ERLE %.1f dB (engine's own estimate %.1f dB)\n", erle,
               dsp.erle_db());
  DCHECK(erle >= 20.0);
}

// near-end speech: alone (no far end) and in double talk after convergence; the level and the shape stay
void test_aec_near_end() {
  const double secs = 16.0;
  std::vector<float> far = talker(secs, 120, 31, -18.0);
  std::vector<float> near = talker(secs, 210, 32, -22.0);
  for (size_t i = 0; i < size_t(8 * kFs); ++i) near[i] = 0;   // the near end talks only in the second half
  const std::vector<float> h = room_ir(2400, 6000, 0.15, -6.0, 6);
  const std::vector<float> echo = convolve(far, h);
  std::vector<float> mixf(far.size());
  for (size_t i = 0; i < mixf.size(); ++i) mixf[i] = echo[i] + near[i];
  std::vector<int16_t> mic = to_i16(mixf), ref = to_i16(far), out = mic, n16 = to_i16(near);
  CaptureDsp dsp;
  DspConfig c;
  c.aec = true;
  c.ns = true;
  c.agc = false;
  dsp.configure(c);
  for (size_t f = 0; f + 960 <= out.size(); f += 960) dsp.process(out.data() + f, 960, ref.data() + f);
  // double talk (8..16 s): the output's near-end part. Correlate with the near end (small lags: the chain's delay)
  const size_t a = size_t(9 * kFs), b = size_t(15.5 * kFs);
  double best = -1;
  int best_lag = 0;
  for (int lag = 0; lag <= 1200; lag += 1) {
    double xy = 0, xx = 0, yy = 0;
    for (size_t i = a; i < b; i += 4) {
      const double x = n16[i], y = out[i + size_t(lag)];
      xy += x * y;
      xx += x * x;
      yy += y * y;
    }
    const double r = xy / std::sqrt(xx * yy + 1e-9);
    if (r > best) {
      best = r;
      best_lag = lag;
    }
  }
  const double lvl = db(energy(out, a + size_t(best_lag), b + size_t(best_lag)) / energy(n16, a, b));
  std::fprintf(stderr, "  aec double talk: near-end correlation %.3f at lag %d, level %+.1f dB\n", best, best_lag, lvl);
  DCHECK(best >= 0.80);
  DCHECK(lvl > -6.0 && lvl < 2.0);

  // near end alone, the whole chain on (canceller with a silent reference, noise suppression, AGC off)
  std::vector<float> solo = talker(8.0, 190, 41, -22.0);
  std::vector<int16_t> s16 = to_i16(solo), so = s16;
  std::vector<int16_t> zero(960, 0);
  CaptureDsp d2;
  d2.configure(c);
  for (size_t f = 0; f + 960 <= so.size(); f += 960) d2.process(so.data() + f, 960, zero.data());
  best = -1;
  best_lag = 0;
  const size_t a2 = size_t(2 * kFs), b2 = size_t(7.5 * kFs);
  for (int lag = 0; lag <= 1200; ++lag) {
    double xy = 0, xx = 0, yy = 0;
    for (size_t i = a2; i < b2; i += 4) {
      const double x = s16[i], y = so[i + size_t(lag)];
      xy += x * y;
      xx += x * x;
      yy += y * y;
    }
    const double r = xy / std::sqrt(xx * yy + 1e-9);
    if (r > best) {
      best = r;
      best_lag = lag;
    }
  }
  const double lvl2 = db(energy(so, a2 + size_t(best_lag), b2 + size_t(best_lag)) / energy(s16, a2, b2));
  std::fprintf(stderr, "  near end alone (aec + ns): correlation %.3f at lag %d, level %+.1f dB\n", best, best_lag, lvl2);
  DCHECK(best >= 0.95);
  DCHECK(std::fabs(lvl2) < 1.5);
}

// The whole path: the game's callback taps 1024 frames at 32728 Hz (stereo) into EchoRef; "the device" plays them at
// 48 kHz through its own converter `out_ms` later; the microphone hears the room; capture arrives in 10 ms chunks
// `in_ms` after the sound; the net thread processes 20 ms frames (+ up to 2 ms late), pairing them through EchoRef.
double run_aec_path(bool game, double secs, double out_ms, double in_ms, double ppm, uint32_t seed, EchoRef* stats_out = nullptr,
                    double* ratio_out = nullptr) {
  const int src_rate = game ? 32728 : kFs;
  const size_t burst_in = game ? 1024 : 480;
  const double burst_ms = 1000.0 * double(burst_in) / src_rate;
  std::vector<float> far_src = talker(secs + 1.0, 125, seed, -18.0, src_rate);
  const std::vector<float> played = game ? device_resample(far_src, src_rate, kFs) : far_src;
  const std::vector<float> h = room_ir(1200, 6000, 0.15, -6.0, seed + 1);
  // the microphone's timeline (48 kHz, its own clock ppm faster): sample q was recorded at q / (48000 (1 + ppm))
  const double cap_rate = kFs * (1.0 + ppm * 1e-6);
  const size_t first_play = size_t(std::lround(out_ms * kFs / 1000.0));   // the first played sample starts then
  std::vector<float> at_mic(size_t(secs * kFs), 0.0f);
  {
    std::vector<float> echo = convolve(played, h);
    for (size_t q = 0; q < at_mic.size(); ++q) {
      const double tt = double(q) / cap_rate;                         // seconds
      const double pi = tt * kFs - double(first_play);                 // index into the played (echo) signal
      if (pi < 0 || pi + 1 >= double(echo.size())) continue;
      const size_t k = size_t(pi);
      const double fr = pi - double(k);
      at_mic[q] = float(echo[k] * (1 - fr) + echo[k + 1] * fr);
    }
  }
  std::mt19937 rng(seed + 2);
  std::normal_distribution<float> nz(0.0f, 0.0003f);
  for (float& v : at_mic) v += nz(rng);
  const std::vector<int16_t> mic = to_i16(at_mic);
  std::vector<int16_t> src16 = to_i16(far_src);
  std::vector<int16_t> out(mic.size(), 0);

  EchoRef ref;
  CaptureDsp dsp;
  DspConfig c;
  c.aec = true;
  c.ns = false;
  c.agc = false;
  dsp.configure(c);
  std::uniform_real_distribution<double> late(0.0, 2.0);
  std::vector<int16_t> stereo(burst_in * 2), r(960);
  size_t tapped = 0, delivered = 0, processed = 0;
  double next_tap = 0.0, next_cap = (480.0 / cap_rate) * 1000.0 + in_ms;
  std::deque<double> pending;   // capture frames ready at these times (ms)
  const double end_ms = secs * 1000.0;
  while (true) {
    const double t_proc = pending.empty() ? 1e18 : pending.front();
    const double t = std::min({next_tap, next_cap, t_proc});
    if (t >= end_ms) break;
    const uint64_t now_us = uint64_t(t * 1000.0) + 1'000'000;
    if (t == next_tap) {
      for (size_t i = 0; i < burst_in; ++i) {
        const int16_t v = tapped + i < src16.size() ? src16[tapped + i] : 0;
        stereo[2 * i] = stereo[2 * i + 1] = v;
      }
      ref.tap(stereo.data(), uint32_t(burst_in), src_rate, game ? 0 : 1, now_us);
      tapped += burst_in;
      next_tap += burst_ms;
    } else if (t == next_cap) {
      delivered += 480;
      ref.capture_stamp(delivered, now_us);
      if (delivered % 960 == 0) pending.push_back(t + late(rng));
      next_cap += (480.0 / cap_rate) * 1000.0;
    } else {
      pending.pop_front();
      if (processed + 960 <= mic.size()) {
        std::memcpy(out.data() + processed, mic.data() + processed, 960 * sizeof(int16_t));
        const bool live = ref.take(r.data(), 960, now_us);
        if (ref.source_changed()) dsp.reset_echo();
        dsp.process(out.data() + processed, 960, live ? r.data() : nullptr);
        processed += 960;
      }
    }
  }
  const size_t a = size_t((secs - 6.0) * kFs), b = processed;
  const double erle = db(energy(mic, a, b) / std::max(energy(out, a, b), 1.0));
  if (stats_out) {
    stats_out->n_drops.store(ref.n_drops.load());
    stats_out->n_backs.store(ref.n_backs.load());
    stats_out->n_starts.store(ref.n_starts.load());
    stats_out->n_stalls.store(ref.n_stalls.load());
  }
  if (ratio_out) *ratio_out = ref.ratio();
  return erle;
}

void test_aec_path() {
  EchoRef st;
  const double g = run_aec_path(true, 16.0, 45.0, 15.0, 0.0, 51, &st);
  std::fprintf(stderr, "  aec path, match (game cb 32728 Hz, out 45 ms, in 15 ms): ERLE %.1f dB; starts %llu drops %llu backs %llu stalls %llu\n",
               g, (unsigned long long)st.n_starts.load(), (unsigned long long)st.n_drops.load(), (unsigned long long)st.n_backs.load(),
               (unsigned long long)st.n_stalls.load());
  DCHECK(g >= 15.0);
  DCHECK(st.n_starts.load() == 1 && st.n_stalls.load() == 0 && st.n_backs.load() == 0);
  EchoRef st2;
  const double r = run_aec_path(false, 16.0, 20.0, 15.0, 0.0, 61, &st2);
  std::fprintf(stderr, "  aec path, room (own device 48 kHz, out 20 ms, in 15 ms): ERLE %.1f dB; starts %llu drops %llu backs %llu\n", r,
               (unsigned long long)st2.n_starts.load(), (unsigned long long)st2.n_drops.load(), (unsigned long long)st2.n_backs.load());
  DCHECK(r >= 15.0);
  // a docked Switch through a TV: 150 ms of output latency, still inside the 250 ms tail
  EchoRef st3;
  const double tv = run_aec_path(true, 16.0, 150.0, 15.0, 0.0, 71, &st3);
  std::fprintf(stderr, "  aec path, TV latency (out 150 ms): ERLE %.1f dB\n", tv);
  DCHECK(tv >= 12.0);
  // a microphone whose clock is off the speakers' (a USB microphone with the built-in speakers): EchoRef measures both
  // clocks (RateFit) and reads the reference at their ratio after 20 s, so the echo path stops sliding; measured over
  // the last 6 s of 50 s (before the fix: 14.9 / 11.5 / 9.8 dB at 20 / 50 / 100 ppm after 24 s)
  for (double ppm : {20.0, 100.0, -100.0}) {
    EchoRef st4;
    double ratio = 0;
    const double d = run_aec_path(true, 50.0, 45.0, 15.0, ppm, 81, &st4, &ratio);
    // the microphone's clock is ppm faster: it takes more samples per second, so the reference runs at 1 / (1 + ppm)
    const double want_ppm = (1.0 / (1.0 + ppm * 1e-6) - 1.0) * 1e6;
    std::fprintf(stderr, "  aec path, drift %+.0f ppm: ERLE %.1f dB; reader ratio %+.1f ppm (true %+.1f); drops %llu backs %llu stalls %llu\n",
                 ppm, d, (ratio - 1.0) * 1e6, want_ppm, (unsigned long long)st4.n_drops.load(), (unsigned long long)st4.n_backs.load(),
                 (unsigned long long)st4.n_stalls.load());
    DCHECK(d >= 18.0);
    DCHECK(std::fabs((ratio - 1.0) * 1e6 - want_ppm) < 5.0);
    DCHECK(st4.n_stalls.load() == 0);
  }
}

// RV-E1: EchoRef when the net thread fell behind. The room's own device taps 20 ms buffers at 48 kHz (no resampling,
// so every reference sample is a played sample, exactly); the samples are a hash of their stream index, so each frame
// EchoRef hands out can be located in what was played.
//   * The first take after an aligner reset (a capture start, a stall, a source change) with 300-680 ms of buffers
//     already in the ring (32768 samples = 682 ms): the start drops all but frame + mid + burst, which moves the reader
//     past what it holds. Before the fix pull() compacted with keep_from > lb_len_: a memmove of ~SIZE_MAX bytes
//     (ASan negative-size-param, SIGBUS in the release build) from 400 ms on.
//   * A window drop mid-stream (the producer 120 ms further ahead for a whole window) at every phase of the reader's
//     compaction cycle (11 frames): the same arithmetic, it failed where the drop and a compaction met.
// After the fix the skipped samples are dropped in the ring: each frame is a whole run of played samples, in order,
// the start pairs exactly `drop` samples into the backlog, and the alignment never stalls or re-reads.
namespace backlog {
int16_t played(size_t n) {   // the sample the device played at stream index n
  uint32_t x = uint32_t(n) * 2654435761u;
  x ^= x >> 15;
  x *= 2246822519u;
  x ^= x >> 13;
  return int16_t(int(x % 40001u) - 20000);
}
int16_t as_ref(size_t n) {   // what EchoRef keeps of it (stereo L = R -> mono -> 16 bit, as tap() does it)
  const float v = played(n);
  return int16_t(std::lround(std::clamp((v + v) * (0.5f / 32768.0f), -1.0f, 1.0f) * 32767.0f));
}
// the stream index the frame starts at (searched from `from` up to `to`), or SIZE_MAX when it is not one run
size_t locate(const std::vector<int16_t>& f, size_t from, size_t to) {
  for (size_t s = from; s + f.size() <= to; ++s) {
    size_t i = 0;
    while (i < f.size() && std::abs(int(f[i]) - int(as_ref(s + i))) <= 1) ++i;
    if (i == f.size()) return s;
  }
  return SIZE_MAX;
}
struct Feed {
  EchoRef r{960};
  std::vector<int16_t> st = std::vector<int16_t>(1920);
  size_t n = 0;               // samples tapped so far (the stream index of the next one)
  uint64_t t = 1'000'000;
  void tap() {
    for (size_t i = 0; i < 960; ++i) st[2 * i] = st[2 * i + 1] = played(n + i);
    r.tap(st.data(), 960, kFs, 1, t);
    n += 960;
  }
  size_t fresh() {   // the source is new to the reader: the ring is emptied, the aligner stays unstarted
    std::vector<int16_t> o(960);
    tap();
    t += 20'000;
    (void)r.take(o.data(), o.size(), t);
    return n;
  }
};
}  // namespace backlog

void test_echo_ref_backlog() {
  using namespace backlog;
  std::vector<int16_t> out(960);
  for (int k : {15, 20, 25, 30, 34}) {   // 300 .. 680 ms of 20 ms buffers before the first take
    Feed f;
    const size_t base = f.fresh();   // the backlog starts here
    for (int i = 0; i < k; ++i) {
      f.tap();
      f.t += 20'000;
    }
    const size_t level = f.r.level();
    bool live = f.r.take(out.data(), out.size(), f.t);
    // the start keeps frame + mid + burst (960 + 480 + 960) and takes the first frame of that
    const size_t want = base + (level - 2400);
    const size_t at0 = locate(out, base, f.n);
    std::fprintf(stderr, "  echo ref, %d ms backlog: level %zu, live %d, first frame at +%lld (want +%lld)\n", k * 20, level,
                 live ? 1 : 0, at0 == SIZE_MAX ? -1LL : (long long)(at0 - base), (long long)(want - base));
    DCHECK(level == size_t(k) * 960);
    DCHECK(live && at0 == want);
    // the next frames follow on (20 frames: the first window's drop comes at 25)
    size_t prev = at0;
    bool follow = at0 != SIZE_MAX;
    for (int i = 0; i < 20 && follow; ++i) {
      f.tap();
      f.t += 20'000;
      live = f.r.take(out.data(), out.size(), f.t) && live;
      const size_t at = locate(out, prev, f.n);
      follow = at == prev + 960;
      prev = at;
    }
    DCHECK(live && follow);
    DCHECK(f.r.n_starts.load() == 1 && f.r.n_stalls.load() == 0 && f.r.restarts.load() == 1);
  }
  // a window drop of 120 ms mid-stream: the start's backlog (3..13 buffers) sets where the reader's compaction cycle
  // stands when the drop comes (frame 125: the window of frames 76-125 sees the extra throughout)
  int big_drops = 0;
  for (int k = 3; k <= 13; ++k) {
    Feed f;
    size_t prev = f.fresh();
    for (int i = 0; i < k; ++i) {
      f.tap();
      f.t += 20'000;
    }
    bool live = true, order = true;
    for (int i = 0; i < 160 && order; ++i) {
      if (i == 30) {
        for (int b = 0; b < 6; ++b) f.tap();   // the producer is 120 ms further ahead (a device burst)
      }
      f.tap();
      f.t += 20'000;
      live = f.r.take(out.data(), out.size(), f.t) && live;
      const size_t at = locate(out, prev, f.n);
      order = at != SIZE_MAX;
      if (order && i > 0 && at - prev > 960 + 4096) ++big_drops;   // a drop past the reader's history
      prev = at;
    }
    DCHECK(live && order);
    DCHECK(f.r.n_starts.load() == 1 && f.r.n_stalls.load() == 0 && f.r.n_backs.load() == 0);
  }
  std::fprintf(stderr, "  echo ref, a 120 ms window drop at 11 phases: %d dropped past the reader's history\n", big_drops);
  DCHECK(big_drops == 11);
}

// the clock fit: a stream at 48000 * (1 + 80 ppm) Hz stamped every 31.3 ms with 1 ms of jitter, with a 2 s gap and a
// break in the middle (the segments' own intercepts must not bias it)
void test_rate_fit() {
  RateFit f;
  std::mt19937 rng(17);
  std::uniform_real_distribution<double> j(-1000.0, 1000.0);
  const double rate = 48000.0 * (1.0 + 80e-6);
  uint64_t base_us = 5'000'000;
  double t = 0;
  uint64_t count = 0;
  for (int seg = 0; seg < 3; ++seg) {
    for (int k = 0; k < 900; ++k) {   // 28 s per segment
      t += 0.0313;
      count = uint64_t(rate * t) + uint64_t(seg) * 77777;   // the third segment jumps (a break before it)
      f.add(count, base_us + uint64_t(t * 1e6 + j(rng)));
    }
    t += 2.0;   // a gap (the device stopped)
    if (seg == 1) f.brk();
  }
  const double est = f.rate();
  std::fprintf(stderr, "  rate fit: %.3f Hz (true %.3f, error %.2f ppm) over %.0f s\n", est, rate, (est / rate - 1.0) * 1e6, f.span_s());
  DCHECK(std::fabs(est / rate - 1.0) < 3e-6);
  DCHECK(f.span_s() > 60.0);
}

// ───────────────────────────────────────────── AGC ─────────────────────────────────────────────

// RMS (dBFS) of `y` over the samples where `x` is active (above 5 % of its own active level): speech without its pauses
double active_dbfs(const std::vector<int16_t>& x, const std::vector<int16_t>& y, size_t a, size_t b, double x_active_dbfs) {
  const double thr = std::pow(10.0, x_active_dbfs / 20.0) * 32768.0 * 0.05;
  double e = 0;
  size_t n = 0;
  for (size_t i = a; i < b; ++i) {
    if (std::abs(int(x[i])) > thr) {
      e += double(y[i]) * y[i];
      ++n;
    }
  }
  return n ? 10.0 * std::log10(e / double(n)) - 20.0 * std::log10(32768.0) : -180.0;
}

void test_agc() {
  DspConfig c;
  c.aec = false;
  c.ns = true;
  c.agc = true;
  // a quiet talker (a headset-jack microphone, console session 1): raised to the target, about -20 dBFS while speaking
  for (double in_db : {-40.0, -25.0}) {
    std::vector<float> q = talker(20.0, 150, 91, in_db);
    std::vector<int16_t> in = to_i16(q), out = in;
    CaptureDsp d;
    d.configure(c);
    for (size_t f = 0; f + 960 <= out.size(); f += 960) d.process(out.data() + f, 960, nullptr);
    const size_t a = size_t(14 * kFs), b = size_t(20 * kFs);
    const double o = active_dbfs(in, out, a, b, in_db);
    int16_t mx = 0;
    for (size_t i = a; i < b; ++i) mx = std::max<int16_t>(mx, int16_t(std::abs(int(out[i]))));
    std::fprintf(stderr, "  agc talker at %.0f dBFS: %.1f dBFS while speaking (agc gain %d dB), peak %d\n", in_db, o, d.agc_gain_db(), int(mx));
    DCHECK(o > -24.0 && o < -16.0);
    DCHECK(mx < 32000);
  }
  // noise alone (a fan, about -55 dBFS) for 20 s: not raised (the gain moves only on speech; no runaway)
  {
    std::mt19937 rng(5);
    std::normal_distribution<float> g(0.0f, 0.001f);
    std::vector<float> nz(size_t(20 * kFs));
    float lp = 0;
    for (float& v : nz) {
      lp = 0.9f * lp + 0.1f * g(rng) * 3.0f;
      v = lp;
    }
    std::vector<int16_t> in = to_i16(nz), out = in;
    CaptureDsp d;
    d.configure(c);
    for (size_t f = 0; f + 960 <= out.size(); f += 960) d.process(out.data() + f, 960, nullptr);
    const size_t a = size_t(10 * kFs), b = size_t(20 * kFs);
    const double ch = db(energy(out, a, b) / energy(in, a, b));
    std::fprintf(stderr, "  agc noise alone: %+.1f dB (agc gain %d dB)\n", ch, d.agc_gain_db());
    DCHECK(ch <= 3.0);
  }
  // a loud talker (-8 dBFS while speaking): brought down to the target, never clipped
  {
    std::vector<float> l = talker(10.0, 160, 93, -8.0);
    std::vector<int16_t> in = to_i16(l), out = in;
    CaptureDsp d;
    d.configure(c);
    for (size_t f = 0; f + 960 <= out.size(); f += 960) d.process(out.data() + f, 960, nullptr);
    const size_t a = size_t(4 * kFs), b = size_t(10 * kFs);
    int16_t mx = 0;
    for (size_t i = a; i < b; ++i) mx = std::max<int16_t>(mx, int16_t(std::abs(int(out[i]))));
    const double o = active_dbfs(in, out, a, b, -8.0);
    std::fprintf(stderr, "  agc loud talker: %.1f dBFS while speaking, peak %d\n", o, int(mx));
    DCHECK(mx < 32767);
    DCHECK(o < -14.0);
  }
}

// ───────────────────────────────────────────── the "Hep açık" gate ─────────────────────────────────────────────

// The gate reads the cleaned level without the AGC's boost and shuts on what the canceller took off: residual echo must
// not open it (the AGC raised it by ~25 dB before the fix: 274 of 300 frames went out in the e2e check), the player
// must (also a quiet one, over the input's own floor), noise must not.
void test_gate() {
  const std::vector<float> h = room_ir(1920, 1200, 0.03, -6.0, 12);
  std::vector<float> far = talker(16.0, 125, 7, -18.0);
  std::vector<float> nearv = talker(16.0, 210, 9, -30.0);
  for (size_t i = 0; i < size_t(9 * kFs); ++i) nearv[i] = 0;   // the near end talks from 9 s on (double talk)
  const std::vector<float> echo = convolve(far, h);
  std::mt19937 rng(3);
  std::normal_distribution<float> nz(0.0f, 0.0009f);   // -61 dBFS
  CaptureDsp d;
  d.configure(DspConfig{});   // the defaults: AEC, noise suppression, AGC on, 100 %
  int echo_open = 0, echo_frames = 0, near_open = 0, near_frames = 0;
  std::vector<int16_t> fr(960), rf(960);
  for (size_t f = 0; f + 960 <= far.size(); f += 960) {
    double ne = 0;
    for (size_t i = 0; i < 960; ++i) {
      fr[i] = int16_t(std::lround(std::clamp((echo[f + i] + nearv[f + i] + nz(rng)) * 32767.0f, -32768.0f, 32767.0f)));
      rf[i] = int16_t(std::lround(far[f + i] * 32767.0f));
      ne += double(nearv[f + i]) * nearv[f + i];
    }
    const CaptureDsp::Out o = d.process(fr.data(), 960, rf.data());
    if (f > size_t(4 * kFs) && f < size_t(9 * kFs)) {
      ++echo_frames;
      echo_open += o.speech ? 1 : 0;
    }
    if (f > size_t(9.5 * kFs) && ne / 960.0 > 1e-5) {
      ++near_frames;
      near_open += o.speech ? 1 : 0;
    }
  }
  std::fprintf(stderr, "  gate: echo only %d of %d frames open; double talk (near end 6 dB under the echo) %d of %d\n", echo_open,
               echo_frames, near_open, near_frames);
  DCHECK(echo_open * 20 <= echo_frames);   // <= 5 %
  DCHECK(near_open * 10 >= near_frames * 7);   // >= 70 %
  // a quiet microphone: the player at -50 dBFS over a -80 dBFS floor, no far end
  {
    std::vector<float> q = talker(10.0, 160, 21, -50.0);
    std::normal_distribution<float> fl(0.0f, 0.0001f);
    CaptureDsp dq;
    dq.configure(DspConfig{});
    int open = 0, act = 0;
    for (size_t f = 0; f + 960 <= q.size(); f += 960) {
      double e = 0;
      for (size_t i = 0; i < 960; ++i) {
        fr[i] = int16_t(std::lround((q[f + i] + fl(rng)) * 32767.0f));
        e += double(q[f + i]) * q[f + i];
      }
      const CaptureDsp::Out o = dq.process(fr.data(), 960, nullptr);
      if (f > size_t(2 * kFs) && e / 960.0 > std::pow(10.0, -58.0 / 10.0)) {
        ++act;
        open += o.speech ? 1 : 0;
      }
    }
    std::fprintf(stderr, "  gate: quiet talker (-50 dBFS) %d of %d speaking frames open\n", open, act);
    DCHECK(open * 10 >= act * 7);
  }
  // noise alone (a fan at about -50 dBFS): shut after the first 2 s
  {
    std::normal_distribution<float> g(0.0f, 0.001f);
    CaptureDsp dn;
    dn.configure(DspConfig{});
    int open = 0, frames = 0;
    float lp = 0;
    for (int f = 0; f < 500; ++f) {
      for (size_t i = 0; i < 960; ++i) {
        lp = 0.9f * lp + 0.1f * g(rng) * 9.0f;
        fr[i] = int16_t(std::lround(lp * 32767.0f));
      }
      const CaptureDsp::Out o = dn.process(fr.data(), 960, nullptr);
      if (f >= 100) {
        ++frames;
        open += o.speech ? 1 : 0;
      }
    }
    std::fprintf(stderr, "  gate: noise alone %d of %d frames open\n", open, frames);
    DCHECK(open * 50 <= frames);   // <= 2 %
  }
}

}  // namespace

namespace blt2::voice {
int dsp_tests() {
  test_resampler();
  test_gains();
  test_aligner();
  test_echo_ref_backlog();   // RV-E1
  test_rate_fit();
  test_aec_direct();
  test_aec_near_end();
  test_aec_path();
  test_gate();
  test_agc();
  std::fprintf(stderr, "voice_tests dsp: %s (%d failures)\n", g_fail ? "FAILED" : "OK", g_fail);
  return g_fail;
}
}  // namespace blt2::voice
