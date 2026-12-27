// app20/host/desktop/filter_measure.h -- [3.7 Q-IOS5] what every display filter costs on this device, measured by the app itself with one
// command (docs/v37/Q-IOS5.md; MEASURE=10 ios/app/run_device.sh runs it on a device). TEST knob BLT2_FILTER_MEASURE=<seconds per filter>;
// the live phone apps drop every BLT2_ variable at start. Presentation only: it reads the host's own timings.
//
// The app starts on Ana ekran, starts single player, and the host swaps that session for the speed test's workload (speedtest_job.h
// speedtest_workload: eight Party players driven by the two generated scripts, a throw-away save, no sound device, no recording), here drawn on
// the screen. In the battle each step below is drawn for 1 s unmeasured, then for the given seconds; frames outside a battle do not count.
// At the end the session is left and the player's own filter is back (nothing is saved).
//
// Output, one JSON line per step on stderr ("[filter-measure] {...}") and in <data folder>/filter_measure.jsonl:
//   {"measure":1,"step":"standard|xbrz|hqx|crt|standard_gl","k":K,"seconds":S,"frames":N,"fps":F,"ds_fps":D,
//    "cost_ms":{"p50":,"p95":,"p99":,"max":},      this device's own cost of a frame: its start to the end of its present, no pacing waits
//    "over_16_7":N,                                frames whose cost was over 16.7 ms
//    "present_ms":{...},                           the swap's part of it
//    "gpu_ms":{...}|null,                          the filter passes on the GPU (timer queries; iOS has none)
//    "gpu_frame_ms":{...}|null,                    the whole frame's work left on the GPU when the CPU was done (glFinish; a second, shorter
//                                                  window of 1/3 of the seconds, not part of the numbers above)
//    "gap_ms":{...},"late":N,                      present to present; late = over 25 ms (a picture shown one refresh late or more)
//    "complete":true}
// and a first line {"measure":1,"device":{...}}, a last one {"measure":1,"done":true,"complete":B}.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2::host {

class FilterMeasure {
 public:
  struct Step {
    const char* name;
    DisplayFilter filter;
  };
  static constexpr Step kSteps[] = {{"standard", DisplayFilter::Standard},
                                    {"xbrz", DisplayFilter::Xbrz},
                                    {"hqx", DisplayFilter::Hqx},
                                    {"crt", DisplayFilter::Crt},
                                    {"standard_gl", DisplayFilter::Standard}};   // Standart in the GL window, until the match ends
  static constexpr int kStepCount = int(sizeof kSteps / sizeof kSteps[0]);
  static constexpr double kSettleS = 1.0;
  static constexpr double kGiveUpS = 420.0;   // from the start of the session

  enum class Do : uint8_t { Nothing, StartSingle, SetFilter, FinishOn, End };
  struct Frame {
    double now_s = 0;
    bool home = false, in_session = false, battle = false;   // battle: a round is played, drawn and not decided
    uint64_t ds_frames = 0;
    int k = 0;
    double cost_ms = -1, present_ms = -1, gpu_ms = -1, finish_ms = -1;
  };

  FilterMeasure() {
    if (const char* v = std::getenv("BLT2_FILTER_MEASURE"); v != nullptr && *v != '\0') seconds_ = std::clamp(std::atof(v), 1.0, 60.0);
  }
  bool on() const { return seconds_ > 0 && phase_ != Phase::Done; }
  DisplayFilter filter() const { return kSteps[step_].filter; }
  void set_output(const std::string& path) { path_ = path; }
  void device(const std::string& json) { device_ = json; }

  // once per presented frame; what the host must do now
  Do frame(const Frame& f) {
    if (!on()) return Do::Nothing;
    switch (phase_) {
      case Phase::Wait:
        if (!f.home) t_ = f.now_s;
        if (f.now_s - t_ < 1.0) return Do::Nothing;
        phase_ = Phase::Boot;
        t0_ = f.now_s;
        return Do::StartSingle;
      case Phase::Boot:
      case Phase::Settle:
      case Phase::Run:
      case Phase::Finish: break;
      case Phase::Done: return Do::Nothing;
    }
    if (f.in_session) seen_ = true;
    if ((seen_ && !f.in_session) || f.now_s - t0_ > kGiveUpS) return end(false);
    if (!f.battle) {
      last_ = -1;
      return Do::Nothing;
    }
    const double dt = last_ >= 0 ? f.now_s - last_ : -1;
    const uint64_t dds = last_ >= 0 && f.ds_frames >= last_ds_ ? f.ds_frames - last_ds_ : 0;
    last_ = f.now_s;
    last_ds_ = f.ds_frames;
    if (dt >= 0) spent_ += dt;
    if (phase_ == Phase::Boot) {
      line("{\"measure\":1,\"device\":" + (device_.empty() ? "{}" : device_) + ",\"seconds\":" + num(seconds_) + "}");
      return begin_step(0);
    }
    if (phase_ == Phase::Settle) {
      if (spent_ < kSettleS) return Do::Nothing;
      go(Phase::Run);
      return Do::Nothing;
    }
    if (dt < 0) return Do::Nothing;
    if (phase_ == Phase::Run) {
      cost_.push_back(f.cost_ms);
      present_.push_back(f.present_ms);
      gap_.push_back(dt * 1000.0);
      if (f.gpu_ms >= 0) gpu_.push_back(f.gpu_ms);
      ds_ += dds;
      k_ = f.k;
      if (spent_ < seconds_) return Do::Nothing;
      span_ = spent_;
      go(Phase::Finish);
      if (step_ == 0) return finish_step();   // the renderer of Standart is not OpenGL
      return Do::FinishOn;
    }
    if (f.finish_ms >= 0) finish_.push_back(f.finish_ms);
    return spent_ < seconds_ / 3 ? Do::Nothing : finish_step();
  }

 private:
  enum class Phase : uint8_t { Wait, Boot, Settle, Run, Finish, Done };

  static std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f", v);
    return b;
  }
  static double pct(std::vector<double> v, double q) {
    std::sort(v.begin(), v.end());
    const size_t r = size_t(q * double(v.size()) + 0.999999);   // nearest rank
    return v[std::min(v.size() - 1, r > 0 ? r - 1 : 0)];
  }
  static std::string stats(const std::vector<double>& v) {
    if (v.empty()) return "null";
    return "{\"p50\":" + num(pct(v, 0.50)) + ",\"p95\":" + num(pct(v, 0.95)) + ",\"p99\":" + num(pct(v, 0.99)) + ",\"max\":" + num(pct(v, 1.0)) + "}";
  }
  static int over(const std::vector<double>& v, double ms) {
    return int(std::count_if(v.begin(), v.end(), [ms](double x) { return x > ms; }));
  }
  void go(Phase p) {
    phase_ = p;
    spent_ = 0;
  }
  Do begin_step(int i) {
    step_ = i;
    go(Phase::Settle);
    last_ = -1;
    cost_.clear();
    present_.clear();
    gap_.clear();
    gpu_.clear();
    finish_.clear();
    ds_ = 0;
    return Do::SetFilter;
  }
  Do finish_step() {
    const size_t n = cost_.size();
    line("{\"measure\":1,\"step\":\"" + std::string(kSteps[step_].name) + "\",\"k\":" + std::to_string(k_) + ",\"seconds\":" + num(span_) +
         ",\"frames\":" + std::to_string(n) + ",\"fps\":" + num(span_ > 0 ? double(n) / span_ : 0) + ",\"ds_fps\":" +
         num(span_ > 0 ? double(ds_) / span_ : 0) + ",\"cost_ms\":" + stats(cost_) + ",\"over_16_7\":" + std::to_string(over(cost_, 16.7)) +
         ",\"present_ms\":" + stats(present_) + ",\"gpu_ms\":" + stats(gpu_) + ",\"gpu_frame_ms\":" + stats(finish_) + ",\"gap_ms\":" + stats(gap_) +
         ",\"late\":" + std::to_string(over(gap_, 25.0)) + ",\"complete\":true}");
    if (step_ + 1 >= kStepCount) return end(true);
    return begin_step(step_ + 1);   // SetFilter also ends the glFinish window
  }
  Do end(bool complete) {
    if (!complete) line("{\"measure\":1,\"step\":\"" + std::string(kSteps[step_].name) + "\",\"complete\":false}");
    line(std::string("{\"measure\":1,\"done\":true,\"complete\":") + (complete ? "true" : "false") + "}");
    phase_ = Phase::Done;
    return Do::End;
  }
  void line(const std::string& s) {
    std::fprintf(stderr, "[filter-measure] %s\n", s.c_str());
    if (path_.empty()) return;
    if (std::FILE* f = std::fopen(path_.c_str(), first_ ? "w" : "a"); f != nullptr) {
      std::fprintf(f, "%s\n", s.c_str());
      std::fclose(f);
      first_ = false;
    }
  }

  double seconds_ = 0;
  Phase phase_ = Phase::Wait;
  int step_ = 0, k_ = 0;
  bool seen_ = false, first_ = true;
  double t_ = 0, t0_ = 0, last_ = -1, spent_ = 0, span_ = 0;
  uint64_t last_ds_ = 0, ds_ = 0;
  std::vector<double> cost_, present_, gap_, gpu_, finish_;
  std::string path_, device_;
};

}  // namespace blt2::host
