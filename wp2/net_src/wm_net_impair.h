// wm_net_impair.h -- per-direction network impairment for the runner-side
// client "wmnet" (bomberman-lt2 PLAN §4.1 "Impairment for tests":
// NDS_WMNET_SIM). C++ port of net/blt2-net/src/impair.rs + rng.rs with the
// same spec syntax, so one spec string means the same in the Rust tools
// (netprobe --sim, blt2-server --sim) and in a runner.
//
// Spec: comma-separated key=value; the plan's call forms ge(p,r) and
// outage(period,len) are accepted too.
//
//   delay=MS            base one-way delay
//   jitter=MS           uniform +-MS per packet (independent, so it can reorder)
//   jitter_exp=MS       exponential jitter with mean MS
//   fifo=1              keep order (delivery = max(previous, t))
//   loss=P              Bernoulli loss
//   ge=P:R              Gilbert-Elliott, P(G->B)=P, P(B->G)=R, 100% loss in B
//   geloss=AVG:BURST    GE from mean loss AVG and mean burst length BURST
//   reorder=P:MS        with probability P add MS extra delay
//   dup=P               duplicate with probability P
//   outage=PERIOD_MS:LEN_MS[:hold]   one outage of LEN every PERIOD (random
//                       phase); packets dropped, or with :hold held until the
//                       end of the window and then released together
//   poutage=HZ:MIN_MS:MAX_MS[:hold]  Poisson outages
//   seed=N              RNG seed (default: 1 + the runner's slot)
// C++-only shorthands (documented in m3a/TRANSPORT_REPORT.md):
//   freeze=PERIOD_MS:LEN_MS          = outage=PERIOD_MS:LEN_MS:hold
//                                      (e.g. freeze=20000:300: a 300 ms freeze
//                                      every 20 s)
//   wifi524[=LEN_MS]                 = outage=524.288:LEN_MS:hold, LEN
//                                      default 120: the periodic 512 TU radio
//                                      impairment measured in E1 with
//                                      Bluetooth/AirDrop on (m0/E1_LATENCY.md)
//
// Both directions of a client built from the same outage schedule and seed
// share their outage windows (a Wi-Fi dropout hits both legs at once).
//
// Single-threaded: owned by the client's network thread.
#pragma once

#include <cstdint>
#include <map>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace wmnet {

// xoshiro256** seeded by SplitMix64 (same streams as the Rust crate::rng).
class Rng {
public:
    explicit Rng(uint64_t seed);
    static Rng derive(uint64_t seed, uint64_t label);
    uint64_t next_u64();
    double f64();  // [0,1)
    bool chance(double p) { return p > 0.0 && f64() < p; }
    double uniform(double lo, double hi) { return lo + (hi - lo) * f64(); }
    uint64_t below(uint64_t n) { return n == 0 ? 0 : next_u64() % n; }
    double exp(double mean);

private:
    uint64_t s_[4];
};

struct ImpairConfig {
    enum class Sched { None, Periodic, Poisson };
    uint64_t delay_us = 0;
    uint64_t jitter_us = 0;
    uint64_t jitter_exp_us = 0;
    bool fifo = false;
    double loss = 0.0;
    bool ge = false;
    double ge_p = 0.0, ge_r = 0.0;
    bool reorder = false;
    double reorder_p = 0.0;
    uint64_t reorder_us = 0;
    double dup = 0.0;
    Sched outage = Sched::None;
    uint64_t period_us = 0, len_us = 0;      // Periodic
    double rate_hz = 0.0;                    // Poisson
    uint64_t min_us = 0, max_us = 0;         // Poisson
    bool hold = false;                       // outage mode: hold instead of drop
    uint64_t seed = 1;
    bool seed_given = false;

    bool is_noop() const;
    // Returns false with *err on a malformed spec. "" = no impairment.
    static bool parse(const std::string& spec, ImpairConfig* out, std::string* err);
    std::string describe() const;
};

struct ImpairStats {
    uint64_t submitted = 0, delivered = 0, lost_random = 0, lost_ge = 0, lost_outage = 0;
    uint64_t held_outage = 0, duplicated = 0, reordered = 0, outages = 0;
};

class OutagePlan {
public:
    OutagePlan() = default;
    OutagePlan(const ImpairConfig& cfg, uint64_t seed);
    // If t is inside an outage, its end time (else 0).
    uint64_t in_outage(uint64_t t);

private:
    void extend_to(uint64_t t);
    ImpairConfig::Sched sched_ = ImpairConfig::Sched::None;
    uint64_t period_us_ = 0, len_us_ = 0, min_us_ = 0, max_us_ = 0;
    double rate_hz_ = 0;
    std::vector<std::pair<uint64_t, uint64_t>> windows_;
    uint64_t next_gen_ = UINT64_MAX;
    Rng rng_{1};
};

// One direction: packets go in with submit(), come out of pop_due() at their
// delivery time.
class Impairer {
public:
    Impairer() = default;
    explicit Impairer(const ImpairConfig& cfg);
    bool active() const { return active_; }
    const ImpairConfig& config() const { return cfg_; }
    void submit(uint64_t now, std::vector<uint8_t> pkt);
    // Earliest delivery time, or UINT64_MAX.
    uint64_t next_due() const;
    void pop_due(uint64_t now, std::vector<std::vector<uint8_t>>* out);
    size_t in_flight() const { return heap_.size(); }
    ImpairStats stats;
    // Tests (M5 tick accounting): NDS_WMNET_SIM_LOG=file logs every link
    // silence this impairer makes -- "O <dir> <start_us> <end_us>" per
    // scheduled outage, "L <dir> <first_lost_us> <first_delivered_us>
    // <packets>" per Gilbert-Elliott burst -- in steady-clock microseconds
    // since its epoch (the clock of the layer C trace). `dir` = label.
    void set_label(char c) { label_ = c; }

private:
    void push(uint64_t t, std::vector<uint8_t> pkt);
    ImpairConfig cfg_;
    bool active_ = false;
    Rng rng_{1};
    bool ge_bad_ = false;
    uint64_t last_delivery_ = 0;
    uint64_t seq_ = 0;
    using Key = std::pair<uint64_t, uint64_t>;  // (time, seq)
    std::priority_queue<Key, std::vector<Key>, std::greater<Key>> heap_;
    std::map<uint64_t, std::vector<uint8_t>> store_;
    OutagePlan outage_;
    uint64_t last_outage_seen_ = 0;
    char label_ = '?';
    uint64_t burst_t0_ = 0, burst_pkts_ = 0;
};

}  // namespace wmnet
