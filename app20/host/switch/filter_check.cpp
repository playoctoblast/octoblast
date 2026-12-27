// app20/host/switch/filter_check.cpp -- see filter_check.h.
#include "filter_check.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "sw2d_perf.h"

namespace blt2::switch_host::fcheck {

const char* to_string(FrameSource s) {
  switch (s) {
    case FrameSource::SessionLive: return "session-live";
    case FrameSource::SessionFrame: return "session-frame";
    case FrameSource::Benign: return "benign-pattern";
    case FrameSource::LastSession: return "last-session-frame";
    case FrameSource::SyntheticBusy: return "synthetic-busy";
  }
  return "?";
}

double reference_emu_ms(uint32_t check_hz) {
  double ms = kRefEmuMs;
  if (check_hz > 0) ms = kRefEmuMs * (double(kRefEmuMhz) * 1e6 / double(check_hz));
  return std::min(kLoadMaxMs, std::max(kLoadMinMs, ms));
}

double normalise_ms(double ms, uint32_t measured_hz, uint32_t check_hz) {
  if (measured_hz == 0 || check_hz == 0) return ms;
  return ms * (double(measured_hz) / double(check_hz));
}

const char* to_string(BurnKind k) { return k == BurnKind::Traffic ? "traffic (fchkmem)" : "chase"; }

bool burn_traffic_token(const char* nro_path) { return perf::name_has_token(nro_path, "fchkmem"); }

CheckPlan plan_check(const PlanInput& in) {
  CheckPlan p;
  p.burn = in.burn;
  if (!in.load_enabled && !(in.session_exists && in.session_stepping && in.frame_shown)) {
    p.source = FrameSource::Benign;
    p.load_ms = 0;
    p.load_why = "load off (NRO token fchkoff)";
    return p;
  }
  if (in.session_exists && in.session_stepping) {
    p.source = in.frame_shown ? FrameSource::SessionLive : FrameSource::SessionFrame;
    p.load_ms = 0;
    p.load_why = "the session steps: real emulation";
    return p;
  }
  if (in.session_exists) p.source = FrameSource::SessionFrame;
  else if (in.captured_ok) p.source = FrameSource::LastSession;
  else p.source = FrameSource::SyntheticBusy;
  // [FILTCHK2] the model at the check clock caps everything; a measured 1x play step of this run (normalised from
  // kRefEmuMhz to the check clock) wins when it is lower
  const double model = reference_emu_ms(in.check_hz);
  const unsigned mhz = in.check_hz / 1000000u;
  char b[200];
  if (in.play_ms_ref > 0) {
    const double scaled = normalise_ms(in.play_ms_ref, kRefEmuMhz * 1000000u, in.check_hz);
    const bool capped = scaled > model;
    p.load_ms = std::min(kLoadMaxMs, std::max(kLoadMinMs, std::min(scaled, model)));
    p.load_from_play = !capped;
    std::snprintf(b, sizeof b, "1x play of this run: %.2f ms at %u MHz over %ld frames, x %u/%u = %.2f ms, %s %.2f ms",
                  in.play_ms_ref, unsigned(kRefEmuMhz), in.play_frames, unsigned(kRefEmuMhz), mhz ? mhz : unsigned(kRefEmuMhz),
                  scaled, capped ? "capped at the model" : "under the model", model);
  } else {
    p.load_ms = model;
    std::snprintf(b, sizeof b, "model: %.2f ms at %u MHz, x %u/%u = %.2f ms (no 1x play yet in this run)", kRefEmuMs,
                  unsigned(kRefEmuMhz), unsigned(kRefEmuMhz), mhz ? mhz : unsigned(kRefEmuMhz), model);
  }
  p.load_why = b;
  return p;
}

std::string describe(const CheckPlan& p) {
  char b[360];
  if (p.load_ms > 0) {
    std::snprintf(b, sizeof b, "frame source %s, emulation load %.1f ms (%s), burn %s", to_string(p.source), p.load_ms,
                  p.load_why.c_str(), to_string(p.burn));
  } else {
    std::snprintf(b, sizeof b, "frame source %s, emulation load %.1f ms (%s)", to_string(p.source), p.load_ms,
                  p.load_why.c_str());
  }
  return b;
}

bool check_load_off_token(const char* nro_path) { return perf::name_has_token(nro_path, "fchkoff"); }

double edge_density(const uint32_t* top, const uint32_t* bottom) {
  if (!top || !bottom) return 0;
  size_t edges = 0;
  for (int s = 0; s < 2; ++s) {
    const uint32_t* p = s == 0 ? top : bottom;
    for (int y = 0; y < kDsH; ++y) {
      for (int x = 0; x < kDsW; ++x) {
        const uint32_t c = p[size_t(y) * kDsW + size_t(x)];
        const bool r = x + 1 < kDsW && p[size_t(y) * kDsW + size_t(x) + 1] != c;
        const bool d = y + 1 < kDsH && p[size_t(y + 1) * kDsW + size_t(x)] != c;
        if (r || d) ++edges;
      }
    }
  }
  return double(edges) / double(kBothPixels);
}

bool frame_is_busy_enough(const uint32_t* top, const uint32_t* bottom) {
  return edge_density(top, bottom) >= kMinCapturedEdge;
}

namespace {
uint32_t hash32(uint32_t v) {
  v ^= v >> 16;
  v *= 0x7feb352du;
  v ^= v >> 15;
  v *= 0x846ca68bu;
  v ^= v >> 16;
  return v;
}
uint32_t rgb(uint32_t h) {   // a saturated-ish colour from a hash, opaque (the DS words are 0xAABBGGRR as the presenter reads them)
  const uint32_t r = 40 + (h & 0xBF), g = 40 + ((h >> 8) & 0xBF), b = 40 + ((h >> 16) & 0xBF);
  return 0xFF000000u | (b << 16) | (g << 8) | r;
}
}  // namespace

void fill_busy_frame(uint32_t* both) {
  for (int s = 0; s < 2; ++s) {
    uint32_t* p = both + size_t(s) * kDsPixels;
    for (int y = 0; y < kDsH; ++y) {
      for (int x = 0; x < kDsW; ++x) {
        // layer 1: a dithered vertical gradient (2x2 ordered dither)
        static const int bayer[4] = {0, 2, 3, 1};
        const int lvl = (y * 255 / kDsH) + (bayer[(y & 1) * 2 + (x & 1)] * 6) - 9;
        const uint32_t v = uint32_t(std::min(255, std::max(0, lvl)));
        uint32_t c = 0xFF000000u | (v << 16) | ((v * 3 / 4) << 8) | (v / 2);
        // layer 2: 12x12 tiles of a hashed colour, each split along a diagonal into two hashed colours
        const int tx = x / 12, ty = y / 12, ix = x % 12, iy = y % 12;
        const uint32_t th = hash32(uint32_t(tx * 7919 + ty * 104729 + s * 15485863));
        if ((th & 3) != 0) {   // three of four tiles are painted
          const bool upper = ((th >> 4) & 1) ? (ix + iy < 12) : (ix > iy);
          c = rgb(upper ? th : hash32(th));
          if (((th >> 8) & 7) == 0 && (ix == 0 || iy == 0)) c = 0xFF101010u;   // a dark grid line on some tiles
        }
        // layer 3: outlined discs
        const int cx = (x % 48) - 24, cy = (y % 40) - 20;
        const int d2 = cx * cx + cy * cy;
        if (d2 >= 13 * 13 && d2 < 15 * 15) c = 0xFFF8F8F8u;
        else if (d2 < 9 * 9 && ((x / 48 + y / 40 + s) & 1)) c = rgb(hash32(uint32_t(x / 48 * 31 + y / 40 * 17 + 5)));
        // layer 4: text-like bands: 1-bit noise in two colours, 8 rows tall every 32 rows
        if ((y % 32) >= 22 && (y % 32) < 30 && x >= 8 && x < kDsW - 8) {
          const uint32_t h = hash32(uint32_t(x * 3 + (y / 32) * 977 + s * 61));
          c = ((h >> 3) & 3) == 0 ? 0xFFF0F0F0u : 0xFF303030u;
        }
        p[size_t(y) * kDsW + size_t(x)] = c;
      }
    }
  }
}

void fill_benign_frame(uint32_t* both) {
  for (int y = 0; y < kDsH * 2; ++y) {
    for (int x = 0; x < kDsW; ++x) {
      const int cx = (x % 64) - 32, cy = (y % 48) - 24;
      uint32_t c = ((x / 8 + y / 8) & 1) ? 0xFF905828u : 0xFF38C048u;
      if ((x + 2 * y) % 40 < 6) c = 0xFFF8F8F8u;
      if (cx * cx + cy * cy < 18 * 18) c = 0xFFE83838u;
      both[size_t(y) * kDsW + size_t(x)] = c;
    }
  }
}

LoadBurner::LoadBurner(BurnKind kind, size_t bytes) : kind_(kind), buf_(std::max<size_t>(bytes / 4, 1024), 1u) {
  if (kind_ == BurnKind::Chase) {
    // [FILTCHK2] one random cycle through every word (Sattolo's shuffle of the identity, fixed seed): buf_[i] = the next
    // index, so a chase from any word visits all of them before it comes back
    const size_t n = buf_.size();
    for (size_t i = 0; i < n; ++i) buf_[i] = uint32_t(i);
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (size_t i = n - 1; i > 0; --i) {
      x ^= x << 13;
      x ^= x >> 7;
      x ^= x << 17;
      const size_t j = size_t(x % i);   // j < i: Sattolo (a single cycle), not Fisher-Yates
      std::swap(buf_[i], buf_[j]);
    }
    idx_ = 0;
  }
}

bool LoadBurner::chase_is_one_cycle() const {
  if (kind_ != BurnKind::Chase) return false;
  size_t len = 0;
  uint32_t i = 0;
  do {
    i = buf_[i];
    ++len;
  } while (i != 0 && len <= buf_.size());
  return len == buf_.size();
}

void LoadBurner::burn(double ms, double (*now)()) {
  if (ms <= 0 || !now) return;
  const double end = now() + ms / 1000.0;
  const size_t mask_len = buf_.size();
  uint32_t i = idx_;
  uint64_t acc = sink_;
  uint64_t steps = 0;
  if (kind_ == BurnKind::Chase) {
    do {
      for (int k = 0; k < 256; ++k) {   // dependent loads: the next address is the word just read
        i = buf_[i];
        acc += i;
      }
      steps += 256;
    } while (now() < end);
  } else {
    do {
      for (int k = 0; k < 256; ++k) {   // pseudo-random read-modify-write over the whole buffer (FILTCHK)
        i = i * 1664525u + 1013904223u;
        uint32_t& w = buf_[i % mask_len];
        w += i ^ (w >> 3);
        acc += w;
      }
      steps += 256;
    } while (now() < end);
  }
  idx_ = i;
  sink_ = acc;
  steps_ += steps;
}

void CostStats::add(double local_ms) {
  if (local_ms < 0) return;
  ++n_;
  sum_ += local_ms;
  if (local_ms > max_) max_ = local_ms;
  if (local_ms > budget_) ++over_;
}

std::string verdict_line(const char* filter, const char* verdict, double fps, double min_fps, const CheckPlan& plan,
                         const CostStats& cost, double budget_ms) {
  char b[700];
  if (cost.frames() > 0) {
    // [FILTCHK2] the own cost split: the burned load and the rest of the frame (the filter's draw, the UI, the upload and
    // the GPU waits inside the draw), the part to compare with the same filter's present in play (perf CSV present_us)
    std::snprintf(b, sizeof b,
                  "check verdict %s %s %.2f FPS (rule >= %.2f): %s; own cost mean %.1f max %.1f ms over %d frames (budget %.2f ms, "
                  "%d over); of which load %.1f + the rest %.1f ms (filter, UI, upload, GPU waits)",
                  filter, verdict, fps, min_fps, describe(plan).c_str(), cost.mean_ms(), cost.max_ms(), cost.frames(),
                  budget_ms, cost.over(), plan.load_ms, cost.mean_ms() - plan.load_ms);
  } else {
    std::snprintf(b, sizeof b, "check verdict %s %s %.2f FPS (rule >= %.2f): %s; own cost unknown", filter, verdict, fps,
                  min_fps, describe(plan).c_str());
  }
  return b;
}

// ── [FILTCHK2] PlayLoad ──
void PlayLoad::add(double step_ms, uint32_t clock_hz) {
  if (step_ms < 0 || clock_hz == 0) return;
  const double ref = normalise_ms(step_ms, clock_hz, kRefEmuMhz * 1000000u);
  int bin = int(ref / kBinMs);
  if (bin < 0) bin = 0;
  if (bin >= kBins) bin = kBins - 1;
  ++count_[bin];
  sum_[bin] += ref;
  ++n_;
  const uint32_t mhz = clock_hz / 1000000u;
  if (min_mhz_ == 0 || mhz < min_mhz_) min_mhz_ = mhz;
  if (mhz > max_mhz_) max_mhz_ = mhz;
}

bool PlayLoad::end_session() {
  last_n_ = n_;
  last_dropped_ = 0;
  last_median_ = last_mean_ = -1;
  last_min_mhz_ = min_mhz_;
  last_max_mhz_ = max_mhz_;
  bool taken = false;
  if (n_ > 0) {
    // the median: the bin holding the middle frame (its own mean, so a 0.1 ms bin does not round it)
    const long mid = (n_ + 1) / 2;
    long seen = 0;
    int mb = 0;
    for (; mb < kBins; ++mb) {
      seen += long(count_[mb]);
      if (seen >= mid) break;
    }
    if (mb >= kBins) mb = kBins - 1;
    last_median_ = count_[mb] ? sum_[mb] / double(count_[mb]) : (mb + 0.5) * kBinMs;
    // the typical value: the mean of the frames up to twice the median (whole bins whose mean is within it)
    const double cut = 2.0 * last_median_;
    double sum = 0;
    long n = 0;
    for (int k = 0; k < kBins; ++k) {
      if (!count_[k]) continue;
      if (sum_[k] / double(count_[k]) <= cut) {
        sum += sum_[k];
        n += long(count_[k]);
      } else {
        last_dropped_ += long(count_[k]);
      }
    }
    if (n > 0) last_mean_ = sum / double(n);
    if (n_ >= kMinPlayFrames && last_mean_ > 0) {
      run_ms_ref_ = last_mean_;
      run_frames_ = n;
      taken = true;
    }
  }
  for (int k = 0; k < kBins; ++k) {
    count_[k] = 0;
    sum_[k] = 0;
  }
  n_ = 0;
  min_mhz_ = max_mhz_ = 0;
  return taken;
}

std::string describe_session_end(const PlayLoad& pl, bool taken) {
  char b[400];
  if (pl.last_frames() == 0) {
    if (pl.known()) {
      std::snprintf(b, sizeof b, "play load: no 1x play frame in this session (a replay, the boot, a pause); the run's %.2f ms "
                    "at %u MHz (%ld frames of an earlier session) stays", pl.ms_at_ref(), unsigned(kRefEmuMhz), pl.run_frames());
    } else {
      std::snprintf(b, sizeof b, "play load: no 1x play frame in this session (a replay, the boot, a pause); none known yet: "
                    "the next checks use the model");
    }
    return b;
  }
  char clk[48];
  if (pl.last_min_mhz() == pl.last_max_mhz()) std::snprintf(clk, sizeof clk, "%u MHz", pl.last_min_mhz());
  else std::snprintf(clk, sizeof clk, "%u-%u MHz", pl.last_min_mhz(), pl.last_max_mhz());
  if (taken) {
    std::snprintf(b, sizeof b, "play load of this session: %.2f ms at %u MHz over %ld 1x play frames (median %.2f, %ld frames over "
                  "twice the median left out; played at %s) -> the next checks use it (capped at the model)",
                  pl.last_mean_ms(), unsigned(kRefEmuMhz), pl.last_frames() - pl.last_dropped(), pl.last_median_ms(),
                  pl.last_dropped(), clk);
  } else if (pl.known()) {
    std::snprintf(b, sizeof b, "play load of this session: only %ld 1x play frames (< %ld): the run's %.2f ms at %u MHz stays",
                  pl.last_frames(), PlayLoad::kMinPlayFrames, pl.ms_at_ref(), unsigned(kRefEmuMhz));
  } else {
    std::snprintf(b, sizeof b, "play load of this session: only %ld 1x play frames (< %ld): none known yet, the next checks use "
                  "the model", pl.last_frames(), PlayLoad::kMinPlayFrames);
  }
  return b;
}

}  // namespace blt2::switch_host::fcheck
