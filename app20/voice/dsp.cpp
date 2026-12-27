// app20/voice/dsp.cpp -- see dsp.h.
#include "voice/dsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>

namespace blt2::voice {

namespace {
constexpr double kPi = 3.14159265358979323846;

double bessel_i0(double x) {
  double sum = 1.0, term = 1.0;
  for (int k = 1; k < 40; ++k) {
    term *= (x / (2.0 * k)) * (x / (2.0 * k));
    sum += term;
    if (term < 1e-12 * sum) break;
  }
  return sum;
}
}  // namespace

float percent_gain(int percent) {
  const float p = float(std::clamp(percent, 0, kMaxGainPercent)) / 100.0f;
  return p * p;
}

double rms_dbfs(const int16_t* s, size_t n) {
  double acc = 0;
  for (size_t i = 0; i < n; ++i) acc += double(s[i]) * double(s[i]);
  const double rms = std::sqrt(acc / double(n ? n : 1)) / 32768.0;
  return rms > 1e-9 ? 20.0 * std::log10(rms) : -180.0;
}

double rms_dbfs(const float* s, size_t n) {
  double acc = 0;
  for (size_t i = 0; i < n; ++i) acc += double(s[i]) * double(s[i]);
  const double rms = std::sqrt(acc / double(n ? n : 1));
  return rms > 1e-9 ? 20.0 * std::log10(rms) : -180.0;
}

// ───────────────────────────────────────────── Resampler ─────────────────────────────────────────────

Resampler::Resampler() : tbl_(size_t(kPhases + 1) * kTaps), buf_(kChunk + 2 * kTaps) { reset(48000, 48000); }

void Resampler::build_table(double rho) {
  constexpr double kBeta = 8.0;
  const double i0b = bessel_i0(kBeta);
  for (int p = 0; p <= kPhases; ++p) {
    float* row = &tbl_[size_t(p) * kTaps];
    double sum = 0;
    for (int k = 0; k < kTaps; ++k) {
      const double u = double(p) / kPhases + (kHalf - 1) - k;   // distance from the output point to tap k (input samples)
      const double x = u / kHalf;
      double w = 0;
      if (std::fabs(x) < 1.0) {
        const double a = rho * u;
        const double sinc = std::fabs(a) < 1e-9 ? 1.0 : std::sin(kPi * a) / (kPi * a);
        w = rho * sinc * bessel_i0(kBeta * std::sqrt(1.0 - x * x)) / i0b;
      }
      row[k] = float(w);
      sum += w;
    }
    for (int k = 0; k < kTaps; ++k) row[k] = float(double(row[k]) / (sum != 0 ? sum : 1.0));   // DC gain exactly 1
  }
}

void Resampler::reset(int in_rate, int out_rate) {
  in_rate_ = std::max(in_rate, 1);
  out_rate_ = std::max(out_rate, 1);
  pass_ = in_rate_ == out_rate_;
  if (!pass_) build_table(0.9 * std::min(1.0, double(out_rate_) / double(in_rate_)));
  std::fill(buf_.begin(), buf_.end(), 0.0f);
  len_ = size_t(kHalf - 1);   // zero history before the first sample
  ip_ = kHalf - 1;
  fn_ = 0;
}

size_t Resampler::process(const float* in, size_t n, float* out, size_t max_out) {
  size_t produced = 0;
  if (pass_) {
    const size_t k = std::min(n, max_out);
    std::memcpy(out, in, k * sizeof(float));
    dropped_ += n - k;
    return k;
  }
  while (n > 0) {
    const size_t room = buf_.size() - len_;
    const size_t k = std::min(n, room);
    std::memcpy(&buf_[len_], in, k * sizeof(float));
    len_ += k;
    in += k;
    n -= k;
    while (ip_ + kHalf < long(len_)) {
      const double ph = double(fn_) * kPhases / double(out_rate_);
      const int pi = std::min(int(ph), kPhases - 1);
      const float pf = float(ph - pi);
      const float* r0 = &tbl_[size_t(pi) * kTaps];
      const float* r1 = r0 + kTaps;
      const float* x = &buf_[size_t(ip_ - kHalf + 1)];
      float acc = 0;
      for (int j = 0; j < kTaps; ++j) acc += x[j] * (r0[j] + pf * (r1[j] - r0[j]));
      if (produced < max_out) out[produced++] = acc;
      else ++dropped_;
      fn_ += in_rate_;
      ip_ += long(fn_ / out_rate_);
      fn_ %= out_rate_;
    }
    const long keep_from = ip_ - kHalf + 1;
    if (keep_from > 0) {
      const size_t kf = std::min(size_t(keep_from), len_);
      std::memmove(&buf_[0], &buf_[kf], (len_ - kf) * sizeof(float));
      len_ -= kf;
      ip_ -= long(kf);
    }
  }
  return produced;
}

// ───────────────────────────────────────────── Limiter ─────────────────────────────────────────────

Limiter::Limiter(float ceiling, float release_ms, int rate)
    : ceiling_(ceiling), rel_(float(1.0 - std::exp(-1.0 / (double(release_ms) * 1e-3 * double(rate))))) {}

void Limiter::process(float* x, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    const float a = std::fabs(x[i]);
    if (a * g_ > ceiling_) {
      g_ = ceiling_ / a;
      ++engaged_;
    }
    x[i] *= g_;
    g_ += (1.0f - g_) * rel_;
  }
}

// ───────────────────────────────────────────── RefAligner ─────────────────────────────────────────────

RefPlan RefAligner::plan(size_t level, size_t burst, size_t hist) {
  RefPlan p;
  if (!started_) {
    if (level == 0) {   // nothing tapped yet: wait (the canceller sees no far end)
      p.zeros = frame_;
      return p;
    }
    started_ = true;
    ++starts;
    p.started = true;
    p.live = true;
    dry_ = 0;
    win_min_ = SIZE_MAX;
    win_n_ = 0;
    win_len_ = 25;   // the first window: 0.5 s at 20 ms frames, then 1 s
    // keep one producer burst more than `mid` behind, so the first window cannot run dry whatever the burst phase
    const size_t keep = mid_ + burst;
    if (level >= frame_ + keep) {
      p.drop = level - frame_ - keep;
      p.take = frame_;
    } else {
      p.take = level > keep ? std::min(frame_, level - keep) : 0;
      p.zeros = frame_ - p.take;
    }
    return p;
  }
  if (level < frame_) {   // the ring ran dry: the producer is late (or stopped)
    const size_t t = level > mid_ ? level - mid_ : 0;
    const size_t need_back = frame_ - t;
    if (++dry_ >= 2 || hist < need_back) {   // twice in a row (or nothing to re-read): a stall, start over when it plays
      ++stalls;
      reset();
      p.zeros = frame_;
      return p;
    }
    ++backs;
    p.take = t;
    p.back = need_back;
    p.live = true;
    win_min_ = SIZE_MAX;
    win_n_ = 0;
    return p;
  }
  dry_ = 0;
  const size_t slack = level - frame_;
  win_min_ = std::min(win_min_, slack);
  if (++win_n_ >= win_len_) {
    if (win_min_ > hi_) {   // the ring grew (drift, a late start): pair with fresher samples, back to `mid`
      p.drop = win_min_ - mid_;
      ++drops;
    }
    win_min_ = SIZE_MAX;
    win_n_ = 0;
    win_len_ = 50;
  }
  p.take = frame_;
  p.live = true;
  return p;
}

// ───────────────────────────────────────────── RateFit ─────────────────────────────────────────────

void RateFit::close() {
  if (open_ && k_ >= 3 && span_ >= 1.0) {
    const double sxx = stt_ - st_ * st_ / k_;
    const double sxy = stn_ - st_ * sn_ / k_;
    if (sxx > 0) {
      p_sxx_ = 0.8 * p_sxx_ + sxx;   // older segments weigh less each time one closes
      p_sxy_ = 0.8 * p_sxy_ + sxy;
      p_span_ = 0.8 * p_span_ + span_;
    }
  }
  open_ = false;
  k_ = st_ = sn_ = stt_ = stn_ = span_ = 0;
}

void RateFit::add(uint64_t count, uint64_t us) {
  if (open_ && (us < last_us_ || us - last_us_ > kGapUs || count < last_n_ || double(us - t0_) * 1e-6 > kSegmentS)) close();
  if (!open_) {
    open_ = true;
    t0_ = us;
    n0_ = count;
  }
  const double t = double(us - t0_) * 1e-6;
  const double n = double(count - n0_);
  k_ += 1;
  st_ += t;
  sn_ += n;
  stt_ += t * t;
  stn_ += t * n;
  span_ = t;
  last_us_ = us;
  last_n_ = count;
}

double RateFit::span_s() const { return p_span_ + (open_ ? span_ : 0.0); }

double RateFit::rate() const {
  double sxx = p_sxx_, sxy = p_sxy_;
  if (open_ && k_ >= 3) {
    sxx += stt_ - st_ * st_ / k_;
    sxy += stn_ - st_ * sn_ / k_;
  }
  return sxx > 0 ? sxy / sxx : 0.0;
}

// ───────────────────────────────────────────── EchoRef ─────────────────────────────────────────────

EchoRef::EchoRef(size_t frame)
    : mono_(Resampler::kChunk),
      res_(Resampler::kChunk * 4 + 64),
      pcm_(Resampler::kChunk * 4 + 64),
      frame_(frame),
      al_(frame, frame / 2, frame),
      lb_(16384),
      tbl_(size_t(Resampler::kPhases + 1) * Resampler::kTaps),
      scratch_(4096) {
  // the fractional reader: a windowed sinc with no band limit (ratio ~1), so a whole-sample position reads the sample
  // itself exactly; rows normalised to DC gain 1
  constexpr int H = Resampler::kHalf, K = Resampler::kTaps, P = Resampler::kPhases;
  const double i0b = bessel_i0(8.0);
  for (int p = 0; p <= P; ++p) {
    float* row = &tbl_[size_t(p) * K];
    double sum = 0;
    for (int k = 0; k < K; ++k) {
      const double u = double(p) / P + (H - 1) - k;
      const double x = u / H;
      double w = 0;
      if (std::fabs(x) < 1.0) {
        const double sinc = std::fabs(u) < 1e-9 ? 1.0 : std::sin(kPi * u) / (kPi * u);
        w = sinc * bessel_i0(8.0 * std::sqrt(1.0 - x * x)) / i0b;
      }
      row[k] = float(w);
      sum += w;
    }
    for (int k = 0; k < K; ++k) row[k] = float(double(row[k]) / sum);
  }
  reset_reader();
}

void EchoRef::tap(const int16_t* stereo, uint32_t frames, int rate, int source, uint64_t now_us) {
  if (frames == 0 || rate < 8000 || rate > 192000) return;
  bool expected = false;
  if (!busy_.compare_exchange_strong(expected, true, std::memory_order_acquire)) {
    tap_busy.fetch_add(1, std::memory_order_relaxed);   // two devices at once: this buffer is lost, start over
    epoch_.fetch_add(1, std::memory_order_release);
    return;
  }
  taps.fetch_add(1, std::memory_order_relaxed);
  bool restart = false;
  if (source != src_ || rate != rate_ || (last_us_ != 0 && now_us - last_us_ > kStaleUs)) {
    rs_.reset(rate, kRate);
    src_ = source;
    rate_ = rate;
    restart = true;
  }
  last_us_ = now_us;
  uint32_t total = 0;
  bool lost = false;
  for (uint32_t done = 0; done < frames;) {
    const uint32_t k = std::min<uint32_t>(frames - done, uint32_t(Resampler::kChunk));
    for (uint32_t i = 0; i < k; ++i) {
      const int16_t* s = stereo + 2u * (done + i);
      mono_[i] = (float(s[0]) + float(s[1])) * (0.5f / 32768.0f);
    }
    const size_t n = rs_.process(mono_.data(), k, res_.data(), res_.size());
    for (size_t i = 0; i < n; ++i) {
      const float v = std::clamp(res_[i], -1.0f, 1.0f) * 32767.0f;
      pcm_[i] = int16_t(std::lround(v));
    }
    const size_t pushed = ring_.push(pcm_.data(), n);
    if (pushed < n) lost = true;
    total += uint32_t(n);
    pushed_ += n;   // the stream's own count (lost samples included: they were played)
    done += k;
  }
  if (lost) {   // nobody took the samples for a long time: the pairing is lost
    overflow.fetch_add(1, std::memory_order_relaxed);
    restart = true;
  }
  if (restart) {
    epoch_.fetch_add(1, std::memory_order_release);
    const Stamp brk{UINT64_MAX, now_us};
    ref_stamps_.push(&brk, 1);
  }
  const Stamp st{pushed_, now_us};
  ref_stamps_.push(&st, 1);   // a full ring (nobody reading) drops it: the fit sees a gap
  burst_.store(total, std::memory_order_relaxed);
  last_tap_us_.store(now_us, std::memory_order_release);
  busy_.store(false, std::memory_order_release);
}

void EchoRef::capture_stamp(uint64_t total, uint64_t now_us) {
  const Stamp st{total, now_us};
  cap_stamps_.push(&st, 1);
}

void EchoRef::drain_stamps() {
  Stamp s[64];
  for (size_t k; (k = ref_stamps_.pop(s, 64)) > 0;) {
    for (size_t i = 0; i < k; ++i) {
      if (s[i].n == UINT64_MAX) fit_ref_.brk();
      else fit_ref_.add(s[i].n, s[i].us);
    }
  }
  for (size_t k; (k = cap_stamps_.pop(s, 64)) > 0;) {
    for (size_t i = 0; i < k; ++i) fit_cap_.add(s[i].n, s[i].us);
  }
  // the clocks' ratio once both are known well enough (until then, and when an estimate is implausible, the reader keeps
  // its ratio: 1 at first); it moves there gently (<= 2e-7 per frame = 10 ppm/s)
  double target = r_;
  if (fit_ref_.span_s() >= kMinFitS && fit_cap_.span_s() >= kMinFitS) {
    const double rr = fit_ref_.rate(), rc = fit_cap_.rate();
    if (rr > 0 && rc > 0 && std::fabs(rr / rc - 1.0) <= kMaxDrift) target = rr / rc;
  }
  r_ += std::clamp(target - r_, -2e-7, 2e-7);
  ratio_.store(r_, std::memory_order_relaxed);
}

void EchoRef::reset_reader() {
  constexpr int H = Resampler::kHalf;
  std::fill(lb_.begin(), lb_.begin() + H, 0.0f);   // silence before the first sample (the kernel's history)
  lb_len_ = size_t(H);
  pos_ = double(H);
}

bool EchoRef::pull(size_t upto) {
  if (upto < lb_len_) return true;
  if (upto >= lb_.size()) {   // keep the history a `back` may need (4096) and the kernel's, drop the rest
    const size_t keep_from = size_t(std::max(0.0, std::floor(pos_) - double(Resampler::kHalf) - 4096.0));
    if (keep_from > 0) {
      // RV-E1: a drop can move pos_ past all that lb_ holds (a start or a window drop over a long backlog); the samples
      // between lb_'s end and keep_from are still in the ring and are skipped there (a short ring: lb_[0] is the next
      // sample it brings, so positions stay those of the stream)
      const size_t from_lb = std::min(keep_from, lb_len_);
      std::memmove(lb_.data(), lb_.data() + from_lb, (lb_len_ - from_lb) * sizeof(float));
      lb_len_ -= from_lb;
      size_t skipped = 0;
      while (from_lb + skipped < keep_from) {
        const size_t k = ring_.pop(scratch_.data(), std::min(keep_from - from_lb - skipped, scratch_.size()));
        if (k == 0) break;
        skipped += k;
      }
      const size_t moved = from_lb + skipped;   // keep_from unless the ring ran short
      pos_ -= double(moved);
      upto -= moved;
    }
    if (upto >= lb_.size()) return false;
  }
  while (lb_len_ <= upto) {
    const size_t k = ring_.pop(scratch_.data(), std::min(upto + 1 - lb_len_, scratch_.size()));
    if (k == 0) return false;
    for (size_t i = 0; i < k; ++i) lb_[lb_len_ + i] = float(scratch_[i]);
    lb_len_ += k;
  }
  return true;
}

float EchoRef::at(double pos) const {
  constexpr int H = Resampler::kHalf, K = Resampler::kTaps, P = Resampler::kPhases;
  const double fl = std::floor(pos);
  const long i = long(fl);
  const double ph = (pos - fl) * P;
  const int pi = std::min(int(ph), P - 1);
  const float pf = float(ph - pi);
  const float* r0 = &tbl_[size_t(pi) * K];
  const float* r1 = r0 + K;
  float acc = 0;
  for (int j = 0; j < K; ++j) {
    const long idx = i - H + 1 + j;
    if (idx < 0 || idx >= long(lb_len_)) continue;
    acc += lb_[size_t(idx)] * (r0[j] + pf * (r1[j] - r0[j]));
  }
  return acc;
}

void EchoRef::idle() {
  ring_.drain();
  al_.reset();
  reset_reader();
  was_live_ = false;
  drain_stamps();
}

bool EchoRef::take(int16_t* out, size_t n, uint64_t now_us) {
  std::memset(out, 0, n * sizeof(int16_t));
  if (n != frame_) return false;
  drain_stamps();
  const uint32_t e = epoch_.load(std::memory_order_acquire);
  if (e != epoch_seen_) {
    epoch_seen_ = e;
    ring_.drain();
    al_.reset();
    reset_reader();
    epoch_seen_changed_ = true;
    restarts.fetch_add(1, std::memory_order_relaxed);
  }
  const uint64_t last = last_tap_us_.load(std::memory_order_acquire);
  if (last == 0 || now_us < last || now_us - last > kStaleUs) {   // nothing plays now
    if (was_live_) {
      ring_.drain();
      al_.reset();
      reset_reader();
      was_live_ = false;
    }
    return false;
  }
  constexpr int H = Resampler::kHalf;
  const double ahead_d = double(lb_len_) - pos_ + double(ring_.size());
  const size_t ahead = ahead_d > 0 ? size_t(ahead_d) : 0;
  const size_t hist = pos_ > double(H) ? size_t(pos_) - size_t(H) : 0;
  const RefPlan p = al_.plan(ahead, burst_.load(std::memory_order_relaxed), std::min<size_t>(hist, 4096));
  n_drops.store(al_.drops, std::memory_order_relaxed);
  n_backs.store(al_.backs, std::memory_order_relaxed);
  n_starts.store(al_.starts, std::memory_order_relaxed);
  n_stalls.store(al_.stalls, std::memory_order_relaxed);
  if (!p.live) {
    if (p.zeros == frame_ && was_live_) {   // a stall: start over when it plays again
      ring_.drain();
      reset_reader();
    }
    was_live_ = false;
    return false;
  }
  if (p.started) reset_reader();
  if (p.drop > 0) {
    pos_ += double(p.drop);
    pull(size_t(std::ceil(pos_)) + size_t(H));
  }
  pos_ -= double(std::min(p.back, hist));
  const size_t z = std::min(p.zeros, n);
  const size_t m = n - z;
  if (m > 0) {
    const double last_pos = pos_ + double(m - 1) * r_;
    if (!pull(size_t(std::floor(last_pos)) + size_t(H))) {
      // the ring ran short of what the plan counted on (a fractional step's rounding): pad with silence, keep going
      while (lb_len_ <= size_t(std::floor(last_pos)) + size_t(H) && lb_len_ < lb_.size()) lb_[lb_len_++] = 0.0f;
    }
    for (size_t i = 0; i < m; ++i) {
      const float v = std::clamp(at(pos_), -32768.0f, 32767.0f);
      out[z + i] = int16_t(std::lround(v));
      pos_ += r_;
    }
  }
  was_live_ = true;
  return true;
}

// ───────────────────────────────────────────── CaptureDsp ─────────────────────────────────────────────

CaptureDsp::CaptureDsp(int tail_ms) : tail_(std::max(kSub, kSub * ((std::max(tail_ms, 20) * 48 + kSub - 1) / kSub))) {}

CaptureDsp::~CaptureDsp() { free_states(); }

void CaptureDsp::free_states() {
  if (pre_) {
    speex_preprocess_state_destroy(pre_);
    pre_ = nullptr;
  }
  if (echo_) {
    speex_echo_state_destroy(echo_);
    echo_ = nullptr;
  }
}

void CaptureDsp::configure(const DspConfig& c) {
  if (have_cfg_ && c == cfg_) return;
  cfg_ = c;
  cfg_.mic_gain = std::clamp(c.mic_gain, 0, kMaxGainPercent);
  have_cfg_ = true;
  const bool need_pre = cfg_.aec || cfg_.ns || cfg_.agc;
  if (pre_ && !need_pre) {
    speex_preprocess_state_destroy(pre_);
    pre_ = nullptr;
  }
  if (cfg_.aec && !echo_) {
    echo_ = speex_echo_state_init(kSub, tail_);
    spx_int32_t rate = 48000;
    if (echo_) speex_echo_ctl(echo_, SPEEX_ECHO_SET_SAMPLING_RATE, &rate);
  }
  if (need_pre && !pre_) pre_ = speex_preprocess_state_init(kSub, 48000);
  if (pre_) {
    // noise suppression off: the denoiser still runs when the canceller is on (its residual echo suppression lives
    // there) with a 0 dB noise floor, so only echo is suppressed
    spx_int32_t denoise = (cfg_.ns || cfg_.aec) ? 1 : 0;
    spx_int32_t noise_db = cfg_.ns ? kNoiseSuppressDb : 0;
    spx_int32_t agc = cfg_.agc ? 1 : 0;
    float level = float(kAgcLevel);
    spx_int32_t max_gain = kAgcMaxGainDb, inc = kAgcIncrementDb, dec = kAgcDecrementDb;
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_DENOISE, &denoise);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &noise_db);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC, &agc);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC_LEVEL, &level);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC_MAX_GAIN, &max_gain);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC_INCREMENT, &inc);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_AGC_DECREMENT, &dec);
    speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_SET_ECHO_STATE, cfg_.aec ? echo_ : nullptr);
  }
  if (!cfg_.aec && echo_) {   // after the preprocessor let go of it
    speex_echo_state_destroy(echo_);
    echo_ = nullptr;
  }
  if (!cfg_.aec) erle_db_ = -1;
}

void CaptureDsp::reset_echo() {
  if (echo_) speex_echo_state_reset(echo_);
  e_in_ = e_out_ = 0;
  e_n_ = 0;
}

int CaptureDsp::agc_gain_db() const {
  if (!pre_ || !cfg_.agc) return 0;
  spx_int32_t g = 0;
  speex_preprocess_ctl(pre_, SPEEX_PREPROCESS_GET_AGC_GAIN, &g);
  return int(g);
}

CaptureDsp::Out CaptureDsp::process(int16_t* frame, size_t n, const int16_t* ref) {
  Out o;
  if (n == 0 || n > tmp_.size() || n % kSub != 0) {
    o.gate_db = o.level_db = o.in_db = rms_dbfs(frame, n);
    o.speech = o.gate_db > kGateDb;
    return o;
  }
  ++frames;
  o.in_db = rms_dbfs(frame, n);
  const bool aec = cfg_.aec && echo_ != nullptr;
  double ein = 0, eout = 0, eref = 0;
  static const int16_t kZeros[kSub] = {};
  // per 10 ms sub-frame: the canceller, then the preprocessor (which reads the canceller's residual echo estimate of
  // the same sub-frame, as SpeexDSP expects)
  for (size_t off = 0; off < n; off += kSub) {
    if (aec) {
      speex_echo_cancellation(echo_, frame + off, ref ? ref + off : kZeros, tmp_.data() + off);
      if (ref) {
        for (size_t i = off; i < off + kSub; ++i) {
          ein += double(frame[i]) * frame[i];
          eout += double(tmp_[i]) * tmp_[i];
          eref += double(ref[i]) * ref[i];
        }
      }
    } else {
      std::memcpy(tmp_.data() + off, frame + off, kSub * sizeof(int16_t));
    }
    if (pre_) speex_preprocess_run(pre_, tmp_.data() + off);
  }
  if (aec) ++aec_frames;
  const bool far_active = ref && eref > double(n) * 100.0 * 100.0;   // the reference carries sound (> -50 dBFS)
  if (aec && far_active) {   // the canceller's own ERLE (before the preprocessor), over 2 s of far-end sound
    e_in_ += ein;
    e_out_ += eout;
    if (++e_n_ >= 100) {
      erle_db_ = e_out_ > 0 ? 10.0 * std::log10(std::max(e_in_, 1.0) / e_out_) : 99.0;
      e_in_ = e_out_ = 0;
      e_n_ = 0;
    }
  }
  // the speech gate ("Hep açık"): the cleaned level without the AGC's boost (the AGC also raises residual echo and
  // noise); open above kGateDb, or for a quiet microphone 15 dB over the input's own noise floor; shut while the far end
  // plays and the canceller took kEchoReturnDb or more off the frame (what is left is echo, not the player)
  const double post_db = rms_dbfs(tmp_.data(), n);
  const int agc_db = (pre_ && cfg_.agc) ? agc_gain_db() : 0;
  o.gate_db = post_db - double(agc_db);
  floor_db_ = std::max(kFloorMinDb, std::min(floor_db_ + kFloorRiseDb, o.in_db));
  const bool echo_left = aec && far_active && o.in_db - o.gate_db >= kEchoReturnDb;
  o.echo_dominated = echo_left;
  const bool like = !echo_left && (o.gate_db > kGateDb || (o.gate_db > kGateMinDb && o.in_db > floor_db_ + kGateOverFloorDb));
  // while the far end plays, one loud frame is more often a residual echo peak than a word: two in a row open the gate
  o.speech = like && (!far_active || speech_like_prev_);
  speech_like_prev_ = like;
  const float g = percent_gain(cfg_.mic_gain);
  if (g != 1.0f) {
    for (size_t i = 0; i < n; ++i) f_[i] = float(tmp_[i]) * (g / 32768.0f);
    if (g > 1.0f) {
      const uint64_t before = lim_.engaged();
      lim_.process(f_.data(), n);
      if (lim_.engaged() != before) ++limited;
    }
    for (size_t i = 0; i < n; ++i) tmp_[i] = int16_t(std::lround(std::clamp(f_[i], -1.0f, 32767.0f / 32768.0f) * 32768.0f));
  }
  std::memcpy(frame, tmp_.data(), n * sizeof(int16_t));
  o.level_db = g == 1.0f ? post_db : rms_dbfs(frame, n);
  return o;
}

}  // namespace blt2::voice
