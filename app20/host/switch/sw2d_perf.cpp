// app20/host/switch/sw2d_perf.cpp -- see sw2d_perf.h (test-only timing log of the Switch host).
#include "sw2d_perf.h"

#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <ctime>

namespace blt2::switch_host::perf {

void FrameLog::enable(const std::string& dir, const std::string& renderer) {
  enabled_ = true;
  dir_ = dir;
  renderer_ = renderer;
  recs_.reserve(kCap);
  // one stamp per app launch, so a relaunch never overwrites the last run's files
  const std::time_t t = std::time(nullptr);
  char stamp[32] = "t0";
  if (const std::tm* tm = t != std::time_t(-1) ? std::localtime(&t) : nullptr) {
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm);
  }
  stamp_ = stamp;
}

uint64_t FrameLog::push(const FrameRec& r) {
  if (!enabled_) return UINT64_MAX;
  if (recs_.size() >= kCap) {
    ++dropped_;
    return UINT64_MAX;
  }
  recs_.push_back(r);
  return recs_.size() - 1;
}

void FrameLog::set_gpu(uint64_t index, int64_t ns, bool probe) {
  if (index >= recs_.size()) return;
  const int32_t us = int32_t(std::min<int64_t>(ns / 1000, INT32_MAX));
  if (probe) recs_[size_t(index)].probe_us = us;
  else recs_[size_t(index)].gpu_us = us;
}

std::string FrameLog::stats(const std::vector<FrameRec>& v, int32_t FrameRec::*col) {
  std::vector<int32_t> x;
  x.reserve(v.size());
  for (const FrameRec& r : v)
    if (r.match != 0 && r.*col >= 0) x.push_back(r.*col);
  if (x.empty()) return "n=0";
  std::sort(x.begin(), x.end());
  double sum = 0;
  for (int32_t a : x) sum += a;
  auto pct = [&](double p) { return double(x[std::min(x.size() - 1, size_t(p * double(x.size())))]) / 1000.0; };
  char t[160];
  std::snprintf(t, sizeof t, "n=%zu mean=%.3f p50=%.3f p90=%.3f p99=%.3f max=%.3f ms", x.size(),
                sum / double(x.size()) / 1000.0, pct(0.50), pct(0.90), pct(0.99), double(x.back()) / 1000.0);
  return t;
}

std::string FrameLog::hitches(const std::vector<FrameRec>& v, int32_t threshold_us) {
  size_t n = 0, hits = 0, last = SIZE_MAX;
  int32_t max_us = -1;
  std::vector<size_t> gaps;
  for (size_t i = 0; i < v.size(); ++i) {
    const FrameRec& r = v[i];
    if (r.match == 0 || r.swap_us < 0) continue;
    ++n;
    max_us = std::max(max_us, r.swap_us);
    if (r.swap_us < threshold_us) continue;
    ++hits;
    if (last != SIZE_MAX) gaps.push_back(i - last);   // host frames between two hitches (one present per host frame)
    last = i;
  }
  if (n == 0) return "swap hitches: n=0";
  char spacing[32] = "-";
  if (!gaps.empty()) {
    std::sort(gaps.begin(), gaps.end());
    std::snprintf(spacing, sizeof spacing, "%zu", gaps[gaps.size() / 2]);
  }
  char t[200];
  std::snprintf(t, sizeof t, "swap hitches >= %.0f ms: %zu of %zu (%.2f %%), median spacing %s frames, max %.1f ms",
                double(threshold_us) / 1000.0, hits, n, 100.0 * double(hits) / double(n), spacing, double(max_us) / 1000.0);
  return t;
}

std::string FrameLog::histogram(const std::vector<FrameRec>& v, int32_t FrameRec::*col) {
  static constexpr int32_t kEdges[] = {4000, 8000, 12000, 16700, 20000, 25000, 33000};   // bucket i: [edge i-1, edge i)
  static const char* const kNames[] = {"<4", "4-8", "8-12", "12-16.7", "16.7-20", "20-25", "25-33", ">=33"};
  constexpr size_t kBuckets = sizeof kNames / sizeof kNames[0];
  size_t cnt[kBuckets] = {};
  size_t n = 0, over = 0;
  for (const FrameRec& r : v) {
    if (r.match == 0 || r.*col < 0) continue;
    ++n;
    size_t b = 0;
    while (b < kBuckets - 1 && r.*col >= kEdges[b]) ++b;
    ++cnt[b];
    if (r.*col >= 16700) ++over;
  }
  if (n == 0) return "n=0";
  std::string s;
  for (size_t b = 0; b < kBuckets; ++b) {
    if (b != 0) s += " | ";
    s += std::string(kNames[b]) + " " + std::to_string(cnt[b]);
  }
  char t[64];
  std::snprintf(t, sizeof t, "; over 16.7 ms %.2f %%", 100.0 * double(over) / double(n));
  return s + t;
}

std::string FrameLog::session_numbers(const std::vector<FrameRec>& v) {
  int32_t und = -1, tmr_lo = INT32_MAX, tmr_hi = -1;
  uint16_t cpu_lo = 0, cpu_hi = 0, gpu_lo = 0, gpu_hi = 0;
  size_t n = 0;
  for (const FrameRec& r : v) {
    if (r.match == 0) continue;
    ++n;
    if (r.und >= 0) und = r.und;
    if (r.tmr_pm >= 0) {
      tmr_lo = std::min(tmr_lo, r.tmr_pm);
      tmr_hi = std::max(tmr_hi, r.tmr_pm);
    }
    if (r.rd_cpu_mhz != 0) {
      cpu_lo = cpu_lo == 0 ? r.rd_cpu_mhz : std::min(cpu_lo, r.rd_cpu_mhz);
      cpu_hi = std::max(cpu_hi, r.rd_cpu_mhz);
    }
    if (r.rd_gpu_mhz != 0) {
      gpu_lo = gpu_lo == 0 ? r.rd_gpu_mhz : std::min(gpu_lo, r.rd_gpu_mhz);
      gpu_hi = std::max(gpu_hi, r.rd_gpu_mhz);
    }
  }
  if (n == 0) return "session numbers: n=0";
  char t[240];
  char tmr[48] = "not measured";
  if (tmr_hi >= 0) std::snprintf(tmr, sizeof tmr, "%.3f .. %.3f", double(tmr_lo) / 1000.0, double(tmr_hi) / 1000.0);
  char und_s[24] = "n/a";
  if (und >= 0) std::snprintf(und_s, sizeof und_s, "%d", und);
  char cpu[32] = "not read", gpu[32] = "not read";
  if (cpu_hi != 0) std::snprintf(cpu, sizeof cpu, "%u..%u MHz", unsigned(cpu_lo), unsigned(cpu_hi));
  if (gpu_hi != 0) std::snprintf(gpu, sizeof gpu, "%u..%u MHz", unsigned(gpu_lo), unsigned(gpu_hi));
  std::snprintf(t, sizeof t, "game audio underruns %s; match timer ratio %s; clocks read back in the match: cpu %s, gpu %s", und_s,
                tmr, cpu, gpu);
  return t;
}

std::string FrameLog::flush(const char* why, const std::string& tag) {
  if (!enabled_ || recs_.empty()) return {};
  ++seq_;
  char name[192];
  std::snprintf(name, sizeof name, "/sw2d_perf_%s%s%s_%s_%d.csv", renderer_.c_str(), tag.empty() ? "" : "_", tag.c_str(),
                stamp_.c_str(), seq_);
  const std::string path = dir_ + name;
  if (FILE* f = std::fopen(path.c_str(), "w")) {
    std::setvbuf(f, nullptr, _IOFBF, 1 << 20);
    std::fprintf(f, "i,emu_us,ui_us,draw_us,swap_us,present_us,gpu_us,probe_us,loop_us,match,clk_mhz,gpu_mhz,aud_cb,aud_us,aud_c0_us,aud_c1_us,aud_c2_us,und,tmr_pm,rd_cpu_mhz,rd_gpu_mhz\n");
    for (size_t i = 0; i < recs_.size(); ++i) {
      const FrameRec& r = recs_[i];
      std::fprintf(f, "%zu,%d,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%d,%d,%d,%d,%d,%d,%d,%u,%u\n", i, r.emu_us, r.ui_us, r.draw_us, r.swap_us, r.present_us,
                   r.gpu_us, r.probe_us, r.loop_us, unsigned(r.match), unsigned(r.clk_mhz), unsigned(r.gpu_mhz),
                   r.aud_cb, r.aud_us, r.aud_c0_us, r.aud_c1_us, r.aud_c2_us, r.und, r.tmr_pm, unsigned(r.rd_cpu_mhz),
                   unsigned(r.rd_gpu_mhz));
    }
    std::fclose(f);
  } else {
    std::fprintf(stderr, "[sw2d-perf] cannot write %s\n", path.c_str());
  }
  std::fprintf(stderr, "[sw2d-perf] %s session %d (%s): %zu frames -> %s%s\n", renderer_.c_str(), seq_, why, recs_.size(),
               path.c_str(), dropped_ ? " (capacity reached; later frames not kept)" : "");
  const struct {
    const char* name;
    int32_t FrameRec::*col;
  } cols[] = {{"emu", &FrameRec::emu_us},         {"ui", &FrameRec::ui_us},     {"draw", &FrameRec::draw_us},
              {"swap", &FrameRec::swap_us},       {"present", &FrameRec::present_us},
              {"gpu", &FrameRec::gpu_us},         {"probe", &FrameRec::probe_us}, {"loop", &FrameRec::loop_us},
              // [3.5 SWFREEZE-2] the SDL audio thread's CPU per host frame (all cores; core 2 = the second 2D worker's)
              {"aud", &FrameRec::aud_us},         {"aud_core2", &FrameRec::aud_c2_us}};
  for (const auto& c : cols)
    std::fprintf(stderr, "[sw2d-perf] %s match %s: %s\n", renderer_.c_str(), c.name, stats(recs_, c.col).c_str());
  // [v3.1 PRES34] the A/B lines (Standart on the SDL_Renderer window vs "glstd")
  std::fprintf(stderr, "[sw2d-perf] %s match %s\n", renderer_.c_str(), hitches(recs_).c_str());
  std::fprintf(stderr, "[sw2d-perf] %s match %s\n", renderer_.c_str(), session_numbers(recs_).c_str());   // [3.5 CILA-SWPERF]
  std::fprintf(stderr, "[sw2d-perf] %s match present histogram ms: %s\n", renderer_.c_str(),
               histogram(recs_, &FrameRec::present_us).c_str());
  std::fprintf(stderr, "[sw2d-perf] %s match loop histogram ms: %s\n", renderer_.c_str(),
               histogram(recs_, &FrameRec::loop_us).c_str());
  std::fflush(stderr);
  recs_.clear();
  dropped_ = 0;
  return path;
}

bool name_has_token(const char* argv0, const char* token) {
  if (argv0 == nullptr || token == nullptr || *token == '\0') return false;
  const char* base = argv0;
  for (const char* p = argv0; *p; ++p)
    if (*p == '/' || *p == ':') base = p + 1;
  const size_t n = std::strlen(token);
  for (const char* p = base; *p;) {
    const char* e = p;
    while (*e && *e != '_' && *e != '-' && *e != '.') ++e;
    if (size_t(e - p) == n && std::strncmp(p, token, n) == 0) return true;
    p = *e ? e + 1 : e;
  }
  return false;
}

}  // namespace blt2::switch_host::perf
