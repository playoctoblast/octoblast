// app20/lansrv/src/replaysim.h -- discrete-event replay of per-station latency series through the real
// sequencer, the core of automatic L (ruling 69 F4; docs/V3_LANSRV.md commit 3).
//
// Port of net/blt2-net/src/replaysim.rs (PLAN §3.6 "Choosing L"): every station steps on its own timer (one
// Step per frame, or two Steps 1.5 ms apart every 2 frames); a Step consumes set g if it has arrived and sends
// input g, which the sequencer places in set g + L; otherwise the frame stalls. The server composes when the last
// input of a set arrives. Links deliver in order per direction.
//
// Floating point: the same IEEE operations in the same order as the Rust code, compiled without FMA contraction
// (CMakeLists.txt), so SeriesLink replays (the only kind automatic L uses) give bit-identical results on every
// platform (vectors/autol.txt, ctest lansrv_autol). SynthLink draws exponential jitter through std::log, so its
// results match Rust only where both use the same libm (the synth vectors are checked on Apple platforms only).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "rng.h"

namespace lansrv {

double frame_ms();

// One direction of one station's link.
class DelayModel {
 public:
  virtual ~DelayModel() = default;
  // Arrival time of a packet sent at t (ms), in order per direction.
  virtual double arrival(double t) = 0;
  // Instantaneous one-way delay at t for the loop criterion.
  virtual double sample_delay(double t) = 0;
};

// cseq_sim.py `Link`: base + exponential jitter + Poisson outages with hold-and-release.
class SynthLink final : public DelayModel {
 public:
  SynthLink(Rng& rng, double base, double jit, double outage_rate_hz, std::pair<double, double> dur_ms,
            double horizon_ms);
  const std::vector<std::pair<double, double>>& outages() const { return outages_; }
  void set_outages(std::vector<std::pair<double, double>> o) { outages_ = std::move(o); }
  double arrival(double t) override;
  double sample_delay(double t) override;

 private:
  double raw(double t);
  double base_, jit_;
  std::vector<std::pair<double, double>> outages_;
  double last_ = 0.0;
  Rng rng_;
};

// A measured series: (send time ms, one-way delay ms or nullopt = lost), sorted by time. A lost sample means the
// data waits for the next datagram that got through.
using Sample = std::pair<double, std::optional<double>>;
class SeriesLink final : public DelayModel {
 public:
  SeriesLink(const std::vector<Sample>& samples, double offset_ms);
  double span_ms() const { return span_; }
  double arrival(double t) override;
  double sample_delay(double t) override;

 private:
  double map(double t) const;
  double delay_series(double x) const;
  std::vector<double> t_;
  std::vector<std::optional<double>> d_;
  // R-1b: next_ok_[k] is the first index >= k whose sample got through (NO_SAMPLE: none up to the end), so a lookup
  // that lands on a lost sample is O(1) instead of a scan through the run of lost samples (a relay history can hold
  // a run of up to L_FILL_MAX of them); the same sample and arithmetic as the scan (replaysim.rs, bit for bit).
  std::vector<size_t> next_ok_;
  double period_, last_ = 0.0, offset_, span_;
};

enum class Pacing : uint8_t { Even, Paired };

struct ReplayCfg {
  size_t n = 1;
  uint32_t l = 2;
  Pacing pacing = Pacing::Even;
  double seconds = 1.0;
  std::optional<std::vector<double>> phases;  // nullopt: uniform in [0, 2F) from the seed
  uint64_t seed = 7;
  double delta_ms = 8.0;  // local delay of the loop criterion
};

struct ReplayResult {
  uint32_t l = 0;
  size_t n = 0;
  double frames = 0;
  std::vector<uint64_t> ticks;
  double speed_min = 0, speed_mean = 0, ticks_per_s_min = 0;
  uint64_t stall_hist[7] = {0, 0, 0, 0, 0, 0, 0};  // runs of 1, 2, 3-5, 6-10, 11-30, 31-60, 61+ frames
  uint64_t stall_frames = 0, longest_stall = 0;
  double p_loop_exceed = 0;  // fraction of frames where max over stations of the loop > L*F
  uint64_t sets_composed = 0, seq_asserts = 0;
};

using Links = std::vector<std::unique_ptr<DelayModel>>;
ReplayResult run(const ReplayCfg& cfg, Links& ups, Links& downs);

struct LRecommendation {
  uint32_t l = 0;
  bool met_targets = false;  // false: no L met them; the smallest L within 0.5 % of the best speed
  std::vector<std::tuple<uint32_t, double, double>> per_l;  // (L, speed_min, p_loop_exceed), ascending L
};

struct ReplaySetup {
  ReplayCfg cfg;
  Links ups, downs;
};
// PLAN §3.6: the smallest L in [lmin, lmax] with speed >= 99.5 % and P(loop > L*F) <= 0.5 % (binary search;
// both are monotone in L); if none qualifies, the smallest L whose speed is within 0.5 % of the speed at lmax.
LRecommendation recommend_l(const std::function<ReplaySetup(uint32_t)>& mk, uint32_t lmin, uint32_t lmax);

}  // namespace lansrv
