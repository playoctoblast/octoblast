// app20/lansrv/src/auto_l.cpp -- see auto_l.h (port of the automatic-L parts of net/blt2-net/src/relay.rs).
#include "auto_l.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "replaysim.h"

namespace lansrv {

namespace {

#if defined(__GNUC__) || defined(__clang__)
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
#endif
std::string fmt(const char* f, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, f);
  std::vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  return buf;
}

// Rust Display of an f64 with no precision for the few values the explanations print (1, 1.5, 2).
std::string disp(double v) {
  if (v == std::floor(v) && std::fabs(v) < 1e15) return std::to_string(static_cast<long long>(v));
  return fmt("%g", v);
}

// sizes are printed as %llu with a cast: the old Windows C library may not know %zu (VLISANS-7); the text is the same everywhere
unsigned long long ull(size_t v) { return static_cast<unsigned long long>(v); }

uint64_t sat_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }

// Rust `as u64` of a non-negative f64 (saturating, NaN -> 0)
uint64_t f2u(double v) {
  if (!(v == v) || v <= 0) return 0;
  if (v >= 18446744073709551615.0) return UINT64_MAX;
  return static_cast<uint64_t>(v);
}

std::string members_str(const LInput& in) {
  std::string s;
  for (size_t i = 0; i < in.members.size(); ++i) {
    const auto& m = in.members[i];
    if (i) s += " ";
    s += fmt("slot%u:%llu/%llu@%.1fs", unsigned(std::get<0>(m)), ull(std::get<2>(m)), ull(std::get<1>(m)), std::get<3>(m));
  }
  return s;
}

}  // namespace

// ------------------------------------------------------------------ HistSeg

HistSeg::HistSeg(const HistSeg& o) : cap_(0), head_(0), len_(0) { *this = o; }

HistSeg::HistSeg(HistSeg&& o) noexcept : buf_(std::move(o.buf_)), cap_(o.cap_), head_(o.head_), len_(o.len_) {
  o.cap_ = o.head_ = o.len_ = 0;
}

HistSeg& HistSeg::operator=(const HistSeg& o) {
  if (this == &o) return *this;
  // the same entries in a buffer of the same capacity
  std::unique_ptr<HistEntry[]> b(o.cap_ ? new HistEntry[o.cap_] : nullptr);
  for (size_t i = 0; i < o.len_; ++i) b[i] = o[i];
  buf_ = std::move(b);
  cap_ = o.cap_;
  head_ = 0;
  len_ = o.len_;
  return *this;
}

HistSeg& HistSeg::operator=(HistSeg&& o) noexcept {
  if (this == &o) return *this;
  buf_ = std::move(o.buf_);
  cap_ = o.cap_;
  head_ = o.head_;
  len_ = o.len_;
  o.cap_ = o.head_ = o.len_ = 0;
  return *this;
}

void HistSeg::realloc_to(size_t cap) {
  std::unique_ptr<HistEntry[]> b(cap ? new HistEntry[cap] : nullptr);
  for (size_t i = 0; i < len_; ++i) b[i] = (*this)[i];
  buf_ = std::move(b);
  cap_ = cap;
  head_ = 0;
}

void HistSeg::push_back(const HistEntry& e) {
  if (len_ == cap_) {
    // RawVec::grow_amortized(len, 1): max(2 x cap, len + 1), at least 4 (MIN_NON_ZERO_CAP for 16-byte elements)
    realloc_to(std::max(std::max(cap_ * 2, len_ + 1), size_t(4)));
  }
  buf_[(head_ + len_) % cap_] = e;
  ++len_;
}

void HistSeg::pop_front() {
  if (len_ == 0) return;
  head_ = (head_ + 1) % cap_;
  --len_;
}

void HistSeg::shrink_to_fit() {
  if (cap_ > len_) realloc_to(len_);
}

// ------------------------------------------------------------------ L9: isolated spikes

namespace {
void sec_insert(std::array<std::pair<uint32_t, uint64_t>, 4>& top, std::pair<uint32_t, uint64_t> e) {
  if (e.first == 0) return;
  for (size_t p = 0; p < top.size(); ++p) {
    if (top[p].first < e.first) {
      for (size_t k = top.size() - 1; k > p; --k) top[k] = top[k - 1];
      top[p] = e;
      return;
    }
  }
}
}  // namespace

void SecTop::add(uint64_t sec, uint32_t v) {
  if (cur.first == 0 || sec != cur.second) {
    sec_insert(top, cur);
    cur = {0, sec};
  }
  cur.first = std::max(cur.first, v);
}

std::pair<uint32_t, uint32_t> SecTop::top2() const {
  std::array<std::pair<uint32_t, uint64_t>, 4> t = top;
  sec_insert(t, cur);
  const uint64_t i1 = t[0].second;
  uint32_t s2 = 0;
  for (size_t k = 1; k < t.size(); ++k) {
    const uint64_t d = t[k].second > i1 ? t[k].second - i1 : i1 - t[k].second;
    if (t[k].first > 0 && d >= 2) {
      s2 = t[k].first;
      break;
    }
  }
  return {t[0].first, s2};
}

std::optional<std::pair<uint32_t, uint32_t>> SecTop::isolated() const {
  const auto [s1, s2] = top2();
  if (s2 > 0 && s1 - s2 >= SPIKE_ISOLATED_US) return std::make_pair(s1, s2);
  return std::nullopt;
}

std::optional<std::pair<uint32_t, uint32_t>> spike_clip_us(const std::vector<std::pair<uint64_t, uint32_t>>& samples) {
  SecTop st;
  for (const auto& [t, r] : samples) st.add(t / 1000000, r);
  return st.isolated();
}

std::string spike_note(const LInput& in) {
  if (in.spikes.empty()) return std::string();
  std::string v;
  for (size_t i = 0; i < in.spikes.size(); ++i) {
    const auto& [s, top, c, n] = in.spikes[i];
    if (i) v += ", ";
    v += fmt("slot%u %.1f -> %.1f ms (%u samples)", unsigned(s), static_cast<double>(top) / 1000.0,
             static_cast<double>(c) / 1000.0, n);
  }
  return " | isolated spikes clipped: " + v;
}

// ------------------------------------------------------------------ l_input

LInput l_input(const std::vector<LMemberHist>& members, double history_s, uint32_t fill_max, bool spike) {
  LInput in;
  static const std::vector<HistSeg> no_prev;
  static const HistSeg no_cur;
  for (const LMemberHist& mh : members) {
    if (!mh.prev && !mh.cur) continue;  // neither a live session nor a parked history
    const std::vector<HistSeg>& prev = mh.prev ? *mh.prev : no_prev;
    const HistSeg& cur = mh.cur ? *mh.cur : no_cur;
    const HistEntry* last = nullptr;
    if (!cur.empty()) {
      last = &cur.back();
    } else if (!prev.empty() && !prev.back().empty()) {
      last = &prev.back().back();
    }
    if (!last) {
      in.span_ok = false;
      continue;
    }
    const uint64_t from = sat_sub(last->t_us, f2u(history_s * 1e6));
    std::vector<std::vector<const HistEntry*>> segs;
    auto take = [&](const HistSeg& seg) {
      std::vector<const HistEntry*> v;
      for (const HistEntry& x : seg)
        if (x.t_us >= from && x.rtt_us > 0) v.push_back(&x);
      if (!v.empty()) segs.push_back(std::move(v));
    };
    for (const HistSeg& seg : prev) take(seg);
    take(cur);
    const uint64_t first_t = segs.empty() ? 0 : segs.front().front()->t_us;
    const uint64_t last_t = segs.empty() ? 0 : segs.back().back()->t_us;
    size_t nsamp = 0;
    for (const auto& v : segs) nsamp += v.size();
    size_t nall = cur.size();
    for (const auto& g : prev) nall += g.size();
    in.members.emplace_back(mh.slot, nall, nsamp, static_cast<double>(sat_sub(last_t, first_t)) / 1e6);
    if (nsamp < 2 || sat_sub(last_t, first_t) < 5000000) in.span_ok = false;
    // L9: a short history clips an isolated spike to the member's maximum outside it
    std::optional<std::pair<uint32_t, uint32_t>> clip;
    if (spike) {
      std::vector<std::pair<uint64_t, uint32_t>> smp;
      smp.reserve(nsamp);
      for (const auto& v : segs)
        for (const HistEntry* x : v) smp.emplace_back(x->t_us, x->rtt_us);
      clip = spike_clip_us(smp);
      if (clip) {
        uint32_t n = 0;
        for (const auto& [t, r] : smp) n += r > clip->second ? 1 : 0;
        in.spikes.emplace_back(mh.slot, clip->first, clip->second, n);
      }
    }
    auto rtt = [&](const HistEntry& x) -> uint32_t { return clip ? std::min(x.rtt_us, clip->second) : x.rtt_us; };
    std::vector<std::pair<double, std::optional<double>>> rows;
    uint32_t fill_left = fill_max;  // R-1: lost-datagram rows this member may still add
    for (const auto& h : segs) {
      for (size_t w = 0; w + 1 < h.size(); ++w) {
        const HistEntry& a = *h[w];
        const HistEntry& b = *h[w + 1];
        const double ow = static_cast<double>(rtt(a)) / 2000.0;
        const double ta = static_cast<double>(a.t_us) / 1000.0 - ow;
        rows.emplace_back(ta, ow);
        in.all_rtt.push_back(static_cast<double>(rtt(a)) / 1000.0);
        const uint32_t gap = b.seq > a.seq ? b.seq - a.seq : 0;
        if (gap > 1 && gap < 100000 && gap - 1 <= fill_left) {
          fill_left -= gap - 1;
          const double tb = static_cast<double>(b.t_us) / 1000.0 - static_cast<double>(rtt(b)) / 2000.0;
          for (uint32_t k = 1; k < gap; ++k) {
            const double t = ta + (tb - ta) * static_cast<double>(k) / static_cast<double>(gap);
            rows.emplace_back(t, std::nullopt);
          }
        }
      }
      if (!h.empty()) {
        const HistEntry& x = *h.back();
        rows.emplace_back(static_cast<double>(x.t_us) / 1000.0 - static_cast<double>(rtt(x)) / 2000.0,
                          static_cast<double>(rtt(x)) / 2000.0);
      }
    }
    if (!rows.empty()) {
      const double t0 = rows[0].first;
      for (auto& r : rows) r.first -= t0;
      in.series.push_back(std::move(rows));
    }
  }
  return in;
}

// ------------------------------------------------------------------ compute_l

LDetail compute_l_detail(const LInput& input, uint32_t min, uint32_t max, size_t replay_rows_max) {
  LDetail d;
  for (const auto& s : input.series) d.rows += s.size();
  std::vector<double> r = input.all_rtt;
  std::stable_sort(r.begin(), r.end(), [](double a, double b) { return a < b; });
  auto q = [&](double p) -> double {
    if (r.empty()) return 0.0;
    size_t i = static_cast<size_t>(f2u(static_cast<double>(r.size()) * p));
    return r[std::min(i, r.size() - 1)];
  };
  auto clamp = [](uint32_t v, uint32_t lo, uint32_t hi) { return std::min(std::max(v, lo), hi); };
  if (input.series.empty() || r.empty()) {
    d.l = clamp(L_NO_HISTORY, min, max);
    d.branch = 0;
    return d;
  }
  if (!input.span_ok) {
    d.l = clamp(l_from_rtt_quantile(q(0.995)) + 1, min, max);
    d.branch = 1;
    return d;
  }
  if (d.rows > replay_rows_max) {
    // R-1c: more datagrams than a real lobby sends; no replay
    d.l = clamp(l_from_rtt_quantile(q(0.995)) + 1, min, max);
    d.branch = 3;
    return d;
  }
  const size_t n = std::min<size_t>(input.series.size(), 8);
  double secs = std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < n; ++i) {
    const double s = input.series[i].empty() ? 0.0 : input.series[i].back().first / 1000.0;
    secs = std::fmin(secs, s);
  }
  secs = std::fmax(secs, 1.0);
  const auto& series = input.series;
  auto mk = [&](uint32_t l) {
    ReplaySetup su;
    su.cfg.n = n;
    su.cfg.l = l;
    su.cfg.pacing = Pacing::Even;
    su.cfg.seconds = secs;
    su.cfg.phases = std::nullopt;
    su.cfg.seed = 7;
    su.cfg.delta_ms = 8.0;
    for (size_t i = 0; i < n; ++i) su.ups.push_back(std::make_unique<SeriesLink>(series[i], 0.0));
    for (size_t i = 0; i < n; ++i) su.downs.push_back(std::make_unique<SeriesLink>(series[i], 0.0));
    return su;
  };
  LRecommendation rec = recommend_l(mk, min, max);
  d.l = rec.l;
  d.branch = 2;
  d.met = rec.met_targets;
  d.per_l = rec.per_l;
  return d;
}

std::pair<uint32_t, std::string> compute_l_explained(const LInput& input, uint32_t min, uint32_t max) {
  return compute_l_explained_max(input, min, max, L_REPLAY_ROWS_MAX);
}

std::pair<uint32_t, std::string> compute_l_explained_max(const LInput& input, uint32_t min, uint32_t max,
                                                         size_t replay_rows_max) {
  std::vector<double> r = input.all_rtt;
  std::stable_sort(r.begin(), r.end(), [](double a, double b) { return a < b; });
  auto q = [&](double p) -> double {
    if (r.empty()) return 0.0;
    size_t i = static_cast<size_t>(f2u(static_cast<double>(r.size()) * p));
    return r[std::min(i, r.size() - 1)];
  };
  double min_span = std::numeric_limits<double>::infinity();
  for (const auto& s : input.series) min_span = std::fmin(min_span, s.empty() ? 0.0 : s.back().first / 1000.0);
  const std::string stats =
      fmt("[%s] %llu member series, history %.1f s (shortest), %llu RTT samples, RTT p50 %.1f / p99 %.1f / p99.5 %.1f / "
          "max %.1f ms",
          members_str(input).c_str(), ull(input.series.size()), std::isfinite(min_span) ? min_span : 0.0, ull(r.size()), q(0.5),
          q(0.99), q(0.995), r.empty() ? 0.0 : r.back());
  const LDetail d = compute_l_detail(input, min, max, replay_rows_max);
  if (d.branch == 0) return {d.l, fmt("no history: conservative default L=%u (%s)", d.l, stats.c_str())};
  if (d.branch == 1)
    return {d.l, fmt("history < 5 s: RTT-quantile rule p99.5 + 1 frame -> L=%u (%s)", d.l, stats.c_str())};
  if (d.branch == 3)
    return {d.l, fmt("history of %llu rows > %llu (R-1c, no replay): RTT-quantile rule p99.5 + 1 frame -> L=%u (%s)",
                     ull(d.rows), ull(replay_rows_max), d.l, stats.c_str())};
  const bool partial = min_span < 59.0;
  std::string per;
  for (size_t i = 0; i < d.per_l.size(); ++i) {
    if (i) per += " ";
    per += fmt("L%u:%.2f%%/%.2f%%", std::get<0>(d.per_l[i]), std::get<1>(d.per_l[i]) * 100.0,
               std::get<2>(d.per_l[i]) * 100.0);
  }
  return {d.l, fmt("replay of %s history (targets ticks >= 99.5 %%, P(loop > L*F) <= 0.5 %%; %s) -> L=%u (%s; %s)",
                   partial ? "the partial (< 60 s)" : "60 s of",
                   d.met ? "met" : "not met under L_MAX: the game waits instead", d.l, per.c_str(), stats.c_str())};
}

uint32_t compute_l(const LInput& input, uint32_t min, uint32_t max) { return compute_l_detail(input, min, max).l; }

// ------------------------------------------------------------------ session rule

void SlotSessHist::add(uint64_t now, uint32_t rtt_us, bool in_match) {
  const uint64_t dt = sat_sub(now, last_us);
  uint64_t w = (last_us == 0 || dt > SESS_GAP_RESET_US) ? 0 : std::min(dt, SESS_WEIGHT_CAP_US);
  if (in_match && last_us != 0) {   // C-ISTEK (relay.rs SlotSessHist::add)
    if (dt >= SESS_STALL_US) {
      stall_until_us = now + SESS_STALL_HOLD_US;
      if (stalls != UINT32_MAX) ++stalls;
    }
    if (now < stall_until_us) w = 0;
  }
  last_us = now;
  ++samples;
  if (w == 0) return;
  const size_t b = std::min<size_t>(rtt_us / 1000, SESS_BUCKETS - 1);
  w_us[b] += w;
  total_us += w;
  if (in_match) match_us += w;
  // L9: the second's highest bucket
  sec.add(now / 1000000, static_cast<uint32_t>(b) + 1);
}

std::pair<double, double> SlotSessHist::sec_top2_ms() const {
  const auto [s1, s2] = sec.top2();
  return {static_cast<double>(s1), static_cast<double>(s2)};
}

double SlotSessHist::spike_tail_ms(double p) const {
  const double q = quantile_ms(p);
  const auto [s1, s2] = sec_top2_ms();
  if (s2 > 0.0 && (s1 - s2) * 1000.0 >= static_cast<double>(SPIKE_ISOLATED_US) && q > s2)
    return quantile_below_ms(p, static_cast<size_t>(s2));
  return q;
}

double SlotSessHist::quantile_ms(double p) const { return quantile_below_ms(p, SESS_BUCKETS); }

double SlotSessHist::quantile_below_ms(double p, size_t nb) const {
  const size_t n = std::min(nb, SESS_BUCKETS);
  uint64_t total = total_us;
  if (nb < SESS_BUCKETS) {
    total = 0;
    for (size_t b = 0; b < n; ++b) total += w_us[b];
  }
  if (total == 0) return 0.0;
  const double pc = std::min(std::max(p, 0.0), 1.0);
  const uint64_t target = f2u(std::ceil(static_cast<double>(total) * pc));
  uint64_t acc = 0;
  for (size_t b = 0; b < n; ++b) {
    acc += w_us[b];
    if (acc >= std::max<uint64_t>(target, 1)) return static_cast<double>(b + 1);
  }
  return static_cast<double>(n);
}

std::optional<std::pair<uint32_t, std::string>> session_l(const std::vector<SessMember>& members, uint32_t min,
                                                          uint32_t max) {
  if (members.empty()) return std::nullopt;
  double shortest_total = std::numeric_limits<double>::infinity();
  double room_match = 0.0;
  for (const auto& m : members) {
    shortest_total = std::fmin(shortest_total, m.total_s);
    room_match = std::fmax(room_match, m.match_s);
  }
  const double k = shortest_total < 20.0 ? 2.0 : (room_match < 60.0 ? 1.5 : 1.0);
  double worst = 0.0;
  std::string parts;
  for (size_t i = 0; i < members.size(); ++i) {
    const auto& m = members[i];
    const double eff = m.p50_ms + k * std::fmax(m.q_ms - m.p50_ms, 0.0);
    worst = std::fmax(worst, eff);
    if (i) parts += " ";
    parts += fmt("slot%u:p50 %.0f/p99.5 %.0f ms@%.0fs (%.0fs match)", unsigned(m.slot), m.p50_ms, m.q_ms, m.total_s,
                 m.match_s);
  }
  const uint32_t raw = l_from_rtt_quantile_uncapped(worst);
  const uint32_t hi = std::min(max, L_MAX);
  const uint32_t l = std::min(std::max(raw, min), hi);
  return std::make_pair(l, fmt("session p99.5, margin x%s -> %.0f ms -> L=%u%s [%s]", disp(k).c_str(), worst, l,
                               raw > l ? fmt(" (wants %u, capped)", raw).c_str() : "", parts.c_str()));
}

void SessHistStore::note(uint64_t now, const std::string& name, uint8_t slot, uint32_t rtt_us, bool in_ds) {
  if (slot >= 8 || rtt_us == 0) return;
  if (!rooms_.count(name)) {
    for (auto it = rooms_.begin(); it != rooms_.end();) {
      if (sat_sub(now, it->second.last_us) > SESS_TTL_US) {
        it = rooms_.erase(it);
      } else {
        ++it;
      }
    }
    while (rooms_.size() >= SESS_ROOMS_MAX) {
      auto oldest = std::min_element(rooms_.begin(), rooms_.end(),
                                     [](const auto& a, const auto& b) { return a.second.last_us < b.second.last_us; });
      rooms_.erase(oldest);
    }
    rooms_[name] = RoomSessHist{};
  }
  RoomSessHist& h = rooms_[name];
  h.last_us = now;
  if (!h.slots[slot]) h.slots[slot] = SlotSessHist{};
  h.slots[slot]->add(now, rtt_us, in_ds);
}

std::optional<std::pair<uint32_t, std::string>> SessHistStore::rule(uint64_t now, const std::string& name,
                                                                    const std::vector<uint8_t>& slots, uint32_t min,
                                                                    uint32_t max, bool spike_filter,
                                                                    std::string* left_out_note) const {
  auto it = rooms_.find(name);
  if (it == rooms_.end()) return std::nullopt;
  const RoomSessHist& h = it->second;
  if (sat_sub(now, h.last_us) > SESS_TTL_US) return std::nullopt;
  // L9: a short history leaves a member's isolated spike out
  const bool spike = spike_filter && short_history(now, name, slots);
  std::vector<SessMember> ms;
  std::string left_out;
  for (uint8_t slot : slots) {
    if (slot >= 8 || !h.slots[slot]) continue;
    const SlotSessHist& sh = *h.slots[slot];
    if (sh.total_us < 2000000) continue;
    const double q = sh.quantile_ms(SESS_Q);
    const double q_ms = spike ? sh.spike_tail_ms(SESS_Q) : q;
    if (q_ms < q)
      left_out += fmt("%sslot%u p99.5 %.0f -> %.0f ms", left_out.empty() ? "" : ", ", unsigned(slot), q, q_ms);
    ms.push_back(SessMember{slot, sh.quantile_ms(0.5), q_ms, static_cast<double>(sh.total_us) / 1e6,
                            static_cast<double>(sh.match_us) / 1e6});
  }
  auto r = session_l(ms, min, max);
  if (!r) return std::nullopt;
  if (left_out_note) *left_out_note = left_out;
  return std::make_pair(r->first, fmt("match %u of this lobby room: %s", h.ds_opens + 1, r->second.c_str()));
}

bool SessHistStore::steady(uint64_t now, const std::string& name, const std::vector<uint8_t>& slots, double ms) const {
  auto it = rooms_.find(name);
  if (it == rooms_.end() || slots.empty()) return false;
  const RoomSessHist& h = it->second;
  if (sat_sub(now, h.last_us) > SESS_TTL_US) return false;
  for (uint8_t slot : slots) {
    if (slot >= 8 || !h.slots[slot] || h.slots[slot]->total_us < 2000000) return false;
    const SlotSessHist& sh = *h.slots[slot];
    if (!(sh.quantile_ms(SESS_Q) - sh.quantile_ms(0.5) < ms)) return false;
  }
  return true;
}

bool SessHistStore::short_history(uint64_t now, const std::string& name, const std::vector<uint8_t>& slots) const {
  auto it = rooms_.find(name);
  if (it == rooms_.end()) return true;
  const RoomSessHist& h = it->second;
  if (sat_sub(now, h.last_us) > SESS_TTL_US) return true;
  double shortest = std::numeric_limits<double>::infinity(), room_match = 0.0;
  bool any = false;
  for (uint8_t slot : slots) {
    if (slot >= 8 || !h.slots[slot]) continue;
    const SlotSessHist& sh = *h.slots[slot];
    if (sh.total_us < 2000000) continue;
    any = true;
    shortest = std::fmin(shortest, static_cast<double>(sh.total_us) / 1e6);
    room_match = std::fmax(room_match, static_cast<double>(sh.match_us) / 1e6);
  }
  if (!any) return true;
  // lcap.rs margin_k > 1 (session_l's k)
  return shortest < 20.0 || room_match < 60.0;
}

void SessHistStore::on_ds_open(const std::string& name) {
  auto it = rooms_.find(name);
  if (it != rooms_.end()) ++it->second.ds_opens;
}

std::optional<uint32_t> SessHistStore::ds_opens(const std::string& name) const {
  auto it = rooms_.find(name);
  if (it == rooms_.end()) return std::nullopt;
  return it->second.ds_opens;
}

const RoomSessHist* SessHistStore::get(const std::string& name) const {
  auto it = rooms_.find(name);
  return it == rooms_.end() ? nullptr : &it->second;
}

// ------------------------------------------------------------------ policy

LPolicy LPolicy::automatic(uint32_t max) {
  LPolicy p;
  p.fixed = false;
  p.min = L_MIN;
  p.max = std::min(std::max(max, L_MIN), L_MAX);
  p.history_s = 60.0;
  return p;
}

std::string LPolicy::debug() const {
  if (fixed) return fmt("Fixed(%u)", l);
  return fmt("Auto { min: %u, max: %u, history_s: %s }", min, max,
             history_s == std::floor(history_s) ? fmt("%.1f", history_s).c_str() : fmt("%g", history_s).c_str());
}

bool parse_l_policy(const std::optional<std::string>& l, uint32_t l_max, LPolicy* out, std::string* err) {
  if (l_max < L_MIN || l_max > L_MAX) {
    if (err) *err = fmt("--l-max must be in %u..=%u (150 ms ceiling)", L_MIN, L_MAX);
    return false;
  }
  if (!l) {
    *out = LPolicy::automatic(l_max);  // the default policy is automatic
    return true;
  }
  if (*l == "auto") {
    *out = LPolicy::automatic(l_max);
    return true;
  }
  // Rust u32::from_str: optional '+', decimal digits only
  const std::string& x = *l;
  size_t i = (!x.empty() && x[0] == '+') ? 1 : 0;
  bool okd = i < x.size();
  uint64_t v = 0;
  for (; i < x.size() && okd; ++i) {
    if (x[i] < '0' || x[i] > '9') {
      okd = false;
      break;
    }
    v = v * 10 + static_cast<uint64_t>(x[i] - '0');
    if (v > 0xFFFFFFFFull) okd = false;
  }
  if (okd && v >= L_MIN && v <= L_MAX) {
    *out = LPolicy::fixed_l(static_cast<uint32_t>(v));
    return true;
  }
  if (err) *err = fmt("--l must be auto or %u..=%u (150 ms ceiling)", L_MIN, L_MAX);
  return false;
}

// ------------------------------------------------------------------ the choice (Relay::choose_l)

std::pair<uint32_t, std::string> AutoL::choose_m5(uint64_t now, LRoomCache& rc, const LMembers& members,
                                                  const std::function<LInput(bool)>& input, bool spike) {
  const LPolicy& p = cfg.policy;
  if (p.fixed) return {std::min(std::max(p.l, 1u), 16u), fmt("fixed --l %u", p.l)};
  const bool full = rc.cached_full;
  const bool same = rc.cached_members == members;
  std::optional<LInput> fresh;
  if (rc.cached_l) {
    const uint32_t l = rc.cached_l->first;
    const uint64_t at = rc.cached_l->second;
    if (!same && full) ++counters.auto_l_cache_member_miss;
    if (full && same && sat_sub(now, at) <= 30000000) {
      fresh = input(spike);
      // L9: a short history with an isolated spike computes now
      if (fresh->spikes.empty()) {
        ++counters.auto_l_cached;
        counters.auto_l_last = l;
        std::string why = fmt("auto (background result %.1f s old): %s | history now [%s]",
                              static_cast<double>(sat_sub(now, at)) / 1e6, rc.cached_why.c_str(),
                              members_str(*fresh).c_str());
        counters.auto_l_why = why;
        return {l, why};
      }
    }
  }
  const auto t0 = std::chrono::steady_clock::now();
  const LInput in = fresh ? std::move(*fresh) : input(spike);
  auto r = compute_l_explained_max(in, p.min, max_for(rc), cfg.l_replay_rows_max);   // v3.1 LCAP: the room's ceiling
  ++counters.auto_l_runs;
  counters.auto_l_last = r.first;
  counters.auto_l_ms_last = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::string why = "auto (computed now): " + r.second + spike_note(in);
  counters.auto_l_why = why;
  return {r.first, why};
}

std::pair<uint32_t, std::string> AutoL::choose_m5_open(uint64_t now, LRoomCache& rc, const LMembers& members,
                                                       const std::function<LInput(bool)>& input, bool spike) {
  if (cfg.policy.fixed) return choose_m5(now, rc, members, input, spike);
  if (rc.l_open_last) {
    const uint64_t age = sat_sub(now, rc.l_open_last->at_us);
    // EQ-1: a changed member list shortens the reuse interval
    const uint64_t reuse_us = rc.l_open_last->members == members ? cfg.l_open_min_us : std::min(cfg.l_open_min_us, L_OPEN_CHANGED_MIN_US);
    if (age < reuse_us) {
      const uint32_t l = rc.l_open_last->l;
      std::string why = fmt("auto (DS_OPEN %.1f s after this room's previous choice, reused: one per %llu s, R-1b): ",
                            static_cast<double>(age) / 1e6,
                            static_cast<unsigned long long>(cfg.l_open_min_us / 1000000)) +
                        rc.l_open_last->why;
      counters.auto_l_last = l;
      counters.auto_l_why = why;
      return {l, why};
    }
  }
  auto r = choose_m5(now, rc, members, input, spike);
  rc.l_open_last = LRoomCache::OpenChoice{now, r.first, r.second, members};
  return r;
}

std::pair<uint32_t, std::string> AutoL::choose(uint64_t now, LRoomCache& rc, const std::string& room_name,
                                               const LMembers& members, const std::function<LInput(bool)>& input) {
  std::vector<uint8_t> slots;
  for (const auto& m : members) slots.push_back(m.first);
  // L9: while the session history is short, the M5 history leaves isolated spikes out too
  const bool spike = cfg.l_spike_filter && sess.short_history(now, room_name, slots);
  auto [l0, why0] = choose_m5_open(now, rc, members, input, spike);
  const LPolicy& p = cfg.policy;
  if (p.fixed) return {l0, why0};
  if (!cfg.l_session) {
    std::string why = "legacy (--l-policy legacy): " + why0;
    counters.auto_l_why = why;
    return {l0, why};
  }
  uint32_t l;
  std::string why, left_out;
  const uint32_t pmax = max_for(rc);   // v3.1 LCAP: the room's ceiling
  if (auto sr = sess.rule(now, room_name, slots, p.min, pmax, cfg.l_spike_filter, &left_out)) {
    l = std::min(std::max(std::max(l0, sr->first), p.min), pmax);
    why = fmt("session policy: L=%u = max(session %u, M5 rule %u) | session: %s | M5: %s", l, sr->first, l0,
              sr->second.c_str(), why0.c_str());
  } else {
    l = l0;
    why = fmt("session policy: L=%u (no session history yet: M5 rule) | M5: %s", l0, why0.c_str());
  }
  const auto opens = sess.ds_opens(room_name);
  const bool first = !opens || *opens == 0;
  const uint32_t max = std::min(pmax, L_MAX);
  if (first && cfg.l_first_step > 0 && l > L_MIN && l < max) {
    if (sess.steady(now, room_name, slots, cfg.l_first_steady_ms)) {   // 3.7 N-GECIKME
      why = fmt("first game, steady links: L=%u | %s", l, why.c_str());
    } else {
      const uint32_t l2 = std::min(l + cfg.l_first_step, max);
      why = fmt("first game +%u: L=%u | %s", l2 - l, l2, why.c_str());
      l = l2;
    }
  }
  // L9: first, so the event log's cut keeps it
  if (!left_out.empty()) why = "isolated spikes left out (" + left_out + ") | " + why;
  counters.auto_l_last = l;
  counters.auto_l_why = why;
  return {l, why};
}

std::optional<LJob> AutoL::take_job(uint64_t now, uint32_t room, LRoomCache& rc, bool eligible,
                                    const LMembers& members, const std::function<LInput()>& input, size_t rows_bound) {
  if (cfg.policy.fixed || !cfg.async_l) return std::nullopt;
  if (!eligible || now < rc.last_l_job + 10000000) return std::nullopt;
  // R-1c: one job per room at a time (asked again at the next poll)
  if (l_jobs_out.count(room)) return std::nullopt;
  // R1B-DOS-1 (3.5): the row budget is checked on an upper bound BEFORE the input is built
  {
    size_t out0 = 0;
    for (const auto& [id, n] : l_jobs_out) out0 += n;
    rc.last_l_job = now;
    const size_t sum0 = rows_bound > SIZE_MAX - out0 ? SIZE_MAX : out0 + rows_bound;
    if (out0 > 0 && sum0 > cfg.l_job_rows_max) return std::nullopt;  // counts as asked: next try in 10 s
  }
  LJob job;
  job.room = room;
  job.input = input();
  bool full = job.input.span_ok && !job.input.members.empty();
  for (const auto& m : job.input.members) full = full && std::get<3>(m) >= 59.0;
  // R-1c: the jobs out hold at most cfg.l_job_rows_max rows (any one job fits alone)
  size_t rows = 0, out = 0;
  for (const auto& s : job.input.series) rows += s.size();
  for (const auto& [id, n] : l_jobs_out) out += n;
  rc.last_l_job = now;
  const size_t sum = rows > SIZE_MAX - out ? SIZE_MAX : out + rows;  // saturating_add
  if (out > 0 && sum > cfg.l_job_rows_max) return std::nullopt;
  rc.last_job_full = {now, full};
  rc.last_job_members = members;
  l_jobs_out[room] = rows;
  job.min = cfg.policy.min;
  job.max = max_for(rc);   // v3.1 LCAP: the room's ceiling
  job.at_us = now;
  job.replay_rows_max = cfg.l_replay_rows_max;
  return job;
}

void AutoL::set_result(LRoomCache& rc, uint32_t l, uint64_t at_us, double ms, std::string why) {
  rc.cached_why = std::move(why);
  rc.cached_full = rc.last_job_full.first == at_us && rc.last_job_full.second;
  rc.cached_members = rc.last_job_full.first == at_us ? rc.last_job_members : LMembers{};
  rc.cached_l = std::make_pair(l, at_us);
  ++counters.auto_l_runs;
  counters.auto_l_ms_last = ms;
}

// ------------------------------------------------------------------ worker

AutoLWorker::AutoLWorker(std::function<void()> on_start) : on_start_(std::move(on_start)), th_([this] { loop(); }) {}

AutoLWorker::~AutoLWorker() {
  {
    std::lock_guard<std::mutex> g(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (th_.joinable()) th_.join();
}

void AutoLWorker::submit(LJob job) {
  {
    std::lock_guard<std::mutex> g(mu_);
    jobs_.push_back(std::move(job));
  }
  cv_.notify_one();
}

std::vector<AutoLWorker::Result> AutoLWorker::take_results() {
  std::lock_guard<std::mutex> g(mu_);
  std::vector<Result> r;
  r.swap(results_);
  return r;
}

void AutoLWorker::loop() {
  if (on_start_) {
    on_start_();  // commit 7: the Switch pins this thread (core, priority); nothing else differs
  } else {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, 0, 10);  // this thread (Linux: per-thread nice)
#endif
  }
  for (;;) {
    LJob job;
    {
      std::unique_lock<std::mutex> lk(mu_);
      cv_.wait(lk, [this] { return stop_ || !jobs_.empty(); });
      if (stop_) return;
      job = std::move(jobs_.front());
      jobs_.pop_front();
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto r = compute_l_explained_max(job.input, job.min, job.max, job.replay_rows_max);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> g(mu_);
    results_.push_back(Result{job.room, r.first, job.at_us, ms, std::move(r.second)});
  }
}

}  // namespace lansrv
