// app20/tests/voice_tests/playout_sim.h -- [v3/voice-fix] AIR30-V1 (docs/V3_T2.md 26.3, docs/V3_VOICEFIX.md): the
// listener's voice playout in virtual time, without two machines. Included by main.cpp (no CMake change:
// app20/CMakeLists.txt is a room identity input). `voice_tests unit` runs the gate (run_playout_gate, about 1 s);
// `voice_tests playout_sim` prints the full tables and runs the same gate.
//
// What is real and what is a model:
//   product  the playout as shipped: voice::JitterBuffer, voice::PlayoutClock, voice::DeviceMeter and voice::pull_need
//            (voice/jitter.*, voice/playout.*), called in the order of the engine's net loop (engine.cpp "playout")
//            and of mix_into (the meter first, then the resampler's pops); [3.6 J-SESLI] each tick is the engine's own
//            voice::MixStep (voice/mix_step.h: pop, pick, decode, mix) with a decoder that only says which frame it got
//            (VOICEFIX RV-4: the gate drives the engine's tick, not a copy of it)
//   legacy   the playout of v3/t2 162dd21, before the fix, for the "before" rows: its jitter buffer copied verbatim
//            (legacy::JitterBuffer) and its engine step replicated line for line (a pop is urgent below low_fill,
//            low_fill and want_fill follow the device's pull size)
//   model    the sender (20 ms capture on its own clock, sent within its net thread's next 0-2 ms), the network (one-way
//            transit = base + log-normal extra, in order, Wi-Fi stalls that hold every datagram and release them
//            together), the listener's net thread (wakes on a datagram, at the end of its wait or at its next tick, plus
//            a scheduler delay), the device (pulls `frames` at `rate` every frames/rate s plus a dispatch jitter,
//            optionally only on the hardware's period boundaries, its clock off by `ppm`), mix_into's linear resampler
//            (popped sample by sample)
// Latency here = spoken (a frame's first sample) -> handed to the device (the pull that takes it); mouth-to-ear adds the
// device's own buffer (room 10 ms, match ~31 ms) and the capture device's (10 ms).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "voice/jitter.h"
#include "voice/mix_step.h"   // [3.6 J-SESLI]
#include "voice/playout.h"
#include "voice/wire.h"

namespace psim {

namespace frame_flag = blt2::voice::frame_flag;
constexpr int kFs = blt2::voice::kFrameSamples;   // 960
constexpr uint64_t kFrameUs = 20000;
constexpr uint64_t kInf = std::numeric_limits<uint64_t>::max();

// ───────────────────── the jitter buffer of v3/t2 162dd21 (voice/jitter.cpp before the fix), verbatim ─────────────────────
namespace legacy {
class JitterBuffer {
 public:
  static constexpr int kSlots = 16;
  enum class Out : uint8_t { None, Frame, Conceal };
  struct Pop {
    Out out = Out::None;
    const std::vector<uint8_t>* opus = nullptr;
    bool reset_decoder = false;
    uint8_t level = 0;
  };
  bool playing() const { return state_ == State::Playing; }
  bool active() const { return state_ != State::Idle; }
  int depth() const {
    int n = 0;
    for (const Slot& s : slots_) n += s.full ? 1 : 0;
    return n;
  }
  uint64_t late_drops = 0, overflow_drops = 0, concealed = 0, played = 0;

  void push(uint64_t now_us, uint32_t seq, uint8_t flags, uint8_t level, const uint8_t* opus, size_t n) {
    if (flags & frame_flag::End) {
      end_seen_ = true;
      last_arrival_us_ = now_us;
      return;
    }
    const bool in_window = state_ != State::Idle && int32_t(seq - next_) >= 0 && int32_t(seq - next_) < kSlots;
    const bool new_spurt = state_ == State::Idle || end_seen_ || ((flags & frame_flag::Start) && !in_window);
    if (new_spurt) {
      clear();
      state_ = State::Buffering;
      next_ = seq;
      first_us_ = now_us;
      fresh_ = true;
      have_transit_ = false;
    }
    const double transit = double(now_us) / 1000.0 - double(seq) * blt2::voice::kFrameMs;
    if (have_transit_ && int32_t(seq - last_seq_) > 0) {
      const double d = std::fabs(transit - last_transit_ms_);
      jitter_ms_ += (d - jitter_ms_) / 16.0;
    }
    if (!have_transit_ || int32_t(seq - last_seq_) > 0) {
      have_transit_ = true;
      last_transit_ms_ = transit;
      last_seq_ = seq;
    }
    const int p = 1 + int(std::ceil(2.5 * jitter_ms_ / blt2::voice::kFrameMs));
    prefill_ = p < 2 ? 2 : (p > 6 ? 6 : p);
    last_arrival_us_ = now_us;
    if (int32_t(seq - next_) < 0) {
      ++late_drops;
      return;
    }
    if (int32_t(seq - next_) >= kSlots) {
      const uint32_t new_next = seq - kSlots + 1;
      for (Slot& s : slots_) {
        if (s.full && int32_t(s.seq - new_next) < 0) {
          s.full = false;
          ++overflow_drops;
        }
      }
      next_ = new_next;
    }
    Slot& s = slots_[seq % kSlots];
    s.full = true;
    s.seq = seq;
    s.level = level;
    s.opus.assign(opus, opus + n);
    if (state_ == State::Playing) {
      while (depth() > prefill_ + 4) {
        uint32_t lo = 0;
        if (!lowest(&lo)) break;
        slots_[lo % kSlots].full = false;
        ++overflow_drops;
        next_ = lo + 1;
      }
    }
  }

  Pop pop(uint64_t now_us, bool urgent) {
    Pop r;
    if (state_ == State::Idle) return r;
    if (state_ == State::Buffering) {
      const int d = depth();
      const bool waited = d > 0 && now_us - first_us_ >= uint64_t(prefill_ * blt2::voice::kFrameMs + blt2::voice::kFrameMs) * 1000;
      if (d >= prefill_ || waited) {
        uint32_t lo = 0;
        if (lowest(&lo)) next_ = lo;
        state_ = State::Playing;
      } else {
        if (d == 0 && now_us - last_arrival_us_ > 400000) {
          clear();
          state_ = State::Idle;
        }
        return r;
      }
    }
    Slot& s = slots_[next_ % kSlots];
    if (s.full && s.seq == next_) {
      out_.swap(s.opus);
      s.full = false;
      r.out = Out::Frame;
      r.opus = &out_;
      r.level = s.level;
      r.reset_decoder = fresh_;
      fresh_ = false;
      ++next_;
      ++played;
      conceal_run_ = 0;
      return r;
    }
    if (!urgent) return r;
    if (depth() > 0) {
      r.out = Out::Conceal;
      ++next_;
      ++concealed;
      if (++conceal_run_ > 5) {
        uint32_t lo = 0;
        if (lowest(&lo)) next_ = lo;
        conceal_run_ = 0;
      }
      return r;
    }
    if (end_seen_ || now_us - last_arrival_us_ > 200000) {
      clear();
      state_ = State::Idle;
      return r;
    }
    if (conceal_run_ < 2) {
      r.out = Out::Conceal;
      ++next_;
      ++concealed;
      ++conceal_run_;
      return r;
    }
    state_ = State::Buffering;
    first_us_ = now_us;
    return r;
  }

 private:
  enum class State : uint8_t { Idle, Buffering, Playing };
  struct Slot {
    bool full = false;
    uint32_t seq = 0;
    uint8_t level = 0;
    std::vector<uint8_t> opus;
  };
  bool lowest(uint32_t* seq) const {
    bool any = false;
    uint32_t best = 0;
    for (const Slot& s : slots_) {
      if (!s.full) continue;
      if (!any || int32_t(s.seq - best) < 0) best = s.seq;
      any = true;
    }
    if (any) *seq = best;
    return any;
  }
  void clear() {
    for (Slot& s : slots_) s.full = false;
    end_seen_ = false;
    conceal_run_ = 0;
  }
  std::array<Slot, kSlots> slots_{};
  State state_ = State::Idle;
  uint32_t next_ = 0;
  bool end_seen_ = false;
  bool fresh_ = true;
  uint64_t first_us_ = 0, last_arrival_us_ = 0;
  int conceal_run_ = 0;
  int prefill_ = 2;
  double jitter_ms_ = 0;
  bool have_transit_ = false;
  double last_transit_ms_ = 0;
  uint32_t last_seq_ = 0;
  std::vector<uint8_t> out_;
};
}  // namespace legacy

// ───────────────────────────────────────────── the models ─────────────────────────────────────────────

// random draws that are the same on every standard library (mt19937_64's raw output is specified; the std::
// distribution classes are not: libc++, libstdc++ and MSVC differ), so the gate's numbers are the same on the Mac, the
// Windows VM and Linux
inline double u01(std::mt19937_64& r) { return double(r() >> 11) * (1.0 / 9007199254740992.0); }   // [0, 1)
inline double gauss(std::mt19937_64& r) {   // Box-Muller
  const double u = 1.0 - u01(r), v = u01(r);
  return std::sqrt(-2.0 * std::log(u)) * std::cos(6.283185307179586 * v);
}
inline double expo(std::mt19937_64& r, double mean) { return -std::log(1.0 - u01(r)) * mean; }

struct Net {
  const char* name;
  double base_ms;            // shortest one-way transit (sender -> relay -> listener)
  double med_ms, p95_ms;     // the extra above base: log-normal with this median and 95th percentile
  double stall_per_s;        // Wi-Fi stalls (Poisson): every datagram due inside one arrives at its end
  double stall_min_ms, stall_max_ms;
};

struct Dev {
  const char* name;
  uint32_t frames;
  int rate;
  double jit_ms;        // dispatch delay of a pull (uniform 0..jit, not cumulative)
  double ppm = 0;       // the device's sample clock against the steady clock (+ = pulls come later)
  double quantum_us = 0;   // > 0: a pull happens only on the hardware's period boundary (SDL resampling to the device)
};

struct Host {
  const char* name;
  double wake_mean_ms;   // the net thread's extra wake-up delay (exponential): scheduler, CPU load
  double proc_ms;        // one net-loop iteration (receive, capture chain, decode)
};

enum class Policy { Legacy, Product };
inline const char* policy_name(Policy p) { return p == Policy::Legacy ? "before (162dd21)" : "after (product)"; }

struct Talk {   // one talk spurt (push-to-talk held), then END
  int frames = 1150;
  double sender_ppm = 0;               // the sender's capture clock against the steady clock (+ = frames come later)
  double stall_at_ms = -1, stall_ms = 0;   // >= 0: one extra stall of this length, this long after the spurt starts
};

struct Result {
  uint64_t sent = 0, recv = 0, played = 0, concealed = 0, late = 0, overflow = 0, ring_empty = 0, starved = 0, slips = 0,
           shrinks = 0, rebuffers = 0, gaps = 0, gap_samples = 0, holds = 0, repads = 0, resyncs = 0, starts = 0;
  int max_depth = 0;
  int64_t max_ring = 0;
  std::vector<double> lat_ms;                    // spoken -> handed to the device, every played frame
  std::vector<std::pair<int, double>> lat_seq;   // (frame index in its spurt, latency) of the last run only
  std::vector<double> late_by;                   // before: a late-dropped frame's arrival - when its slot was concealed
  void add(const Result& o) {
    sent += o.sent;
    recv += o.recv;
    played += o.played;
    concealed += o.concealed;
    late += o.late;
    overflow += o.overflow;
    ring_empty += o.ring_empty;
    starved += o.starved;
    slips += o.slips;
    shrinks += o.shrinks;
    rebuffers += o.rebuffers;
    gaps += o.gaps;
    gap_samples += o.gap_samples;
    holds += o.holds;
    repads += o.repads;
    resyncs += o.resyncs;
    starts += o.starts;
    max_depth = std::max(max_depth, o.max_depth);
    max_ring = std::max(max_ring, o.max_ring);
    late_by.insert(late_by.end(), o.late_by.begin(), o.late_by.end());
    lat_ms.insert(lat_ms.end(), o.lat_ms.begin(), o.lat_ms.end());
    lat_seq = o.lat_seq;
  }
  double share(uint64_t n) const { return recv ? double(n) / double(recv) : 0.0; }
};

inline double pctl(std::vector<double> v, double q) {
  if (v.empty()) return -1;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5))];
}

struct Pkt {
  uint64_t at;       // arrival at the listener's socket
  uint64_t t_cap;    // the frame's capture completed (its first sample was spoken 20 ms earlier)
  uint32_t seq;
  uint8_t flags;
  uint8_t level;
};

inline std::vector<Pkt> make_spurt(const Net& n, const Talk& tk, uint64_t seed, uint64_t t0) {
  std::mt19937_64 rng(seed);
  const double mu = std::log(std::max(n.med_ms, 1e-3));
  const double sigma = n.p95_ms > n.med_ms ? std::log(n.p95_ms / n.med_ms) / 1.6448536 : 0.0;
  const double frame_us = double(kFrameUs) * (1.0 + tk.sender_ppm * 1e-6);
  std::vector<std::pair<uint64_t, uint64_t>> stalls;
  if (n.stall_per_s > 0) {
    double t = double(t0);
    const double end = double(t0) + double(tk.frames + 10) * frame_us + 2e6;
    for (;;) {
      t += expo(rng, 1e6 / n.stall_per_s);
      if (t > end) break;
      const double d = (n.stall_min_ms + (n.stall_max_ms - n.stall_min_ms) * u01(rng)) * 1000.0;
      stalls.emplace_back(uint64_t(t), uint64_t(t + d));
    }
  }
  if (tk.stall_at_ms >= 0) stalls.emplace_back(t0 + uint64_t(tk.stall_at_ms * 1000.0), t0 + uint64_t((tk.stall_at_ms + tk.stall_ms) * 1000.0));
  std::vector<Pkt> v;
  uint64_t prev_at = 0;
  const uint32_t seq0 = 5000;
  for (int k = 0; k <= tk.frames; ++k) {
    Pkt p;
    p.seq = seq0 + uint32_t(k);
    p.flags = k == 0 ? frame_flag::Start : (k == tk.frames ? frame_flag::End : 0);
    p.level = (k / 25) % 4 == 3 ? 20 : 160;   // a quiet 0.5 s in every 2 s (pauses between words)
    p.t_cap = t0 + uint64_t(double(k) * frame_us) + uint64_t(300.0 * u01(rng));   // the source thread's sleep_until
    const uint64_t t_send = p.t_cap + uint64_t(2000.0 * u01(rng));                // the sender's net loop (<= 2 ms)
    const double extra = n.med_ms > 0 ? std::exp(mu + sigma * gauss(rng)) : 0.0;
    uint64_t at = t_send + uint64_t((n.base_ms + extra) * 1000.0);
    for (const auto& s : stalls) {
      if (at >= s.first && at < s.second) at = s.second;
    }
    at = std::max(at, prev_at + 50);   // the relay path keeps the order (one socket, one hop each way)
    prev_at = at;
    p.at = at;
    v.push_back(p);
  }
  return v;
}

struct Chunk {
  int64_t seq;   // -1: silence or PLC
  int left;
  bool started;
  uint64_t t_cap;
};

class Listener {
 public:
  Listener(Policy pol, const Dev& d, const Host& h, uint64_t seed) : pol_(pol), dev_(d), host_(h), rng_(seed) {}

  Result run(const std::vector<Pkt>& pk) {
    pk_ = &pk;
    const uint64_t t0 = pk.front().t_cap > 200000 ? pk.front().t_cap - 200000 : 0;
    seq0_ = pk.front().seq;
    const double period_us = double(dev_.frames) * 1e6 / double(dev_.rate) * (1.0 + dev_.ppm * 1e-6);
    const double cb0 = double(t0) + period_us * u01(rng_);
    uint64_t k_cb = 0;
    auto cb_time = [&](uint64_t k) {
      double t = cb0 + double(k) * period_us;
      if (dev_.quantum_us > 0) t = std::ceil(t / dev_.quantum_us) * dev_.quantum_us;
      return uint64_t(t + dev_.jit_ms * 1000.0 * u01(rng_));
    };
    uint64_t t_cb = cb_time(0);
    uint64_t t_net = t0;
    const uint64_t t_end = pk.back().at + 1'500'000;
    for (const Pkt& p : pk) {
      if (!(p.flags & frame_flag::End)) {
        ++res_.sent;
        cap_of_[p.seq % 4096] = p.t_cap;
      }
    }
    while (std::min(t_cb, t_net) < t_end) {
      if (t_cb <= t_net) {
        callback(t_cb);
        t_cb = std::max(t_cb + 1, cb_time(++k_cb));
        continue;
      }
      net_iter(t_net);
      // the next iteration (engine.cpp "receive"): udp_recv waits up to 2 ms (audio active) or 10 ms, returns at once on a
      // datagram; after the fix the wait also ends by the clock's next tick (whole ms, rounded down: a tick may run
      // up to 1 ms early)
      const uint64_t after = t_net + uint64_t(host_.proc_ms * 1000.0);
      const bool active = pol_ == Policy::Legacy ? ljb_.active() : jb_.active();
      uint64_t wait = active ? 2000 : 10000;
      if (pol_ == Policy::Product && clock_.running()) wait = std::min<uint64_t>(wait, uint64_t(clock_.wait_ms(after)) * 1000);
      const uint64_t next_at = pi_ < pk.size() ? pk[pi_].at : kInf;
      uint64_t nt = next_at <= after ? after : std::min(next_at, after + wait);
      nt += host_.wake_mean_ms > 0 ? uint64_t(expo(rng_, host_.wake_mean_ms * 1000.0)) : 0;
      t_net = std::max(nt, t_net + 1);
    }
    if (pol_ == Policy::Legacy) {
      res_.played = ljb_.played;
      res_.concealed = ljb_.concealed;
      res_.late = ljb_.late_drops;
      res_.overflow = ljb_.overflow_drops;
    } else {
      res_.played = jb_.played;
      res_.concealed = jb_.concealed;
      res_.late = jb_.late_drops;
      res_.overflow = jb_.overflow_drops;
      res_.slips = jb_.slips;
      res_.shrinks = jb_.shrinks;
      res_.holds = clock_.holds;
      res_.repads = clock_.repads;
      res_.resyncs = clock_.resyncs;
      res_.starts = clock_.starts;
    }
    return res_;
  }

 private:
  // ---- the net thread
  void net_iter(uint64_t t) {
    const std::vector<Pkt>& pk = *pk_;
    while (pi_ < pk.size() && pk[pi_].at <= t) {
      const Pkt& p = pk[pi_++];
      if (!(p.flags & frame_flag::End)) ++res_.recv;
      uint8_t op[4];
      std::memcpy(op, &p.seq, 4);
      const bool end = (p.flags & frame_flag::End) != 0;
      if (pol_ == Policy::Legacy) {
        const uint64_t late0 = ljb_.late_drops;
        ljb_.push(t, p.seq, p.flags, p.level, end ? nullptr : op, end ? 0 : 4);
        if (ljb_.late_drops > late0 && conceal_at_[p.seq % 4096].first == p.seq) {
          res_.late_by.push_back(double(p.at - conceal_at_[p.seq % 4096].second) / 1000.0);
        }
      } else {
        jb_.push(t, p.seq, p.flags, p.level, end ? nullptr : op, end ? 0 : 4);
      }
    }
    if (pol_ == Policy::Legacy) playout_legacy(t);
    else playout_product(t);
    res_.max_depth = std::max(res_.max_depth, pol_ == Policy::Legacy ? ljb_.depth() : jb_.depth());
    res_.max_ring = std::max(res_.max_ring, ring_);
  }

  static int64_t seq_of(const std::vector<uint8_t>* opus) {
    if (!opus || opus->size() != 4) return -1;
    uint32_t s;
    std::memcpy(&s, opus->data(), 4);
    return s;
  }

  // engine.cpp net_loop "playout" after the fix: the clock takes the device's news, starts when the buffer is ready,
  // and every due tick pops the buffer once (Hold: nothing); nothing popped -> the clock stops
  void playout_product(uint64_t t) {
    const bool was_playing = jb_.playing();
    const blt2::voice::PullStats ps = meter_.take();
    uint32_t pad = clock_.update(t, size_t(ring_), ps);
    if (!clock_.running() && jb_.ready(t)) pad = clock_.start(t, size_t(ring_));
    if (pad) add_silence(pad);
    for (int guard = 0; guard < 8 && clock_.due(t); ++guard) {
      if (clock_.tick(t, size_t(ring_)) == blt2::voice::PlayoutClock::Tick::Hold) {
        if (clock_.stalled()) jb_.add_catchup(1);   // [3.6 J-SESLI] as the engine
        continue;
      }
      // [3.6 J-SESLI] the engine's tick (voice/mix_step.h) on stream 0
      mix_.fill(0.0f);
      const blt2::voice::MixTickResult r = step_.run(t, jbs_, picker_, [this](int) { return &dec_; }, 1.0f, mix_.data());
      if (!r.any) {
        clock_.stop();
        break;
      }
      meter_.queued(wpos_, t);
      add_chunk(r.played ? dec_.last_seq : -1);
    }
    if (was_playing && jb_.active() && !jb_.playing()) ++res_.rebuffers;
  }

  // engine.cpp net_loop "playout" before the fix: keep the ring at want_fill with the frames that are there; a pop is
  // urgent (conceal what is missing) below low_fill
  void playout_legacy(uint64_t t) {
    const bool was_playing = ljb_.playing();
    for (int guard = 0; guard < 8; ++guard) {
      const int64_t have = ring_;
      if (have >= int64_t(want_fill_)) break;
      const bool urgent = have < int64_t(low_fill_);
      if (!ljb_.active()) break;
      const legacy::JitterBuffer::Pop p = ljb_.pop(t, urgent);
      if (p.out == legacy::JitterBuffer::Out::None) break;
      int64_t seq = -1;
      if (p.out == legacy::JitterBuffer::Out::Frame) {
        seq = seq_of(p.opus);
        expect_ = uint32_t(seq) + 1;
      } else {
        conceal_at_[expect_ % 4096] = {expect_, t};   // the slot the buffer gave up on (its next_)
        ++expect_;
      }
      add_chunk(seq);
    }
    if (was_playing && ljb_.active() && !ljb_.playing()) ++res_.rebuffers;
  }

  void add_chunk(int64_t seq) {
    ring_ += kFs;
    wpos_ += kFs;
    chunks_.push_back(Chunk{seq, kFs, false, seq >= 0 ? cap_of_[uint64_t(seq) % 4096] : 0});
  }
  void add_silence(int64_t n) {
    ring_ += n;
    wpos_ += uint64_t(n);
    chunks_.push_back(Chunk{-1, int(n), false, 0});
  }

  // ---- the audio thread: engine.cpp mix_into (output not computed)
  void callback(uint64_t t) {
    const uint32_t frames = dev_.frames;
    const int rate = dev_.rate;
    const double step = double(blt2::voice::kRate) / double(rate);
    if (pol_ == Policy::Legacy) {   // the want/low update of mix_into before the fix
      const uint32_t pull = uint32_t(std::ceil(double(frames) * step)) + 2;
      const uint32_t want = std::min<uint32_t>(pull + uint32_t(kFs) + 240, 12000);
      const uint32_t cur = want_fill_;
      const uint32_t next = want >= cur ? want : cur - (cur - want + 255) / 256;
      want_fill_ = next;
      low_fill_ = next > uint32_t(kFs) ? next - uint32_t(kFs) : 0;
    } else {
      meter_.on_pull(t, rpos_, blt2::voice::pull_need(phase_, frames, rate), size_t(ring_), out_live_);
    }
    if (ring_ == 0 && !prev_nz_ && !cur_nz_) {
      if (out_live_) ++res_.ring_empty;
      out_live_ = false;
      return;
    }
    out_live_ = ring_ > 0;
    const bool speaking = pol_ == Policy::Legacy ? ljb_.playing() : jb_.playing();
    bool gap = false;
    for (uint32_t i = 0; i < frames; ++i) {
      while (phase_ >= 1.0) {
        prev_nz_ = cur_nz_;
        bool got = false;
        if (ring_ > 0) {
          --ring_;
          ++rpos_;
          got = true;
          Chunk& c = chunks_.front();
          if (!c.started) {
            c.started = true;
            if (c.seq >= 0) {
              const double t_out = double(t) + double(i) * 1e6 / double(rate);
              const double lat = (t_out - (double(c.t_cap) - double(kFrameUs))) / 1000.0;
              res_.lat_ms.push_back(lat);
              res_.lat_seq.emplace_back(int(c.seq - int64_t(seq0_)), lat);
            }
          }
          if (--c.left == 0) chunks_.pop_front();
        } else if (out_live_) {
          ++res_.starved;   // the ring ran dry inside a pull (incl. a spurt's natural end)
          if (speaking) {   // ... while the speaker's buffer still plays: a gap the listener hears
            ++res_.gap_samples;
            gap = true;
          }
        }
        cur_nz_ = got;
        phase_ -= 1.0;
      }
      phase_ += step;
    }
    if (gap) ++res_.gaps;
  }

  Policy pol_;
  Dev dev_;
  Host host_;
  std::mt19937_64 rng_;
  const std::vector<Pkt>* pk_ = nullptr;
  size_t pi_ = 0;
  uint32_t seq0_ = 0;
  // product ([3.6 J-SESLI] the engine's eight buffers, picker and mix step; the talker is stream 0)
  struct SeqDec {   // decodes nothing: remembers which frame it was given (a frame's 4 bytes are its seq)
    int64_t last_seq = -1;
    void reset() {}
    int decode(const uint8_t* d, int n, float* out) {
      last_seq = d && n == 4 ? int64_t(uint32_t(d[0]) | uint32_t(d[1]) << 8 | uint32_t(d[2]) << 16 | uint32_t(d[3]) << 24) : -1;
      for (int i = 0; i < kFs; ++i) out[i] = 0.0f;
      return kFs;
    }
  };
  std::array<blt2::voice::JitterBuffer, 8> jbs_;
  blt2::voice::JitterBuffer& jb_ = jbs_[0];
  blt2::voice::StreamPicker picker_;
  blt2::voice::MixStep step_;
  SeqDec dec_;
  std::array<float, kFs> mix_{};
  blt2::voice::PlayoutClock clock_;
  blt2::voice::DeviceMeter meter_;
  // legacy
  legacy::JitterBuffer ljb_;
  uint32_t want_fill_ = 1680, low_fill_ = 720;   // engine.h defaults before the fix
  std::array<std::pair<uint32_t, uint64_t>, 4096> conceal_at_{};
  uint32_t expect_ = 0;
  // the ring and the device side
  int64_t ring_ = 0;
  uint64_t wpos_ = 0, rpos_ = 0;   // ring samples ever written / read (the meter's positions)
  std::deque<Chunk> chunks_;
  std::array<uint64_t, 4096> cap_of_{};
  double phase_ = 1.0;
  bool prev_nz_ = false, cur_nz_ = false, out_live_ = false;
  Result res_;
};

inline Result run_many(Policy pol, const Net& n, const Dev& d, const Host& h, int spurts, const Talk& tk, uint64_t seed) {
  Result all;
  for (int i = 0; i < spurts; ++i) {
    const uint64_t s = seed * 1000003ull + uint64_t(i) * 7919ull;
    const std::vector<Pkt> pk = make_spurt(n, tk, s, 1'000'000);
    Listener l(pol, d, h, s ^ 0x5bd1e995ull);
    all.add(l.run(pk));
  }
  return all;
}

inline void print_row(const Net& n, const Dev& d, const Host& h, Policy pol, const Result& r) {
  std::fprintf(stderr,
               "  %-10s %-8s %-4s %-16s recv %6llu/%6llu played %5.1f%% conceal %5.2f%% late %5.2f%% slips %5.2f%% shrinks %4llu "
               "gaps %3llu rebuf %4llu over %3llu holds %3llu repads %3llu lat p50 %6.1f p95 %6.1f p99 %6.1f ms\n",
               n.name, d.name, h.name, policy_name(pol), (unsigned long long)r.recv, (unsigned long long)r.sent,
               100.0 * r.share(r.played), 100.0 * r.share(r.concealed), 100.0 * r.share(r.late), 100.0 * r.share(r.slips),
               (unsigned long long)r.shrinks, (unsigned long long)r.gaps, (unsigned long long)r.rebuffers,
               (unsigned long long)r.overflow, (unsigned long long)r.holds, (unsigned long long)r.repads, pctl(r.lat_ms, 0.5),
               pctl(r.lat_ms, 0.95), pctl(r.lat_ms, 0.99));
}

// the latency over a range of frame indices of the last run (lat_seq)
inline double lat_p50_range(const Result& r, int from, int to) {
  std::vector<double> v;
  for (const auto& e : r.lat_seq) {
    if (e.first >= from && e.first < to) v.push_back(e.second);
  }
  return pctl(v, 0.5);
}

}  // namespace psim
