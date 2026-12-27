// app20/host/common/pace_meter.h -- [3.7 X-AKIS] one log line a minute that says how evenly the game's pictures come and whether the
// sound keeps up with them (docs/v37/X-AKIS.md). Every platform's main program feeds it once per presented frame.
//
//   [perf] pace kind=single by=clock secs=60 frames=3589 gap_ms=16.7/17.3/17.9/20.4 short=0.0% long=0.0% skipped=0 behind_ms=47.2
//          first=47.0 most=52.3 queue_ms=26-71 underruns=0 cut_ms=0 block=1024 rss_mb=... peak_mb=...
//
//   by       clock | sound (host/common/local_pace.h), room = a room's own timer
//   gap_ms   between two presents that showed a NEW game picture: p50 / p90 / p99 / longest; short = under 8 ms, long = over 25 ms
//            (the time the present returned; what the display makes of it is not known here)
//   skipped  game pictures no present ever showed (two came before one present)
//   behind_ms  how far the sound is behind the picture: the game sound still queued (the device's own delay comes on top, it is
//            constant). Average of the last 10 s; first = the first 10 s of the session, most = the worst 10 s. now - first = drift
//   queue_ms lowest - highest of the minute;  underruns / cut_ms: the minute's sound gaps and skipped late sound
//   block    frames the sound device takes at once
// Only played frames count: no pause, no boot, no replay at 2x or while it searches, no hidden window (the host's `play`).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include "app/perf_line.h"
#include "host/common/local_pace.h"
#include "session/session_api.h"
#include "session/xd_lock.h"   // [3.7 X-60HZ]
#include "sfx/game_audio.h"
#include "ui/ui_input.h"

namespace blt2::host::common {

// [3.7 X-ODA H-121] the FPS badge: game pictures that reached the screen in the last second, not frames run. A present counts only
// when it shows a new SessionStats::frames value. A catch-up can present faster than the game's own rate; those extra pictures
// do not make up for a freeze: at most kRate a second count, with a small bank for uneven presents. Display only.
class ShownFps {
 public:
  void present(double t_s, uint64_t ds_frames, bool shown) {
    if (!started_) {
      started_ = true;
      win_ = last_t_ = t_s;
      last_frames_ = ds_frames;
      return;
    }
    credit_ = std::min(kBank, credit_ + (t_s - last_t_) * kRate);
    last_t_ = t_s;
    if (shown && ds_frames != last_frames_) {
      last_frames_ = ds_frames;
      if (credit_ > 0.99) {
        credit_ -= 1.0;
        ++n_;
      }
    }
    if (t_s - win_ >= 1.0) {
      fps_ = float(double(n_) / (t_s - win_));
      win_ = t_s;
      n_ = 0;
    }
  }
  float fps() const { return fps_; }   // 0 until the first second is over

 private:
  static constexpr double kRate = 60.0, kBank = 3.0;
  bool started_ = false;
  double win_ = 0, last_t_ = 0, credit_ = kBank;
  uint64_t last_frames_ = 0;
  uint32_t n_ = 0;
  float fps_ = 0;
};

class PaceMeter {
 public:
  ShownFps shown;   // [3.7 X-ODA H-121] fed by pace_presented, reset with the session
  static constexpr double kLineEveryS = 60.0, kLeastS = 5.0, kSoundRate = 33513982 / 1024;

  struct Frame {
    double t_s = 0;             // when the present returned (any steady clock)
    uint64_t ds_frames = 0;     // game pictures so far (SessionStats::frames)
    bool play = false;
    uint32_t queued = 0, block = 0;
    uint64_t underruns = 0, cut_frames = 0;   // running totals
  };

  void begin(const char* kind, const char* by) {
    *this = PaceMeter{};
    kind_ = kind;
    by_ = by;
  }
  // true: a line is due (fields())
  bool frame(const Frame& f) {
    if (!f.play || kind_ == nullptr) {
      chain_ = false;
      return false;
    }
    if (!chain_) {   // the first played frame after a pause: nothing to compare with
      chain_ = true;
      last_ = f;
      return false;
    }
    if (f.ds_frames <= last_.ds_frames) return false;   // the same picture again
    const double gap = f.t_s - last_.t_s;
    ++gaps_[size_t(std::clamp(gap * 1e4 + 0.5, 0.0, double(gaps_.size() - 1)))];
    ++n_;
    longest_ = std::max(longest_, gap);
    short_ += gap < 0.008;
    long_ += gap > 0.025;
    skipped_ += f.ds_frames - last_.ds_frames - 1;
    secs_ += gap;
    frames_ += f.ds_frames - last_.ds_frames;
    if (f.underruns > last_.underruns) underruns_ += f.underruns - last_.underruns;
    if (f.cut_frames > last_.cut_frames) cut_ += f.cut_frames - last_.cut_frames;
    q_low_ = std::min(q_low_, f.queued);
    q_high_ = std::max(q_high_, f.queued);
    block_ = f.block;
    win_sum_ += f.queued;
    ++win_n_;
    win_s_ += gap;
    last_ = f;
    if (win_s_ >= 10.0) close_window();
    return secs_ >= kLineEveryS;
  }
  bool end() const { return secs_ >= kLeastS; }   // a rest worth a line?

  std::string fields() {
    if (win_n_ > 0 && behind_ < 0) close_window();
    char b[320];
    const double n = double(std::max<uint64_t>(n_, 1));
    std::snprintf(b, sizeof b,
                  "kind=%s by=%s secs=%.0f frames=%llu gap_ms=%.1f/%.1f/%.1f/%.1f short=%.1f%% long=%.1f%% skipped=%llu behind_ms=%.1f "
                  "first=%.1f most=%.1f queue_ms=%.0f-%.0f underruns=%llu cut_ms=%.0f block=%u",
                  kind_ ? kind_ : "?", by_ ? by_ : "?", secs_, (unsigned long long)frames_, quantile(0.5), quantile(0.9), quantile(0.99),
                  longest_ * 1e3, 100.0 * double(short_) / n, 100.0 * double(long_) / n, (unsigned long long)skipped_, behind_, first_, most_,
                  q_low_ == UINT32_MAX ? 0.0 : q_low_ / kSoundRate * 1e3, q_high_ / kSoundRate * 1e3, (unsigned long long)underruns_,
                  double(cut_) / kSoundRate * 1e3, block_);
    return b;
  }
  void next_line() {   // a new minute; the session's first / worst sound delay and the running window stay
    gaps_.fill(0);
    n_ = short_ = long_ = skipped_ = frames_ = underruns_ = cut_ = 0;
    longest_ = secs_ = 0;
    q_low_ = UINT32_MAX;
    q_high_ = 0;
  }
  double quantile(double q) const {   // ms, to 0.1
    uint64_t want = uint64_t(q * double(n_ > 0 ? n_ - 1 : 0)), at = 0;
    for (size_t i = 0; i < gaps_.size(); ++i) {
      at += gaps_[i];
      if (at > want) return double(i) * 0.1;
    }
    return 0;
  }

 private:
  void close_window() {
    behind_ = double(win_sum_) / double(win_n_) / kSoundRate * 1e3;
    if (first_ < 0) first_ = behind_;
    most_ = std::max(most_, behind_);
    win_sum_ = win_n_ = 0;
    win_s_ = 0;
  }

  const char* kind_ = nullptr;
  const char* by_ = nullptr;
  bool chain_ = false;
  Frame last_;
  std::array<uint32_t, 2000> gaps_{};   // 0.1 ms bins, the last one = 200 ms and more
  uint64_t n_ = 0, short_ = 0, long_ = 0, skipped_ = 0, frames_ = 0, underruns_ = 0, cut_ = 0;
  double longest_ = 0, secs_ = 0;
  uint32_t q_low_ = UINT32_MAX, q_high_ = 0, block_ = 0;
  uint64_t win_sum_ = 0, win_n_ = 0;
  double win_s_ = 0, behind_ = -1, first_ = -1, most_ = -1;
};

// ── the three calls of a main program (its loop thread) ──

inline void pace_session_start(PaceMeter& m, session::SessionKind kind) {
  using K = session::SessionKind;
  const bool room = kind == K::RoomHost || kind == K::RoomClient;
  const bool clock = local_pace_is_clock() || session::xd::g_hub.locks();   // [3.7 X-60HZ] the lock is a clock on every platform
  m.begin(room ? "room" : kind == K::Single ? "single" : kind == K::Party ? "party" : "replay", room ? "room" : clock ? "clock" : "sound");
  sfx::g_game_audio.cut_late.store(!room && clock);
}
inline void pace_print(PaceMeter& m) {
  perf::line("pace", "%s", m.fields().c_str());
  m.next_line();
}
// normal play on the screen: the game runs at 1x and is shown
inline bool pace_plays(const UiFrameInput& in, const session::EngineSession& s) {
  if ((in.state != AppState::Match && in.state != AppState::MatchMenu) || s.phase() != session::SessionPhase::InGame) return false;
  if (in.match.paused || in.match.spect.catching_up) return false;
  const UiReplayPlayer& pl = in.replay.player;
  return in.match.kind != MatchKind::Replay || !(pl.speed > 1 || pl.seeking || pl.paused || pl.ended);
}
// after every present of a session (visible: false when this pass showed no picture of the game). [3.7 X-60HZ] `ready_s` = how much later than now
// the picture is really ready or on the glass, where the host knows it
inline void pace_presented(PaceMeter& m, double t_s, const session::EngineSession& s, bool play, bool visible = true, double ready_s = 0) {
  const session::SessionStats& st = s.stats();
  m.shown.present(t_s, st.frames, visible);
  if (session::xd::g_hub.wants_display()) {   // [3.7 X-60HZ] BLT2_XD_LOCK: "[perf] display ...", once a minute
    std::string line;
    if (session::xd::g_hub.presented(st.frames, session::xd::now_s() + ready_s, play, &line)) perf::line("display", "%s", line.c_str());
  }
  const sfx::GameAudio& a = sfx::g_game_audio;
  PaceMeter::Frame f;
  f.t_s = t_s;
  f.ds_frames = st.frames;
  f.play = play;
  f.queued = a.queued.load(std::memory_order_relaxed);
  f.block = a.block.load(std::memory_order_relaxed);
  f.underruns = st.audio_underruns;
  f.cut_frames = a.cut_frames.load(std::memory_order_relaxed);
  if (m.frame(f)) pace_print(m);
}
inline void pace_session_end(PaceMeter& m) {
  if (m.end()) pace_print(m);
  m = PaceMeter{};
  sfx::g_game_audio.cut_late.store(false);
}

}  // namespace blt2::host::common
