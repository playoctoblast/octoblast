// app20/host/common/session_control.h -- [3.6 UC-ANA-PROGRAM] the session-side work every main program does the same way.
//
// AppMachine asks the host for session changes through AppRequests (app/app_api.h) and learns about the session through
// SessionEvents. The three main programs (desktop, Switch, PS4) wrote the same lines for it three times; they are here once:
//   * apply_session_settings: the player's sound settings and the late-data cushion handed to a new session;
//   * apply_common_requests: the AppRequests that go straight to the running session (sound, volumes, cushion, input
//     block, pause, the leave-guard answer, the host-gone statue) and "Kopyala" (the platform's clipboard);
//   * session_create_failed: the Error event the app gets when EngineSession::create fails;
//   * drain_session_events: the session's events to the app, once per frame after step();
//   * session_ended_by_exit: a quit during a session is a clean end (the app removes the crash marker).
// Creating and destroying the session, the window, the clock, the audio devices and the logs stay in each main program.
// Header only, like app_config_fill.h (no build file changes on any platform).
#pragma once

#include <functional>
#include <string>

#include "app/app_api.h"
#include "host/common/start_gate.h"   // [3.7 X-GIRIS] the host's START waits for the members on their way
#include "session/net_late.h"   // [KUCUK-2] the late-data cushion (pacing only)
#include "session/session_api.h"

namespace blt2::host::common {

// The settings a new session starts with: sound on/off, the game volume, music / effects, the late-data cushion in force
// ([3.6 C-PAY-ODA] the room's number when it set one). Called right after EngineSession::create succeeded.
inline void apply_session_settings(session::EngineSession& s, const app::AppMachine& app) {
  const app::Settings& st = app.settings();
  start_gate().reset();   // [3.7 X-GIRIS]
  s.set_sound_on(st.sound);
  s.set_volume(st.volume);                                    // task E (V21-SES)
  s.set_mix_volumes(st.music_volume, st.effects_volume);      // [SES-AYRI-1]
  session::netlate::set_cushion_max_setting(app.late_cushion_in_force());   // [KUCUK-2]; [3.6 C-PAY-ODA]
}

// The requests every platform executes the same way: those that go to the running session (no-ops without one), the cushion
// setting (pacing only, also without a session) and "Kopyala" (copy_text through PlatformServices::set_clipboard; `p` may be
// null in tests). `on_event(name, detail_json)`, when given, is told the leave-guard answer ("leave_guard") and the host-gone
// statue ("match_host_gone") as the desktop's automation events. Starting / stopping the session, the window, the display
// filter, screenshots, the file picker, the video export, the speed test and quit stay with the host.
inline void apply_common_requests(const app::AppRequests& r, session::EngineSession* s, app::PlatformServices* p,
                                  const std::function<void(const std::string&, const std::string&)>& on_event = {}) {
  if (r.sound_on && s) s->set_sound_on(*r.sound_on);
  if (r.volume && s) s->set_volume(*r.volume);
  if (r.mix_volume && s) s->set_mix_volumes(r.mix_volume->first, r.mix_volume->second);   // [SES-AYRI-1]
  if (r.late_cushion_max) session::netlate::set_cushion_max_setting(*r.late_cushion_max);   // [KUCUK-2]
  if (r.durum_app_part) session::durum_set_app_part(*r.durum_app_part);   // [3.6 DURUM-UYGULAMA] process-wide (no session needed)
  if (r.durum_ok_hold) session::durum_set_ok_hold(*r.durum_ok_hold);
  if (r.input_blocked) start_gate().app_blocked(*r.input_blocked);   // [3.7 X-GIRIS] what a held start goes back to
  if (r.start_gate) start_gate().want(*r.start_gate);
  if (r.input_blocked && s) s->set_input_blocked(*r.input_blocked);
  if (r.paused && s) s->set_paused(*r.paused);
  if (r.copy_text && p) p->set_clipboard(*r.copy_text);
  if (r.leave_guard_answer && s) {   // [v22-s1] V22-BGUARD: Evet lets one B through, Hayır drops it
    s->answer_leave_guard(*r.leave_guard_answer);
    if (on_event) on_event("leave_guard", std::string("{\"answer\":") + (*r.leave_guard_answer ? "\"yes\"" : "\"no\"") + "}");
  }
  if (r.match_host_gone && s) {   // [v3 T2] ruling 69 F2: the match goes on to its first host-driven screen
    s->set_match_host_gone(*r.match_host_gone);
    if (on_event) on_event("match_host_gone", std::string("{\"gone\":") + (*r.match_host_gone ? "true" : "false") + "}");
  }
}

// EngineSession::create failed: the app shows the error ("EngineSession::create failed" when `err` is empty).
inline void session_create_failed(app::AppMachine& app, const std::string& err) {
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::Error;
  ev.text = err.empty() ? "EngineSession::create failed" : err;
  app.on_session_event(ev, session::SessionStats{});
}

// The session's events of this step to the app (with the stats after the step). `each`, when given, sees every event
// first (the hosts' automation / log lines).
inline void drain_session_events(session::EngineSession& s, app::AppMachine& app,
                                 const std::function<void(const session::SessionEvent&)>& each = {}) {
  for (const auto& ev : s.take_events()) {
    if (each) each(ev);
    app.on_session_event(ev, s.stats());
  }
  {   // [3.7 X-GIRIS]
    app::MatchEntryView v;
    v.gate = start_gate().view();
    v.ds_l = s.stats().input_delay_L;
    if (v.ds_l < 0) {   // (only until this device's game is in the match)
      UiRamSnapshot r;
      v.battle = s.read_ram(r);
      v.joined = r.wl_phase == 8 && r.wl_comm == 10;
      v.moving = r.wl_phase == 9 || r.wl_phase == 10 || (r.wl_phase >= 5 && r.wl_phase <= 7);
    }
    app.on_match_entry(v);
  }
  std::string part;   // [3.6 DURUM-UYGULAMA] the core loaded a host's J: its app part (the bets' board) to the app
  uint32_t tracker = 0;
  if (session::durum_take_loaded(&part, &tracker)) app.on_durum_loaded(part, tracker);
  if (session::RoundPointTake* t = app.round_point_take())   // [3.7 P-CILA4] a stored server replay without round points: this view's
    for (session::RoundPoint rp; t->next(&rp);) app.on_round_point(std::move(rp));
}

// The host quits while a session runs and has destroyed it: tell the app the session ended (PhaseChanged Ended), so it
// removes the crash marker and the next start shows no "Oyun beklenmedik şekilde kapandı".
inline void session_ended_by_exit(app::AppMachine& app) {
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::Ended;
  app.on_session_event(ev, session::SessionStats{});
}

}  // namespace blt2::host::common
