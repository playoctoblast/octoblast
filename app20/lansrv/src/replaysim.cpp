// app20/lansrv/src/replaysim.cpp -- see replaysim.h (port of net/blt2-net/src/replaysim.rs).
#include "replaysim.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>

#include "dsseq.h"
#include "relay_link.h"

namespace lansrv {

double frame_ms() { return 1000.0 / DS_FRAME_HZ; }

namespace {
// SeriesLink's "no later sample got through" (replaysim.rs NO_SAMPLE)
constexpr size_t NO_SAMPLE = static_cast<size_t>(-1);
// f64::min / f64::max: NaN-ignoring, as Rust
inline double fmin_r(double a, double b) { return std::fmin(a, b); }
inline double fmax_r(double a, double b) { return std::fmax(a, b); }
// f64::rem_euclid
inline double rem_euclid(double x, double m) {
  const double r = std::fmod(x, m);
  return r < 0.0 ? r + std::fabs(m) : r;
}
}  // namespace

// ------------------------------------------------------------------ SynthLink

SynthLink::SynthLink(Rng& rng, double base, double jit, double outage_rate_hz, std::pair<double, double> dur_ms,
                     double horizon_ms)
    : base_(base), jit_(jit), rng_(0) {
  double t = 0.0;
  while (outage_rate_hz > 0.0 && t < horizon_ms) {
    t += rng.exp(1.0 / outage_rate_hz) * 1000.0;
    const double d = rng.uniform(dur_ms.first, dur_ms.second);
    outages_.emplace_back(t, t + d);
    t += d;
  }
  rng_ = Rng(rng.next_u64());
}

double SynthLink::raw(double t) {
  double a = t + base_;
  a = a + (jit_ > 0.0 ? rng_.exp(jit_) : 0.0);
  // outages are sorted; the one that may contain t (partition_point o0 <= t)
  auto it = std::upper_bound(outages_.begin(), outages_.end(), t,
                             [](double v, const std::pair<double, double>& o) { return v < o.first; });
  if (it != outages_.begin()) {
    const auto& o = *(it - 1);
    if (o.first <= t && t < o.second) a = fmax_r(a, o.second + base_);
  }
  return a;
}

double SynthLink::arrival(double t) {
  const double a = fmax_r(raw(t), last_);
  last_ = a;
  return a;
}

double SynthLink::sample_delay(double t) { return raw(t) - t; }

// ------------------------------------------------------------------ SeriesLink

SeriesLink::SeriesLink(const std::vector<Sample>& samples, double offset_ms) : offset_(offset_ms) {
  std::vector<Sample> s = samples;
  std::stable_sort(s.begin(), s.end(), [](const Sample& a, const Sample& b) { return a.first < b.first; });
  for (const auto& x : s) {
    t_.push_back(x.first);
    d_.push_back(x.second);
  }
  if (t_.size() >= 2) {
    period_ = fmax_r((t_.back() - t_[0]) / static_cast<double>(t_.size() - 1), 0.1);
  } else {
    period_ = frame_ms();
  }
  span_ = t_.empty() ? 0.0 : t_.back() - t_[0] + period_;
  next_ok_.assign(d_.size(), NO_SAMPLE);
  size_t next = NO_SAMPLE;
  for (size_t k = d_.size(); k-- > 0;) {
    if (d_[k]) next = k;
    next_ok_[k] = next;
  }
}

double SeriesLink::map(double t) const {
  if (t_.empty()) return t;
  const double base = t_[0];
  double x = t + offset_;
  if (span_ > 0.0) x = rem_euclid(x, span_);
  return base + x;
}

double SeriesLink::delay_series(double x) const {
  if (t_.empty()) return 0.0;
  const double key = x - period_ / 2.0;
  size_t k = static_cast<size_t>(std::lower_bound(t_.begin(), t_.end(), key) - t_.begin());  // partition_point tk < key
  if (k >= t_.size()) k = t_.size() - 1;
  if (d_[k]) return *d_[k];
  // lost: the next sample that got through, after k up to the end, else (wrapped once) from the start; none at all:
  // 1e9. R-1b: the same sample and arithmetic as the scan this replaces, without the scan.
  size_t j = k + 1 < t_.size() ? next_ok_[k + 1] : NO_SAMPLE;
  double wrapped = 0.0;
  if (j == NO_SAMPLE) {
    j = next_ok_[0];
    wrapped += span_;
  }
  if (j < d_.size() && d_[j]) {
    const double wait = fmax_r(t_[j] + wrapped - x, 0.0);
    return wait + *d_[j];
  }
  return 1e9;
}

double SeriesLink::arrival(double t) {
  const double x = map(t);
  const double a = fmax_r(t + delay_series(x), last_);
  last_ = a;
  return a;
}

double SeriesLink::sample_delay(double t) { return delay_series(map(t)); }

// ------------------------------------------------------------------ run

namespace {

size_t stall_bucket(uint64_t len) {
  if (len <= 1) return 0;
  if (len == 2) return 1;
  if (len <= 5) return 2;
  if (len <= 10) return 3;
  if (len <= 30) return 4;
  if (len <= 60) return 5;
  return 6;
}

struct Ev {
  double t;
  uint64_t seq;
  bool step;  // Step(s, k) or Input(s, i)
  size_t s;
  uint64_t k;
};
// min-heap on (t, seq), as replaysim.rs's reversed Ord
struct EvLater {
  bool operator()(const Ev& a, const Ev& b) const {
    if (a.t < b.t) return false;
    if (b.t < a.t) return true;
    return a.seq > b.seq;
  }
};

}  // namespace

ReplayResult run(const ReplayCfg& cfg, Links& ups, Links& downs) {
  const size_t n = cfg.n;
  ReplayResult res;
  if (n < 1 || n > 8 || ups.size() != n || downs.size() != n) return res;  // replaysim.rs asserts
  const double f = frame_ms();
  const uint32_t l = cfg.l;
  Rng rng = Rng::derive(cfg.seed, 0x5eed);
  std::vector<double> phase;
  if (cfg.phases) {
    phase = *cfg.phases;
  } else {
    for (size_t s = 0; s < n; ++s) phase.push_back(rng.uniform(0.0, 2.0 * f));
  }
  auto step_time = [&](size_t s, uint64_t k) -> double {
    if (cfg.pacing == Pacing::Even) return phase[s] + static_cast<double>(k) * f;
    return phase[s] + static_cast<double>(k / 2) * 2.0 * f + static_cast<double>(k % 2) * 1.5;
  };
  std::vector<uint8_t> aids;
  for (size_t s = 0; s < n; ++s) aids.push_back(static_cast<uint8_t>(s));
  const uint16_t bitmap = static_cast<uint16_t>((1u << n) - 1);
  std::vector<ComposedSet> start;
  Sequencer seq(l, bitmap, 32, aids, false, &start);
  std::vector<std::vector<double>> arrival(n, std::vector<double>(l, 0.0));
  std::vector<uint64_t> g(n, 0), ticks(n, 0), run_len(n, 0);
  uint64_t stall_hist[7] = {0, 0, 0, 0, 0, 0, 0};
  uint64_t stall_frames = 0, longest = 0;
  const double end = cfg.seconds * 1000.0;
  std::priority_queue<Ev, std::vector<Ev>, EvLater> heap;
  uint64_t evseq = 0;
  auto push = [&](double t, bool step, size_t s, uint64_t k) {
    ++evseq;
    heap.push(Ev{t, evseq, step, s, k});
  };
  for (size_t s = 0; s < n; ++s) push(step_time(s, 0), true, s, 0);
  uint8_t data[32] = {0};
  std::vector<ComposedSet> sets;
  while (!heap.empty()) {
    const Ev ev = heap.top();
    heap.pop();
    if (ev.t > end) continue;
    if (ev.step) {
      const size_t s = ev.s;
      const bool have = g[s] < arrival[s].size() && arrival[s][g[s]] <= ev.t;
      if (have) {
        const double a = ups[s]->arrival(ev.t);
        push(a, false, s, g[s]);
        ++g[s];
        ++ticks[s];
        if (run_len[s] > 0) {
          ++stall_hist[stall_bucket(run_len[s])];
          longest = std::max(longest, run_len[s]);
          run_len[s] = 0;
        }
      } else {
        ++stall_frames;
        ++run_len[s];
      }
      push(step_time(s, ev.k + 1), true, s, ev.k + 1);
    } else {
      const size_t s = ev.s;
      const uint64_t i = ev.k;
      data[0] = static_cast<uint8_t>(s);
      for (int b = 0; b < 8; ++b) data[1 + b] = static_cast<uint8_t>(i >> (8 * b));
      sets.clear();
      if (seq.add_inputs(static_cast<uint8_t>(s), i, data, 1, 32, &sets) == SeqError::Ok) {
        for (size_t c = 0; c < sets.size(); ++c) {
          for (size_t x = 0; x < n; ++x) {
            const double a = downs[x]->arrival(ev.t);
            arrival[x].push_back(a);
          }
        }
      }
    }
  }
  for (size_t s = 0; s < n; ++s) {
    if (run_len[s] > 0) {
      ++stall_hist[stall_bucket(run_len[s])];
      longest = std::max(longest, run_len[s]);
    }
  }
  // loop criterion over frames
  const double frames = end / f;
  const uint64_t nf = frames >= 0 ? static_cast<uint64_t>(frames) : 0;
  uint64_t exceed = 0;
  const double lf = static_cast<double>(l) * f;
  for (uint64_t k = 0; k < nf; ++k) {
    const double t = static_cast<double>(k) * f;
    double worst = 0.0;
    for (size_t s = 0; s < n; ++s) {
      const double dn = downs[s]->sample_delay(t);  // evaluated before ups[s], as Rust's left-to-right
      const double up = ups[s]->sample_delay(t);
      const double lp = dn + cfg.delta_ms + up;
      worst = fmax_r(worst, lp);
    }
    if (worst > lf) ++exceed;
  }
  double speed_min = std::numeric_limits<double>::infinity(), sum = 0.0;
  for (size_t s = 0; s < n; ++s) {
    const double sp = static_cast<double>(ticks[s]) / frames;
    speed_min = fmin_r(speed_min, sp);
    sum += sp;
  }
  res.l = l;
  res.n = n;
  res.frames = frames;
  res.ticks = ticks;
  res.speed_min = speed_min;
  res.speed_mean = sum / static_cast<double>(n);
  res.ticks_per_s_min = speed_min * DS_FRAME_HZ;
  std::copy(stall_hist, stall_hist + 7, res.stall_hist);
  res.stall_frames = stall_frames;
  res.longest_stall = longest;
  res.p_loop_exceed = nf > 0 ? static_cast<double>(exceed) / static_cast<double>(nf) : 0.0;
  res.sets_composed = seq.stats.sets_composed;
  res.seq_asserts = seq.asserts.total();
  return res;
}

LRecommendation recommend_l(const std::function<ReplaySetup(uint32_t)>& mk, uint32_t lmin, uint32_t lmax) {
  const uint32_t lo0 = std::max(lmin, L_MIN);
  const uint32_t hi0 = std::max(std::min(lmax, L_MAX), lo0);
  std::map<uint32_t, std::pair<double, double>> memo;
  auto eval = [&](uint32_t l) -> std::pair<double, double> {
    auto it = memo.find(l);
    if (it != memo.end()) return it->second;
    ReplaySetup su = mk(l);
    ReplayResult r = run(su.cfg, su.ups, su.downs);
    memo[l] = {r.speed_min, r.p_loop_exceed};
    return memo[l];
  };
  auto ok = [](std::pair<double, double> v) { return v.first >= 0.995 && v.second <= 0.005; };
  const auto top = eval(hi0);
  uint32_t l;
  bool met;
  if (ok(top)) {
    uint32_t lo = lo0, hi = hi0;
    while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;
      if (ok(eval(mid))) {
        hi = mid;
      } else {
        lo = mid + 1;
      }
    }
    l = lo;
    met = true;
  } else {
    const double target = top.first - 0.005;
    uint32_t lo = lo0, hi = hi0;
    while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;
      if (eval(mid).first >= target) {
        hi = mid;
      } else {
        lo = mid + 1;
      }
    }
    l = lo;
    met = false;
  }
  LRecommendation rec;
  rec.l = l;
  rec.met_targets = met;
  for (const auto& kv : memo) rec.per_l.emplace_back(kv.first, kv.second.first, kv.second.second);
  return rec;
}

}  // namespace lansrv
