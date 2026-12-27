// app20/host/desktop/filter_perf.h -- [AND-15] the display filter's cost per frame, for a device run (the phone step of AND-15,
// docs/v35/AND-15.md) without extra tooling. Presentation only: it reads the host's own timings, never emulated state.
//
// Always on (a few lines per minute at most, only while a filter is on or being checked; stderr = logcat + octoblast.log on
// Android, the app log elsewhere):
//   [filter-perf] <filter> k=<K> <S> s: <N> frames (<F> FPS), own cost p50/p95/max a/b/c ms, gpu p50/p95/max d/e/f ms
//                 (<n> timed | no GPU timer), over budget 16.8 ms: <m> frames; guard <checking|watching|off> ...
//                 every 30 s of drawing, and for the window of each check when it ends (the line says "check");
//   [filter] <event> ...   check start / passed / failed / not measured, watchdog, Standart again, greyed choice, and
//                 "after watchdog: 2.0 s of Standart ... own cost p95 x ms inside|STILL OVER the budget" (as the Switch's FILT-WD-GL).
// TEST knob BLT2_FILTER_PERF=<path>: one CSV row per presented frame while the GL present mode is open, header below.
// Columns are only ever appended (name-based readers).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "ui/ui_input.h"   // DisplayFilter, to_string

namespace blt2::host {

struct FilterPerfRow {
  double t_s = 0;                 // the host clock at the end of the present
  uint64_t frame = 0;             // host frame number
  uint64_t ds_frames = 0;         // the session's DS frame counter (0 outside a session)
  bool gl = false;                // the GL present mode is open
  bool in_session = false;
  DisplayFilter filter = DisplayFilter::Standard;   // what was drawn (Standard = the presenter's nearest)
  int k = 0;                      // the xBRZ / HQx factor of the draw (0 = none)
  double draw_cpu_ms = -1;        // SdlHost::present_timing().draw_cpu_ms
  double gpu_ms = -1;             // the last finished GPU timer of the filter passes (-1 = none / no timer)
  double local_ms = -1;           // the frame's own cost (the watchdog's local_ms)
  double loop_ms = -1;            // present to present
  double present_ms = -1;         // the swap
  const char* guard = "off";      // checking | watching | off
  double guard_fps = 0;           // FilterGuard::measured_fps
  double guard_cost_ms = -1;      // FilterGuard::local_cost_ms
  double budget_ms = 0;           // FilterGuard::frame_budget_ms
  double bad_run_s = 0;
};

class FilterPerf {
 public:
  static constexpr double kSummaryS = 30.0;

  // once per presented frame
  void frame(const FilterPerfRow& r) {
    budget_ = r.budget_ms > 0 ? r.budget_ms : budget_;
    if (r.gl) csv_row(r);
    const bool drawn = r.gl && r.filter != DisplayFilter::Standard;
    if (drawn && (r.filter != win_f_ || r.k != win_k_)) reset_window(r.t_s, r.filter, r.k);
    if (drawn) {
      add(&win_, r);
      if (r.t_s - win_t0_ >= kSummaryS) {
        summary("", r.t_s - win_t0_, win_, r);
        reset_window(r.t_s, r.filter, r.k);
      }
      if (checking_) add(&check_, r);
    } else if (win_f_ != DisplayFilter::Standard) {
      win_f_ = DisplayFilter::Standard;
      win_.clear();
    }
    if (after_wd_t0_ >= 0 && r.gl == after_wd_gl_) {   // the 2 s after a watchdog (from 0.5 s on): Standart's own cost
      const double dt = r.t_s - after_wd_t0_;
      if (dt >= 0.5 && dt < 2.5) add(&after_wd_, r);
      if (dt >= 2.5) {
        const double p95 = pct(after_wd_.local, 0.95);
        std::fprintf(stderr, "[filter] after watchdog: 2.0 s of Standart (%s), %zu frames, own cost p50/p95/max %.1f/%.1f/%.1f ms: %s\n",
                     r.gl ? "gl mode, presenter nearest" : "renderer", after_wd_.local.size(), pct(after_wd_.local, 0.5), p95,
                     mx(after_wd_.local), p95 <= budget_ ? "inside the budget" : "STILL OVER the budget");
        after_wd_t0_ = -1;
        after_wd_.clear();
      }
    }
    last_ = r;
  }

  void check_start(double t_s, DisplayFilter f) {
    checking_ = true;
    check_t0_ = t_s;
    check_.clear();
    std::fprintf(stderr, "[filter] check %s: 3 s at 59.5 FPS (after 0.5 s warm-up)\n", to_string(f));
    mark("check_start", f);
  }
  // CheckPassed / CheckFailed / CheckNotMeasured
  void check_end(double t_s, const char* result, DisplayFilter f, double fps) {
    if (!checking_) return;
    checking_ = false;
    std::fprintf(stderr, "[filter] check %s: %s, %.2f FPS\n", to_string(f), result, fps);
    FilterPerfRow r = last_;
    r.filter = f;
    summary("check ", t_s - check_t0_, check_, r);
    check_.clear();
    mark(result, f);
  }
  void watchdog(double t_s, DisplayFilter f, double room_fps, double cost_ms, double budget_ms) {
    std::fprintf(stderr, "[filter] watchdog: %s off after 10 s under 59.5 FPS (room %.2f FPS, own cost %.1f ms, budget %.1f ms): Standart\n",
                 to_string(f), room_fps, cost_ms, budget_ms);
    checking_ = false;
    after_wd_t0_ = t_s;
    after_wd_gl_ = true;   // in a session Standart stays in the GL window (presenter nearest) until the session ends
    after_wd_.clear();
    mark("watchdog", f);
  }
  void note(const char* what, DisplayFilter f, const std::string& detail) {
    std::fprintf(stderr, "[filter] %s %s%s%s\n", what, to_string(f), detail.empty() ? "" : ": ", detail.c_str());
    mark(what, f);
  }
  void session_end() {
    if (win_f_ != DisplayFilter::Standard && !win_.local.empty()) summary("session end ", last_.t_s - win_t0_, win_, last_);
    if (csv_ != nullptr) std::fflush(csv_);
    win_f_ = DisplayFilter::Standard;
    win_.clear();
  }

 private:
  struct Acc {
    std::vector<double> local, gpu;
    size_t frames = 0, over = 0;
    void clear() {
      local.clear();
      gpu.clear();
      frames = over = 0;
    }
  };
  static double pct(std::vector<double> v, double q) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size())))];
  }
  static double mx(const std::vector<double>& v) { return v.empty() ? -1 : *std::max_element(v.begin(), v.end()); }
  void add(Acc* a, const FilterPerfRow& r) const {
    ++a->frames;
    if (r.local_ms >= 0) a->local.push_back(r.local_ms);
    if (r.gpu_ms >= 0) a->gpu.push_back(r.gpu_ms);
    if (std::max(r.local_ms, r.gpu_ms) > budget_) ++a->over;
  }
  void reset_window(double t, DisplayFilter f, int k) {
    win_t0_ = t;
    win_f_ = f;
    win_k_ = k;
    win_.clear();
  }
  void summary(const char* what, double span_s, const Acc& a, const FilterPerfRow& r) const {
    char gpu[96];
    if (a.gpu.empty()) std::snprintf(gpu, sizeof gpu, "no GPU timer");
    else std::snprintf(gpu, sizeof gpu, "gpu p50/p95/max %.2f/%.2f/%.2f ms (%zu timed)", pct(a.gpu, 0.5), pct(a.gpu, 0.95), mx(a.gpu), a.gpu.size());
    std::fprintf(stderr,
                 "[filter-perf] %s%s k=%d %.1f s: %zu frames (%.1f FPS), own cost p50/p95/max %.1f/%.1f/%.1f ms, %s, over budget "
                 "%.1f ms: %zu frames; guard %s, fps %.2f, cost %.1f ms\n",
                 what, to_string(r.filter), r.k, span_s, a.frames, span_s > 0 ? double(a.frames) / span_s : 0.0, pct(a.local, 0.5),
                 pct(a.local, 0.95), mx(a.local), gpu, budget_, a.over, r.guard, r.guard_fps, r.guard_cost_ms);
  }
  bool csv_open() {
    if (!csv_tried_) {
      csv_tried_ = true;
      if (const char* p = std::getenv("BLT2_FILTER_PERF"); p != nullptr && *p != '\0') {
        csv_ = std::fopen(p, "w");
        if (csv_ != nullptr) {
          std::setvbuf(csv_, nullptr, _IOFBF, 1 << 18);
          std::fputs("t_s,frame,ds_frames,in_session,filter,k,draw_cpu_ms,gpu_ms,local_ms,loop_ms,present_ms,guard,guard_fps,"
                     "guard_cost_ms,budget_ms,over_budget,bad_run_s,event\n",
                     csv_);
          std::fprintf(stderr, "[filter] per-frame CSV: %s\n", p);
        }
      }
    }
    return csv_ != nullptr;
  }
  void csv_row(const FilterPerfRow& r) {
    if (!csv_open()) return;
    std::fprintf(csv_, "%.4f,%llu,%llu,%d,%s,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%s,%.2f,%.3f,%.2f,%d,%.2f,%s\n", r.t_s,
                 (unsigned long long)r.frame, (unsigned long long)r.ds_frames, r.in_session ? 1 : 0, to_string(r.filter), r.k,
                 r.draw_cpu_ms, r.gpu_ms, r.local_ms, r.loop_ms, r.present_ms, r.guard, r.guard_fps, r.guard_cost_ms, r.budget_ms,
                 std::max(r.local_ms, r.gpu_ms) > r.budget_ms ? 1 : 0, r.bad_run_s, pending_.c_str());
    pending_.clear();
  }
  void mark(const char* what, DisplayFilter f) {   // the event goes into the next CSV row's last column
    if (!pending_.empty()) pending_ += ";";
    pending_ += std::string(what) + ":" + to_string(f);
  }

  double budget_ = 1000.0 / 59.5;
  Acc win_, check_, after_wd_;
  double win_t0_ = 0, check_t0_ = 0, after_wd_t0_ = -1;
  bool after_wd_gl_ = true;
  DisplayFilter win_f_ = DisplayFilter::Standard;
  int win_k_ = 0;
  bool checking_ = false;
  FilterPerfRow last_;
  std::string pending_;
  bool csv_tried_ = false;
  std::FILE* csv_ = nullptr;
};

}  // namespace blt2::host
