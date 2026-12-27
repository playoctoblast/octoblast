// app20/session/xd_lock.h -- [3.7 X-60HZ, X-60HZ2] a session of this device alone (single player, Parti Modu) follows the display's
// refresh, so no picture is shown twice or left out (F-004 XD-BEAT; docs/v37/X-60HZ2.md, before it X-60HZ.md). No present ever waits for
// the display (ruling 448: no added key delay): only the moment a frame starts moves. On where kOnHere says so; BLT2_XD_LOCK=0 turns it
// off, 1 turns it on elsewhere, watch counts repeats and skips only and changes no pace.
//
// The game makes 59.8261 pictures a second, the display shows 60.000 (59.94, 120): every 5.7 s a picture is shown twice. With the lock
// the frame timer of net_pace_frame runs at the display's rate and at a fixed distance before its flip:
//   RefreshFit  the display's refresh times (the host's display clock) -> its real period and phase, or "not known"
//   Pace        the speed of the game: moves by at most 0.01 % a frame, stays within +0.5 %, and steers every frame's start to
//               flip - (what a frame costs until it is on the glass, or until its present) - margin
//   Hub         what the display clock's thread, the host's main thread and the session's thread tell each other
// The sound follows by the core's own resampler (SPU::SetOutputSkew with the same speed), so the queue neither grows nor empties.
// Only time and sound change: the emulated frames never see it (ruling 133).
//
// Never in a room, a replay, a rebuild (watching, a returned player, a newcomer for a seat) or a video export: session_may_lock().
// Never when the display, or a whole part of its rate, is not within 59.9 to 60.1 Hz, or its rate is unsteady: today's pace.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "session/session_api.h"

namespace blt2::session::xd {

constexpr double kGameS = 560190.0 / 33513982.0;   // one DS frame, 1 / 59.8261 s
constexpr double kLowHz = 59.9, kHighHz = 60.1;    // the pictures a second the lock may make
constexpr double kMaxSpeed = 1.005;                // against the DS

inline double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Where it runs without being asked. macOS: measured (docs/v37/X-60HZ2.md), and its display clock starts only where a picture cannot come out
// worse than today. The others have a display clock (host/desktop/display_clock.cpp, host/switch/display_clock_switch.h) that nobody has
// measured on a device yet, where a wrong guess of the display's last moment costs a refresh: today's pace until then.
#if defined(__APPLE__) && TARGET_OS_OSX
constexpr bool kOnHere = true;
#else
constexpr bool kOnHere = false;
#endif

enum class Mode : uint8_t { Off, Watch, Lock };
inline Mode mode_from(const char* v, bool here = kOnHere) {
  if (v == nullptr || *v == '\0') return here ? Mode::Lock : Mode::Off;
  return std::strcmp(v, "1") == 0 ? Mode::Lock : std::strcmp(v, "watch") == 0 ? Mode::Watch : Mode::Off;
}
inline Mode mode_from_env() {
  const char *v = std::getenv("BLT2_XD_LOCK"), *sound = std::getenv("BLT2_SP_PACE");
  // the old pace asked for by name (BLT2_SP_PACE=audio, the way back of local_pace.h) stays the old pace
  return mode_from(v, kOnHere && !(sound != nullptr && std::strcmp(sound, "audio") == 0));
}

// The whole list of who may: a session whose game nobody else's clock drives.
inline bool session_may_lock(const SessionConfig& c) {
  const bool alone = c.kind == SessionKind::Single || c.kind == SessionKind::Party;
  return alone && !c.spectator && !c.replay_source && !c.av_sink && c.rejoin_aid < 0 && !c.take_seat && c.relay_addr.empty() &&
         c.ticket.empty() && c.room_party_players == 0;
}

// ── the display ──
struct Display {
  double period = 0;   // seconds between two refreshes
  double at = 0;       // one flip (steady seconds): the others are whole periods away
  int per_frame = 0;   // refreshes a game picture stays on the screen; 0 = this rate is not for the lock
};

inline int refreshes_per_frame(double period) {
  if (!(period > 1e-4)) return 0;
  const double hz = 1.0 / period;
  const int m = int(std::lround(hz / 60.0));
  return m >= 1 && hz / m >= kLowHz && hz / m <= kHighHz ? m : 0;
}

class RefreshFit {
 public:
  static constexpr size_t kKeep = 240, kNeed = 90;
  static constexpr double kStaleS = 0.3, kMaxRmsS = 0.0008;

  void add(double t) {
    if (n_ > 0) {
      const double dt = t - last();
      if (dt < 0.0005) return;         // the same refresh again
      if (dt > kStaleS) n_ = 0;        // asleep, another mode: a new start
    }
    t_[(head_ + n_) % kKeep] = t;
    if (n_ < kKeep) ++n_;
    else head_ = (head_ + 1) % kKeep;
    ++serial_;
  }
  void reset() { n_ = head_ = 0; ++serial_; }

  // false: too few refreshes yet, none lately, or they do not come evenly (a variable rate)
  bool get(double now, Display* d) const {
    if (n_ < kNeed || now - last() > kStaleS) return false;
    if (serial_ != done_) {
      done_ = serial_;
      ok_ = fit();
    }
    if (ok_) *d = d_;
    return ok_;
  }

 private:
  double last() const { return t_[(head_ + n_ - 1) % kKeep]; }
  bool fit() const {
    std::array<double, kKeep> t{}, dt{}, k{};
    for (size_t i = 0; i < n_; ++i) t[i] = t_[(head_ + i) % kKeep];
    for (size_t i = 1; i < n_; ++i) dt[i - 1] = t[i] - t[i - 1];
    std::nth_element(dt.begin(), dt.begin() + long((n_ - 1) / 2), dt.begin() + long(n_ - 1));
    const double p0 = dt[(n_ - 1) / 2];
    size_t single = 0;
    double at = t[0], at_k = 0;   // a smoothed refresh, so that one late callback does not shift the count
    for (size_t i = 1; i < n_; ++i) {
      const double step = std::round((t[i] - at) / p0);
      k[i] = at_k + step;
      single += k[i] - k[i - 1] == 1.0;
      at += step * p0;
      at_k = k[i];
      at += 0.1 * (t[i] - at);
    }
    if (single * 10 < (n_ - 1) * 9) return false;
    // a straight line through (k, t); a second time without the samples that lie far off (a callback that ran late)
    double a = 0, b = p0, rms = 1;
    size_t used = 0;
    for (int pass = 0; pass < 2; ++pass) {
      double sk = 0, st = 0, skk = 0, skt = 0, m = 0;
      const double t0 = t[0], cut = std::max(3 * rms, 0.0002);
      for (size_t i = 0; i < n_; ++i) {
        const double y = t[i] - t0;
        if (pass > 0 && std::abs(y - (a + b * k[i])) > cut) continue;
        sk += k[i]; st += y; skk += k[i] * k[i]; skt += k[i] * y; m += 1;
      }
      const double den = m * skk - sk * sk;
      if (m < double(kNeed) * 0.8 || den <= 0) return false;
      b = (m * skt - sk * st) / den;
      a = (st - b * sk) / m;
      double e2 = 0;
      used = 0;
      for (size_t i = 0; i < n_; ++i) {
        const double e = t[i] - t0 - (a + b * k[i]);
        if (pass > 0 && std::abs(e) > cut) continue;
        e2 += e * e;
        ++used;
      }
      rms = std::sqrt(e2 / double(std::max<size_t>(used, 1)));
    }
    if (used * 10 < n_ * 9 || rms > kMaxRmsS) return false;
    d_.period = b;
    d_.at = t[0] + a + b * k[n_ - 1];
    d_.per_frame = refreshes_per_frame(b);
    return true;
  }

  std::array<double, kKeep> t_{};
  size_t head_ = 0, n_ = 0;
  uint64_t serial_ = 0;
  mutable uint64_t done_ = UINT64_MAX;
  mutable bool ok_ = false;
  mutable Display d_;
};

// ── the pace ──
class Pace {
 public:
  static constexpr double kStep = 0.0001;   // the speed changes by at most this much a frame: no step in the sound's pitch
  static constexpr double kSlew = 0.002;    // what it leaves the display's own rate by while it looks for its place
  static constexpr double kFrames = 60;     // the last millisecond is closed over about a second

  // The length of the frame that ends at last_due + it. `d` nullptr = no lock (any more): the speed goes back to 1 as gently.
  // `lead` = how long before a flip a frame has to start.
  double next(double last_due, const Display* d, double lead) {
    double goal = 1.0;
    err_ = 1.0;
    if (d != nullptr && d->per_frame > 0) {
      const double frame = d->per_frame * d->period, base = kGameS / frame;
      const double up = std::min(kSlew, kMaxSpeed - base), down = kSlew;
      double e = std::fmod(last_due + frame - (d->at - lead), d->period);   // the next start comes this much after its place
      if (e < 0) e += d->period;
      if (e * down > (d->period - e) * up) e -= d->period;   // the quicker way round
      err_ = e;
      goal = base + std::clamp(e / (kFrames * frame), -down, up);
    }
    speed_ += std::clamp(goal - speed_, -kStep, kStep);
    if (d == nullptr && std::abs(speed_ - 1.0) < 1e-9) speed_ = 1.0;
    in_place_ = d != nullptr && std::abs(err_) < (locked() ? 0.003 : 0.001) ? in_place_ + 1 : 0;
    return kGameS / speed_;
  }
  double speed() const { return speed_; }     // 1 = the DS's own; also the sound's resampling factor
  bool locked() const { return in_place_ >= 30; }
  double error() const { return err_; }       // seconds; 1 = no lock
  void reset() { speed_ = 1.0; err_ = 1.0; in_place_ = 0; }

 private:
  double speed_ = 1.0, err_ = 1.0;
  int in_place_ = 0;
};

// What a frame costs from its start until it is there: nearly the slowest (19 of 20 are quicker; goes up quickly, comes down slowly), or the
// middle one.
class CostMeter {
 public:
  explicit CostMeter(double quicker = 0.95) : quicker_(quicker) {}
  void add(double s) {
    if (!(s >= 0 && s < 0.1)) return;
    q_ += s > q_ ? quicker_ * kGain : -(1 - quicker_) * kGain;
    q_ = std::clamp(q_, 0.0005, 0.014);
  }
  double value() const { return q_; }

 private:
  static constexpr double kGain = 0.00005;
  double q_ = 0.005, quicker_;
};

// Repeats and skips as the refresh times say: every new picture is shown from the first flip after its present.
class Tally {
 public:
  struct Sum { uint64_t pictures = 0, repeats = 0, skips = 0; };
  void picture(double ready, uint64_t ds_frame, const Display& d) {
    const double flip = d.at + std::ceil((ready - d.at) / d.period) * d.period;
    if (have_ && ds_frame > frame_ && d.per_frame > 0 && flip - flip_ < 1.0) {
      const long n = std::lround((flip - flip_) / d.period);
      ++sum_.pictures;
      sum_.skips += (ds_frame - frame_ - 1) + (n == 0);
      if (n > d.per_frame) sum_.repeats += uint64_t(n - d.per_frame);
    }
    if (have_ && ds_frame <= frame_) return;
    have_ = true;
    flip_ = flip;
    frame_ = ds_frame;
  }
  bool taken(double ready, const Display& d) const {   // the refresh that would show it has a picture already
    return have_ && d.at + std::ceil((ready - d.at) / d.period) * d.period < flip_ + d.period / 2;
  }
  void gap() { have_ = false; }
  Sum take() { return std::exchange(sum_, Sum{}); }

 private:
  bool have_ = false;
  double flip_ = 0;
  uint64_t frame_ = 0;
  Sum sum_;
};

// ── one per process (one session at a time) ──
class Hub {
 public:
  static constexpr double kMarginS = 0.004;     // nearly every frame is presented this long before the display takes it (the graphics card has to
                                                // finish it in between), unless the clock knows better (set_aim). A guess: not measured on a device
  static constexpr int kSureFrames = 60;        // everything has to be right for a second before the lock takes hold

  // the session's create / end (its thread)
  void begin(const SessionConfig& c, Mode m) {
    std::lock_guard<std::mutex> l(m_);
    const Mode now = session_may_lock(c) ? m : Mode::Off;
    clear();
    margin_ = kMarginS;
    middle_ = false;
    if (m != Mode::Off)
      std::fprintf(stderr, "[xd] the display's pace: %s\n", now == Mode::Off ? "not for this kind of session" : now == Mode::Lock ? "where the display allows it" : "counts only");
    mode_.store(now);
  }
  void end() {
    mode_.store(Mode::Off);
    std::lock_guard<std::mutex> l(m_);
    clear();
  }
  bool locks() const { return mode_.load(std::memory_order_relaxed) == Mode::Lock; }     // the session's pace may follow
  bool engaged() const { return on_.load(std::memory_order_relaxed); }                   // the display has the pace now
  bool in_place() const { return in_place_.load(std::memory_order_relaxed); }            // and the frames are where they belong
  bool wants_display() const { return mode_.load(std::memory_order_relaxed) != Mode::Off; }   // the host runs its display clock

  // the display clock's thread: the moment up to which a picture is still taken for the next refresh
  void refresh(double t) {
    std::lock_guard<std::mutex> l(m_);
    fit_.add(t);
  }
  // Where pictures queue for the display: whether one presented now would be the second for its refresh while the lock has the pace. Such a
  // picture would make every later one a refresh late, for good; the host leaves it out.
  bool crowded(double now) {
    if (!engaged()) return false;
    std::lock_guard<std::mutex> l(m_);
    Display d;
    return fit_.get(now, &d) && tally_.taken(now, d);
  }
  // The display clock, where the display's own timing says when a picture may come: the middle one of the pictures is there `s` before the refresh.
  void set_aim(double s) {
    std::lock_guard<std::mutex> l(m_);
    margin_ = s;
    if (const char* v = std::getenv("BLT2_XD_AIM_MS"); v != nullptr && *v != '\0') margin_ = std::atof(v) / 1e3;   // measurements only
    if (!std::exchange(middle_, true)) cost_ = CostMeter(0.5);
  }
  void display_changed() {   // another screen, another mode
    std::lock_guard<std::mutex> l(m_);
    fit_.reset();
    tally_.gap();
  }

  // the host's loop, right after a present: game picture `ds_frame` was ready (on the glass where the host knows that) at `ready`; `play` =
  // normal play that the player sees.
  // True once a minute: `line` is for the log.
  bool presented(uint64_t ds_frame, double ready, bool play, std::string* line) {
    if (!wants_display()) return false;
    std::lock_guard<std::mutex> l(m_);
    Display d;
    const bool known = fit_.get(ready, &d);
    play_t_ = play ? ready : -1;
    if (!play || !known) tally_.gap();
    if (!play) {
      line_t_ = -1;
      return false;
    }
    if (ds_frame > shown_) {
      const Start& s = start_[ds_frame % start_.size()];
      if (s.frame.load(std::memory_order_acquire) == ds_frame) cost_.add(ready - s.t.load(std::memory_order_relaxed));
      shown_ = ds_frame;
    }
    if (known) tally_.picture(ready, ds_frame, d);
    if (line_t_ < 0) line_t_ = ready;
    if (ready - line_t_ < 60.0) return false;
    const Tally::Sum t = tally_.take();
    char b[320];
    std::snprintf(b, sizeof b, "mode=%s display_hz=%.3f per_picture=%d secs=%.0f pictures=%llu repeats=%llu skips=%llu locked=%.0f%% taken=%llu "
                  "lost=%llu speed=%.5f off_ms=%.2f cost_ms=%.1f margin_ms=%.1f",
                  locks() ? "lock" : "watch", known ? 1.0 / d.period : 0.0, known ? d.per_frame : 0, ready - line_t_, (unsigned long long)t.pictures,
                  (unsigned long long)t.repeats, (unsigned long long)t.skips, 100.0 * double(locked_n_) / double(std::max<uint64_t>(steps_n_, 1)),
                  (unsigned long long)taken_, (unsigned long long)lost_, pace_.speed(), known && pace_.error() < 1 ? pace_.error() * 1e3 : 0.0,
                  cost_.value() * 1e3, margin(known ? d.period : kGameS) * 1e3);
    *line = b;
    line_t_ = ready;
    locked_n_ = steps_n_ = 0;
    return true;
  }

  // The session's thread, once per paced frame: the length of the frame that starts at last_due. `steady` = the sound runs and has
  // enough in its queue. A frame timer that had to jump (`moved`) starts over.
  double next(double now, double last_due, bool steady) {
    std::unique_lock<std::mutex> l(m_, std::try_to_lock);
    if (!l.owns_lock()) return kGameS / pace_.speed();   // the game's thread never waits for the others here: this frame as the last one
    if (moved_.exchange(false)) drop("the frame timer had to start again");
    Display d;
    const bool known = fit_.get(now, &d) && d.per_frame > 0;
    const bool seen = play_t_ > 0 && now - play_t_ < 0.25;
    const char* why = !known ? "the display's rate is not known or not for it" : !seen ? "not in play or not seen" : !steady ? "the sound ran short" : nullptr;
    if (why != nullptr) drop(why);
    else ++sure_;
    const bool want = sure_ >= kSureFrames;
    const double len = pace_.next(last_due, want ? &d : nullptr, cost_.value() + margin(d.period));
    if (want && !on_) {
      on_ = true;
      ++taken_;
      std::fprintf(stderr, "[xd] takes the display's pace: %.3f Hz, %d refresh%s a picture, %.4f times the DS's speed\n", 1.0 / d.period, d.per_frame,
                   d.per_frame == 1 ? "" : "es", kGameS / (d.per_frame * d.period));
    }
    ++steps_n_;
    locked_n_ += pace_.locked();
    in_place_.store(on_ && pace_.locked(), std::memory_order_relaxed);
    return len;
  }
  double speed() const { return pace_.speed(); }   // the session's thread
  bool locked() const { return pace_.locked(); }
  void moved() { moved_.store(true); }   // the frame timer jumped (a long stall, a refill of the sound); next() acts on it
  void stopped() {   // no frame timer or no sound device: the DS's own pace at once
    std::lock_guard<std::mutex> l(m_);
    drop("the sound or the game stopped");
    pace_.reset();
  }
  void started(uint64_t frame, double t) {   // the picture the host will show as `frame` (SessionStats::frames) starts at t
    Start& s = start_[frame % start_.size()];
    s.t.store(t, std::memory_order_relaxed);
    s.frame.store(frame, std::memory_order_release);
  }

 private:
  struct Start { std::atomic<uint64_t> frame{0}; std::atomic<double> t{0}; };   // a slot is used again 64 frames later: never read then
  double margin(double period) const { return middle_ ? margin_ : std::min(margin_, period / 3); }
  void drop(const char* why) {
    sure_ = 0;
    in_place_.store(false, std::memory_order_relaxed);
    if (!on_) return;
    on_ = false;
    ++lost_;
    std::fprintf(stderr, "[xd] back to the DS's pace: %s\n", why);
  }
  void clear() {
    fit_.reset();
    pace_.reset();
    cost_ = CostMeter{};
    tally_ = Tally{};
    for (Start& s : start_) s.frame.store(0);
    moved_.store(false);
    shown_ = taken_ = lost_ = locked_n_ = steps_n_ = 0;
    play_t_ = line_t_ = -1;
    sure_ = 0;
    on_ = false;
    in_place_ = false;
  }

  std::atomic<Mode> mode_{Mode::Off};
  mutable std::mutex m_;
  RefreshFit fit_;
  Pace pace_;
  CostMeter cost_;
  Tally tally_;
  std::array<Start, 64> start_{};
  uint64_t shown_ = 0, taken_ = 0, lost_ = 0, locked_n_ = 0, steps_n_ = 0;
  double play_t_ = -1, line_t_ = -1, margin_ = kMarginS;
  bool middle_ = false;   // set_aim
  int sure_ = 0;
  std::atomic<bool> moved_{false};
  std::atomic<bool> on_{false}, in_place_{false};   // written under m_
};
inline Hub g_hub;

}  // namespace blt2::session::xd
