// wm_net_impair.cpp -- see wm_net_impair.h (port of net/blt2-net/src/impair.rs).
#include "wm_net_impair.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace wmnet {

namespace {
uint64_t splitmix64(uint64_t* x) {
    *x += 0x9E3779B97F4A7C15ull;
    uint64_t z = *x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
}  // namespace

Rng::Rng(uint64_t seed) {
    uint64_t x = seed;
    for (int i = 0; i < 4; ++i) s_[i] = splitmix64(&x);
}

Rng Rng::derive(uint64_t seed, uint64_t label) {
    uint64_t x = seed ^ (label * 0xD6E8FEB86659FD93ull);
    (void)splitmix64(&x);
    return Rng(splitmix64(&x));
}

uint64_t Rng::next_u64() {
    uint64_t result = rotl(s_[1] * 5, 7) * 9;
    uint64_t t = s_[1] << 17;
    s_[2] ^= s_[0];
    s_[3] ^= s_[1];
    s_[1] ^= s_[2];
    s_[0] ^= s_[3];
    s_[2] ^= t;
    s_[3] = rotl(s_[3], 45);
    return result;
}

double Rng::f64() { return double(next_u64() >> 11) * (1.0 / double(1ull << 53)); }

double Rng::exp(double mean) {
    if (mean <= 0) return 0;
    double u = 1.0 - f64();
    return -std::log(u) * mean;
}

// ------------------------------------------------------------------ config

bool ImpairConfig::is_noop() const {
    return delay_us == 0 && jitter_us == 0 && jitter_exp_us == 0 && loss == 0.0 && !ge &&
           !reorder && dup == 0.0 && outage == Sched::None;
}

namespace {
std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> v;
    size_t a = 0;
    for (;;) {
        size_t b = s.find(c, a);
        v.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return v;
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
bool parse_f64(const std::string& v, double* out) {
    if (v.empty()) return false;
    char* end = nullptr;
    double x = std::strtod(v.c_str(), &end);
    if (!end || *end != 0 || !std::isfinite(x)) return false;
    *out = x;
    return true;
}
bool parse_ms(const std::string& v, uint64_t* out) {
    double x;
    if (!parse_f64(v, &x) || x < 0) return false;
    *out = uint64_t(std::llround(x * 1000.0));
    return true;
}
std::string replace_all(std::string s, const std::string& a, const std::string& b) {
    size_t p = 0;
    while ((p = s.find(a, p)) != std::string::npos) {
        s.replace(p, a.size(), b);
        p += b.size();
    }
    return s;
}
}  // namespace

bool ImpairConfig::parse(const std::string& spec, ImpairConfig* out, std::string* err) {
    ImpairConfig c;
    std::string norm = replace_all(replace_all(replace_all(spec, "ge(", "ge="), "outage(", "outage="),
                                   ")", "");
    std::vector<std::string> parts;
    for (std::string tok : split(norm, ',')) {
        tok = trim(tok);
        if (tok.empty()) continue;
        if (tok.find('=') == std::string::npos) {
            if (tok == "wifi524") {
                parts.push_back("wifi524=120");
                continue;
            }
            if (!parts.empty()) {
                parts.back() += ":" + tok;
                continue;
            }
            if (err) *err = "bad token '" + tok + "'";
            return false;
        }
        parts.push_back(tok);
    }
    auto fail = [err](const std::string& m) {
        if (err) *err = m;
        return false;
    };
    for (const std::string& p : parts) {
        size_t eq = p.find('=');
        std::string k = p.substr(0, eq), v = p.substr(eq + 1);
        std::vector<std::string> f = split(v, ':');
        if (k == "delay") {
            if (!parse_ms(v, &c.delay_us)) return fail("bad number '" + v + "'");
        } else if (k == "jitter") {
            if (!parse_ms(v, &c.jitter_us)) return fail("bad number '" + v + "'");
        } else if (k == "jitter_exp") {
            if (!parse_ms(v, &c.jitter_exp_us)) return fail("bad number '" + v + "'");
        } else if (k == "fifo") {
            c.fifo = v != "0";
        } else if (k == "loss") {
            if (!parse_f64(v, &c.loss)) return fail("bad number '" + v + "'");
        } else if (k == "ge") {
            if (f.size() != 2 || !parse_f64(f[0], &c.ge_p) || !parse_f64(f[1], &c.ge_r))
                return fail("ge=P:R");
            c.ge = true;
        } else if (k == "geloss") {
            double avg, burst;
            if (f.size() != 2 || !parse_f64(f[0], &avg) || !parse_f64(f[1], &burst))
                return fail("geloss=AVG:BURST");
            burst = std::max(burst, 1.0);
            double r = 1.0 / burst;
            double pp = avg >= 1.0 ? 1.0 : avg * r / (1.0 - avg);
            c.ge = true;
            c.ge_p = pp;
            c.ge_r = r;
        } else if (k == "reorder") {
            if (f.size() != 2 || !parse_f64(f[0], &c.reorder_p) || !parse_ms(f[1], &c.reorder_us))
                return fail("reorder=P:MS");
            c.reorder = true;
        } else if (k == "dup") {
            if (!parse_f64(v, &c.dup)) return fail("bad number '" + v + "'");
        } else if (k == "outage" || k == "freeze") {
            if (f.size() < 2 || !parse_ms(f[0], &c.period_us) || !parse_ms(f[1], &c.len_us))
                return fail(k + "=PERIOD_MS:LEN_MS" + (k == "outage" ? "[:hold]" : ""));
            c.outage = Sched::Periodic;
            c.hold = k == "freeze" || (f.size() > 2 && f[2] == "hold");
        } else if (k == "wifi524") {
            uint64_t len;
            if (!parse_ms(v, &len)) return fail("wifi524[=LEN_MS]");
            c.outage = Sched::Periodic;
            c.period_us = 524288;  // 512 TU
            c.len_us = len;
            c.hold = true;
        } else if (k == "poutage") {
            if (f.size() < 3 || !parse_f64(f[0], &c.rate_hz) || !parse_ms(f[1], &c.min_us) ||
                !parse_ms(f[2], &c.max_us))
                return fail("poutage=RATE_HZ:MIN_MS:MAX_MS[:hold]");
            c.outage = Sched::Poisson;
            c.hold = f.size() > 3 && f[3] == "hold";
        } else if (k == "seed") {
            char* end = nullptr;
            c.seed = std::strtoull(v.c_str(), &end, 10);
            if (v.empty() || !end || *end) return fail("bad seed");
            c.seed_given = true;
        } else {
            return fail("unknown impairment key '" + k + "'");
        }
    }
    if (c.loss < 0 || c.loss > 1 || c.dup < 0 || c.dup > 1)
        return fail("probabilities must be in [0,1]");
    if (c.outage == Sched::Periodic && c.len_us > c.period_us)
        return fail("outage length longer than its period");
    *out = c;
    return true;
}

std::string ImpairConfig::describe() const {
    char b[512];
    int n = std::snprintf(b, sizeof(b), "delay=%.3fms jitter=%.3fms loss=%.4f",
                          delay_us / 1000.0, jitter_us / 1000.0, loss);
    std::string s(b, size_t(n));
    if (jitter_exp_us) s += " jitter_exp=" + std::to_string(jitter_exp_us) + "us";
    if (ge) {
        std::snprintf(b, sizeof(b), " ge=%.5f:%.5f(avg %.4f)", ge_p, ge_r,
                      ge_p + ge_r > 0 ? ge_p / (ge_p + ge_r) : 0.0);
        s += b;
    }
    if (reorder) s += " reorder=" + std::to_string(reorder_p) + ":" + std::to_string(reorder_us) + "us";
    if (dup > 0) s += " dup=" + std::to_string(dup);
    if (outage == Sched::Periodic) {
        std::snprintf(b, sizeof(b), " outage=%.3fms/%.3fms%s", period_us / 1000.0, len_us / 1000.0,
                      hold ? ":hold" : "");
        s += b;
    } else if (outage == Sched::Poisson) {
        std::snprintf(b, sizeof(b), " poutage=%.3fHz:%.1f-%.1fms%s", rate_hz, min_us / 1000.0,
                      max_us / 1000.0, hold ? ":hold" : "");
        s += b;
    }
    if (fifo) s += " fifo";
    s += " seed=" + std::to_string(seed);
    return s;
}

// ------------------------------------------------------------------ outages

OutagePlan::OutagePlan(const ImpairConfig& cfg, uint64_t seed)
    : sched_(cfg.outage),
      period_us_(cfg.period_us),
      len_us_(cfg.len_us),
      min_us_(cfg.min_us),
      max_us_(cfg.max_us),
      rate_hz_(cfg.rate_hz),
      rng_(Rng::derive(seed, 0x07a6e)) {
    switch (sched_) {
        case ImpairConfig::Sched::Periodic:
            next_gen_ = rng_.below(std::max<uint64_t>(period_us_, 1));
            break;
        case ImpairConfig::Sched::Poisson:
            next_gen_ = rate_hz_ > 0 ? uint64_t(rng_.exp(1.0 / rate_hz_) * 1e6) : UINT64_MAX;
            break;
        case ImpairConfig::Sched::None:
            next_gen_ = UINT64_MAX;
            break;
    }
}

void OutagePlan::extend_to(uint64_t t) {
    while (next_gen_ != UINT64_MAX && next_gen_ <= t + 1) {
        uint64_t s = next_gen_;
        if (sched_ == ImpairConfig::Sched::Periodic) {
            windows_.emplace_back(s, s + len_us_);
            next_gen_ = s + std::max<uint64_t>(period_us_, 1);
        } else if (sched_ == ImpairConfig::Sched::Poisson) {
            uint64_t len = uint64_t(rng_.uniform(double(min_us_), double(max_us_)));
            windows_.emplace_back(s, s + len);
            next_gen_ = s + len + uint64_t(rng_.exp(1.0 / rate_hz_) * 1e6);
        } else {
            next_gen_ = UINT64_MAX;
        }
        if (windows_.size() > 64) windows_.erase(windows_.begin(), windows_.begin() + 32);
    }
}

uint64_t OutagePlan::in_outage(uint64_t t) {
    extend_to(t);
    for (const auto& w : windows_) {
        if (w.first <= t && t < w.second) return w.second;
    }
    return 0;
}

// ------------------------------------------------------------------ impairer

Impairer::Impairer(const ImpairConfig& cfg)
    : cfg_(cfg), active_(!cfg.is_noop()), rng_(cfg.seed), outage_(cfg, cfg.seed) {}

void Impairer::push(uint64_t t, std::vector<uint8_t> pkt) {
    ++seq_;
    store_.emplace(seq_, std::move(pkt));
    heap_.push(Key(t, seq_));
}

namespace {
// NDS_WMNET_SIM_LOG (tests): see wm_net_impair.h. Network thread only.
FILE* sim_log() {
    static FILE* f = [] {
        const char* p = std::getenv("NDS_WMNET_SIM_LOG");
        FILE* h = (p && *p) ? std::fopen(p, "w") : nullptr;
        if (h) std::setvbuf(h, nullptr, _IOLBF, 4096);
        return h;
    }();
    return f;
}
uint64_t abs_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}
}  // namespace

void Impairer::submit(uint64_t now, std::vector<uint8_t> pkt) {
    ++stats.submitted;
    if (!active_) {
        push(now, std::move(pkt));
        return;
    }
    uint64_t release_at = 0;
    bool held = false;
    uint64_t end = outage_.in_outage(now);
    if (end) {
        if (last_outage_seen_ != end) {
            last_outage_seen_ = end;
            ++stats.outages;
            if (FILE* f = sim_log()) {
                const uint64_t a = abs_us();
                std::fprintf(f, "O %c %llu %llu\n", label_, static_cast<unsigned long long>(a),
                             static_cast<unsigned long long>(a + (end - now)));
            }
        }
        if (!cfg_.hold) {
            ++stats.lost_outage;
            return;
        }
        ++stats.held_outage;
        release_at = end;
        held = true;
    }
    if (cfg_.ge) {
        if (ge_bad_) {
            if (rng_.chance(cfg_.ge_r)) {
                ge_bad_ = false;
                if (FILE* f = sim_log())
                    std::fprintf(f, "L %c %llu %llu %llu\n", label_,
                                 static_cast<unsigned long long>(burst_t0_),
                                 static_cast<unsigned long long>(abs_us()),
                                 static_cast<unsigned long long>(burst_pkts_));
            }
        } else if (rng_.chance(cfg_.ge_p)) {
            ge_bad_ = true;
            burst_t0_ = sim_log() ? abs_us() : 0;
            burst_pkts_ = 0;
        }
        if (ge_bad_) {
            ++stats.lost_ge;
            ++burst_pkts_;
            return;
        }
    }
    if (rng_.chance(cfg_.loss)) {
        ++stats.lost_random;
        return;
    }
    int copies = 1;
    if (rng_.chance(cfg_.dup)) {
        ++stats.duplicated;
        copies = 2;
    }
    for (int i = 0; i < copies; ++i) {
        uint64_t base = held ? release_at : now;
        uint64_t t = base + cfg_.delay_us;
        if (cfg_.jitter_us > 0) {
            double j = rng_.uniform(-double(cfg_.jitter_us), double(cfg_.jitter_us));
            int64_t tt = int64_t(t) + int64_t(j);
            t = uint64_t(std::max<int64_t>(tt, int64_t(base)));
        }
        if (cfg_.jitter_exp_us > 0) t += uint64_t(rng_.exp(double(cfg_.jitter_exp_us)));
        if (cfg_.reorder && rng_.chance(cfg_.reorder_p)) {
            t += cfg_.reorder_us;
            ++stats.reordered;
        }
        if (cfg_.fifo) {
            t = std::max(t, last_delivery_);
            last_delivery_ = t;
        }
        if (i + 1 < copies) {
            push(t, pkt);
        } else {
            push(t, std::move(pkt));
        }
    }
}

uint64_t Impairer::next_due() const { return heap_.empty() ? UINT64_MAX : heap_.top().first; }

void Impairer::pop_due(uint64_t now, std::vector<std::vector<uint8_t>>* out) {
    while (!heap_.empty() && heap_.top().first <= now) {
        uint64_t s = heap_.top().second;
        heap_.pop();
        auto it = store_.find(s);
        if (it != store_.end()) {
            out->push_back(std::move(it->second));
            store_.erase(it);
            ++stats.delivered;
        }
    }
}

}  // namespace wmnet
