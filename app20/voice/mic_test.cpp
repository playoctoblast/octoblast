// app20/voice/mic_test.cpp -- see mic_test.h. [3.6 MIK-TEST]
#include "voice/mic_test.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "voice/wire.h"

namespace blt2::voice {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kFloorDb = -60.0;      // the bar's zero (mic_level_of_db)
constexpr int kSpeechHoldFrames = 15;   // 300 ms, the engine's kVadHoldUs
constexpr double kVadGateDb = -45.0;    // the engine's gate without the capture chain (voice/engine.cpp kVadGateDb)
}  // namespace

const char* to_string(MicTestState s) {
  switch (s) {
    case MicTestState::Off: return "off";
    case MicTestState::Running: return "running";
    case MicTestState::Away: return "away";
    case MicTestState::NoMic: return "no_mic";
    case MicTestState::Room: return "room";
    case MicTestState::Match: return "match";
    case MicTestState::VoiceOff: return "voice_off";
  }
  return "?";
}

MicTestState mic_test_state(const MicTestIn& in) {
  if (!in.asked || !in.board_open) return MicTestState::Off;
  if (!in.voice_on) return MicTestState::VoiceOff;
  if (in.session_active) return MicTestState::Match;
  if (in.linked) return MicTestState::Room;
  if (!in.can_capture) return MicTestState::NoMic;
  if (!in.focused || !in.seen) return MicTestState::Away;
  return MicTestState::Running;
}

float mic_level_of_db(double dbfs) { return float(std::clamp((dbfs - kFloorDb) / -kFloorDb, 0.0, 1.0)); }

float mic_gate_mark() { return mic_level_of_db(CaptureDsp::kGateDb); }

void MicMeter::frame(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  level = std::max(x, level - kFallPerFrame);
  if (x >= peak) {
    peak = x;
    peak_age = 0;
  } else if (++peak_age > kPeakHold) {
    peak = std::max(x, peak - kFallPerFrame);
  }
  if (level < 0) level = 0;
  if (peak < level) peak = level;
}

// ───────────────────────────────────────────── the synthetic microphone ─────────────────────────────────────────────

TestSignal::TestSignal(const std::string& spec) {
  std::vector<std::string> f;
  for (size_t p = 0; p <= spec.size();) {
    const size_t q = spec.find(':', p);
    f.push_back(spec.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  const std::string kind = f.empty() ? "silence" : f[0];
  auto num = [&](size_t i, double d) { return i < f.size() && !f[i].empty() ? std::atof(f[i].c_str()) : d; };
  if (kind == "silence") kind_ = 0;
  else if (kind == "tone") kind_ = 1;
  else if (kind == "bursts") kind_ = 2;
  else if (kind == "noise") kind_ = 3;
  else {
    kind_ = 1;   // wav:... and anything else: the engine's own test source plays it; the board's test hears a tone
    known_ = false;
  }
  hz_ = kind_ == 2 ? num(1, 880.0) : (known_ ? num(1, 440.0) : 440.0);
  if (!(hz_ > 0 && hz_ < 20000)) hz_ = 440.0;
  on_ = uint64_t(std::max(0.0, num(2, 200))) * kRate / 1000;
  period_ = std::max<uint64_t>(uint64_t(std::max(0.0, num(3, 1000))) * kRate / 1000, 1);
}

void TestSignal::fill(int16_t* out, size_t n) {
  for (size_t i = 0; i < n; ++i, ++sample_) {
    double v = 0;
    if (kind_ == 1) {
      v = 0.3 * std::sin(2.0 * kPi * hz_ * double(sample_) / kRate);
    } else if (kind_ == 2) {
      const uint64_t ph = sample_ % period_;
      if (ph < on_) v = 0.4 * std::sin(2.0 * kPi * hz_ * double(ph) / kRate);
    } else if (kind_ == 3) {   // roughly the engine's gaussian noise (sigma 3000): the sum of four uniforms
      double s = 0;
      for (int k = 0; k < 4; ++k) {
        rng_ = rng_ * 1664525u + 1013904223u;
        s += double(rng_ >> 8) / double(1u << 24) - 0.5;
      }
      v = s * (3000.0 / 32768.0) * 1.7320508;
    }
    out[i] = int16_t(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0));
  }
}

// ───────────────────────────────────────────── MicTest ─────────────────────────────────────────────

MicTest::MicTest() = default;
MicTest::~MicTest() = default;

void MicTest::set_config(const DspConfig& c) {
  ns_.store(c.ns ? 1 : 0, std::memory_order_relaxed);
  agc_.store(c.agc ? 1 : 0, std::memory_order_relaxed);
  gain_.store(std::clamp(c.mic_gain, 0, kMaxGainPercent), std::memory_order_relaxed);
}

void MicTest::start(const DspConfig& c) {
  set_config(c);
  level_.store(0);
  peak_.store(0);
  speech_.store(false);
  heard_.store(false);
  frames_.store(0);
  gen_.fetch_add(1, std::memory_order_acq_rel);
  lgen_.fetch_add(1, std::memory_order_acq_rel);
  on_.store(true, std::memory_order_release);
}

void MicTest::stop() {
  on_.store(false, std::memory_order_release);
  listen_.store(false, std::memory_order_relaxed);
  gen_.fetch_add(1, std::memory_order_acq_rel);
  level_.store(0);
  peak_.store(0);
  speech_.store(false);
}

void MicTest::set_listen(bool on, int volume_percent) {
  listen_gain_.store(percent_gain(volume_percent), std::memory_order_relaxed);
  const bool v = on && active();
  if (v && !listen_.load(std::memory_order_relaxed)) lgen_.fetch_add(1, std::memory_order_acq_rel);   // nothing older plays
  listen_.store(v, std::memory_order_relaxed);
}

MicTest::View MicTest::view() const {
  View v;
  if (!active()) return v;
  v.level = level_.load(std::memory_order_relaxed);
  v.peak = peak_.load(std::memory_order_relaxed);
  v.speech = speech_.load(std::memory_order_relaxed);
  v.frames = frames_.load(std::memory_order_relaxed);
  v.heard = heard_.load(std::memory_order_relaxed);
  return v;
}

void MicTest::pump_test_source(const std::string& spec, uint64_t now_us) {
  if (!active()) return;
  const uint32_t g = gen_.load(std::memory_order_acquire);
  if (!sig_ || spec != sig_spec_ || g != sig_gen_) {
    sig_ = std::make_unique<TestSignal>(spec);
    sig_spec_ = spec;
    sig_gen_ = g;
    sig_last_us_ = now_us;
    return;
  }
  if (now_us <= sig_last_us_) return;
  uint64_t due = (now_us - sig_last_us_) * uint64_t(kRate) / 1000000u;
  if (due == 0) return;
  sig_last_us_ += due * 1000000u / uint64_t(kRate);
  due = std::min<uint64_t>(due, uint64_t(kRate) / 5);   // a stalled loop does not pay back more than 200 ms
  int16_t buf[960];
  while (due > 0) {
    const size_t k = size_t(std::min<uint64_t>(due, 960));
    sig_->fill(buf, k);
    push(buf, k);
    due -= k;
  }
}

void MicTest::push(const int16_t* s, size_t n) {
  if (!active()) return;
  const uint32_t g = gen_.load(std::memory_order_acquire);
  if (g != cap_gen_) {   // a new test: the chain, the meter and the frame start fresh
    cap_gen_ = g;
    acc_n_ = 0;
    meter_.reset();
    speech_hold_ = 0;
    dsp_.reset();
  }
  while (n > 0) {
    const size_t k = std::min(n, size_t(kFrameSamples) - acc_n_);
    std::copy(s, s + k, acc_ + acc_n_);
    acc_n_ += k;
    s += k;
    n -= k;
    if (acc_n_ == size_t(kFrameSamples)) {
      frame_done(acc_);
      acc_n_ = 0;
    }
  }
}

void MicTest::frame_done(int16_t* f) {
  DspConfig dc;
  dc.aec = false;   // no reference: the test plays nothing but its own delayed self-listen
  dc.ns = ns_.load(std::memory_order_relaxed) != 0;
  dc.agc = agc_.load(std::memory_order_relaxed) != 0;
  dc.mic_gain = gain_.load(std::memory_order_relaxed);
  double sent_db;
  bool speech;
  if (dc.ns || dc.agc || dc.mic_gain != 100) {   // the engine's rule (need_dsp), without the echo canceller
    if (!dsp_) dsp_ = std::make_unique<CaptureDsp>();
    dsp_->configure(dc);
    const CaptureDsp::Out o = dsp_->process(f, size_t(kFrameSamples), nullptr);
    sent_db = o.level_db;
    speech = o.speech;
  } else {
    sent_db = rms_dbfs(f, size_t(kFrameSamples));
    speech = sent_db > kVadGateDb;
  }
  const float inst = mic_level_of_db(sent_db);
  meter_.frame(inst);
  speech_hold_ = speech ? kSpeechHoldFrames : std::max(0, speech_hold_ - 1);
  level_.store(meter_.level, std::memory_order_relaxed);
  peak_.store(meter_.peak, std::memory_order_relaxed);
  speech_.store(speech_hold_ > 0, std::memory_order_relaxed);
  if (inst > 0.0f) heard_.store(true, std::memory_order_relaxed);
  frames_.fetch_add(1, std::memory_order_relaxed);
  if (listen_.load(std::memory_order_relaxed)) ring_.push(f, size_t(kFrameSamples));   // full: the oldest stays, the rest waits
}

bool MicTest::mix_into(int16_t* stereo, uint32_t frames, int rate, bool write) {
  const bool want = active() && listen_.load(std::memory_order_relaxed);
  const uint32_t g = lgen_.load(std::memory_order_acquire);
  if (!want || g != out_gen_) {
    out_gen_ = g;
    if (ring_.size() > 0) ring_.drain();
    primed_ = false;
    phase_ = 1.0;
    prev_ = cur_ = 0;
    if (!want) return false;
  }
  if (rate <= 0 || frames == 0) return false;
  if (!primed_) {
    if (ring_.size() < size_t(kRate) * size_t(kListenDelayMs) / 1000u) return false;
    primed_ = true;
  }
  const float gain = listen_gain_.load(std::memory_order_relaxed);
  const double step = double(kRate) / double(rate);
  bool any = false;
  for (uint32_t i = 0; i < frames; ++i) {
    phase_ += step;
    while (phase_ >= 1.0) {
      phase_ -= 1.0;
      prev_ = cur_;
      int16_t x = 0;
      if (ring_.pop(&x, 1) == 1) {
        cur_ = float(x) / 32768.0f;
        listened_.fetch_add(1, std::memory_order_relaxed);
      } else {   // ran dry: silence until the delay has built up again
        cur_ = 0;
        if (primed_) underruns_.fetch_add(1, std::memory_order_relaxed);
        primed_ = false;
      }
    }
    const float v = (prev_ + (cur_ - prev_) * float(phase_)) * gain;
    if (v != 0.0f) any = true;
    if (write) {
      for (int ch = 0; ch < 2; ++ch) {
        const float y = float(stereo[2 * i + uint32_t(ch)]) + v * 32767.0f;
        stereo[2 * i + uint32_t(ch)] = int16_t(std::lround(std::clamp(y, -32768.0f, 32767.0f)));
      }
    }
    if (!primed_ && ring_.size() == 0 && cur_ == 0.0f && prev_ == 0.0f) break;   // nothing left to play this pull
  }
  return any;
}

}  // namespace blt2::voice
