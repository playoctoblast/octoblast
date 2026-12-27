// app20/host/switch/display_mode.cpp -- see display_mode.h.
#include "display_mode.h"

#include <cstdio>
#include <cstring>

namespace blt2::switch_host::display {

const char* to_string(Mode m) {
  switch (m) {
    case Mode::Renderer: return "renderer";
    case Mode::Gl: return "gl";
    case Mode::None: break;
  }
  return "none";
}

Switched switch_mode(WindowOps& ops, Mode from, Mode to) {
  Switched s;
  if (from == to) {
    s.mode = to;
    s.as_asked = true;
    return s;
  }
  if (from == Mode::Renderer) {
    ops.close_renderer();
  } else if (from == Mode::Gl) {
    ops.close_gl();
  }
  // [V3-SWFILTER] the GL mode's core context left SDL_GL_CONTEXT_FLAGS = FORWARD_COMPATIBLE in SDL's process-wide
  // attributes; the opengles2 renderer's ES 2.0 context must not inherit it (the console's Mesa: EGL_BAD_ATTRIBUTE)
  const auto open_renderer = [&ops](std::string* e) {
    ops.reset_gl_attributes();
    return ops.open_renderer(e);
  };
  std::string err, err2;
  if (to == Mode::Gl) {
    if (ops.open_gl(&err)) {
      s.mode = Mode::Gl;
      s.as_asked = true;
      return s;
    }
    s.error = "GL present mode: " + err;
    if (open_renderer(&err2)) {
      s.mode = Mode::Renderer;
      return s;
    }
    s.error += "; SDL_Renderer window: " + err2;
    return s;
  }
  if (to == Mode::Renderer) {
    if (open_renderer(&err)) {
      s.mode = Mode::Renderer;
      s.as_asked = true;
      return s;
    }
    s.error = "SDL_Renderer window: " + err;
    if (ops.open_gl(&err2)) {
      s.mode = Mode::Gl;
      return s;
    }
    s.error += "; GL present mode: " + err2;
    return s;
  }
  s.as_asked = true;   // to == None: closed
  return s;
}

void FilterState::start(bool docked) {
  docked_ = docked;
  app_.set_docked(docked_);
  if (app_.saved_filter() != DisplayFilter::Standard) apply(app_.saved_filter(), false, "saved");
  else if (std_gl_) apply(DisplayFilter::Standard, false, "saved");   // [v3.1 PRES34] glstd: Standart in the GL mode
}

Switched FilterState::to_mode(Mode m) {
  const Mode from = mode_;
  Switched s = switch_mode(ops_, from, m);
  mode_ = s.mode;
  if (s.mode == Mode::None) {
    guard_.stop();
    cur_ = check_ = DisplayFilter::Standard;
    app_.log(std::string("window rebuild ") + to_string(from) + " -> " + to_string(m) + " failed, no window left: " + s.error);
    app_.fatal("the window could not be rebuilt: " + s.error);
    return s;
  }
  if (!s.as_asked && m == Mode::Renderer) {
    // the SDL_Renderer window did not open: Standart from the GL mode (the presenter's nearest) for the rest of the run
    renderer_failed_ = true;
    guard_.stop();
    cur_ = check_ = DisplayFilter::Standard;
    app_.log("window rebuild gl -> renderer failed (" + s.error + "); the GL present mode is open again and shows "
             "Standart (the presenter's nearest) from now on");
  } else {
    app_.log(std::string("window rebuilt: ") + to_string(from) + " -> " + to_string(s.mode) +
             (s.as_asked ? "" : " (fallback: " + s.error + ")"));
  }
  return s;
}

void FilterState::apply(DisplayFilter f, bool check, const char* why) {
  if (quit_) return;
  const double now = app_.now_s();
  check_ = DisplayFilter::Standard;
  if (f == DisplayFilter::Standard) {
    guard_.stop();
    cur_ = DisplayFilter::Standard;
    const char* how = "";
    if (std_gl_) {
      // [v3.1 PRES34] glstd: Standart is the GL mode's own draw; never back to the SDL_Renderer window. The SDL_Renderer
      // window is open here only at start() (main()'s boot window) or after a GL mode that did not open (a filter's
      // fallback): the GL mode opens now (never in a session); if it does not, Standart stays on the SDL_Renderer
      // window for the rest of the run (as renderer_failed_ the other way round)
      pending_renderer_ = false;
      if (!gl() && !std_gl_failed_ && !app_.session_running()) {
        if (to_mode(Mode::Gl).mode == Mode::None) return;   // fatal: the host ended the process (tests: nothing left to do)
        if (!gl()) std_gl_failed_ = true;
      }
      how = gl() ? ", in the GL present mode (glstd)" : ", on the SDL_Renderer window (glstd: the GL present mode did not open)";
    } else if (gl()) {
      if (app_.session_running()) {
        pending_renderer_ = true;   // no window rebuild in the middle of a session
        how = ", back to the SDL_Renderer window when the session ends";
      } else if (!renderer_failed_) {
        to_mode(Mode::Renderer);
      } else {
        how = ", in the GL present mode (the SDL_Renderer window did not open earlier)";
      }
    }
    // [3.5 CILA-SWPERF FILT-WD-GL] the way Standart is drawn from this frame on ("" outside the Switch host's GL mode)
    const bool filter_went_off = std::strcmp(why, "watchdog") == 0 || std::strcmp(why, "check_failed") == 0;
    const std::string path = filter_went_off ? app_.standard_path_note() : std::string();
    app_.log(std::string("standard (") + why + how + ")" + (path.empty() ? std::string() : "; draws on: " + path));
    return;
  }
  if ((offered_ & (1u << unsigned(f))) == 0) {
    app_.report(app::DisplayFilterReport::Kind::Unavailable, f, 0, "not offered by this build");
    return;
  }
  if (!gl() && std_gl_failed_ && app_.session_running()) {   // [Y-OYUNFILTRE] the GL mode did not open before: no window rebuild beside a game to try again
    app_.report(app::DisplayFilterReport::Kind::Unavailable, f, 0, unavail_.empty() ? "the GL present mode did not open" : unavail_);
    return;
  }
  if (!gl()) {
    const Switched s = to_mode(Mode::Gl);
    if (s.mode != Mode::Gl) {
      if (s.mode == Mode::None) return;   // fatal: the host ended the process (tests: nothing left to do)
      unavail_ = s.error.empty() ? "GL present mode failed" : s.error;
      app_.report(app::DisplayFilterReport::Kind::Unavailable, f, 0, unavail_);
      return;
    }
  }
  unavail_.clear();
  pending_renderer_ = false;
  cur_ = f;
  if (check) {
    check_ = f;
    guard_.begin_check(now);
    plan_ = app_.plan_check(f);   // [v3.1 FILTCHK] what is presented and added meanwhile
    cost_.reset();
    cost_.set_budget(guard_.frame_budget_ms());
    check_t0_ = now;
    chk_session_ = app_.session_shown();
  } else {
    guard_.watch(now);
  }
  app_.log(std::string(check ? "check " : "on ") + blt2::to_string(f) + " (" + why + ", " + (docked_ ? "docked" : "handheld") +
           " mode)" + (check ? "; " + fcheck::describe(plan_) : std::string()));
}

void FilterState::after_present(const Frame& fr) {
  if (quit_ || mode_ == Mode::None) return;
  if (fr.docked != docked_) {   // the other mode's own setting
    docked_ = fr.docked;
    app_.set_docked(docked_);
    mode_apply_pending_ = true;
    app_.log(std::string("operation mode ") + (docked_ ? "docked" : "handheld") + ": its filter is " +
             blt2::to_string(app_.saved_filter()));
  }
  if (mode_apply_pending_ && (!app_.session_running() || app_.saved_filter() == DisplayFilter::Standard)) {
    mode_apply_pending_ = false;
    if (app_.saved_filter() != active()) apply(app_.saved_filter(), false, "mode");
  }
  present::FrameSample smp;
  smp.now_s = fr.now_s;
  smp.visible = fr.visible;
  smp.session = fr.session;   // [Y-OYUNFILTRE] a check in a running game measures only its played frames
  smp.session_live = fr.session_live;
  // [v3.1 FILTCHK2] a replay not at 1x is not judged by the watchdog (the guard restarts its windows), nor grace_s after it
  if (fr.replay_not_1x) {
    not_1x_until_ = fr.now_s + guard_.config().grace_s;
    if (!not_1x_logged_ && guard_.watching()) {
      app_.log(std::string("watchdog: ") + blt2::to_string(cur_) +
               " not judged while the replay does not play at 1x (2x/4x, seeking, paused or ended)");
      not_1x_logged_ = true;
    }
  } else if (fr.now_s >= not_1x_until_) {
    not_1x_logged_ = false;
  }
  if (fr.replay_not_1x || fr.now_s < not_1x_until_) smp.session_live = false;
  smp.not_play = fr.not_play;   // [KUCUK-4] only played frames are judged
  smp.session_frames = fr.session_frames;
  smp.local_ms = fr.local_ms;   // [V3U-2]; the GPU time is not known here (OpenGL ES has no timer queries)
  if (post_off_t0_ >= 0) {   // [3.5 CILA-SWPERF FILT-WD-GL] what Standart costs right after the watchdog (the frames of a live session)
    if (!fr.session_live || fr.replay_not_1x) {
      post_off_t0_ = -1;   // the session paused / ended: nothing to learn from the frames that follow
    } else if (fr.now_s >= post_off_t0_ + kPostOffSkipS) {
      if (fr.local_ms >= 0) {
        post_off_sum_ += fr.local_ms;
        ++post_off_n_;
      }
      if (fr.now_s >= post_off_t0_ + kPostOffSkipS + kPostOffS) {
        const double budget = guard_.frame_budget_ms();
        char b[240];
        if (post_off_n_ > 0) {
          const double mean = post_off_sum_ / post_off_n_;
          std::snprintf(b, sizeof b, "watchdog: %.1f s after %s went off, Standart's own frame cost %.1f ms over %d frames "
                        "(budget %.2f ms): %s", kPostOffS, blt2::to_string(post_off_filter_), mean, post_off_n_, budget,
                        mean <= budget ? "inside the budget (the cheap path works)"
                                       : "STILL OVER the budget (the cost was not only the filter's)");
        } else {
          std::snprintf(b, sizeof b, "watchdog: %.1f s after %s went off, no frame cost reported", kPostOffS,
                        blt2::to_string(post_off_filter_));
        }
        app_.log(b);
        post_off_t0_ = -1;
      }
    }
  }
  // [v3.1 FILTCHK] the frames of the guard's measured window (after its warm-up) for the verdict line
  if (guard_.checking() && fr.now_s >= check_t0_ + guard_.config().warmup_s) cost_.add(fr.own_ms);
  if (guard_.checking() && fr.session != chk_session_) {   // [Y-OYUNFILTRE] a session began or ended under the check: what is shown and added now
    chk_session_ = fr.session;
    plan_ = app_.plan_check(check_);
    cost_.reset();
    cost_.set_budget(guard_.frame_budget_ms());
    check_t0_ = fr.now_s;
    app_.log(std::string("check ") + blt2::to_string(check_) + " goes on " + (fr.session ? "in the game" : "outside a game") + "; " + fcheck::describe(plan_));
  }
  const bool held_before = guard_.check_held();
  const present::GuardEvent ev = guard_.on_frame(smp);
  if (guard_.check_held()) {   // [Y-OYUNFILTRE] the check waits for the game to play on: its cost log starts again with the window
    cost_.reset();
    cost_.set_budget(guard_.frame_budget_ms());
    check_t0_ = fr.now_s;
  }
  if (guard_.check_held() != held_before && guard_.checking()) {
    app_.log(std::string("check ") + blt2::to_string(check_) + (guard_.check_held() ? ": waits for the running game (only its played frames count)"
                                                                                  : ": the game plays, the window starts"));
  }
  if (present::FilterGuard::SkippedRun sk; guard_.take_skipped(&sk) && sk.seconds() >= 0.5) {   // [KUCUK-4] what it cost
    char b[240];
    std::snprintf(b, sizeof b, "not judged (%s): %s %.1f s, %llu DS frames (room %.2f FPS), own cost mean/max %.1f/%.1f ms "
                  "(budget %.1f ms): the watchdog counts only played frames", present::not_play_text(sk.why).c_str(),
                  blt2::to_string(cur_), sk.seconds(), (unsigned long long)sk.ds_frames, sk.room_fps(), sk.cost_mean_ms,
                  sk.cost_max_ms, guard_.frame_budget_ms());
    app_.log(b);
  }
  if (ev == present::GuardEvent::CheckPassed || ev == present::GuardEvent::CheckFailed ||
      ev == present::GuardEvent::CheckNotMeasured) {
    const char* verdict = ev == present::GuardEvent::CheckPassed ? "PASS"
                          : ev == present::GuardEvent::CheckFailed ? "REFUSED (the filter stays off)" : "NOT-MEASURED";
    app_.log(fcheck::verdict_line(blt2::to_string(check_), verdict, guard_.measured_fps(), guard_.config().min_fps, plan_,
                                  cost_, guard_.frame_budget_ms()) + app_.clock_note());   // [v3.1 GPU] + the clocks
  }
  if (ev == present::GuardEvent::CheckPassed) {
    const DisplayFilter f = check_;
    check_ = DisplayFilter::Standard;
    app_.report(app::DisplayFilterReport::Kind::CheckPassed, f, guard_.measured_fps(), std::string());
  } else if (ev == present::GuardEvent::CheckFailed || ev == present::GuardEvent::CheckNotMeasured) {
    const DisplayFilter f = check_;
    app_.report(ev == present::GuardEvent::CheckFailed ? app::DisplayFilterReport::Kind::CheckFailed
                                                       : app::DisplayFilterReport::Kind::NotMeasured,
                f, guard_.measured_fps(), std::string());
    apply(app_.saved_filter(), false, "check_failed");
  } else if (ev == present::GuardEvent::WatchdogFired) {
    post_off_filter_ = cur_;
    {   // [v3.1 FILTCHK] the safety net says what it saw (the check passed earlier; see the verdict line of that check)
      char b[200];
      std::snprintf(b, sizeof b, "watchdog: %s under %.2f FPS for %.0f s in play (rate %.2f FPS, own frame cost %.1f ms, budget %.2f ms)",
                    blt2::to_string(cur_), guard_.config().min_fps, guard_.config().watchdog_s, guard_.measured_fps(),
                    guard_.local_cost_ms(), guard_.frame_budget_ms());
      app_.log(std::string(b) + app_.clock_note());   // [v3.1 GPU] + the clocks
    }
    app_.report(app::DisplayFilterReport::Kind::WatchdogOff, cur_, guard_.measured_fps(), std::string());
    apply(DisplayFilter::Standard, false, "watchdog");
    post_off_t0_ = fr.now_s;   // [3.5 CILA-SWPERF FILT-WD-GL]
    post_off_sum_ = 0;
    post_off_n_ = 0;
  }
  if (pending_renderer_ && !app_.session_running() && gl() && cur_ == DisplayFilter::Standard) {
    pending_renderer_ = false;
    if (!renderer_failed_) to_mode(Mode::Renderer);
  }
}

void FilterState::quit() {
  if (quit_) return;
  quit_ = true;
  guard_.stop();
  if (mode_ == Mode::Gl) {
    ops_.close_gl();   // nothing is rebuilt on the way out
    mode_ = Mode::None;
    app_.log("quit: the GL present mode is closed, no window rebuilt");
  }
}

}  // namespace blt2::switch_host::display
