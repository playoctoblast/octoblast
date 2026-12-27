// app20/lansrv/src/stats.h -- log-linear latency histogram of the in-process LAN server (port of
// net/blt2-net/src/stats.rs Hist/HistSummary: 8 us resolution below 1 ms, 64 sub-buckets per power of two above;
// quantiles are the upper bound of the bucket, capped at the maximum). The relay's added-latency and processing
// histograms (relay_core.h), written by blt2-lansrv --stats-json in blt2-server's shape.
#pragma once

#include <cstdint>
#include <vector>

namespace lansrv {

struct HistSummary {
  uint64_t count = 0, min = 0;
  double mean = 0;
  uint64_t p50 = 0, p90 = 0, p99 = 0, p999 = 0, max = 0;
};

class Hist {
 public:
  Hist();
  void add(uint64_t v);
  uint64_t count() const { return n_; }
  uint64_t quantile(double q) const;
  HistSummary summary() const;

 private:
  std::vector<uint64_t> counts_;
  uint64_t n_ = 0;
  long double sum_ = 0;
  uint64_t min_ = UINT64_MAX, max_ = 0;
};

}  // namespace lansrv
