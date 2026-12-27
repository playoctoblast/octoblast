// app20/tests/present_tests/main.cpp -- [v3-upscale] the display filters (docs/V3_UPSCALE.md).
//
//   present_tests          the 59.5 FPS check and the watchdog (present/filter_guard.*; [V3U-2] its local frame cost),
//                          the xBRZ tables and this port's CPU form (present/xbrz.*), the HQx tables, YUV and CPU form
//                          (present/hqx.*): pure, no window
//   present_tests --cpu FILTER W H X0 IN OUT   no test: one 256x192 screen (BGRX words) as W x H words, X0 = its left edge in the window
//   present_tests --gl     one hidden OpenGL 3.3 core window: the GLSL xBRZ (2x..6x) against xbrz_cpu, the GLSL HQx
//                          (2x..4x) against hqx_cpu, byte for byte, on synthetic pixel art and noise; the CRT program
//                          compiles and draws. Needs a real video driver (exit 0 with "skipped" under
//                          SDL_VIDEODRIVER=dummy). The window never takes the focus.
//                          [v3.1 XBRZPERF] also every FilterTune combination (lut, fuse, sync; sync through prepare()
//                          too) against xbrz_cpu and against the 3.1 passes, HQx with sync against hqx_cpu, and the
//                          pass profiler's marks. [v3.1 XBRZDEF] HQx under lut + sync (the hqx31 way back: the 3.1 HQx
//                          passes) and with hqx_sync ([v3.1 CILA2-SW] ruling 146: the Switch default), the profiler's
//                          step down (XR-STEPDOWN). [3.7 Y-CRT] the CRT pass against its CPU copy (video_frame.cpp crt(), whose
//                          level curve video_frame_tests checks): at most 2 apart per channel.
//   present_tests --xbrzprof [seconds]   [v3.1 XBRZPERF] not a test (no CTest entry): a timing run on this machine's GPU
//                          (the CPU protocol's timing rule applies). xBRZ and HQx at the console's two layouts (handheld
//                          1280x720: k 2, docked 1920x1080: k 3) for the 3.1 passes and each candidate, the pass
//                          profiler's line per run (GL_TIMESTAMP per pass).
//
// With BLT2_HQX_REF_LIB = the test-only hqx reference library (tests/hqx_ref/build_ref.sh; never shipped, built from a
// checkout outside the repository), both runs also compare with the reference itself: its YUV table for all 2^24
// colours and hqx_cpu against hq2x/hq3x/hq4x (plain run), the GLSL HQx against hq2x/hq3x/hq4x (--gl). Without it those
// checks are skipped (said so in the output).
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "present/filter_chain.h"
#include "present/filter_guard.h"
#include "present/filter_offer.h"   // [AND-15]
#include "present/hqx.h"
#include "present/video_frame.h"   // [3.7 Y-CRT] the CRT's CPU copy
#include "present/pass_prof.h"
#include "present/xbrz.h"
#include "session/gl_api.h"
#include "session/gl_consts.h"

using namespace blt2;
using namespace blt2::present;

namespace {

int g_fail = 0;
#define EXPECT(c)                                                            \
  do {                                                                       \
    if (!(c)) {                                                              \
      ++g_fail;                                                              \
      std::fprintf(stderr, "%s:%d: EXPECT(%s) failed\n", __FILE__, __LINE__, #c); \
    }                                                                        \
  } while (0)

// ── FilterGuard ──
// a session presenting `fps` DS frames per second (frames accumulate fractionally, as a real pacer's counter does)
struct Play {
  double t = 0;
  double frames = 0;
};
GuardEvent run_frames(FilterGuard& g, double* t, double dt, int n, bool visible = true, bool live = false, float fps = 0,
                      Play* play = nullptr) {
  for (int i = 0; i < n; ++i) {
    *t += dt;
    FrameSample s;
    s.now_s = *t;
    s.visible = visible;
    s.session_live = live;
    if (play != nullptr) {
      play->frames += double(fps) * dt;
      s.session_frames = uint64_t(play->frames);
    }
    const GuardEvent e = g.on_frame(s);
    if (e != GuardEvent::None) return e;
  }
  return GuardEvent::None;
}

// [V3U-2] a live session whose room presents `fps` while this device spends `local_ms` (and its GPU `gpu_ms`) per frame
GuardEvent run_cost(FilterGuard& g, double* t, double dt, int n, float fps, Play* play, double local_ms, double gpu_ms = -1) {
  for (int i = 0; i < n; ++i) {
    *t += dt;
    FrameSample s;
    s.now_s = *t;
    s.session_live = true;
    play->frames += double(fps) * dt;
    s.session_frames = uint64_t(play->frames);
    s.local_ms = local_ms;
    s.gpu_ms = gpu_ms;
    const GuardEvent e = g.on_frame(s);
    if (e != GuardEvent::None) return e;
  }
  return GuardEvent::None;
}

// [V3U-2] the watchdog judges this device's frame cost, not the room's rate alone
void test_guard_local_cost() {
  {   // a room slowed to 30 FPS by another station (lockstep) while this device needs 6 ms a frame: never fires
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_cost(g, &t, 1.0 / 30.0, 30 * 60, 30.0f, &play, 6.0) == GuardEvent::None);   // a minute
    EXPECT(g.watching());
    EXPECT(g.measured_fps() < 31.0);                      // the room is slow ...
    EXPECT(std::fabs(g.local_cost_ms() - 6.0) < 1e-6);    // ... this device is not
    EXPECT(g.local_fps() > 150.0);
    EXPECT(g.room_slow_not_local());
    EXPECT(g.bad_run_s(t) == 0);
  }
  {   // this device's own load (33 ms a frame: CPU) fires after grace + the 2 s window + 10 s, as the rate-only rule did
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    GuardEvent e = run_cost(g, &t, 1.0 / 30.0, 30 * 30, 30.0f, &play, 33.0);
    EXPECT(e == GuardEvent::WatchdogFired);
    EXPECT(t > 14.9 && t < 15.6);
    EXPECT(!g.watching() && !g.room_slow_not_local());
    EXPECT(g.local_cost_ms() > 32.0);   // kept for the report
  }
  {   // the filter's GPU passes over the budget (CPU side small, the swap not yet blocking): fires
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_cost(g, &t, 1.0 / 30.0, 30 * 30, 30.0f, &play, 4.0, 30.0) == GuardEvent::WatchdogFired);
  }
  {   // the budget is 1000 / 59.5 = 16.81 ms: a device at 16.5 ms in a room at 55 FPS keeps its filter; at 17.5 ms in a
      // room at 57 FPS it does not
    for (double ms : {16.5, 17.5}) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.watch(t);
      const float fps = ms < 16.81 ? 55.0f : 57.0f;
      const GuardEvent e = run_cost(g, &t, 1.0 / double(fps), int(fps * 40), fps, &play, ms);
      EXPECT(e == (ms < 16.81 ? GuardEvent::None : GuardEvent::WatchdogFired));
      EXPECT(std::fabs(g.frame_budget_ms() - 1000.0 / 59.5) < 1e-9);
    }
  }
  {   // a cheap device in a healthy room: nothing; an expensive frame cost in a healthy room (59.8) does not fire either
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_cost(g, &t, 1.0 / 59.83, 60 * 30, 59.83f, &play, 25.0) == GuardEvent::None);
  }
  {   // 9 s of the room slowed elsewhere, then this device's own load: the bad run starts with the local load (fires
      // 10 s after it, once its cost dominates the 2 s window), not 10 s after the room slowed
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_cost(g, &t, 1.0 / 30.0, 30 * 12, 30.0f, &play, 6.0) == GuardEvent::None);   // grace + 9 s remote
    const double t_load = t;
    GuardEvent e = run_cost(g, &t, 1.0 / 30.0, 30 * 9, 30.0f, &play, 40.0);
    EXPECT(e == GuardEvent::None);   // 9 s of local load
    e = run_cost(g, &t, 1.0 / 30.0, 30 * 5, 30.0f, &play, 40.0);
    EXPECT(e == GuardEvent::WatchdogFired);
    EXPECT(t - t_load > 10.0 && t - t_load < 12.5);
  }
  {   // not-live samples clear the cost window too (a paused match, a stalled relay)
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    run_cost(g, &t, 1.0 / 30.0, 30 * 8, 30.0f, &play, 33.0);
    EXPECT(g.bad_run_s(t) > 2.0);
    run_frames(g, &t, 1.0 / 60.0, 10, true, false);
    EXPECT(g.local_cost_ms() < 0 && g.bad_run_s(t) == 0);
  }
}

// [3.5 KUCUK-4, ruling 261] a synthetic frame-time stream with phases: `not_play` = 0 for normal play, else the NotPlay bits
// of the frames (the round's end sequence, the round-end screen with the Son An clips, ...); `skips` collects the runs the
// guard hands over (take_skipped) after every frame
GuardEvent run_phase(FilterGuard& g, double* t, double seconds, float fps, Play* play, double local_ms, uint8_t not_play,
                     std::vector<FilterGuard::SkippedRun>* skips = nullptr) {
  const double dt = 1.0 / double(fps);
  const int n = int(seconds * double(fps) + 0.5);
  for (int i = 0; i < n; ++i) {
    *t += dt;
    FrameSample s;
    s.now_s = *t;
    s.session_live = true;
    s.not_play = not_play;
    play->frames += double(fps) * dt;
    s.session_frames = uint64_t(play->frames);
    s.local_ms = local_ms;
    const GuardEvent e = g.on_frame(s);
    FilterGuard::SkippedRun sk;
    if (g.take_skipped(&sk) && skips != nullptr) skips->push_back(sk);
    if (e != GuardEvent::None) return e;
  }
  return GuardEvent::None;
}

// AND-TUR-1's phone (xBRZ on a Mali-G57): play holds 59.83 at ~10 ms a frame; every round end runs at 42 FPS and 23.5 ms
// a frame for ~16 s (6 s of the end sequence, then the round-end screen with the Son An clips)
constexpr float kPlayFps = 59.83f, kEndFps = 42.0f;
constexpr double kPlayMs = 10.0, kEndMs = 23.5;
GuardEvent run_round(FilterGuard& g, double* t, Play* play, bool flagged, double play_s = 60.0,
                     std::vector<FilterGuard::SkippedRun>* skips = nullptr) {
  GuardEvent e = run_phase(g, t, play_s, kPlayFps, play, kPlayMs, 0, skips);
  if (e != GuardEvent::None) return e;
  e = run_phase(g, t, 6.0, kEndFps, play, kEndMs, flagged ? kNotPlayRoundEnd : 0, skips);
  if (e != GuardEvent::None) return e;
  return run_phase(g, t, 10.0, kEndFps, play, kEndMs, flagged ? uint8_t(kNotPlayRoundEnd | kNotPlayRoundScreen) : 0, skips);
}

void test_guard_play_only() {
  {   // the mapping
    EXPECT(not_play_of(PlayPhase{}) == 0);
    PlayPhase p;
    p.round_decided = true;
    EXPECT(not_play_of(p) == kNotPlayRoundEnd);
    p.round_end_screen = p.fast = p.hidden = true;
    EXPECT(not_play_of(p) == uint8_t(kNotPlayRoundEnd | kNotPlayRoundScreen | kNotPlayFast | kNotPlayHidden));
    EXPECT(not_play_text(0) == "play");
    EXPECT(not_play_text(kNotPlayRoundEnd | kNotPlayRoundScreen) == "round end, round-end screen");
    EXPECT(FrameSample{}.not_play == 0);   // a host that fills nothing keeps today's rule
  }
  {   // (a) steady play at 59.83 with a slow round end (the Son An clips) after every round: three rounds, never fires
    FilterGuard g;
    double t = 0;
    Play play;
    std::vector<FilterGuard::SkippedRun> skips;
    g.watch(t);
    for (int r = 0; r < 3; ++r) EXPECT(run_round(g, &t, &play, true, 60.0, &skips) == GuardEvent::None);
    EXPECT(run_phase(g, &t, 5.0, kPlayFps, &play, kPlayMs, 0, &skips) == GuardEvent::None);   // the next round starts
    EXPECT(g.watching());
    EXPECT(g.bad_run_s(t) == 0);
    // every round end was handed over once, whole: 16 s, ~42 FPS, 23.5 ms, both reasons
    EXPECT(skips.size() == 3);
    for (const auto& sk : skips) {
      EXPECT(sk.why == uint8_t(kNotPlayRoundEnd | kNotPlayRoundScreen));
      EXPECT(sk.seconds() > 15.9 && sk.seconds() < 16.1);
      EXPECT(sk.room_fps() > 41.5 && sk.room_fps() < 42.5);
      EXPECT(std::fabs(sk.cost_mean_ms - kEndMs) < 1e-6 && std::fabs(sk.cost_max_ms - kEndMs) < 1e-6);
      EXPECT(sk.presents == uint64_t(16 * 42));
    }
    // the same stream unflagged (the rule before ruling 261) fires in the first round end: the bug of AND-TUR-1 T1-1
    FilterGuard old;
    double t2 = 0;
    Play play2;
    old.watch(t2);
    EXPECT(run_round(old, &t2, &play2, false) == GuardEvent::WatchdogFired);
    EXPECT(t2 > 60.0 + 10.0 && t2 < 60.0 + 13.0);   // 10 s of bad seconds after the round end began (+ the 2 s window)
  }
  {   // (b) genuinely slow play (23.5 ms a frame, the room at 42) still fires at the same moment as before: grace + window + 10 s
    double fired[2] = {-1, -1};
    for (int flagged = 0; flagged < 2; ++flagged) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.watch(t);
      // flagged: a round end (not judged) first, then the slow play; unflagged: plain slow play from the start of the
      // watch. Both measure from the first played frame.
      double from = 0;
      if (flagged) {
        EXPECT(run_phase(g, &t, 5.0, kEndFps, &play, kEndMs, kNotPlayRoundScreen) == GuardEvent::None);
        from = t;
      }
      const GuardEvent e = run_phase(g, &t, 30.0, kEndFps, &play, kEndMs, 0);
      EXPECT(e == GuardEvent::WatchdogFired);
      fired[flagged] = t - from;
    }
    EXPECT(fired[0] > 14.9 && fired[0] < 15.6);   // the grace (3 s) is part of it: the watch began with the play
    EXPECT(fired[1] > 11.9 && fired[1] < 12.6);   // the grace was spent in the round end: window + 10 s
    // slow play, a round end in the middle of its bad run (the run restarts, as for a paused match), slow play again: fires
    // 12 s into the second stretch of play
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_phase(g, &t, 11.0, kEndFps, &play, kEndMs, 0) == GuardEvent::None);
    EXPECT(g.bad_run_s(t) > 5.0);
    EXPECT(run_phase(g, &t, 16.0, kEndFps, &play, kEndMs, kNotPlayRoundEnd | kNotPlayRoundScreen) == GuardEvent::None);
    EXPECT(g.bad_run_s(t) == 0 && g.watching());
    const double t_play = t;
    EXPECT(run_phase(g, &t, 20.0, kEndFps, &play, kEndMs, 0) == GuardEvent::WatchdogFired);
    EXPECT(t - t_play > 11.9 && t - t_play < 12.6);
  }
  {   // (c) a filter too slow in play: today's behaviour, frame for frame. run_cost (the V3U-2 helper, which never touches
      // not_play) and run_phase with not_play = 0 drive two guards with the same stream; after every frame the verdict, the
      // rate, the cost and the bad run are equal, and the verdicts are the V3U-2 ones (16.5 ms at 55: kept; 17.5 ms at 57
      // and 33 ms at 30: off, the latter 15 s after the watch began)
    for (double ms : {16.5, 17.5, 33.0}) {
      const float fps = ms < 16.81 ? 55.0f : ms < 20.0 ? 57.0f : 30.0f;
      FilterGuard a, b;
      double ta = 0, tb = 0;
      Play pa, pb;
      a.watch(ta);
      b.watch(tb);
      GuardEvent ea = GuardEvent::None, eb = GuardEvent::None;
      bool same = true;
      for (int i = 0; i < int(fps * 40) && ea == GuardEvent::None; ++i) {
        ea = run_cost(a, &ta, 1.0 / double(fps), 1, fps, &pa, ms);
        eb = run_phase(b, &tb, 1.0 / double(fps), fps, &pb, ms, 0);
        same = same && ea == eb && ta == tb && a.measured_fps() == b.measured_fps() && a.local_cost_ms() == b.local_cost_ms() &&
               a.bad_run_s(ta) == b.bad_run_s(tb) && a.watching() == b.watching();
      }
      EXPECT(same);
      EXPECT(ea == (ms < 16.81 ? GuardEvent::None : GuardEvent::WatchdogFired));
      if (ms == 33.0) EXPECT(ta > 14.9 && ta < 15.6);
    }
  }
  {   // the other reasons are not judged either: a replay not at 1x / a catch-up, a window nobody sees
    for (uint8_t why : {uint8_t(kNotPlayFast), uint8_t(kNotPlayHidden)}) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.watch(t);
      EXPECT(run_phase(g, &t, 60.0, 30.0f, &play, 33.0, why) == GuardEvent::None);
      EXPECT(g.watching());
      FilterGuard::SkippedRun sk;
      EXPECT(!g.take_skipped(&sk));   // still under way
      run_frames(g, &t, 1.0 / 60.0, 1, true, false);   // the session pauses: the run ends
      EXPECT(g.take_skipped(&sk) && sk.why == why && sk.seconds() > 59.0);
      EXPECT(!g.take_skipped(&sk));   // once
    }
  }
}

// [AND-15] which filters Ayarlar offers / greys (present/filter_offer.h), with the Android cases
void test_filter_offer() {
  const uint8_t all = offered_filters();
  const uint8_t sb = filter_bit(DisplayFilter::Standard), xb = filter_bit(DisplayFilter::Xbrz), cb = filter_bit(DisplayFilter::Crt),
                hb = filter_bit(DisplayFilter::Hqx);
  EXPECT(parse_filter_list("") == 0);
  EXPECT(parse_filter_list("xbrz,hqx") == (xb | hb));
  EXPECT(parse_filter_list("CRT") == cb);
  EXPECT(parse_filter_list("all") == (xb | cb | hb));
  EXPECT(parse_filter_list("standard,bogus, crt") == cb);   // Standard is never greyed
  EXPECT(unfit_filters_for_renderer("") == 0);
  EXPECT(unfit_filters_for_renderer("Mali-G57 MP1") == 0);   // the table is filled only from a measurement (none yet)
  {   // a desktop / phone that can open the filter mode: everything as before AND-15
    FilterOfferInput in;
    in.build_offered = all;
    in.gl_possible = true;
    in.gl_renderer = "Mali-G57 MP1";
    const FilterOffer o = filter_offer(in);
    EXPECT(o.offered == (all | sb) && o.available && o.unfit == 0);
    for (DisplayFilter f : {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx}) EXPECT(filter_selectable(o, f));
    EXPECT(startup_filter(DisplayFilter::Hqx, o) == DisplayFilter::Hqx);
  }
  {   // Android without an OpenGL ES 3.0 context (gles3_failed_: filters_possible() false): Standart only, greyed
    FilterOfferInput in;
    in.build_offered = all;
    in.gl_possible = false;
    const FilterOffer o = filter_offer(in);
    EXPECT(o.offered == sb && !o.available);
    EXPECT(!filter_selectable(o, DisplayFilter::Xbrz) && filter_selectable(o, DisplayFilter::Standard));
    EXPECT(startup_filter(DisplayFilter::Xbrz, o) == DisplayFilter::Standard);   // a saved filter starts in Standart
  }
  {   // the context was tried and failed (filter_unavailable_): the row is greyed with its note, Standart
    FilterOfferInput in;
    in.build_offered = all;
    in.gl_possible = true;
    in.gl_failed = true;
    const FilterOffer o = filter_offer(in);
    EXPECT(!o.available);
    EXPECT(startup_filter(DisplayFilter::Crt, o) == DisplayFilter::Standard);
  }
  {   // a measured misfit (the TEST knob stands in for the table): that choice greyed, the others selectable
    FilterOfferInput in;
    in.build_offered = all;
    in.gl_possible = true;
    in.unfit_env = "xbrz";
    const FilterOffer o = filter_offer(in);
    EXPECT(o.available && o.unfit == xb);
    EXPECT(!filter_selectable(o, DisplayFilter::Xbrz) && filter_selectable(o, DisplayFilter::Hqx) && filter_selectable(o, DisplayFilter::Crt));
    EXPECT(startup_filter(DisplayFilter::Xbrz, o) == DisplayFilter::Standard);
    EXPECT(startup_filter(DisplayFilter::Crt, o) == DisplayFilter::Crt);
  }
  {   // every filter misfit: the whole row greyed ("bu cihazda çalışmıyor")
    FilterOfferInput in;
    in.build_offered = all;
    in.gl_possible = true;
    in.unfit_env = "all";
    const FilterOffer o = filter_offer(in);
    EXPECT(!o.available && o.unfit == (xb | cb | hb));
  }
  {   // a build without the GL present mode
    FilterOfferInput in;
    in.gl_possible = true;
    EXPECT(filter_offer(in).offered == sb && !filter_offer(in).available);
  }
  {   // [AND-15] the phone's watchdog case: the room holds 59.8 by the pacer but the GPU passes (ES timer) cost 20 ms a frame,
      // the CPU side 6 ms: the filter goes off (the GPU cost counts as this device's cost); 14 ms on the GPU does not
    for (double gpu : {20.0, 14.0}) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.watch(t);
      const GuardEvent e = run_cost(g, &t, 1.0 / 50.0, 60 * 20, 50.0f, &play, 6.0, gpu);
      EXPECT((e == GuardEvent::WatchdogFired) == (gpu > 16.8));
    }
  }
}

void test_guard() {
  {   // 60 Hz: passes after warm-up + 3 s, measured ~60
    FilterGuard g;
    double t = 10.0;
    g.begin_check(t);
    EXPECT(g.checking());
    EXPECT(std::fabs(g.check_left_s(t) - 3.5) < 1e-9);
    const GuardEvent e = run_frames(g, &t, 1.0 / 60.0, 400);
    EXPECT(e == GuardEvent::CheckPassed);
    EXPECT(std::fabs(g.measured_fps() - 60.0) < 0.05);
    EXPECT(g.watching());
    EXPECT(t < 10.0 + 0.5 + 3.0 + 0.1);
  }
  {   // 120 Hz ProMotion-like: passes
    FilterGuard g;
    double t = 0;
    g.begin_check(t);
    EXPECT(run_frames(g, &t, 1.0 / 120.0, 800) == GuardEvent::CheckPassed);
  }
  {   // vsync 60 Hz with every 10th frame missed (54.5 FPS): fails
    FilterGuard g;
    double t = 0;
    g.begin_check(t);
    GuardEvent e = GuardEvent::None;
    for (int i = 0; i < 400 && e == GuardEvent::None; ++i) {
      t += (i % 10 == 9) ? 2.0 / 60.0 : 1.0 / 60.0;
      FrameSample s;
      s.now_s = t;
      e = g.on_frame(s);
    }
    EXPECT(e == GuardEvent::CheckFailed);
    EXPECT(g.measured_fps() < 59.5 && g.measured_fps() > 50.0);
    EXPECT(!g.checking() && !g.watching());
  }
  {   // at the limit: 59.5 passes, 59.4 fails
    for (double hz : {59.5, 59.4}) {
      FilterGuard g;
      double t = 0;
      g.begin_check(t);
      const GuardEvent e = run_frames(g, &t, 1.0 / hz, 400);
      EXPECT(e == (hz >= 59.5 ? GuardEvent::CheckPassed : GuardEvent::CheckFailed));
    }
  }
  {   // the session's paced bursts at 59.83 Hz (a frame 2 periods late, the next at once), even right at the window's
      // end: the slope ignores them (frames/span would read 59.4 here)
    for (int burst_at : {60, 170, 178, 179}) {
      FilterGuard g;
      double t = 0;
      g.begin_check(t);
      const double p = 1.0 / 59.8261;
      GuardEvent e = GuardEvent::None;
      for (int i = 0; i < 400 && e == GuardEvent::None; ++i) {
        const int k = i - 30;   // presents after the warm-up
        double dt = p;
        if (k == burst_at || k == burst_at + 60) dt = 2.0 * p;
        if (k == burst_at + 1 || k == burst_at + 61) dt = 0.0005;
        t += dt;
        FrameSample s;
        s.now_s = t;
        e = g.on_frame(s);
      }
      EXPECT(e == GuardEvent::CheckPassed);
      EXPECT(g.measured_fps() > 59.6);
    }
  }
  {   // a frame slower than the whole window ends it at once (fails)
    FilterGuard g;
    double t = 0;
    g.begin_check(t);
    run_frames(g, &t, 0.6, 1);   // past the warm-up: the window starts
    EXPECT(run_frames(g, &t, 5.0, 1) == GuardEvent::CheckFailed);
    EXPECT(g.measured_fps() < 1.0);
  }
  {   // hidden window during the check: not measured
    FilterGuard g;
    double t = 0;
    g.begin_check(t);
    run_frames(g, &t, 1.0 / 60.0, 60);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 300, false) == GuardEvent::CheckNotMeasured);
  }
  {   // the warm-up frames do not count (a slow first frame: shader compile)
    FilterGuard g;
    double t = 0;
    g.begin_check(t);
    run_frames(g, &t, 0.4, 1);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 400) == GuardEvent::CheckPassed);
  }
  {   // watchdog: 10 s in a row under 59.5 in play fires (after the 2 s rate window fills); a short stutter does not;
      // not-live samples restart everything
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 12, true, true, 59.83f, &play) == GuardEvent::None);   // healthy
    EXPECT(g.bad_run_s(t) == 0 && std::fabs(g.measured_fps() - 59.83) < 0.25);   // 60 Hz samples of a 59.83 counter
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 3, true, true, 45.0f, &play) == GuardEvent::None);   // a 3 s stutter
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 4, true, true, 59.83f, &play) == GuardEvent::None);
    EXPECT(g.bad_run_s(t) == 0);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 9, true, true, 50.0f, &play) == GuardEvent::None);   // 9 s
    EXPECT(g.bad_run_s(t) > 6.0);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 30, true, false, 20.0f, &play) == GuardEvent::None);   // a stall: not live
    EXPECT(g.bad_run_s(t) == 0);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 11, true, true, 50.0f, &play) == GuardEvent::None);   // 2 s window + 9 s
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 2, true, true, 50.0f, &play) == GuardEvent::WatchdogFired);
    EXPECT(!g.watching());
    EXPECT(std::fabs(g.measured_fps() - 50.0) < 0.3);
  }
  {   // 59.3 in play (a filter slightly too slow) fires within ~3 + 2 + 10 s; 59.7 does not in 30 s
    for (float fps : {59.3f, 59.7f}) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.watch(t);
      const GuardEvent e = run_frames(g, &t, 1.0 / fps, int(fps * 30), true, true, fps, &play);
      EXPECT(e == (fps < 59.5f ? GuardEvent::WatchdogFired : GuardEvent::None));
      if (fps < 59.5f) EXPECT(t > 14.9 && t < 15.5);
    }
  }
  {   // a passed check hands over to the watchdog (with its grace)
    FilterGuard g;
    double t = 0;
    Play play;
    g.begin_check(t);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 400) == GuardEvent::CheckPassed);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 14, true, true, 30.0f, &play) == GuardEvent::None);   // 3 s grace + 2 s + 9 s
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 2, true, true, 30.0f, &play) == GuardEvent::WatchdogFired);
  }
  {   // stop(): nothing more
    FilterGuard g;
    double t = 0;
    Play play;
    g.watch(t);
    g.stop();
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 20, true, true, 10.0f, &play) == GuardEvent::None);
  }
}

// ── xBRZ tables and CPU port ──
std::vector<uint32_t> image(int kind, int w, int h, uint32_t seed) {
  std::vector<uint32_t> v(size_t(w) * h);
  uint32_t x = seed;
  auto rnd = [&]() {
    x = x * 1664525u + 1013904223u;
    return x >> 8;
  };
  static const uint32_t pal4[4] = {0xFF000000u, 0xFFFFFFFFu, 0xFFE03020u, 0xFF2060E0u};
  for (int y = 0; y < h; ++y) {
    for (int i = 0; i < w; ++i) {
      uint32_t c = 0;
      switch (kind) {
        case 0: {   // pixel art: diagonals, circles, checkerboard
          int k = ((i / 8 + y / 8) & 1) ? 1 : 0;
          if ((i + 2 * y) % 40 < 6) k = 2;
          const int cx = (i % 64) - 32, cy = (y % 48) - 24;
          if (cx * cx + cy * cy < 18 * 18) k = 3;
          c = pal4[k];
          break;
        }
        case 1: c = pal4[rnd() & 3]; break;                          // 4-colour noise: blends everywhere
        case 2: c = 0xFF000000u | (rnd() & 0xFFFFFFu); break;        // full-colour noise
        default: c = 0xFF000000u | (uint32_t(i) << 16) | (uint32_t(y) << 8) | uint32_t((i + y) & 255); break;   // gradient
      }
      v[size_t(y) * w + size_t(i)] = c;
    }
  }
  return v;
}

void test_xbrz_cpu() {
  for (int k = kXbrzMinScale; k <= kXbrzMaxScale; ++k) {
    for (int p = 0; p < kXbrzPatterns; ++p) {
      const auto& taps = xbrz_taps(k, XbrzPattern(p));
      EXPECT(!taps.empty());
      for (const XbrzTap& t : taps) EXPECT(t.i >= 0 && t.i < k && t.j >= 0 && t.j < k && t.m > 0 && t.m <= t.d);
      // no pixel twice in one pattern (one blend per pixel and rotation, as the shader assumes)
      for (size_t a = 0; a < taps.size(); ++a)
        for (size_t b = a + 1; b < taps.size(); ++b) EXPECT(!(taps[a].i == taps[b].i && taps[a].j == taps[b].j));
      // every pattern touches the corner pixel of the block it blends towards
      bool corner = false;
      for (const XbrzTap& t : taps) corner = corner || (t.i == k - 1 && t.j == k - 1);
      EXPECT(corner);
    }
    // steep is shallow transposed
    const auto& sh = xbrz_taps(k, XbrzPattern::Shallow);
    const auto& st = xbrz_taps(k, XbrzPattern::Steep);
    EXPECT(sh.size() == st.size());
    for (size_t i = 0; i < sh.size() && i < st.size(); ++i) EXPECT(sh[i].i == st[i].j && sh[i].j == st[i].i);
    EXPECT(xbrz_glsl_weights(k).find("ivec2 xbrz_w(") == 0);
  }
  EXPECT(xbrz_taps(1, XbrzPattern::Corner).empty() && xbrz_taps(7, XbrzPattern::Corner).empty());
  // a flat image stays flat; an edge-free one is a plain block copy
  {
    const int w = 16, h = 12;
    std::vector<uint32_t> src(size_t(w) * h, 0xFF336699u), dst(size_t(w * 3) * (h * 3), 0);
    xbrz_cpu(src.data(), w, h, 3, dst.data());
    bool flat = true;
    for (uint32_t c : dst) flat = flat && c == 0xFF336699u;
    EXPECT(flat);
  }
  // a diagonal edge gets in-between colours (blending happened) and only colours of the two sides' mix
  {
    const int w = 16, h = 16;
    std::vector<uint32_t> src(size_t(w) * h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) src[size_t(y) * w + x] = x > y ? 0xFFFFFFFFu : 0xFF000000u;
    for (int k = 2; k <= 6; ++k) {
      std::vector<uint32_t> dst(size_t(w * k) * (h * k), 0);
      xbrz_cpu(src.data(), w, h, k, dst.data());
      int grey = 0, bad = 0;
      for (uint32_t c : dst) {
        const uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
        if (r != g || g != b) ++bad;
        if (r != 0 && r != 255) ++grey;
      }
      EXPECT(grey > 0);
      EXPECT(bad == 0);
    }
  }
  // the scale geometry of the auto factor
  EXPECT(auto_xbrz_scale(256, 192) == 2 && auto_xbrz_scale(1024, 768) == 4 && auto_xbrz_scale(1400, 1050) == 5);
  EXPECT(auto_xbrz_scale(2560, 1920) == 6 && auto_xbrz_scale(100, 80) == 2 && auto_xbrz_scale(896, 672) == 4);
  EXPECT((offered_filters() & 1u) && (offered_filters() & (1u << unsigned(DisplayFilter::Xbrz))) &&
         (offered_filters() & (1u << unsigned(DisplayFilter::Crt))) && (offered_filters() & (1u << unsigned(DisplayFilter::Hqx))));
}

// ── [v3.1 XBRZPERF] the weight table of FilterTune::lut, the profiler's stats, the tune names ──
void test_xbrzperf_pure() {
  for (int k = kXbrzMinScale; k <= kXbrzMaxScale; ++k) {
    const std::vector<float> t = xbrz_weight_table(k);
    EXPECT(t.size() == size_t(kXbrzPatterns) * size_t(k) * size_t(k) * 4u);
    int taps = 0;
    for (int p = 0; p < kXbrzPatterns && t.size() == size_t(kXbrzPatterns * k * k * 4); ++p) {
      for (int i = 0; i < k; ++i) {
        for (int j = 0; j < k; ++j) {
          const float* e = &t[size_t(((p * k + i) * k + j) * 4)];
          int m = 0, d = 1;
          for (const XbrzTap& x : xbrz_taps(k, XbrzPattern(p))) {
            if (x.i == i && x.j == j) m = x.m, d = x.d;
          }
          if (m != 0) ++taps;
          EXPECT(e[0] == float(m) && e[1] == float(d - m) && e[2] == 1.0f / float(d) && e[3] == 0.0f);
          // the float blend equals the integer one for every pair of 8-bit values (the shader's exactness argument)
          if (m != 0 && (i + j + p) % 3 == 0) {
            for (int f = 0; f < 256; f += 5) {
              for (int b = 0; b < 256; b += 3) {
                const int want = (f * m + b * (d - m)) / d;
                const float got = std::floor((float(f) * e[0] + float(b) * e[1] + 0.5f) * e[2]);
                if (int(got) != want) {
                  ++g_fail;
                  std::fprintf(stderr, "weight table k%d p%d (%d,%d): f %d b %d -> %d, want %d\n", k, p, i, j, f, b, int(got), want);
                }
              }
            }
          }
        }
      }
    }
    int all = 0;
    for (int p = 0; p < kXbrzPatterns; ++p) all += int(xbrz_taps(k, XbrzPattern(p)).size());
    EXPECT(taps == all);
  }
  EXPECT(xbrz_weight_table(1).empty() && xbrz_weight_table(7).empty());

  PassStats st;
  st.add_frame();
  st.add_gpu("pre", 1.0);
  st.add_gpu("scale", 3.0);
  st.add_cpu("pre", 0.5);
  st.add_frame();
  st.add_gpu("pre", 2.0);
  st.add_gpu("scale", 5.0);
  st.add_gpu_frame(8.0, 1.5);
  st.add_gpu_frame(9.0, -1);
  st.add_dropped();
  EXPECT(st.frames() == 2 && st.gpu_frames() == 2 && st.dropped() == 1);
  EXPECT(std::fabs(st.gpu_mean("pre") - 1.5) < 1e-9 && std::fabs(st.gpu_mean("scale") - 4.0) < 1e-9);
  EXPECT(std::fabs(st.cpu_mean("pre") - 0.5) < 1e-9 && st.cpu_mean("scale") < 0 && st.gpu_mean("nope") < 0);
  const std::string l = st.line("gpu ms");
  EXPECT(l.find("gpu ms mean/max: pre 1.50/2.00 scale 4.00/5.00 | span 8.50/9.00 queue 1.50/1.50") == 0);
  EXPECT(l.find("| cpu ms mean/max: pre 0.50/0.50 | 2 frames (2 gpu-timed, 1 not timed)") != std::string::npos);
  st.reset();
  EXPECT(st.frames() == 0 && st.line("x").find("x mean/max: - | cpu ms mean/max: - | 0 frames") == 0);

  FilterTune ft;
  EXPECT(describe(ft) == "3.1");
  ft.lut = ft.sync = true;
  EXPECT(describe(ft) == "lut sync");
  ft.fuse = true;
  EXPECT(describe(ft) == "lut fuse sync");
  ft.hqx_sync = true;   // [v3.1 XBRZDEF]
  EXPECT(describe(ft) == "lut fuse sync hqxsync");
  FilterTune hq;
  hq.hqx_sync = true;
  EXPECT(describe(hq) == "hqxsync");
}

// ── HQx: tables, YUV, CPU port; the reference (optional) ──
struct HqxRef {
  int (*init)(int*, int*) = nullptr;
  uint32_t (*yuv)(uint32_t) = nullptr;
  void (*scale)(int, const uint32_t*, int, int, uint32_t*) = nullptr;
  bool ok = false;
  int init_mismatch = -1, patched = 0, changed = 0;
};
const HqxRef& hqx_ref() {
  static HqxRef r = [] {
    HqxRef x;
    const char* path = std::getenv("BLT2_HQX_REF_LIB");
    if (path == nullptr || *path == 0) return x;
    void* so = SDL_LoadObject(path);
    if (so == nullptr) {
      std::printf("  hqx reference: cannot load %s: %s\n", path, SDL_GetError());
      ++g_fail;
      return x;
    }
    x.init = reinterpret_cast<int (*)(int*, int*)>(SDL_LoadFunction(so, "hqx_ref_init"));
    x.yuv = reinterpret_cast<uint32_t (*)(uint32_t)>(SDL_LoadFunction(so, "hqx_ref_yuv"));
    x.scale = reinterpret_cast<void (*)(int, const uint32_t*, int, int, uint32_t*)>(SDL_LoadFunction(so, "hqx_ref_scale"));
    if (x.init == nullptr || x.yuv == nullptr || x.scale == nullptr) {
      std::printf("  hqx reference: %s lacks the hqx_ref_* entry points\n", path);
      ++g_fail;
      return x;
    }
    x.init_mismatch = x.init(&x.patched, &x.changed);
    std::printf("  hqx reference: %s loaded; init.c self-check: %d mismatching entries; %d entries had a negative double "
                "converted to uint32_t (given the x86-64 meaning; %d of them differ from this build's own conversion)\n",
                path, x.init_mismatch, x.patched, x.changed);
    x.ok = x.init_mismatch == 0;
    if (!x.ok) ++g_fail;
    return x;
  }();
  return r;
}

// test pictures for HQx: kinds 0..3 = image(); 4 = DS colours (5 bits per channel) in blocks with noise; 5 = colours
// on the YUV boundaries (the exceptions of hqx_yuv_fix) next to grey offsets of 6..8 / 47..49 levels (Y differs by 48 is
// the threshold), so the outcome depends on the exceptions
std::vector<uint32_t> hqx_cells_image(int* cells);
std::vector<uint32_t> hqx_image(int kind, int w, int h, uint32_t seed) {
  if (kind < 4) return image(kind, w, h, seed);
  if (kind == 6) {   // the rule-cell picture is 256x192; other sizes take its top-left corner
    int cells = 0;
    const std::vector<uint32_t> full = hqx_cells_image(&cells);
    std::vector<uint32_t> v(size_t(w) * h);
    for (int y = 0; y < h; ++y)
      for (int i = 0; i < w; ++i) v[size_t(y) * w + i] = full[size_t(y % 192) * 256 + size_t(i % 256)];
    return v;
  }
  std::vector<uint32_t> v(size_t(w) * h);
  uint32_t x = seed * 2654435761u + 1u;
  auto rnd = [&]() {
    x = x * 1664525u + 1013904223u;
    return x >> 8;
  };
  if (kind == 4) {
    uint32_t pal[16];
    for (uint32_t& c : pal) {
      uint32_t o = 0xFF000000u;
      for (int sh = 0; sh <= 16; sh += 8) {
        const uint32_t q = rnd() & 31;
        o |= ((q << 3) | (q >> 2)) << sh;
      }
      c = o;
    }
    for (int y = 0; y < h; ++y)
      for (int i = 0; i < w; ++i) {
        const uint32_t cell = uint32_t((i / 6) * 131 + (y / 5) * 71) ^ seed;
        v[size_t(y) * w + i] = (rnd() % 7 == 0) ? pal[rnd() & 15] : pal[(cell * 2654435761u >> 28) & 15];
      }
    return v;
  }
  // kind 5
  static const std::vector<uint32_t> boundary = [] {
    std::vector<uint32_t> b;
    const std::vector<uint8_t>& f = hqx_yuv_fix();
    for (int p = 0; p < 256; ++p)
      for (int q = 0; q < 256; ++q) {
        const uint8_t* t = &f[(size_t(q) * 256 + size_t(p)) * 4];
        for (int c = 0; c < 256; ++c) {
          // (p, q) = (r, g) for Y and V, (g, b) for U
          if (t[0] && (299 * p + 587 * q + 114 * c) % 1000 == 0) b.push_back(0xFF000000u | uint32_t(p) << 16 | uint32_t(q) << 8 | uint32_t(c));
          if (t[1] && (500 * p - 419 * q - 81 * c) % 1000 == 0) b.push_back(0xFF000000u | uint32_t(p) << 16 | uint32_t(q) << 8 | uint32_t(c));
          if (t[2] && (500 * q - 169 * c - 331 * p) % 1000 == 0) b.push_back(0xFF000000u | uint32_t(c) << 16 | uint32_t(p) << 8 | uint32_t(q));
        }
      }
    return b;
  }();
  static const int offs[12] = {-49, -48, -47, 47, 48, 49, -8, -7, -6, 6, 7, 8};
  for (int y = 0; y < h; ++y) {
    for (int i = 0; i < w; ++i) {
      uint32_t c = boundary[rnd() % boundary.size()];
      const uint32_t mode = rnd() % 4;
      if (i > 0 && mode < 2) {   // the left neighbour shifted along grey (only Y changes, by exactly the offset)
        const uint32_t l = v[size_t(y) * w + size_t(i - 1)];
        const int d = offs[rnd() % 12];
        int ch[3];
        bool okc = true;
        for (int k = 0; k < 3; ++k) {
          ch[k] = int((l >> (16 - 8 * k)) & 255) + d;
          okc = okc && ch[k] >= 0 && ch[k] <= 255;
        }
        if (okc) c = 0xFF000000u | uint32_t(ch[0]) << 16 | uint32_t(ch[1]) << 8 | uint32_t(ch[2]);
      } else if (y > 0 && mode == 2) {   // the pixel above, each channel nudged by -6..6
        const uint32_t u = v[size_t(y - 1) * w + size_t(i)];
        c = 0xFF000000u;
        for (int k = 0; k < 3; ++k) {
          const int q = std::max(0, std::min(255, int((u >> (16 - 8 * k)) & 255) + int(rnd() % 13) - 6));
          c |= uint32_t(q) << (16 - 8 * k);
        }
      }
      v[size_t(y) * w + i] = c;
    }
  }
  return v;
}
// kind 6: every rule cell. One 3x3 block per (pattern, edges) pair (64 x 64 blocks = 192x192 pixels, the rest of the
// 256x192 picture grey): the centre is mid-grey; the side neighbours w2, w4, w6, w8 come from the first combination of a
// small palette that gives the wanted side bits of the pattern and the wanted edge tests; the corners w1, w3, w7, w9
// are the centre colour (bit clear) or black (bit set). `cells` = how many of the 4096 pairs the picture realises.
std::vector<uint32_t> build_hqx_cells_image(int* cells) {
  const uint32_t centre = 0xFF808080u;
  std::vector<uint32_t> pal;
  for (int dy : {-90, -60, -40, -20, 0, 20, 40, 60, 90})
    for (int dc : {-24, -12, -6, 0, 6, 12, 24}) {   // grey steps (Y) and a red/blue tilt (U, V): 63 colours
      const int r = 128 + dy + dc, g = 128 + dy, b = 128 + dy - dc;
      pal.push_back(0xFF000000u | uint32_t(std::clamp(r, 0, 255)) << 16 | uint32_t(std::clamp(g, 0, 255)) << 8 | uint32_t(std::clamp(b, 0, 255)));
    }
  const size_t n = pal.size();
  std::vector<uint32_t> yp(n);
  for (size_t i = 0; i < n; ++i) yp[i] = hqx_yuv(pal[i]);
  const uint32_t yc = hqx_yuv(centre);
  // side class: bit 0..3 = w2, w4, w6, w8 differ from the centre; bit 4..7 = the edge tests (w2,w6) (w6,w8) (w8,w4) (w4,w2)
  std::vector<int> found(256, -1);
  for (size_t a = 0; a < n; ++a)
    for (size_t b = 0; b < n; ++b)
      for (size_t c = 0; c < n; ++c)
        for (size_t d = 0; d < n; ++d) {   // a = w2, b = w4, c = w6, d = w8
          const int cls = (hqx_yuv_differ(yc, yp[a]) ? 1 : 0) | (hqx_yuv_differ(yc, yp[b]) ? 2 : 0) |
                          (hqx_yuv_differ(yc, yp[c]) ? 4 : 0) | (hqx_yuv_differ(yc, yp[d]) ? 8 : 0) |
                          (hqx_yuv_differ(yp[a], yp[c]) ? 16 : 0) | (hqx_yuv_differ(yp[c], yp[d]) ? 32 : 0) |
                          (hqx_yuv_differ(yp[d], yp[b]) ? 64 : 0) | (hqx_yuv_differ(yp[b], yp[a]) ? 128 : 0);
          if (found[size_t(cls)] < 0) found[size_t(cls)] = int(((a * n + b) * n + c) * n + d);
        }
  std::vector<uint32_t> v(size_t(256) * 192, centre);
  *cells = 0;
  for (int cell = 0; cell < 4096; ++cell) {
    const int pattern = cell / 16, edges = cell % 16;
    // pattern bits: 0 w1, 1 w2, 2 w3, 3 w4, 4 w6, 5 w7, 6 w8, 7 w9
    const int sides = ((pattern >> 1) & 1) | (((pattern >> 3) & 1) << 1) | (((pattern >> 4) & 1) << 2) | (((pattern >> 6) & 1) << 3);
    const int f = found[size_t(sides | edges << 4)];
    if (f < 0) continue;
    ++*cells;
    const size_t w2 = size_t(f) / (n * n * n), w4 = size_t(f) / (n * n) % n, w6 = size_t(f) / n % n, w8 = size_t(f) % n;
    const int bx = (cell % 64) * 3, by = (cell / 64) * 3;
    const uint32_t blk[9] = {(pattern & 1) ? 0xFF000000u : centre, pal[w2], (pattern & 4) ? 0xFF000000u : centre,
                             pal[w4], centre, pal[w6],
                             (pattern & 32) ? 0xFF000000u : centre, pal[w8], (pattern & 128) ? 0xFF000000u : centre};
    for (int i = 0; i < 9; ++i) v[size_t(by + i / 3) * 256 + size_t(bx + i % 3)] = blk[i];
  }
  return v;
}
std::vector<uint32_t> hqx_cells_image(int* cells) {
  static int n = 0;
  static const std::vector<uint32_t> v = build_hqx_cells_image(&n);
  *cells = n;
  return v;
}

constexpr int kHqxKinds = 7;
const char* const kHqxKindNames[kHqxKinds] = {"pixel-art", "4-colour noise", "full-colour noise", "gradient", "DS colours", "YUV boundaries",
                                              "all rule cells"};

// how many distinct (pattern, edges) pairs an image reaches (coverage of the 256 x 16 rule cells)
int hqx_coverage(const std::vector<uint32_t>& src, int w, int h, std::vector<uint8_t>* seen) {
  int fresh = 0;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      uint32_t q[10];
      for (int i = 1; i <= 9; ++i) {
        const int xx = std::max(0, std::min(w - 1, x + (i - 1) % 3 - 1)), yy = std::max(0, std::min(h - 1, y + (i - 1) / 3 - 1));
        q[i] = hqx_yuv(src[size_t(yy) * w + size_t(xx)]);
      }
      int pattern = 0, flag = 1;
      for (int i = 1; i <= 9; ++i) {
        if (i == 5) continue;
        if (hqx_yuv_differ(q[5], q[i])) pattern |= flag;
        flag <<= 1;
      }
      const int edges = (hqx_yuv_differ(q[2], q[6]) ? 1 : 0) | (hqx_yuv_differ(q[6], q[8]) ? 2 : 0) |
                        (hqx_yuv_differ(q[8], q[4]) ? 4 : 0) | (hqx_yuv_differ(q[4], q[2]) ? 8 : 0);
      uint8_t& s = (*seen)[size_t(pattern * 16 + edges)];
      if (!s) ++fresh;
      s = 1;
    }
  return fresh;
}

int count_diff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, int* first) {
  int bad = 0;
  *first = -1;
  for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
    if (a[i] != b[i]) {
      if (*first < 0) *first = int(i);
      ++bad;
    }
  }
  return bad + int(a.size() > b.size() ? a.size() - b.size() : b.size() - a.size());
}

void test_hqx_cpu() {
  // the tables: valid neighbours, weights that add up to 1 << shift (common.h's Interpolate_2/_3)
  for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
    int bad = 0;
    for (int pattern = 0; pattern < 256; ++pattern)
      for (int edges = 0; edges < 16; ++edges)
        for (int pos = 0; pos < k * k; ++pos) {
          const HqxOp op = hqx_op(k, pattern, edges, pos);
          const HqxWeights w = hqx_weights(op);
          int sum = 0;
          for (int i = 0; i < 3; ++i) {
            sum += w.w[i];
            if (w.idx[i] < 1 || w.idx[i] > 9) ++bad;
          }
          if (op.interp > 10 || sum != (1 << w.shift)) ++bad;
        }
    EXPECT(bad == 0);
    EXPECT(hqx_rule_lut(k).size() == size_t(256) * 16 * size_t(k * k) * 4);
  }
  // pattern 0 (no neighbour differs): hq2x/hq4x blend the corners with Interp2 / centre copies (the reference's case 0)
  EXPECT(hqx_op(2, 0, 0, 0).interp == 2 && hqx_op(2, 0, 0, 0).a == 5);
  EXPECT(hqx_op(3, 0, 0, 4).interp == 0 && hqx_op(3, 0, 0, 4).a == 5);
  EXPECT(hqx_rule_lut(1).empty() && hqx_rule_lut(5).empty());
  // the YUV exceptions: a fingerprint of IEEE-754 double arithmetic without fused multiply-add (an x86-64 build of the
  // reference): any other count means this compiler evaluates init.c's expressions differently
  const HqxYuvFixStats st = hqx_yuv_fix_stats();
  std::printf("  hqx yuv exceptions: Y %d, U %d, V %d, unexpected %d\n", st.y, st.u, st.v, st.unexpected);
  EXPECT(st.y == 3464 && st.u == 591 && st.v == 6371 && st.unexpected == 0);
  EXPECT(hqx_yuv(0x000000u) == ((0u << 16) | (128u << 8) | 128u));
  EXPECT(hqx_yuv(0xFFFF0000u) == hqx_yuv(0x00FF0000u));   // alpha ignored
  EXPECT(!hqx_yuv_differ(hqx_yuv(0x808080u), hqx_yuv(0xA0A0A0u)) && hqx_yuv_differ(hqx_yuv(0x404040u), hqx_yuv(0xA0A0A0u)));
  // a flat image stays flat
  {
    const int w = 16, h = 12;
    std::vector<uint32_t> src(size_t(w) * h, 0xFF336699u);
    for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
      std::vector<uint32_t> dst(size_t(w * k) * (h * k), 0);
      hqx_cpu(src.data(), w, h, k, dst.data());
      bool flat = true;
      for (uint32_t c : dst) flat = flat && c == 0xFF336699u;
      EXPECT(flat);
    }
  }
  // a black/white diagonal gets greys (interpolation happened), never colour
  {
    const int w = 16, h = 16;
    std::vector<uint32_t> src(size_t(w) * h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) src[size_t(y) * w + x] = x > y ? 0xFFFFFFFFu : 0xFF000000u;
    for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
      std::vector<uint32_t> dst(size_t(w * k) * (h * k), 0);
      hqx_cpu(src.data(), w, h, k, dst.data());
      int grey = 0, bad = 0;
      for (uint32_t c : dst) {
        const uint32_t r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
        if (r != g || g != b) ++bad;
        if (r != 0 && r != 255) ++grey;
      }
      EXPECT(grey > 0 && bad == 0);
    }
  }
  EXPECT(auto_hqx_scale(256, 192) == 2 && auto_hqx_scale(640, 480) == 3 && auto_hqx_scale(1024, 768) == 4);
  EXPECT(auto_hqx_scale(2560, 1920) == 4 && auto_hqx_scale(100, 80) == 2 && auto_hqx_scale(700, 525) == 3);
  // the YUV boundary picture depends on the exceptions (else it would not test them)
  {
    const std::vector<uint32_t> src = hqx_image(5, 256, 192, 5u);
    std::vector<uint32_t> a(size_t(512) * 384), b(a.size());
    hqx_cpu(src.data(), 256, 192, 2, a.data(), true);
    hqx_cpu(src.data(), 256, 192, 2, b.data(), false);
    int first = 0;
    const int n = count_diff(a, b, &first);
    std::printf("  hqx: %d output pixels of the YUV-boundary picture (hq2x) depend on the exceptions\n", n);
    EXPECT(n > 0);
  }
  // coverage of the rule cells by the test pictures: the rule-cell picture realises every (pattern, edges) pair
  {
    int cells = 0;
    const std::vector<uint32_t> cp = hqx_cells_image(&cells);
    std::vector<uint8_t> seen(256 * 16, 0), seen_cells(256 * 16, 0);
    hqx_coverage(cp, 256, 192, &seen_cells);
    int nc = 0;
    for (uint8_t v : seen_cells) nc += v;
    for (int kind = 0; kind < kHqxKinds - 1; ++kind) {
      hqx_coverage(hqx_image(kind, 256, 192, 7u + uint32_t(kind)), 256, 192, &seen);
      hqx_coverage(hqx_image(kind, 256, 192, 1234u + uint32_t(kind)), 256, 192, &seen);
    }
    int n = 0;
    for (uint8_t v : seen) n += v;
    std::printf("  hqx: rule cells: the random pictures reach %d of the 4096 (pattern, edges) pairs, the rule-cell picture "
                "builds %d and reaches %d\n", n, cells, nc);
    EXPECT(cells == 4096 && nc == 4096);
  }
  // the reference (optional)
  const HqxRef& ref = hqx_ref();
  if (!ref.ok) {
    std::printf("  hqx reference: not loaded (set BLT2_HQX_REF_LIB, tests/hqx_ref/build_ref.sh): skipped\n");
    return;
  }
  {   // the YUV table, every colour
    int bad = 0;
    uint32_t first = 0;
    for (uint32_t c = 0; c < 16777216u; ++c) {
      if (hqx_yuv(c) != ref.yuv(c)) {
        if (bad == 0) first = c;
        ++bad;
      }
    }
    std::printf("  hqx yuv vs reference: %d of 16777216 colours differ%s\n", bad, bad ? "" : " (identical)");
    if (bad) std::printf("    first %06x: port %06x reference %06x\n", first, hqx_yuv(first), ref.yuv(first));
    EXPECT(bad == 0);
  }
  {   // the scalers: hqx_cpu == hq2x/hq3x/hq4x, several sizes (edges: 1x1, thin, odd)
    const int sizes[][2] = {{256, 192}, {37, 23}, {1, 1}, {1, 9}, {9, 1}, {2, 2}};
    int total = 0, compared = 0;
    for (int kind = 0; kind < kHqxKinds; ++kind) {
      for (const auto& sz : sizes) {
        const int w = sz[0], h = sz[1];
        const std::vector<uint32_t> src = hqx_image(kind, w, h, 99u + uint32_t(kind) + uint32_t(w));
        for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
          std::vector<uint32_t> mine(size_t(w * k) * size_t(h * k)), theirs(mine.size());
          hqx_cpu(src.data(), w, h, k, mine.data());
          ref.scale(k, src.data(), w, h, theirs.data());
          int first = 0;
          const int bad = count_diff(mine, theirs, &first);
          compared += int(mine.size());
          total += bad;
          if (bad) {
            std::printf("  hqx_cpu vs reference: %s %dx%d hq%dx: %d differ (first at %d: port %08x reference %08x)\n",
                        kHqxKindNames[kind], w, h, k, bad, first, mine[size_t(first)], theirs[size_t(first)]);
          }
        }
      }
    }
    std::printf("  hqx_cpu vs reference: %d of %d pixels differ%s\n", total, compared, total ? "" : " (byte-identical)");
    EXPECT(total == 0);
  }
}

// ── GL: the shader against the CPU port ──
bool read_layer(unsigned tex, int layer, int w, int h, std::vector<uint32_t>* out) {
  const glapi::Api* gl = glapi::get();
  unsigned fb = 0;
  gl->GenFramebuffers(1, &fb);
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, fb);
  gl->FramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0, layer);
  gl->ReadBuffer(GL_COLOR_ATTACHMENT0);
  if (gl->CheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
  gl->PixelStorei(GL_PACK_ALIGNMENT, 4);
  std::vector<uint8_t> rgba(size_t(w) * h * 4);
  gl->ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  gl->DeleteFramebuffers(1, &fb);
  out->resize(size_t(w) * h);
  for (size_t i = 0; i < out->size(); ++i) {
    const uint8_t* p = &rgba[i * 4];
    (*out)[i] = 0xFF000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
  }
  return gl->GetError() == GL_NO_ERROR;
}

// [v3.1 XBRZPERF] every FilterTune combination against xbrz_cpu and the 3.1 passes (k 2..6, both layers, the four
// kinds; sync also through prepare()), HQx with sync against hqx_cpu, and the profiler's marks
void upload_pair(unsigned src, const std::vector<uint32_t>& top, const std::vector<uint32_t>& bottom) {
  const glapi::Api* gl = glapi::get();
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src);
  gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, top.data());
  gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, bottom.data());
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
}

void test_gl_xbrzperf(FilterChain& chain, unsigned src) {
  const glapi::Api* gl = glapi::get();
  const char* names[4] = {"pixel-art", "4-colour noise", "full-colour noise", "gradient"};
  const UiRect a{0, 0, 160, 120}, b{0, 120, 160, 120};
  int vs_cpu = 0, vs_31 = 0, runs = 0, not_used = 0;
  size_t px = 0;
  for (int kind = 0; kind < 4; ++kind) {
    const std::vector<uint32_t> top = image(kind, 256, 192, 7u + uint32_t(kind)), bottom = image(kind, 256, 192, 1234u + uint32_t(kind));
    upload_pair(src, top, bottom);
    const bool exact_required = kind != 2;   // as the 3.1 check: full-colour noise may tie a threshold within float rounding
    for (int k = kXbrzMinScale; k <= kXbrzMaxScale; ++k) {
      std::vector<uint32_t> cpu[2], ref[2];
      chain.set_tune(FilterTune());
      EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, k));
      gl->Finish();
      for (int layer = 0; layer < 2; ++layer) {
        cpu[layer].resize(size_t(256 * k) * (192 * k));
        xbrz_cpu((layer == 0 ? top : bottom).data(), 256, 192, k, cpu[layer].data());
        EXPECT(read_layer(chain.scaled_texture(), layer, 256 * k, 192 * k, &ref[layer]));
      }
      for (int combo = 1; combo < 8; ++combo) {
        FilterTune t;
        t.lut = (combo & 1) != 0;
        t.fuse = (combo & 2) != 0;
        t.sync = (combo & 4) != 0;
        chain.set_tune(t);
        for (int via = 0; via < (t.sync ? 2 : 1); ++via) {
          if (via == 1) EXPECT(chain.prepare(DisplayFilter::Xbrz, src, a, k));
          EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, k));
          gl->Finish();
          const FilterChain::Ran& ran = chain.last_ran();
          if (ran.lut != t.lut || ran.fused != t.fuse || ran.fixed != t.sync || ran.prepared != (via == 1)) {
            ++not_used;
            std::printf("  xbrz %dx tune %s via %s: ran lut %d fuse %d fixed %d prepared %d (%s)\n", k, describe(t).c_str(),
                        via ? "prepare" : "draw", ran.lut, ran.fused, ran.fixed, ran.prepared, chain.last_error().c_str());
          }
          for (int layer = 0; layer < 2; ++layer) {
            std::vector<uint32_t> gpu;
            if (!read_layer(chain.scaled_texture(), layer, 256 * k, 192 * k, &gpu)) {
              ++g_fail;
              continue;
            }
            int f1 = -1, f2 = -1;
            const int bc = count_diff(gpu, cpu[layer], &f1), br = count_diff(gpu, ref[layer], &f2);
            const double lim = exact_required ? 0.0 : 1e-4 * double(gpu.size());
            if (double(bc) > lim || double(br) > lim) {
              ++g_fail;
              std::printf("  %-18s xbrz %dx layer %d tune %s via %s: %d differ from xbrz_cpu, %d from the 3.1 passes\n",
                          names[kind], k, layer, describe(t).c_str(), via ? "prepare" : "draw", bc, br);
            }
            vs_cpu += bc;
            vs_31 += br;
            px += gpu.size();
            ++runs;
          }
        }
      }
    }
  }
  chain.set_tune(FilterTune());
  EXPECT(not_used == 0);
  std::printf("present_tests --gl: xbrz tunes: %d layer runs (7 combinations, sync also via prepare), %zu pixels: %d differ "
              "from xbrz_cpu, %d from the 3.1 passes; candidates not used: %d\n", runs, px, vs_cpu, vs_31, not_used);

  // HQx against hqx_cpu under three tunes: hqx_sync alone (fixed framebuffers, also via prepare), lut + sync without it (the
  // "hqx31" way back: HQx must stay on the 3.1 passes, no fixed framebuffer) and lut + sync + hqx_sync ([v3.1 CILA2-SW]
  // ruling 146: the Switch default; the desktop stays off)
  int hq_bad = 0, hq_runs = 0, hq_wrong_path = 0;
  for (int kind = 0; kind < 2; ++kind) {
    const std::vector<uint32_t> top = hqx_image(kind, 256, 192, 7u + uint32_t(kind)), bottom = hqx_image(kind, 256, 192, 99u + uint32_t(kind));
    upload_pair(src, top, bottom);
    for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
      for (int tune = 0; tune < 3; ++tune) {
        FilterTune t;
        t.hqx_sync = tune != 1;
        t.lut = t.sync = tune >= 1;
        chain.set_tune(t);
        for (int via = 0; via < 2; ++via) {
          if (via == 1) EXPECT(chain.prepare(DisplayFilter::Hqx, src, a, k));
          EXPECT(chain.draw(DisplayFilter::Hqx, src, a, b, 320, 480, k));
          gl->Finish();
          if (chain.last_ran().fixed != t.hqx_sync || chain.last_ran().prepared != (via == 1) || chain.last_ran().lut) {
            ++hq_wrong_path;
            std::printf("  hqx %dx tune %s via %s: ran fixed %d prepared %d lut %d\n", k, describe(t).c_str(),
                        via ? "prepare" : "draw", chain.last_ran().fixed, chain.last_ran().prepared, chain.last_ran().lut);
          }
          for (int layer = 0; layer < 2; ++layer) {
            std::vector<uint32_t> gpu, cpu(size_t(256 * k) * (192 * k));
            EXPECT(read_layer(chain.scaled_texture(), layer, 256 * k, 192 * k, &gpu));
            hqx_cpu((layer == 0 ? top : bottom).data(), 256, 192, k, cpu.data());
            int f = -1;
            hq_bad += count_diff(gpu, cpu, &f);
            ++hq_runs;
          }
        }
      }
    }
  }
  chain.set_tune(FilterTune());
  EXPECT(hq_bad == 0 && hq_wrong_path == 0);
  std::printf("present_tests --gl: hqx under hqx_sync alone, lut sync (the hqx31 way back) and lut sync hqx_sync (the Switch "
              "default, ruling 146): %d layer runs, %d pixels differ from hqx_cpu, %d ran another path than asked\n", hq_runs,
              hq_bad, hq_wrong_path);
  {   // [v3.1 XBRZDEF] hqx_sync alone leaves xBRZ on its 3.1 passes (no fixed framebuffer)
    FilterTune t;
    t.hqx_sync = true;
    chain.set_tune(t);
    EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, 2) && !chain.last_ran().fixed && !chain.last_ran().lut);
    chain.set_tune(FilterTune());
  }
  // prepare() refuses CRT and Standart; a draw of another k after a prepare runs its own passes
  EXPECT(!chain.prepare(DisplayFilter::Crt, src, a) && !chain.prepare(DisplayFilter::Standard, src, a));
  EXPECT(chain.prepare(DisplayFilter::Xbrz, src, a, 3));
  EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, 2) && !chain.last_ran().prepared && chain.last_scale() == 2);

  // the profiler: marks after every pass, read back without waiting (or the glFinish brackets where there is no counter)
  const PassProfiler::Mode wants[3] = {PassProfiler::Mode::Timer, PassProfiler::Mode::Elapsed, PassProfiler::Mode::Finish};
  const char* want_names[3] = {"timer", "elapsed", "finish"};
  for (int want = 0; want < 3; ++want) {
    PassProfiler prof;
    std::string why;
    EXPECT(prof.init(wants[want], false, &why));
    std::printf("present_tests --gl: profiler asked %s: %s, %s\n", want_names[want], prof.mode_name(), why.c_str());
    if (want == 2) EXPECT(prof.mode() == PassProfiler::Mode::Finish);
    chain.set_profiler(&prof);
    std::string line;
    double now = 0;
    for (int frame = 0; frame < 40; ++frame) {
      prof.begin_frame();
      prof.mark("upload");
      EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, 2));
      prof.end_frame("xbrz k2 3.1");
      now += 1.0 / 30.0;
      if (frame > 4) gl->Finish();
      const std::string l = prof.take_line(now);
      if (!l.empty()) line = l;
    }
    chain.set_profiler(nullptr);
    std::printf("  %s\n", line.c_str());
    EXPECT(line.find("[xbrzprof] xbrz k2 3.1 (") == 0);
    // the segments in the frame's order, GPU and CPU columns
    const size_t g = line.find(" mean/max: "), c = line.find("| cpu ms mean/max: ");
    EXPECT(g != std::string::npos && c != std::string::npos && line.find(" upload ", g) < line.find(" pre ", g) &&
           line.find(" pre ", g) < line.find(" decide ", g) && line.find(" decide ", g) < line.find(" scale ", g) &&
           line.find(" scale ", g) < line.find(" present ", g) && line.find(" present ", g) < c);
    EXPECT(line.find(" frame ", c) != std::string::npos);
    EXPECT(prof.take_pending().empty());
    // [v3.1 XBRZDEF] the Timer line says that its per-pass split is unreliable on the Switch
    if (prof.mode() == PassProfiler::Mode::Timer) EXPECT(line.find("per pass unreliable on the Switch") != std::string::npos);
    // [v3.1 XBRZDEF] XR-STEPDOWN: a step down (Timer -> Elapsed with new queries, Elapsed -> Finish) leaves no GL error and
    // the next mode still gives lines
    if (prof.mode() != PassProfiler::Mode::Finish) {
      while (gl->GetError() != GL_NO_ERROR) {
      }
      const PassProfiler::Mode before = prof.mode();
      const std::string before_name = prof.mode_name();
      prof.test_step_down();
      bool said = false;   // the old mode's window line (if any), then the step down's own line
      for (std::string sd = prof.take_pending(); !sd.empty(); sd = prof.take_pending()) {
        said = said || sd.find("stepped down by a test") != std::string::npos;
      }
      EXPECT(said);
      EXPECT(prof.mode() == (before == PassProfiler::Mode::Timer ? PassProfiler::Mode::Elapsed : PassProfiler::Mode::Finish));
      chain.set_profiler(&prof);
      std::string after;
      for (int frame = 0; frame < 40; ++frame) {
        prof.begin_frame();
        prof.mark("upload");
        EXPECT(chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, 2));
        prof.end_frame("xbrz k2 3.1");
        now += 1.0 / 30.0;
        if (frame > 4) gl->Finish();
        const std::string l = prof.take_line(now);
        if (!l.empty()) after = l;
      }
      chain.set_profiler(nullptr);
      std::printf("  after the step down (%s -> %s): %s\n", before_name.c_str(), prof.mode_name(), after.c_str());
      EXPECT(after.find(std::string("[xbrzprof] xbrz k2 3.1 (") + prof.mode_name()) == 0);
      EXPECT(after.find(" scale ") != std::string::npos);
      if (prof.mode() == PassProfiler::Mode::Finish) EXPECT(after.find(" tail ") == std::string::npos);   // no mixed window
      EXPECT(gl->GetError() == GL_NO_ERROR);
    }
    prof.shutdown();
  }
  EXPECT(gl->GetError() == GL_NO_ERROR);
}

// [v3.1 XBRZPERF] present_tests --xbrzprof [seconds]: the desktop sanity check of the console profile (a timing run)
int bench_xbrzprof(double seconds) {
  SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    std::printf("present_tests --xbrzprof: no SDL video: %s\n", SDL_GetError());
    return 1;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  const int fb_w = 1920, fb_h = 1080;
  SDL_Window* win = SDL_CreateWindow("present_tests xbrzprof", 0, 0, fb_w, fb_h, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext ctx = win ? SDL_GL_CreateContext(win) : nullptr;
  if (ctx == nullptr || SDL_GL_MakeCurrent(win, ctx) != 0 || glapi::get() == nullptr) {
    std::printf("present_tests --xbrzprof: no OpenGL 3.3 core context: %s\n", SDL_GetError());
    return 1;
  }
  SDL_GL_SetSwapInterval(0);
  const glapi::Api* gl = glapi::get();
  std::printf("present_tests --xbrzprof: %s | %s, %.1f s per run\n", glapi::string(GL_RENDERER), glapi::string(GL_VERSION), seconds);
  FilterChain chain;
  std::string err;
  if (!chain.init(&err)) {
    std::printf("present_tests --xbrzprof: FilterChain init: %s\n", err.c_str());
    return 1;
  }
  unsigned src = 0;
  gl->GenTextures(1, &src);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 256, 192, 2, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
  // two busy pictures, swapped every frame (the upload is real, as in play): pixel art and 4-colour noise (blends everywhere)
  const std::vector<uint32_t> pa = image(0, 256, 192, 7u), pb = image(1, 256, 192, 8u), na = image(1, 256, 192, 9u),
                              nb = image(0, 256, 192, 10u);
  struct Layout {
    const char* name;
    UiRect a, b;
  };
  // the console's DS rects: handheld 1280x720 = two 480x360 screens stacked (k 2), docked 1920x1080 = 720x540 (k 3)
  const Layout layouts[2] = {{"handheld", {720, 0, 480, 360}, {720, 360, 480, 360}},
                             {"docked", {600, 0, 720, 540}, {600, 540, 720, 540}}};
  struct Config {
    DisplayFilter f;
    FilterTune t;
  };
  std::vector<Config> configs;
  for (int combo : {0, 1, 2, 4, 5, 7}) {   // [v3.1 XBRZDEF] + 5 = lut + sync (the Switch's default)
    FilterTune t;
    t.lut = (combo & 1) != 0;
    t.fuse = (combo & 2) != 0;
    t.sync = (combo & 4) != 0;
    configs.push_back({DisplayFilter::Xbrz, t});
  }
  configs.push_back({DisplayFilter::Hqx, FilterTune()});
  FilterTune hs;
  hs.hqx_sync = true;   // [v3.1 XBRZDEF] HQx's own sync
  configs.push_back({DisplayFilter::Hqx, hs});
  PassProfiler prof;
  for (const Layout& lay : layouts) {
    for (const Config& c : configs) {
      std::string why;
      prof.init(PassProfiler::Mode::Timer, false, &why);
      chain.set_tune(c.t);
      chain.set_profiler(&prof);
      std::string line;
      const double t0 = double(SDL_GetPerformanceCounter()) / double(SDL_GetPerformanceFrequency());
      long frames = 0;
      for (;;) {
        const double now = double(SDL_GetPerformanceCounter()) / double(SDL_GetPerformanceFrequency());
        if (now - t0 > seconds) break;
        prof.begin_frame();
        upload_pair(src, (frames & 1) ? pb : pa, (frames & 1) ? nb : na);
        prof.mark("upload");
        if (c.f == DisplayFilter::Xbrz ? c.t.sync : c.t.hqx_sync) chain.prepare(c.f, src, lay.a);
        gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl->Viewport(0, 0, fb_w, fb_h);
        gl->ClearColor(0.05f, 0.05f, 0.08f, 1.0f);
        gl->Clear(0x00004000u);   // GL_COLOR_BUFFER_BIT
        prof.mark("clear");
        chain.draw(c.f, src, lay.a, lay.b, fb_w, fb_h);
        const char* fname = c.f == DisplayFilter::Xbrz ? "xbrz" : "hqx";
        prof.end_frame(std::string(fname) + " k" + std::to_string(chain.last_scale()) + " " + describe(c.t) + " " + lay.name);
        SDL_GL_SwapWindow(win);
        ++frames;
        const std::string l = prof.take_line(now);
        if (!l.empty()) line = l;
      }
      chain.set_profiler(nullptr);
      std::printf("%s\n  (%ld frames in %.1f s; profiler %s: %s)\n", line.c_str(), frames, seconds, prof.mode_name(), why.c_str());
      prof.shutdown();
    }
  }
  chain.set_tune(FilterTune());
  chain.shutdown();
  gl->DeleteTextures(1, &src);
  SDL_GL_DeleteContext(ctx);
  SDL_DestroyWindow(win);
  SDL_Quit();
  return 0;
}

// [3.7 Y-CRT] the CRT pass itself against video_frame.cpp's crt() (the same maths on the CPU; video_frame_tests checks its level
// curve): the app's rects at 2.8125x (two screens at 1080p), 2.75x, 3x, 4x, 1.875x and 5.625x, seen through the 320x480 window (the
// rect's corner may lie outside), on pixel art, a gradient and flat bright colours. At most 2 apart per channel.
void test_gl_crt(FilterChain& chain, unsigned src) {
  const glapi::Api* gl = glapi::get();
  const int kW = 320, kH = 480;
  const UiRect rects[] = {{0, 0, 720, 540},       {-300, -60, 704, 528},    {-96, -90, 768, 576},
                          {-600, -240, 1024, 768}, {-120, 0, 480, 360},      {-900, -600, 1440, 1080}};
  int worst = 0;
  size_t over = 0, px = 0;
  for (int kind = 0; kind < 3; ++kind) {
    std::vector<uint32_t> pic = image(kind == 0 ? 0 : 3, 256, 192, 41u);
    if (kind == 2) {   // flat tiles, 32x24: greys up to white and the primaries
      const uint32_t tiles[8] = {0xFFFFFFFFu, 0xFFE0E0E0u, 0xFFB0B0B0u, 0xFF606060u, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFC72Cu};
      for (int y = 0; y < 192; ++y)
        for (int x = 0; x < 256; ++x) pic[size_t(y) * 256 + size_t(x)] = tiles[size_t(x / 32 + y / 24 * 3) % 8];
    }
    upload_pair(src, pic, pic);
    for (const UiRect& r : rects) {
      const UiRect away{0, kH + 8, r.w, r.h};   // the other screen: below the window
      gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
      EXPECT(chain.draw(DisplayFilter::Crt, src, r, away, kW, kH));
      gl->Finish();
      std::vector<uint8_t> got(size_t(kW) * kH * 4);
      gl->BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
      gl->PixelStorei(GL_PACK_ALIGNMENT, 4);
      gl->ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
      std::vector<uint32_t> cpu(size_t(r.w) * size_t(r.h));
      video::filter_screen(DisplayFilter::Crt, pic.data(), r.w, r.h, cpu.data(), size_t(r.w), 0, r.h, r.x);
      int rect_worst = 0;
      for (int y = std::max(0, r.y); y < std::min(kH, r.y + r.h); ++y) {
        for (int x = std::max(0, r.x); x < std::min(kW, r.x + r.w); ++x) {
          const uint8_t* g = &got[(size_t(kH - 1 - y) * size_t(kW) + size_t(x)) * 4];
          const uint32_t c = cpu[size_t(y - r.y) * size_t(r.w) + size_t(x - r.x)];
          int d = 0;
          for (int k = 0; k < 3; ++k) d = std::max(d, std::abs(int(g[k]) - int((c >> (16 - 8 * k)) & 0xFFu)));
          rect_worst = std::max(rect_worst, d);
          over += d > 2;
          ++px;
        }
      }
      if (rect_worst > 2) std::printf("  crt %dx%d at %d,%d picture %d: up to %d apart from the CPU copy\n", r.w, r.h, r.x, r.y, kind, rect_worst);
      worst = std::max(worst, rect_worst);
    }
  }
  std::printf("present_tests --gl: crt: %zu pixels against video_frame's crt(): at most %d apart, %zu over 2\n", px, worst, over);
  EXPECT(over == 0 && px > 0);
  EXPECT(gl->GetError() == GL_NO_ERROR);
}

// [3.7 Y-OYUNFILTRE] FilterChain::warm before a match: afterwards the first use of every filter, at every scale, builds nothing (its first draw
// costs what a later one costs), warm leaves no GL error and no state of its own, and the picture is the one of a chain that was never warmed.
void test_gl_warm(FilterChain& plain, unsigned src) {
  const glapi::Api* gl = glapi::get();
  const UiRect a{0, 0, 320, 240}, b{0, 240, 320, 240};
  const auto ms_of = [gl](const std::function<void()>& f) {
    gl->Finish();
    const uint64_t t0 = SDL_GetPerformanceCounter();
    f();
    gl->Finish();
    return double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
  };
  for (int tuned = 0; tuned < 2; ++tuned) {   // the desktop's passes and the Switch's (lut + sync)
    FilterChain cold, warm;
    std::string err;
    EXPECT(cold.init(&err) && warm.init(&err));
    FilterTune t;
    t.lut = t.sync = t.hqx_sync = tuned == 1;
    cold.set_tune(t);
    warm.set_tune(t);
    const double w = ms_of([&] { EXPECT(warm.warm(offered_filters(), src, a, b, 320, 480) == 0); });
    EXPECT(gl->GetError() == GL_NO_ERROR);
    EXPECT(warm.last_scale() == 0 && !warm.build_failed());
    const double again = ms_of([&] { EXPECT(warm.warm(offered_filters(), src, a, b, 320, 480) == 0); });
    double first_warm = 0, first_cold = 0;
    for (DisplayFilter f : {DisplayFilter::Xbrz, DisplayFilter::Hqx, DisplayFilter::Crt}) {
      for (int k = f == DisplayFilter::Crt ? 1 : 2; k <= (f == DisplayFilter::Xbrz ? kXbrzMaxScale : f == DisplayFilter::Hqx ? kHqxMaxScale : 1); ++k) {
        first_warm = std::max(first_warm, ms_of([&] { EXPECT(warm.draw(f, src, a, b, 320, 480, k)); }));
        std::vector<uint32_t> p, q;
        if (f != DisplayFilter::Crt) EXPECT(read_layer(warm.scaled_texture(), 1, 256 * k, 192 * k, &p));
        first_cold = std::max(first_cold, ms_of([&] { EXPECT(cold.draw(f, src, a, b, 320, 480, k)); }));
        EXPECT(plain.draw(f, src, a, b, 320, 480, k));
        if (f != DisplayFilter::Crt) {
          EXPECT(read_layer(plain.scaled_texture(), 1, 256 * k, 192 * k, &q));
          EXPECT(!p.empty() && p == q);
        }
      }
    }
    EXPECT(gl->GetError() == GL_NO_ERROR);
    std::printf("present_tests --gl: warm (%s): %.1f ms, again %.1f ms; the longest first draw after it %.1f ms, without it %.1f ms\n",
                tuned ? "lut + sync" : "default passes", w, again, first_warm, first_cold);
    cold.shutdown();
    warm.shutdown();
  }
}

int test_gl() {
  if (const char* vd = std::getenv("SDL_VIDEODRIVER"); vd != nullptr && std::string(vd) == "dummy") {
    std::printf("present_tests --gl: skipped (SDL_VIDEODRIVER=dummy: no GL)\n");
    return 0;
  }
  SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    std::printf("present_tests --gl: skipped (SDL_Init: %s)\n", SDL_GetError());
    return 0;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  SDL_Window* win = SDL_CreateWindow("present_tests", 0, 0, 320, 480, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
  SDL_GLContext ctx = win ? SDL_GL_CreateContext(win) : nullptr;
  if (ctx == nullptr || SDL_GL_MakeCurrent(win, ctx) != 0 || glapi::get() == nullptr) {
    std::printf("present_tests --gl: FAIL (no OpenGL 3.3 core context: %s)\n", SDL_GetError());
    return 1;
  }
  std::printf("present_tests --gl: %s | %s\n", glapi::string(GL_RENDERER), glapi::string(GL_VERSION));
  const glapi::Api* gl = glapi::get();
  FilterChain chain;
  std::string err;
  if (!chain.init(&err)) {
    std::printf("present_tests --gl: FAIL init: %s\n", err.c_str());
    return 1;
  }
  unsigned src = 0;
  gl->GenTextures(1, &src);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 256, 192, 2, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
  const char* names[4] = {"pixel-art", "4-colour noise", "full-colour noise", "gradient"};
  int total_bad = 0;
  for (int kind = 0; kind < 4; ++kind) {
    const std::vector<uint32_t> top = image(kind, 256, 192, 7u + uint32_t(kind)), bottom = image(kind, 256, 192, 1234u + uint32_t(kind));
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src);
    gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, top.data());
    gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, bottom.data());
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    for (int k = kXbrzMinScale; k <= kXbrzMaxScale; ++k) {
      const UiRect a{0, 0, 160, 120}, b{0, 120, 160, 120};
      if (!chain.draw(DisplayFilter::Xbrz, src, a, b, 320, 480, k)) {
        std::printf("  xbrz %dx: draw failed: %s\n", k, chain.last_error().c_str());
        ++g_fail;
        continue;
      }
      gl->Finish();
      for (int layer = 0; layer < 2; ++layer) {
        std::vector<uint32_t> gpu, cpu(size_t(256 * k) * (192 * k));
        if (!read_layer(chain.scaled_texture(), layer, 256 * k, 192 * k, &gpu)) {
          std::printf("  xbrz %dx: readback failed\n", k);
          ++g_fail;
          continue;
        }
        xbrz_cpu((layer == 0 ? top : bottom).data(), 256, 192, k, cpu.data());
        int bad = 0, first = -1;
        for (size_t i = 0; i < cpu.size(); ++i) {
          if (cpu[i] != gpu[i]) {
            if (first < 0) first = int(i);
            ++bad;
          }
        }
        const bool exact_required = kind != 2;   // full-colour noise may tie a threshold within float rounding
        std::printf("  %-18s xbrz %dx layer %d: %d of %zu pixels differ%s", names[kind], k, layer, bad, cpu.size(),
                    bad ? "" : " (byte-identical)");
        if (bad) {
          std::printf(" (first at x=%d y=%d: gpu %08x cpu %08x)", first % (256 * k), first / (256 * k), gpu[size_t(first)], cpu[size_t(first)]);
        }
        std::printf("\n");
        if (exact_required && bad) ++g_fail;
        if (!exact_required && double(bad) > 1e-4 * double(cpu.size())) ++g_fail;
        total_bad += bad;
      }
    }
    const UiRect a{0, 0, 320, 240}, b{0, 240, 320, 240};
    EXPECT(chain.draw(DisplayFilter::Crt, src, a, b, 320, 480));
    EXPECT(!chain.draw(DisplayFilter::Standard, src, a, b, 320, 480));
    EXPECT(gl->GetError() == GL_NO_ERROR);
  }
  // [CILA-MAC HQX-3] a filter whose shader does not build: draw() says false and build_failed() says why the picture stays plain;
  // the next draw with a good shader clears it. BLT2_FILTER_TEST_BREAK appends an #error to the programs it names.
  {
    const UiRect a{0, 0, 160, 120}, b{0, 120, 160, 120};
#ifdef _WIN32
    _putenv_s("BLT2_FILTER_TEST_BREAK", "hqx_scale");
#else
    setenv("BLT2_FILTER_TEST_BREAK", "hqx_scale", 1);
#endif
    EXPECT(!chain.draw(DisplayFilter::Hqx, src, a, b, 320, 480, 3));
    EXPECT(chain.build_failed());
    EXPECT(chain.last_error().find("hqx_scale3") != std::string::npos);
    EXPECT(chain.draw(DisplayFilter::Crt, src, a, b, 320, 480));   // another filter still draws
    EXPECT(!chain.build_failed());
#ifdef _WIN32
    _putenv_s("BLT2_FILTER_TEST_BREAK", "");
#else
    unsetenv("BLT2_FILTER_TEST_BREAK");
#endif
    EXPECT(chain.draw(DisplayFilter::Hqx, src, a, b, 320, 480, 3));
    EXPECT(!chain.build_failed());
    EXPECT(!chain.draw(DisplayFilter::Standard, src, a, b, 320, 480) && !chain.build_failed());   // not a build failure
  }
  // HQx 2x..4x: the GLSL against hqx_cpu and (when loaded) the reference, byte for byte, every kind strict (integers)
  const HqxRef& ref = hqx_ref();
  int hqx_bad = 0, hqx_ref_bad = 0;
  size_t hqx_px = 0;
  for (int kind = 0; kind < kHqxKinds; ++kind) {
    const std::vector<uint32_t> top = hqx_image(kind, 256, 192, 7u + uint32_t(kind)), bottom = hqx_image(kind, 256, 192, 1234u + uint32_t(kind));
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src);
    gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, top.data());
    gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 256, 192, 1, GL_BGRA, GL_UNSIGNED_BYTE, bottom.data());
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    for (int k = kHqxMinScale; k <= kHqxMaxScale; ++k) {
      const UiRect a{0, 0, 160, 120}, b{0, 120, 160, 120};
      if (!chain.draw(DisplayFilter::Hqx, src, a, b, 320, 480, k) || chain.last_scale() != k) {
        std::printf("  hqx %dx: draw failed: %s\n", k, chain.last_error().c_str());
        ++g_fail;
        continue;
      }
      gl->Finish();
      for (int layer = 0; layer < 2; ++layer) {
        const std::vector<uint32_t>& in = layer == 0 ? top : bottom;
        std::vector<uint32_t> gpu, cpu(size_t(256 * k) * (192 * k));
        if (!read_layer(chain.scaled_texture(), layer, 256 * k, 192 * k, &gpu)) {
          std::printf("  hqx %dx: readback failed\n", k);
          ++g_fail;
          continue;
        }
        hqx_cpu(in.data(), 256, 192, k, cpu.data());
        int first = -1;
        const int bad = count_diff(gpu, cpu, &first);
        std::printf("  %-18s hqx %dx layer %d: %d of %zu pixels differ from hqx_cpu%s", kHqxKindNames[kind], k, layer, bad, cpu.size(),
                    bad ? "" : " (byte-identical)");
        if (bad) std::printf(" (first at x=%d y=%d: gpu %08x cpu %08x)", first % (256 * k), first / (256 * k), gpu[size_t(first)], cpu[size_t(first)]);
        if (ref.ok) {
          std::vector<uint32_t> theirs(cpu.size());
          ref.scale(k, in.data(), 256, 192, theirs.data());
          int rf = -1;
          const int rb = count_diff(gpu, theirs, &rf);
          std::printf("; from the reference: %d%s", rb, rb ? "" : " (byte-identical)");
          hqx_ref_bad += rb;
        }
        std::printf("\n");
        hqx_bad += bad;
        hqx_px += cpu.size();
      }
    }
  }
  EXPECT(hqx_bad == 0 && hqx_ref_bad == 0);
  std::printf("present_tests --gl: hqx: %d of %zu pixels differ from hqx_cpu; %s\n", hqx_bad, hqx_px,
              ref.ok ? (hqx_ref_bad == 0 ? "reference: byte-identical" : "reference: DIFFERS") : "reference: not loaded (BLT2_HQX_REF_LIB), skipped");
  EXPECT(gl->GetError() == GL_NO_ERROR);
  test_gl_warm(chain, src);       // [3.7 Y-OYUNFILTRE]
  test_gl_xbrzperf(chain, src);   // [v3.1 XBRZPERF]
  test_gl_crt(chain, src);        // [3.7 Y-CRT]
  int64_t ns = 0;
  int timed = 0;
  gl->Finish();
  while (chain.take_gpu_ns(&ns)) ++timed;
  std::printf("present_tests --gl: %d differing pixels in total; timer queries %s (%d results)\n", total_bad,
              chain.timer_available() ? "on" : "off", timed);
  chain.shutdown();
  gl->DeleteTextures(1, &src);
  SDL_GL_DeleteContext(ctx);
  SDL_DestroyWindow(win);
  SDL_Quit();
  return 0;
}

// [3.7 Y-OYUNFILTRE] ruling 379: the check started from the in-game menu. `n` frames of a session at `fps`: live or not, not_play bits, this
// device's own cost.
GuardEvent run_game(FilterGuard& g, double* t, double seconds, double fps, Play* play, double local_ms, bool live = true, uint8_t not_play = 0) {
  const int n = int(seconds * fps + 0.5);
  for (int i = 0; i < n; ++i) {
    *t += 1.0 / fps;
    FrameSample s;
    s.now_s = *t;
    s.session = true;
    s.session_live = live;
    s.not_play = not_play;
    if (live) play->frames += 1;
    s.session_frames = uint64_t(play->frames);
    s.local_ms = local_ms;
    const GuardEvent e = g.on_frame(s);
    if (e != GuardEvent::None) return e;
  }
  return GuardEvent::None;
}

void test_guard_check_in_game() {
  {   // a game that plays: 0.5 s + 3 s of its frames, as in a menu
    FilterGuard g;
    double t = 0;
    Play play;
    g.begin_check(t);
    EXPECT(run_game(g, &t, 10, 59.83, &play, 8.0) == GuardEvent::CheckPassed);
    EXPECT(t > 3.4 && t < 3.6 && g.watching() && !g.check_room_slow());
  }
  {   // paused behind the menu of a single / Parti game (fast vsync presents that prove nothing): the check waits, however long, then
      // measures the game; a device that fails in play fails although the pause presented at 120
    FilterGuard g;
    double t = 0;
    Play play;
    g.begin_check(t);
    EXPECT(run_game(g, &t, 60, 120.0, &play, 2.0, false) == GuardEvent::None);
    EXPECT(g.checking() && g.check_held() && g.check_left_s(t) == 3.0);
    EXPECT(run_game(g, &t, 10, 48.0, &play, 20.8) == GuardEvent::CheckFailed);
    EXPECT(t > 63.3 && t < 63.8 && std::fabs(g.measured_fps() - 48.0) < 0.2);
  }
  {   // the round ends in the middle of the window, or the relay stalls: those frames do not count, the window starts again
    for (int kind = 0; kind < 2; ++kind) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.begin_check(t);
      EXPECT(run_game(g, &t, 2.5, 59.83, &play, 8.0) == GuardEvent::None);
      EXPECT(run_game(g, &t, 5, 30.0, &play, 30.0, kind == 0, kind == 0 ? uint8_t(kNotPlayRoundEnd) : uint8_t(0)) == GuardEvent::None);
      EXPECT(g.check_held());
      const double t1 = t;
      EXPECT(run_game(g, &t, 10, 59.83, &play, 8.0) == GuardEvent::CheckPassed);
      EXPECT(t - t1 > 3.4 && t - t1 < 3.7);
    }
  }
  {   // a room slowed to 45 FPS by another station: this device's 9 ms a frame is inside the budget, the filter stays
    FilterGuard g;
    double t = 0;
    Play play;
    g.begin_check(t);
    EXPECT(run_game(g, &t, 10, 45.0, &play, 9.0) == GuardEvent::CheckPassed);
    EXPECT(g.check_room_slow() && std::fabs(g.measured_fps() - 45.0) < 0.2 && std::fabs(g.check_cost_ms() - 9.0) < 1e-6);
  }
  {   // the same room slowed by this device (22 ms a frame), or a host that reports no cost: refused
    for (double ms : {22.0, -1.0}) {
      FilterGuard g;
      double t = 0;
      Play play;
      g.begin_check(t);
      EXPECT(run_game(g, &t, 10, 45.0, &play, ms) == GuardEvent::CheckFailed);
    }
  }
  {   // outside a game the own cost never excuses a low rate (the rule of before)
    FilterGuard g;
    double t = 0;
    GuardEvent e = GuardEvent::None;
    g.begin_check(t);
    for (int i = 0; i < 400 && e == GuardEvent::None; ++i) {
      t += 1.0 / 45.0;
      FrameSample s;
      s.now_s = t;
      s.local_ms = 2.0;
      e = g.on_frame(s);
    }
    EXPECT(e == GuardEvent::CheckFailed);
  }
  {   // a check that began in a menu and meets a starting game: the menu's frames do not count for the game
    FilterGuard g;
    double t = 0;
    Play play;
    g.begin_check(t);
    EXPECT(run_frames(g, &t, 1.0 / 60.0, 60 * 3) == GuardEvent::None);
    const double t1 = t;
    EXPECT(run_game(g, &t, 10, 59.83, &play, 8.0) == GuardEvent::CheckPassed);
    EXPECT(t - t1 > 3.4 && t - t1 < 3.7);
  }
  {   // a window nobody sees during the check in a game: not measured, as before
    FilterGuard g;
    double t = 0;
    GuardEvent e = GuardEvent::None;
    g.begin_check(t);
    for (int i = 0; i < 400 && e == GuardEvent::None; ++i) {
      t += 1.0 / 59.83;
      FrameSample s;
      s.now_s = t;
      s.visible = false;
      s.session = s.session_live = true;
      s.not_play = kNotPlayHidden;
      s.local_ms = 5;
      e = g.on_frame(s);
    }
    EXPECT(e == GuardEvent::CheckNotMeasured);
  }
}

}  // namespace

// [3.7 Q-IOS5] the CPU copy of a filter's picture (video_frame.h, which --gl holds the GPU against) for a real frame: the reference that
// ios/tools/sim_gate_q5.py compares the iOS app's own screenshot with
int cpu_picture(char** a) {
  const std::string name = a[0];
  const DisplayFilter f = name == "xbrz" ? DisplayFilter::Xbrz : name == "hqx" ? DisplayFilter::Hqx : name == "crt" ? DisplayFilter::Crt : DisplayFilter::Standard;
  const int w = std::atoi(a[1]), h = std::atoi(a[2]), x0 = std::atoi(a[3]);
  std::vector<uint32_t> in(256 * 192), out(size_t(w) * size_t(h));
  std::FILE* i = std::fopen(a[4], "rb");
  const bool read = i != nullptr && std::fread(in.data(), 4, in.size(), i) == in.size();
  if (i != nullptr) std::fclose(i);
  if (!read || out.empty()) return 1;
  video::filter_screen(f, in.data(), w, h, out.data(), size_t(w), 0, h, x0);
  std::FILE* o = std::fopen(a[5], "wb");
  const bool written = o != nullptr && std::fwrite(out.data(), 4, out.size(), o) == out.size();
  if (o != nullptr) std::fclose(o);
  return written ? 0 : 1;
}

int main(int argc, char** argv) {
  if (argc == 8 && std::strcmp(argv[1], "--cpu") == 0) return cpu_picture(argv + 2);
  if (argc > 1 && std::strcmp(argv[1], "--xbrzprof") == 0) {   // [v3.1 XBRZPERF] a timing run, not a test
    return bench_xbrzprof(argc > 2 ? std::atof(argv[2]) : 2.5);
  }
  const bool gl = argc > 1 && std::strcmp(argv[1], "--gl") == 0;
  if (gl) {
    const int rc = test_gl();
    std::printf("present_tests --gl: %s\n", (rc == 0 && g_fail == 0) ? "OK" : "FAILED");
    return (rc == 0 && g_fail == 0) ? 0 : 1;
  }
  test_guard();
  test_guard_local_cost();   // [V3U-2]
  test_guard_play_only();    // [KUCUK-4] ruling 261
  test_guard_check_in_game();   // [3.7 Y-OYUNFILTRE] ruling 379
  test_filter_offer();       // [AND-15]
  test_xbrz_cpu();
  test_xbrzperf_pure();   // [v3.1 XBRZPERF]
  test_hqx_cpu();
  std::printf("present_tests: %s (%d failures)\n", g_fail == 0 ? "OK" : "FAILED", g_fail);
  return g_fail == 0 ? 0 : 1;
}
