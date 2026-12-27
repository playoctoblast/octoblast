// ps4/src/ps4_voice_fake.cpp -- see ps4_voice_fake.h (3.5 PS4-11; host tests and the desk twin only).
#include "ps4_voice_fake.h"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <random>
#include <thread>

namespace blt2::ps4voice {

namespace {
FakeSce* g_active = nullptr;
using Clock = std::chrono::steady_clock;
constexpr size_t kRecordMax = 48000u * 2u * 60u;   // a minute of stereo
}  // namespace

struct FakeSce::Impl {
  std::mutex mu;
  std::condition_variable cv;
  // the opened input
  int32_t in_handle = -1;
  uint32_t in_freq = 0, in_param = 0, in_len = 0;
  bool in_open = false;
  uint64_t in_n = 0;                // samples made so far (per channel)
  Clock::time_point in_next{};
  int32_t next_handle = 100;
  // the opened output
  int32_t out_handle = -1;
  bool out_open = false;
  Clock::time_point out_next{};
  std::vector<int16_t> rec;
};

FakeSce::FakeSce() : p_(new Impl) {}
FakeSce::~FakeSce() {
  if (g_active == this) g_active = nullptr;
  delete p_;
}
FakeSce* FakeSce::active() { return g_active; }

std::vector<int16_t> FakeSce::out_recorded() {
  std::lock_guard<std::mutex> g(p_->mu);
  return p_->rec;
}
void FakeSce::out_clear() {
  std::lock_guard<std::mutex> g(p_->mu);
  p_->rec.clear();
}

namespace {
FakeSce::Impl& I() { return FakeSce::active()->impl(); }

// [3.5 PS4-COKME-1] the desk twin's start-timing stress: BLT2_PS4_TWIN_JITTER_US=N sleeps a random 0..N us in the fake
// sceAudioInInit (the first call of the microphone probe thread: its start moves against the main thread's first frame) and
// in every fake sceAudioInOpen (each probe step). Desk only: this file is never in the eboot.
void twin_jitter() {
  static const long max_us = [] {
    const char* e = std::getenv("BLT2_PS4_TWIN_JITTER_US");
    return e ? std::atol(e) : 0L;
  }();
  if (max_us <= 0) return;
  thread_local std::minstd_rand r(static_cast<unsigned>(std::hash<std::thread::id>{}(std::this_thread::get_id()) ^
                                                        static_cast<unsigned>(Clock::now().time_since_epoch().count())));
  std::this_thread::sleep_for(std::chrono::microseconds(static_cast<long>(r() % static_cast<unsigned long>(max_us + 1))));
}

int32_t f_in_init() {
  twin_jitter();
  if (FakeSce* f = FakeSce::active()) ++f->in_init_calls;
  return 0;
}

int32_t f_in_open(int32_t user, uint32_t type, uint32_t, uint32_t len, uint32_t freq, uint32_t param) {
  twin_jitter();
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  if (f->in_port_limit.load() > 0 && f->in_opens.load() >= f->in_port_limit.load()) {   // [PS4-SES-PORT] no port comes back
    ++f->in_open_fails;
    return FakeSce::kInPortFullRc;
  }
  if (f->refuse_all_opens.load() || f->refuse_type.load() == int(type)) {
    ++f->in_open_fails;
    return FakeSce::kBusyRc;
  }
  if (f->only_freq.load() != 0 && f->only_freq.load() != freq) {
    ++f->in_open_fails;
    return FakeSce::kBadRc;
  }
  if ((param == kParamMono && f->refuse_mono.load()) || (param != kParamMono && param != kParamStereo)) {
    ++f->in_open_fails;
    return FakeSce::kBadRc;
  }
  if (len == 0 || len % 256 != 0) {   // the console's grain rule
    ++f->in_open_fails;
    return FakeSce::kBadRc;
  }
  FakeSce::Impl& m = I();
  std::lock_guard<std::mutex> g(m.mu);
  m.in_handle = m.next_handle++;
  m.in_freq = freq;
  m.in_param = param;
  m.in_len = len;
  m.in_open = true;
  m.in_n = 0;
  m.in_next = Clock::now();
  ++f->in_opens;
  f->last_user = user;
  f->last_type = type;
  f->last_len = len;
  f->last_freq = freq;
  f->last_param = param;
  return m.in_handle;
}

int32_t f_in_input(int32_t handle, void* dest) {
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  FakeSce::Impl& m = I();
  std::unique_lock<std::mutex> lk(m.mu);
  ++f->in_inputs;
  if (!m.in_open || handle != m.in_handle) return FakeSce::kBadRc;
  while (f->hang.load() && m.in_open && handle == m.in_handle && !f->unplugged.load()) m.cv.wait_for(lk, std::chrono::milliseconds(20));
  if (!m.in_open || handle != m.in_handle) return FakeSce::kBadRc;   // closed while it hung
  if (f->unplugged.load()) return FakeSce::kUnplugRc;
  const uint32_t ch = m.in_param == kParamStereo ? 2 : 1;
  const double dur = double(m.in_len) / double(m.in_freq);
  m.in_next += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(dur));
  const auto when = m.in_next;
  const uint32_t len = m.in_len, freq = m.in_freq;
  const uint64_t n0 = m.in_n;
  m.in_n += len;
  lk.unlock();
  std::this_thread::sleep_until(when);   // one blocking grain, as the device
  int16_t* d = static_cast<int16_t*>(dest);
  const double a = f->silent.load() ? 0.0 : f->amplitude.load() * 32767.0, hz = f->tone_hz.load();
  for (uint32_t i = 0; i < len; ++i) {
    const int16_t v = int16_t(std::lround(a * std::sin(2.0 * 3.14159265358979323846 * hz * double(n0 + i) / double(freq))));
    for (uint32_t c = 0; c < ch; ++c) d[size_t(i) * ch + c] = v;
  }
  return int32_t(len);
}

int32_t f_in_close(int32_t handle) {
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  FakeSce::Impl& m = I();
  std::lock_guard<std::mutex> g(m.mu);
  if (!m.in_open || handle != m.in_handle) {
    ++f->in_closes_failed;
    return FakeSce::kBadRc;
  }
  m.in_open = false;
  ++f->in_closes;
  m.cv.notify_all();
  return 0;
}

int32_t f_out_init() { return 0; }

int32_t f_out_open(int32_t, uint32_t, uint32_t, uint32_t len, uint32_t freq, uint32_t param) {
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  if (f->out_port_limit.load() > 0 && f->out_opens.load() >= f->out_port_limit.load()) {   // [PS4-SES-PORT] no port comes back
    ++f->out_open_fails;
    return FakeSce::kOutPortFullRc;
  }
  if (f->out_refuse_open.load() || freq != 48000 || param != kOutParamStereo || len != kOutGrain) {
    ++f->out_open_fails;
    return FakeSce::kBusyRc;
  }
  FakeSce::Impl& m = I();
  std::lock_guard<std::mutex> g(m.mu);
  m.out_handle = m.next_handle++;
  m.out_open = true;
  m.out_next = Clock::now();
  ++f->out_opens;
  return m.out_handle;
}

int32_t f_out_output(int32_t handle, const void* src) {
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  FakeSce::Impl& m = I();
  Clock::time_point when;
  {
    std::lock_guard<std::mutex> g(m.mu);
    if (!m.out_open || handle != m.out_handle) return FakeSce::kBadRc;
    if (f->out_fail_output.load()) return FakeSce::kUnplugRc;
    ++f->out_outputs;
    const int16_t* s = static_cast<const int16_t*>(src);
    if (m.rec.size() < kRecordMax) m.rec.insert(m.rec.end(), s, s + size_t(kOutGrain) * 2);
    m.out_next += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(kOutGrain) / 48000.0));
    when = m.out_next;
  }
  std::this_thread::sleep_until(when);   // the port takes one grain per grain time
  return 0;
}

int32_t f_out_close(int32_t handle) {
  FakeSce* f = FakeSce::active();
  if (!f) return FakeSce::kBadRc;
  FakeSce::Impl& m = I();
  std::lock_guard<std::mutex> g(m.mu);
  if (!m.out_open || handle != m.out_handle) return FakeSce::kBadRc;
  m.out_open = false;
  ++f->out_closes;
  return 0;
}

int32_t f_out_vol(int32_t, int32_t, int32_t*) {
  if (FakeSce* f = FakeSce::active()) ++f->out_volume_calls;
  return 0;
}
int32_t f_user() { return FakeSce::active() ? FakeSce::active()->user.load() : -1; }
}  // namespace

SceFns FakeSce::fns() {
  g_active = this;
  SceFns s;
  s.in_init = &f_in_init;
  s.in_open = &f_in_open;
  s.in_input = &f_in_input;
  s.in_close = &f_in_close;
  s.out_init = &f_out_init;
  s.out_open = &f_out_open;
  s.out_output = &f_out_output;
  s.out_close = &f_out_close;
  s.out_set_volume = &f_out_vol;
  s.user_id = &f_user;
  return s;
}

}  // namespace blt2::ps4voice
