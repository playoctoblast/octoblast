// app20/host/switch/sw1200_policy.cpp -- see sw1200_policy.h (v3.1 SW-1200: worker count and play clock on the Switch).
#include "sw1200_policy.h"

#include <algorithm>

#include "sw2d_perf.h"

namespace blt2::switch_host::sw1200 {

int workers_token(const char* nro_path) {
  if (perf::name_has_token(nro_path, "t2d0")) return 0;
  if (perf::name_has_token(nro_path, "t2dinline")) return -1;
  if (perf::name_has_token(nro_path, "t2d1")) return 1;
  if (perf::name_has_token(nro_path, "t2d2")) return 2;
  return kNoToken;
}

int choose_workers(int token, bool gl_renderer, bool room) {
  if (token != kNoToken) return token;
  if (gl_renderer) return 0;
  return room ? kRoomWorkers : kSoloWorkers;
}

const char* workers_reason(int token, bool gl_renderer, bool room) {
  if (token != kNoToken) return "NRO token";
  if (gl_renderer) return "gl renderer build";
  return room ? "room (R1: core 2 is voice and the LAN server's)" : "outside rooms";
}

ClockKnob clock_knob(const char* nro_path) {
  if (perf::name_has_token(nro_path, "clk1785")) return ClockKnob::Force1785;
  if (perf::name_has_token(nro_path, "clk1428")) return ClockKnob::Force1428;
  if (perf::name_has_token(nro_path, "clk1224")) return ClockKnob::Force1224;
  return ClockKnob::Auto;
}

const char* to_string(ClockKnob k) {
  switch (k) {
    case ClockKnob::Force1224: return "clk1224 (forced)";
    case ClockKnob::Force1428: return "clk1428 (forced)";
    case ClockKnob::Force1785: return "clk1785 (forced)";
    case ClockKnob::Auto: break;
  }
  return "auto";
}

uint32_t knob_hz(ClockKnob k) {
  switch (k) {
    case ClockKnob::Force1224: return kPlayHz1224;
    case ClockKnob::Force1428: return kPlayHz1428;
    case ClockKnob::Force1785: return kPlayHz1785;
    case ClockKnob::Auto: break;
  }
  return 0;
}

uint32_t base_play_hz(DisplayFilter f) {
  return (f == DisplayFilter::Hqx || f == DisplayFilter::Xbrz) ? kPlayHz1428 : kPlayHz1224;
}

uint32_t choose_play_hz(const ClockInputs& in) {
  if (in.knob != ClockKnob::Auto) return knob_hz(in.knob);
  if (in.docked) return kPlayHz1785;   // owner ruling 5 Nov 2026: docked play holds 1785 MHz
  if (in.catching_up) return kPlayHz1785;   // [3.5 SEY-10] a spectator's unpaced catch-up
  if (in.workers < 1 || !in.in_game) return kPlayHz1785;
  uint32_t hz = base_play_hz(in.filter);
  if (in.filter == DisplayFilter::Hqx || in.filter == DisplayFilter::Xbrz) return hz;   // ruling 98: 1428 fixed, no ladder
  if (in.floor_hz > hz) hz = in.floor_hz;
  return hz > kPlayHz1785 ? kPlayHz1785 : hz;
}

bool ladder_applies(const ClockInputs& in) {
  if (in.knob != ClockKnob::Auto || in.docked || in.catching_up || in.workers < 1 || !in.in_game) return false;
  return in.filter != DisplayFilter::Hqx && in.filter != DisplayFilter::Xbrz;
}

const char* clock_reason(const ClockInputs& in) {
  if (in.knob != ClockKnob::Auto) return "forced by the NRO token";
  if (in.docked) return "docked";
  if (in.catching_up) return "spectator catching up (the match so far, unpaced)";
  if (in.workers < 1) return "no 2D worker";
  if (!in.in_game) return "console construct / boot";
  if (ladder_applies(in) && in.floor_hz > base_play_hz(in.filter)) return "fallback step (over budget at a lower clock)";
  switch (in.filter) {
    case DisplayFilter::Hqx:
    case DisplayFilter::Xbrz: return "HQx/xBRZ filter with 2D workers (1428 fixed, no fallback)";
    case DisplayFilter::Crt: return "CRT filter with 2D workers";
    case DisplayFilter::Standard: break;
  }
  return "standard play with 2D workers";
}

uint32_t construct_hz(ClockKnob k) {
  return k == ClockKnob::Auto ? kPlayHz1785 : knob_hz(k);
}

uint32_t check_hz(ClockKnob k, DisplayFilter f, bool docked, int workers) {
  ClockInputs in;
  in.knob = k;
  in.workers = workers;
  in.filter = f;
  in.in_game = true;
  in.docked = docked;
  return choose_play_hz(in);
}

uint32_t next_step_hz(uint32_t hz) {
  return hz < kPlayHz1428 ? kPlayHz1428 : kPlayHz1785;
}

double own_cost_ms(int32_t emu_us, int32_t present_us, int32_t swap_us) {
  if (emu_us < 0 || present_us < 0) return -1.0;
  const int32_t wait_us = swap_us > kSwapWorkCapUs ? swap_us - kSwapWorkCapUs : 0;
  const int64_t own_us = int64_t(emu_us) + int64_t(present_us) - int64_t(wait_us);
  return own_us > 0 ? double(own_us) / 1000.0 : 0.0;
}

namespace {
present::GuardConfig governor_config() {
  present::GuardConfig c;
  c.watchdog_s = kGovernorWatchS;
  c.grace_s = 0.0;   // the governor keeps its own hold (grace, start settle, save hold): hold_until_ / last_save_s_
  return c;          // min_fps 59.5, rate window 2 s: the filters' rule
}
}  // namespace

ClockGovernor::ClockGovernor() : guard_(governor_config()) {}

void ClockGovernor::follow(ClockKnob knob, uint32_t hz, double now_s, bool ladder) {
  const bool judged = ladder && knob == ClockKnob::Auto && hz != 0 && hz < kPlayHz1785;
  if (!judged) {
    stop();
    return;
  }
  if (guard_.watching() && watched_hz_ == hz) return;
  guard_.watch(now_s);   // fresh rate and cost windows
  watched_hz_ = hz;
  hold_until_ = now_s + (first_watch_done_ ? kGovernorGraceS : kGovernorStartSettleS);
  first_watch_done_ = true;
}

void ClockGovernor::stop() {
  guard_.stop();
  watched_hz_ = 0;
  judging_ = false;
}

void ClockGovernor::reset() {
  stop();
  floor_hz_ = 0;
  steps_ = 0;
  first_watch_done_ = false;
  hold_until_ = 0;
  last_save_s_ = -1e9;
  last_not_1x_s_ = -1e9;
  not_1x_frames_ = 0;
  room_slow_s_ = 0;
  last_judged_s_ = -1;
  judged_from_s_ = 0;
  fired_fps_ = 0;
  fired_cost_ms_ = -1;
  fired_from_hz_ = 0;
}

bool ClockGovernor::on_frame(const GovernorFrame& f) {
  if (f.save_write) last_save_s_ = f.now_s;
  if (f.replay_not_1x) {   // [v3.1 FILTCHK2]
    last_not_1x_s_ = f.now_s;
    ++not_1x_frames_;
  }
  if (!guard_.watching()) {
    judging_ = false;
    return false;
  }
  present::FrameSample s;
  s.now_s = f.now_s;
  s.visible = f.visible;
  s.session_frames = f.session_frames;
  s.local_ms = f.own_ms;
  // GOV-2: not judged (the guard restarts its windows): not live, own cost unknown, inside the grace / start settle, a
  // save write in this frame or within kGovernorSaveHoldS before it; [v3.1 FILTCHK2] a replay frame not at 1x or within
  // kGovernorReplayHoldS after one
  s.session_live = f.session_live && f.own_ms >= 0 && f.now_s >= hold_until_ && !f.save_write &&
                   f.now_s - last_save_s_ >= kGovernorSaveHoldS && !f.replay_not_1x &&
                   f.now_s - last_not_1x_s_ >= kGovernorReplayHoldS;
  judging_ = s.session_live;
  const present::GuardEvent ev = guard_.on_frame(s);
  // [3.5 CILA-SWPERF SR-3] the time of judged frames on which the room was slow and this console was not (never more than
  // 0.25 s per frame, so a gap in the samples is not counted as slowness)
  // the rate is the guard's 2 s window: counted only once the window has been fed for its length and clearly under the rule
  // (a rate of 58 FPS or less), so the first moments of a window and 59.4-vs-59.5 noise never count
  if (s.session_live) {
    if (last_judged_s_ < 0) judged_from_s_ = f.now_s;
    else if (guard_.room_slow_not_local() && f.now_s - judged_from_s_ >= guard_.config().rate_window_s &&
             guard_.measured_fps() > 0 && guard_.measured_fps() <= kRoomSlowFps) {
      room_slow_s_ += std::min(f.now_s - last_judged_s_, 0.25);
    }
    last_judged_s_ = f.now_s;
  } else {
    last_judged_s_ = -1;
  }
  if (ev != present::GuardEvent::WatchdogFired) return false;
  fired_fps_ = guard_.measured_fps();
  fired_cost_ms_ = guard_.local_cost_ms();   // kept by the guard for the firing second (stop() clears it)
  fired_from_hz_ = watched_hz_;
  floor_hz_ = next_step_hz(watched_hz_);
  ++steps_;
  stop();   // the next follow() with the raised clock starts a fresh watch (1428) or none (1785)
  return true;
}

}  // namespace blt2::switch_host::sw1200
