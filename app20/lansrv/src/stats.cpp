// app20/lansrv/src/stats.cpp -- see stats.h (stats.rs Hist).
#include "stats.h"

#include <algorithm>
#include <cmath>

namespace lansrv {

namespace {
constexpr uint64_t LIN = 1024, LIN_RES = 8, SUB = 64;

size_t idx(uint64_t v) {
  if (v < LIN) return static_cast<size_t>(v / LIN_RES);
  uint64_t e = 63;
  while (!(v >> e)) --e;  // >= 10
  const uint64_t sub = (v >> (e - 6)) & (SUB - 1);
  return static_cast<size_t>(LIN / LIN_RES + (e - 10) * SUB + sub);
}

uint64_t upper(size_t i) {
  const uint64_t k0 = i, lin_n = LIN / LIN_RES;
  if (k0 < lin_n) return (k0 + 1) * LIN_RES - 1;
  const uint64_t k = k0 - lin_n, e = 10 + k / SUB, sub = k % SUB;
  const uint64_t base = (1ull << e) + (sub << (e - 6));
  return base + (1ull << (e - 6)) - 1;
}
}  // namespace

Hist::Hist() : counts_(LIN / LIN_RES + 54 * SUB, 0) {}

void Hist::add(uint64_t v) {
  ++counts_[std::min(idx(v), counts_.size() - 1)];
  ++n_;
  sum_ += static_cast<long double>(v);
  min_ = std::min(min_, v);
  max_ = std::max(max_, v);
}

uint64_t Hist::quantile(double q) const {
  if (n_ == 0) return 0;
  const uint64_t target = std::min<uint64_t>(std::max<uint64_t>(static_cast<uint64_t>(std::ceil(q * double(n_))), 1), n_);
  uint64_t acc = 0;
  for (size_t i = 0; i < counts_.size(); ++i) {
    acc += counts_[i];
    if (acc >= target) return std::min(upper(i), max_);
  }
  return max_;
}

HistSummary Hist::summary() const {
  HistSummary s;
  s.count = n_;
  s.min = n_ == 0 ? 0 : min_;
  s.mean = n_ == 0 ? 0.0 : static_cast<double>(sum_ / static_cast<long double>(n_));
  s.p50 = quantile(0.50);
  s.p90 = quantile(0.90);
  s.p99 = quantile(0.99);
  s.p999 = quantile(0.999);
  s.max = max_;
  return s;
}

}  // namespace lansrv
