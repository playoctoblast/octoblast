// app20/voice/playout.cpp -- see playout.h.
#include "voice/playout.h"

#include <algorithm>

namespace blt2::voice {

namespace {
constexpr double kSamplesPerUs = double(kRate) / 1e6;
}

// ───────────────────────────────────────────── DeviceMeter ─────────────────────────────────────────────

void DeviceMeter::queued(uint64_t pos, uint64_t now_us) {
  const uint32_t h = m_head_.load(std::memory_order_relaxed);
  const uint32_t t = m_tail_.load(std::memory_order_acquire);
  if (h - t >= uint32_t(kMarks)) {   // the device has not read for 2.5 s: this frame's slack is not measured
    dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  marks_[h % kMarks] = Mark{pos, now_us};
  m_head_.store(h + 1, std::memory_order_release);
}

void DeviceMeter::on_pull(uint64_t now_us, uint64_t pos, uint32_t need, size_t have, bool live) {
  // a pull of another size (the room's device -> the game's callback): a new device rhythm
  const bool new_rhythm = prev_need_ == 0 || need > prev_need_ + prev_need_ / 4 || need + need / 4 < prev_need_;
  if (new_rhythm) {
    period_ = early_ = 0;
    rhythm_pulls_ = 0;
  } else if (prev_us_ != 0 && now_us > prev_us_ && now_us - prev_us_ < 200000) {
    const double dt = double(now_us - prev_us_);
    if (period_ == 0) {
      period_ = dt;
    } else {
      // a device whose pulls fall on its hardware's period boundaries comes up to one boundary early now and then
      early_ = std::max(early_ * 0.995, period_ - dt);
      period_ += (dt - period_) / 8.0;
    }
  }
  prev_us_ = now_us;
  prev_need_ = need;
  need_.store(need, std::memory_order_relaxed);
  period_us_.store(uint32_t(period_), std::memory_order_relaxed);
  if (rhythm_pulls_ < 48) ++rhythm_pulls_;
  // a young rhythm may not have shown its early pulls yet (one in ~15 for SDL resampling to the hardware's period)
  early_us_.store(uint32_t(rhythm_pulls_ < 48 ? std::max(early_, period_ / 3.0) : early_), std::memory_order_relaxed);
  last_us_.store(now_us, std::memory_order_relaxed);
  // the frames whose first sample this pull reads (positions [pos, pos + need)): their slack
  const uint32_t h = m_head_.load(std::memory_order_acquire);
  uint32_t t = m_tail_.load(std::memory_order_relaxed);
  const uint64_t end = pos + std::min<uint64_t>(need, have);
  uint32_t n = 0;
  int32_t lo = PullStats::kNoSlack;
  while (t != h && marks_[t % kMarks].pos < end) {
    const Mark& mk = marks_[t % kMarks];
    if (mk.pos >= pos) {   // (one before pos was drained by a flush: never read)
      const int64_t s = int64_t(now_us) - int64_t(mk.us);
      lo = std::min<int32_t>(lo, int32_t(std::clamp<int64_t>(s, -(1 << 30), 1 << 30)));
      ++n;
    }
    ++t;
  }
  m_tail_.store(t, std::memory_order_release);
  if (n > 0) {
    frames_.fetch_add(n, std::memory_order_relaxed);
    int32_t cur = slack_min_.load(std::memory_order_relaxed);
    while (lo < cur && !slack_min_.compare_exchange_weak(cur, lo, std::memory_order_relaxed)) {
    }
  }
  if (live && have < need) shorts_.fetch_add(1, std::memory_order_relaxed);
  pulls_.fetch_add(1, std::memory_order_release);
}

PullStats DeviceMeter::take() {
  PullStats d;
  const uint32_t p = pulls_.load(std::memory_order_acquire);
  const uint32_t s = shorts_.load(std::memory_order_relaxed);
  const uint32_t f = frames_.load(std::memory_order_relaxed);
  d.pulls = p - pulls_seen_;
  d.shorts = s - shorts_seen_;
  d.frames = f - frames_seen_;
  pulls_seen_ = p;
  shorts_seen_ = s;
  frames_seen_ = f;
  d.slack_min_us = slack_min_.exchange(PullStats::kNoSlack, std::memory_order_relaxed);
  d.need = need_.load(std::memory_order_relaxed);
  d.last_us = last_us_.load(std::memory_order_relaxed);
  d.period_us = period_us_.load(std::memory_order_relaxed);
  d.early_us = early_us_.load(std::memory_order_relaxed);
  return d;
}

// ───────────────────────────────────────────── PlayoutClock ─────────────────────────────────────────────

void PlayoutClock::reset_window() {
  win_min_ = PullStats::kNoSlack;
  win_frames_ = 0;
  win_ticks_ = 0;
}

uint32_t PlayoutClock::pad_for(uint64_t now_us, size_t ring, uint64_t first_tick_us) const {
  // the device's next pull on its average rhythm (0.5 ms early for the dispatch); unknown or overdue: now
  double c0 = double(now_us);
  if (pull_us_ != 0 && pull_period_us_ > 0) {
    const double next = double(pull_us_) + pull_period_us_ - 500.0;
    if (next > c0) c0 = next;
  }
  // the worst pull finds (ring + pad) + what the ticks add from the first one on (on average 48 samples per ms)
  // - what the pulls take from the next one on; its minimum over the phases is (ring + pad) + 48 * (c0 - first tick),
  // less what a pull that comes early (pull_early_us_ before its rhythm) takes before its time
  const double want = double(need_) + double(margin_samples()) + kSamplesPerUs * pull_early_us_ -
                      kSamplesPerUs * (c0 - double(first_tick_us));
  const double pad = std::ceil(want) - double(ring);
  return pad > 0 ? uint32_t(std::min(pad, 4.0 * kFrameSamples)) : 0;
}

uint32_t PlayoutClock::update(uint64_t now_us, size_t ring, const PullStats& d) {
  if (d.need > 0) need_ = d.need;
  if (d.last_us != 0) {
    pull_us_ = d.last_us;
    pull_period_us_ = double(d.period_us);
    pull_early_us_ = double(d.early_us);
  }
  if (!running_) return 0;
  if (d.slack_min_us != PullStats::kNoSlack) win_min_ = std::min(win_min_, d.slack_min_us);
  win_frames_ += d.frames;
  if (d.shorts > 0) {   // a gap was heard: lead again (a device switch, a thread held up beyond the margin)
    ++repads;
    last_repad_ms = int64_t((now_us - start_us_) / 1000);
    margin_us_ = std::min(margin_us_ + kMarginStepUs, kMarginMaxUs);
    reset_window();
    hist_n_ = 0;   // the slack seen before the gap no longer holds
    const uint32_t pad = pad_for(now_us, ring, next_us_ > now_us ? next_us_ : now_us);
    shift_us_ -= double(pad) / kSamplesPerUs;
    return pad;
  }
  return 0;
}

uint32_t PlayoutClock::start(uint64_t now_us, size_t ring) {
  running_ = true;
  ++starts;
  start_us_ = now_us;
  next_f_ = double(now_us);
  next_us_ = now_us;
  period_ = double(kTickUs);
  reset_window();
  hist_n_ = 0;
  shift_us_ = 0;
  return pad_for(now_us, ring, now_us);
}

void PlayoutClock::stop() {
  running_ = false;
  period_ = double(kTickUs);
  reset_window();
}

PlayoutClock::Tick PlayoutClock::tick(uint64_t now_us, size_t ring) {
  ++ticks;
  const uint64_t late = now_us > next_us_ ? now_us - next_us_ : 0;
  late2 += late > 2000 ? 1 : 0;
  late5 += late > 5000 ? 1 : 0;
  late10 += late > 10000 ? 1 : 0;
  if (now_us > next_us_ + uint64_t(kResyncTicks) * kTickUs) {   // held up: the frames wait in the jitter buffers instead
    next_f_ = double(now_us);
    ++resyncs;
  }
  Tick r = Tick::Play;
  stalled_ = false;
  if (++win_ticks_ >= kWindowTicks) {
    if (win_frames_ >= 3 && win_min_ != PullStats::kNoSlack) {
      for (int i = kHistory - 1; i > 0; --i) {
        hist_min_[size_t(i)] = hist_min_[size_t(i - 1)];
        hist_shift_[size_t(i)] = hist_shift_[size_t(i - 1)];
      }
      hist_min_[0] = double(win_min_);
      hist_shift_[0] = shift_us_;
      hist_n_ = std::min(hist_n_ + 1, kHistory);
    }
    if (hist_n_ > 0) {
      // the smallest slack of the last 2 s, as it would be now -> the margin: half the error per window (the period
      // fraction err / 1 s moves the ticks by err / 2 over the next 25 ticks)
      double low = 1e18;
      for (int i = 0; i < hist_n_; ++i) low = std::min(low, hist_min_[size_t(i)] - (shift_us_ - hist_shift_[size_t(i)]));
      double err = low - double(margin_us_);
      if (hist_n_ < kHistory) err = std::min(err, 0.0);   // the first 2 s of a spurt only ever add slack
      if (err >= double(kTickUs)) {   // a whole tick too early: this tick holds
        r = Tick::Hold;
        ++holds;
      }
      period_ = double(kTickUs) * (1.0 + std::clamp(err / 1e6, -kMaxTrim, kMaxTrim));
    }
    margin_us_ = std::max(kMarginUs, margin_us_ - kMarginDecayUs);   // a window without a gap
    reset_window();
  }
  // far above any need (the device stopped pulling): hold, the jitter buffers keep the frames (and cap themselves)
  if (ring > size_t(2 * need_ + margin_samples() + 2 * uint32_t(kFrameSamples)) && r == Tick::Play) {
    r = Tick::Hold;
    ++holds;
    stalled_ = true;   // [3.6 J-SESLI]
    ++stalls;
  }
  shift_us_ += (period_ - double(kTickUs)) + (r == Tick::Hold ? double(kTickUs) : 0.0);
  next_f_ += period_;
  next_us_ = uint64_t(next_f_);
  return r;
}

}  // namespace blt2::voice
