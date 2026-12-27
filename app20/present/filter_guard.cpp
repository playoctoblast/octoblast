// app20/present/filter_guard.cpp -- see filter_guard.h.
#include "present/filter_guard.h"

#include <cstddef>

namespace blt2::present {

const char* to_string(GuardEvent e) {
  switch (e) {
    case GuardEvent::None: return "none";
    case GuardEvent::CheckPassed: return "check_passed";
    case GuardEvent::CheckFailed: return "check_failed";
    case GuardEvent::CheckNotMeasured: return "check_not_measured";
    case GuardEvent::WatchdogFired: return "watchdog_fired";
  }
  return "?";
}

void FilterGuard::restart_window(double now_s) {
  t0_ = now_s;
  win_first_ = -1;
  win_n_ = 0;
  sum_i_ = sum_ii_ = sum_t_ = sum_it_ = 0;
  hidden_ = false;
  chk_live_ = true;
  chk_cost_ = 0;
  chk_n_ = 0;
}

void FilterGuard::begin_check(double now_s) {
  mode_ = Mode::Checking;
  restart_window(now_s);
  held_ = false;
  chk_session_ = -1;
  check_room_slow_ = false;
  live_.clear();
  fps_ = 0;
}

void FilterGuard::clear_watch() {
  live_.clear();
  cost_.clear();
  cost_ms_ = -1;
  remote_slow_ = false;
  bad_since_ = -1;
}

void FilterGuard::watch(double now_s) {
  mode_ = Mode::Watching;
  t0_ = now_s;
  clear_watch();
  skip_on_ = skip_ready_ = false;
}

void FilterGuard::stop() {
  mode_ = Mode::Off;
  clear_watch();
  skip_on_ = skip_ready_ = false;
}

uint8_t not_play_of(const PlayPhase& p) {
  return uint8_t((p.round_decided ? kNotPlayRoundEnd : 0) | (p.round_end_screen ? kNotPlayRoundScreen : 0) |
                 (p.fast ? kNotPlayFast : 0) | (p.hidden ? kNotPlayHidden : 0));
}

std::string not_play_text(uint8_t mask) {
  if (mask == 0) return "play";
  std::string t;
  auto add = [&](uint8_t bit, const char* what) {
    if (!(mask & bit)) return;
    if (!t.empty()) t += ", ";
    t += what;
  };
  add(kNotPlayRoundEnd, "round end");
  add(kNotPlayRoundScreen, "round-end screen");
  add(kNotPlayFast, "replay not 1x / catch-up");
  add(kNotPlayHidden, "not seen");
  return t;
}

void FilterGuard::skip_tally(const FrameSample& s) {
  const double cost = s.local_ms < 0 ? -1 : (s.gpu_ms > s.local_ms ? s.gpu_ms : s.local_ms);
  if (!skip_on_) {
    skip_on_ = true;
    skip_ = SkippedRun{};
    skip_.from_s = s.now_s;
    skip_ds0_ = s.session_frames;
    skip_cost_sum_ = 0;
  }
  skip_.why = uint8_t(skip_.why | s.not_play);
  skip_.to_s = s.now_s;
  ++skip_.presents;
  skip_.ds_frames = s.session_frames >= skip_ds0_ ? s.session_frames - skip_ds0_ : 0;
  if (cost >= 0) {
    ++skip_.cost_n;
    skip_cost_sum_ += cost;
    skip_.cost_mean_ms = skip_cost_sum_ / skip_.cost_n;
    if (cost > skip_.cost_max_ms) skip_.cost_max_ms = cost;
  }
}

void FilterGuard::skip_end() {
  if (!skip_on_) return;
  skip_on_ = false;
  skip_done_ = skip_;
  skip_ready_ = true;
}

bool FilterGuard::take_skipped(SkippedRun* out) {
  if (!skip_ready_) return false;
  skip_ready_ = false;
  if (out) *out = skip_done_;
  return true;
}

double FilterGuard::check_left_s(double now_s) const {
  if (mode_ != Mode::Checking) return 0;
  if (held_) return cfg_.check_s;   // [Y-OYUNFILTRE] waiting: all of it is still to come
  const double end = (win_first_ < 0 ? t0_ + cfg_.warmup_s : win_first_) + cfg_.check_s;
  return end > now_s ? end - now_s : 0;
}

double FilterGuard::bad_run_s(double now_s) const {
  return (mode_ == Mode::Watching && bad_since_ >= 0) ? now_s - bad_since_ : 0;
}

GuardEvent FilterGuard::on_frame(const FrameSample& s) {
  if (mode_ == Mode::Checking) {
    // [Y-OYUNFILTRE] inside a session only its played frames are measured: anything else starts the warm-up again (a hidden window stays
    // the NotMeasured case below)
    held_ = s.session && s.visible && (!s.session_live || (s.not_play & ~unsigned(kNotPlayHidden)) != 0);
    const bool moved = chk_session_ >= 0 && chk_session_ != int(s.session);   // a game began or ended under the check: one kind of frames only
    chk_session_ = int(s.session);
    if (held_ || moved) {
      restart_window(s.now_s);
      return GuardEvent::None;
    }
    if (s.now_s < t0_ + cfg_.warmup_s) return GuardEvent::None;
    if (!s.visible) hidden_ = true;
    if (win_first_ < 0) win_first_ = s.now_s;   // the measured window starts at the first present after the warm-up
    const double i = double(win_n_), t = s.now_s - win_first_;
    sum_i_ += i;
    sum_ii_ += i * i;
    sum_t_ += t;
    sum_it_ += i * t;
    ++win_n_;
    if (!s.session || !s.session_live) chk_live_ = false;
    if (s.local_ms >= 0) {
      chk_cost_ += s.gpu_ms > s.local_ms ? s.gpu_ms : s.local_ms;
      ++chk_n_;
    } else {
      chk_live_ = false;   // a host that reports no cost keeps the rate-only rule
    }
    if (t < cfg_.check_s) return GuardEvent::None;
    // the window is full: frame time = the least-squares slope of t over i (a frame slower than the whole window
    // ends it at once: then two points, the slope is that frame)
    const double n = double(win_n_);
    const double den = n * sum_ii_ - sum_i_ * sum_i_;
    const double slope = den > 0 ? (n * sum_it_ - sum_i_ * sum_t_) / den : t;
    fps_ = slope > 0 ? 1.0 / slope : 0.0;
    if (hidden_) {
      mode_ = Mode::Off;
      return GuardEvent::CheckNotMeasured;
    }
    const bool rate_ok = fps_ + 1e-6 >= cfg_.min_fps;
    check_room_slow_ = !rate_ok && chk_live_ && chk_n_ > 0 && check_cost_ms() <= frame_budget_ms() + 1e-6;   // [Y-OYUNFILTRE] V3U-2's rule
    if (rate_ok || check_room_slow_) {
      const double fps = fps_;
      watch(s.now_s);
      fps_ = fps;
      return GuardEvent::CheckPassed;
    }
    mode_ = Mode::Off;
    return GuardEvent::CheckFailed;
  }
  if (mode_ == Mode::Watching) {
    // [KUCUK-4, ruling 261] a live frame that is not normal play is not judged: it restarts the watchdog as a frame that is
    // not live does (the thresholds are unchanged); its cost is tallied for the log
    if (s.session_live && s.not_play != 0) skip_tally(s);
    else skip_end();
    if (!s.session_live || s.not_play != 0 || s.now_s - t0_ < cfg_.grace_s) {
      clear_watch();
      return GuardEvent::None;
    }
    // [V3U-2] this device's cost of the frame, over the same window as the rate
    if (s.local_ms >= 0) {
      cost_.emplace_back(s.now_s, s.gpu_ms > s.local_ms ? s.gpu_ms : s.local_ms);
      while (!cost_.empty() && cost_.front().first <= s.now_s - cfg_.rate_window_s) cost_.pop_front();
      double sum = 0;
      for (const auto& c : cost_) sum += c.second;
      cost_ms_ = sum / double(cost_.size());
    } else {
      cost_.clear();
      cost_ms_ = -1;
    }
    if (!live_.empty() && s.session_frames == live_.back().second) return GuardEvent::None;   // no new DS frame
    live_.emplace_back(s.now_s, s.session_frames);
    while (live_.size() >= 2 && live_[1].first <= s.now_s - cfg_.rate_window_s) live_.pop_front();
    if (live_.back().first - live_.front().first + 1e-9 < cfg_.rate_window_s) return GuardEvent::None;
    // frames per second = the inverse of the least-squares slope of time over the DS frame number
    const double t0 = live_.front().first, f0 = double(live_.front().second);
    double n = 0, sx = 0, sxx = 0, sy = 0, sxy = 0;
    for (const auto& [t, f] : live_) {
      const double x = double(f) - f0, y = t - t0;
      n += 1;
      sx += x;
      sxx += x * x;
      sy += y;
      sxy += x * y;
    }
    const double den = n * sxx - sx * sx;
    const double slope = den > 0 ? (n * sxy - sx * sy) / den : 0;
    fps_ = slope > 0 ? 1.0 / slope : 0;
    // [V3U-2] bad = the room is under min_fps AND this device cannot hold min_fps by itself (its frame cost is over the
    // budget); a device that reports no cost keeps the rate-only rule
    const bool rate_bad = fps_ + 1e-6 < cfg_.min_fps;
    const bool local_bad = cost_ms_ < 0 || cost_ms_ > frame_budget_ms() + 1e-6;
    remote_slow_ = rate_bad && !local_bad;
    if (!rate_bad || !local_bad) {
      bad_since_ = -1;
      return GuardEvent::None;
    }
    if (bad_since_ < 0) bad_since_ = s.now_s;
    if (s.now_s - bad_since_ >= cfg_.watchdog_s) {
      mode_ = Mode::Off;
      const double cost = cost_ms_;
      clear_watch();
      cost_ms_ = cost;   // kept for the report (local_fps() of the firing second)
      return GuardEvent::WatchdogFired;
    }
  }
  return GuardEvent::None;
}

}  // namespace blt2::present
