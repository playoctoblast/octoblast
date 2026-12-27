// app20/host/desktop/host_loop.h -- the desktop app's main loop (track A; U3_PLAN 2 "frame order", 2.1).
//
// One iteration (frame()), main thread, as docs/U3_PLAN.md 2 orders it:
//   poll events -> InputRouter (ImGui | session | app raw | host action)  ->  session.step() + its events
//   -> app.tick() -> upload the DS textures -> ram_view::read -> UiFrameInput = app.snapshot() + host fields
//   -> ImGui frame: ui::draw -> Render -> [screenshot] -> present -> [v3-voice2] the voice heartbeat (the frame and
//      whether it showed the "Mikrofon açık" mark to anyone: drawn and the window seen, V5R-P1; voice/ui_heartbeat.h)
//   -> app.apply(actions) -> app.take_requests()
//   -> session.after_present() (audio / pacing) -> execute the requests in AppRequests' order:
//      stop_session, start_session, fullscreen / sound / pause / input block / window size, screenshot, clipboard, quit.
// [T2-17] With the emulation thread (BLT2_EMU_THREAD, emu_thread.h) session_ is an EmuThreadSession: the session's own
// step / after_present (emulation, audio feed, pacing) run on that thread; here step() takes its newest frame and
// after_present() waits for the next one, so a stall of this thread (the Cocoa event pump, the present) no longer
// starves the audio queue.
// Outside a session the loop is vsync-paced (and capped at 60 Hz where vsync is not real: software renderer,
// headless); inside a session vsync is off and the session paces itself.
//
// Automation (the U2 names, track C's verbs): BLT2_AUTO_CMD / BLT2_AUTO_STATUS are served by AppMachine::tick; the
// host adds its own events (session_created, session_destroyed, shot_saved, shot_failed, fullscreen, external, ...)
// to the same status file. The automation port (debug_port.h) takes these request lines:
//   ping | state | events [since] | session | shot [name] | ui_size W H | window minimize|restore | quit
//   input key <SDL key name> [down|up|tap] | input pad <button> [down|up|tap] | input click X Y (framebuffer px)
//   vpad attach [name] [physical] | vpad button|axis ... | vpad detach [n]   SDL virtual game controllers
// [v22-polish-2] F-1: with BLT2_KEY_SCRIPT set (a key-scripted test run) the host drops every keyboard and controller
// event of this machine's own devices before ImGui, the router, the app and the session see it, and ImGui's pad
// navigation reads only the `vpad` controllers. The `input` verb's events carry kSyntheticTag and pass; `input key|pad
// ... physical` and `vpad attach <name> physical` leave the tag off / count as an owner's device (the tests' stand-ins
// for a real keyboard or pad). Runs without the variable are unchanged.
//   input drop <path>                            [v3-pub] an SDL_DROPFILE (the Kurulum's drop path; host event "drop")
//   voice [ptt on|off|auto]                      [v3-voice] the voice engine's state, counters and latency marks; `ptt`
//                                                holds / releases push-to-talk for tests (auto = the real key / button)
//   action <ui action name> [value] [text]       apply one UiAction (names of blt2::to_string(UiActionKind));
//                                                a first argument that is not a number is the text
//   stub <verb> [arg]                            the stub session's control (BLT2_SESSION_STUB builds)
//   anything else                                an AppMachine verb (host, join, start, ui lan, ...), queued
// Replies are one JSON line; `shot` replies once the PNG is written.
// [v22-s1] `state` also carries "leave_guard" {screen, asking, host} and "teams" {on, team[8]}; the leave card is
// answered with `action leave_guard_answer 1|0` or the AppMachine verb `guard yes|no`; host events "leave_guard"
// ({asking, host} when the card opens/closes, {answer} when the session gets it). The real session's runner debug port
// (BLT2_RUNNER_DEBUG_PORT) answers {"cmd":"v22"}: the OK reads, the guard, the teams and the profile-name state.
#pragma once

#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "host/common/pace_meter.h"   // [3.7 X-AKIS]
#include "host/desktop/debug_port.h"
#include "host/desktop/display_clock.h"   // [3.7 X-60HZ]
#include "host/desktop/emu_thread.h"   // [T2-17]
#include "host/desktop/highlight_scan.h"   // [3.6 G-ONE-CIKAN]
#include "host/common/input_kind.h"   // [3.7 Q-KOL] PadWords
#include "host/common/p1_pad_map.h"   // [3.7 T-CILASON 1]
#include "host/desktop/input_router.h"
#include "host/desktop/platform_desktop.h"
#include "host/desktop/sdl_host.h"
#include "host/desktop/touch_pad_input.h"   // [MUI-2]
#include "host/desktop/filter_measure.h"  // [3.7 Q-IOS5]
#include "host/desktop/speedtest_job.h"   // [3.5 HIZ-KAPI]
#include "host/desktop/video_export.h"   // [h265]
#include "host/desktop/analysis_job.h"   // [3.7 P-ANALIZ]
#include "present/filter_guard.h"
#include "present/filter_offer.h"   // [AND-15]
#include "host/desktop/filter_perf.h"   // [AND-15]
#include "host/desktop/voice_host.h"
#include "session/session_api.h"
#include "sfx/menu_sfx_sdl.h"   // [B1] the menu sounds

namespace blt2::host {

struct HostOptions {
  SdlHostOptions window;
  std::string assets_dir;
  app::AppConfig app;
  int debug_port = 0;            // 0 = no automation port
  int frames = 0;                // > 0: exit after this many frames (tests)
  std::string shot_at_end;       // with frames: screenshot of the last frame
  std::string shot_dir;          // BLT2_UI_SHOT_DIR (shot verb); "" = the data folder's shots/
  bool rom_known = true;         // ram_view addresses keyed on the EU YB2P ROM hash (the stub: always)
  bool prewarm_boards = true;    // ui::prewarm(.., true) once after the window opens
  bool quiet = false;
  ExportHooks export_hooks;      // [3.7 P-VIDEO1] the same for the stretches of a replay the video of marked moments runs past
  AnalysisHooks analysis_hooks;  // [3.7 P-ANALIZ] the real build's: the job's session draws no 2D pictures (main_desktop.cpp)
  // tests only ([v3-voice2] V3R-1, host_tests voice_dialog_pause): stands in for the system "open a file" dialog of
  // Kurulum's "Dosya seç" (blocking, between two frames, as the real one; also in headless runs). Empty = the real one.
  std::function<std::optional<std::string>(const std::string& title)> pick_file_for_tests;
  // tests only ([v3-voice2] the heartbeat gate, host_tests voice_dialog_pause_heartbeat): runs inside start_session
  // right before EngineSession::create, on this loop, as a slow session construct blocks it (RV2-P7; the Switch logs
  // 5.5 s). Empty = nothing.
  std::function<void()> session_construct_for_tests;
  // tests only ([v3-voice2] the heartbeat gate): false skips VoiceHost::before_blocking_dialog (V3R-1's specific pause)
  // before the file dialog, so a test can show that the heartbeat gate alone stops the sending. Always true otherwise.
  bool voice_dialog_pause = true;
  // tests only ([v3-voice2] review V5R-P1, host_tests voice_unseen_window): asked once per frame after the platform's
  // answer (SdlHost::presence); false = the window is not seen (why "test"), as behind the lock screen or fully covered,
  // while it keeps the focus and draws. It can only hide the window, never show one the platform hides. Empty = nothing.
  std::function<bool()> window_seen_for_tests;
  // tests only ([mac-ses] AIR1-1, host_tests present_bound): the "test" reason of window_seen_for_tests skips the present too,
  // as a platform reason (display asleep, locked, covered) does; and a present that takes this long more (a CAMetalLayer that
  // waits for a drawable of a sleeping display) so the slow-present bound can be shown without one.
  bool test_unseen_skips_present = false;
  int test_present_delay_ms = 0;
  // tests only ([MUI-2], host_tests touch_*): this desktop test host behaves as a mobile one for the touch controller (the virtual
  // pad, the finger router, the haptic hook), whatever the app's platform says. Default off; nothing else reads it.
  bool touch_for_tests = false;
};

// [T217FIX-1] The display-filter guard's frame count. Without the emulation thread the host loop steps the session once per host
// frame, so SessionStats::frames is the rate this device presents. With the thread the session keeps its own pace (59.8) while a
// filter too heavy for the host loop only slows the picture, so the guard must count the frames the main thread presents
// (host_frames: one per host loop iteration; after_present waits for the next publish, so a healthy host is paced at the
// session's rate, a held pacer gives a low rate with a small cost (no fire) and a heavy filter a low rate with a big cost (fire)).
inline uint64_t guard_session_frames(bool emu_thread, uint64_t session_frames, uint64_t host_frames) {
  return emu_thread ? host_frames : session_frames;
}

class DesktopApp {
 public:
  DesktopApp();
  ~DesktopApp();
  bool init(const HostOptions& o, std::string* error);
  bool frame();          // false: quit
  void shutdown();
  int run(const HostOptions& o);

  // test access
  app::AppMachine& app() { return *app_; }
  session::EngineSession* session() { return session_.get(); }
  SdlHost& sdl() { return sdl_; }
  const UiFrameInput& last_input() const { return last_in_; }
  std::string command(const std::string& line);   // a port request answered at once ("" = deferred: shot)
  void set_voice_dialog_pause(bool on) { opt_.voice_dialog_pause = on; }   // [v3-voice2] tests only (HostOptions)
  void set_touch_for_tests(bool on) { opt_.touch_for_tests = on; }          // [MUI-2] tests only (HostOptions)
  TouchPadInput& touch_input() { return touch_; }                           // [MUI-2] tests
  SDL_JoystickID touch_pad_id() const { return touch_pad_id_; }             // [MUI-2] tests (-1 = not attached)
  uint64_t haptic_ticks_for_tests() const { return haptic_ticks_; }

 private:
  struct HostEvent {
    uint64_t seq;
    double t;
    std::string event;
    std::string detail_json;
  };
  void host_event(const std::string& name, const std::string& detail_json = "{}");
  void collect_app_events();
  void poll_input(double now);
  void handle_action(HostAction a);
  void open_pad(int device_index);
  bool synthetic_pad(SDL_JoystickID id) const;      // [v22-polish-2] a `vpad attach` controller not flagged physical
  bool from_owner_device(const SDL_Event& e) const;   // [v22-polish-2] F-1: a keyboard/controller event of a real device
  std::vector<SDL_GameController*> synthetic_pads() const;
  void close_pad(SDL_JoystickID id);
  // [MUI-2] the mobile touch controller: the router's geometry for this frame, the SDL virtual pad the buttons feed (attached while
  // the controller is wanted and a session runs), the effects of a finger event, the haptic tick
  void touch_frame();                                 // geometry -> touch_; releases what a change of layout / mode / state cancels
  void touch_pad_sync(bool session_will_run);         // attach / detach the virtual pad as the mode and the pads say
  void touch_pad_detach();
  void touch_apply(const TouchEffects& fx);
  void touch_haptic_tick();
  std::string touch_json() const;                     // the `touch` automation verb                           // one short vibration (Android; a no-op elsewhere)
  bool touch_pad_event(const SDL_Event& e) const;     // an event of the virtual pad itself (device or button)
  bool touch_wanted(bool session_will_run) const;
  bool mobile_p1_is_touch() const;                    // [PARTY-MOB] SP-6 on the mobile path: touch plays P1, so the pads are P2.. (never menus)
  bool mobile_touch() const { return opt_.touch_for_tests || last_in_.platform.mobile(); }
  app::RawInput raw_of(const SDL_Event& e) const;
  void step_session();
  UiFrameInput build_input(double now, float dt);
  void execute(app::AppRequests& r, const UiFrameInput& in);
  void start_session(const session::SessionConfig& cfg, const UiFrameInput& in);
  void stop_session(const char* why);
  void start_export(const app::VideoExportRequest& r);   // [h265] "Videoya çevir": the job's thread
  void stop_export(const char* why);
  void poll_export();                                     // every frame: the job's report -> the app
  void start_speedtest(const app::SpeedRequest& r);       // [3.5 HIZ-KAPI] the device speed test: the job's thread (it owns the emulator)
  void stop_speedtest(const char* why);
  void poll_speedtest();                                  // every frame: the job's report -> the app
  void start_analysis(const app::AnalysisRequest& r);     // [3.7 P-ANALIZ] «Analiz»: the job's thread (it owns the emulator)
  void stop_analysis(const char* why, bool wait = true);   // [3.7 P-CILA2] wait = false: asked to stop, let go by poll_analysis
  void poll_analysis();                                   // every frame: the job's report -> the app
  void serve_port();
  void push_synthetic(const std::vector<std::string>& args, std::string* reply);
  std::string vpad_command(const std::vector<std::string>& w);   // U3-3: SDL virtual game controllers for the pad gates
  std::string shot_path(const std::string& name) const;
  std::string state_json() const;
  std::string session_json() const;
  RouteMode current_route_mode() const;   // [v22-s1] the app state's mode, MatchMenu while the leave guard asks
  bool guard_asking() const;              // [v22-s1] the session's leave-guard card is up (read live, not last frame's)
  // [v3-upscale] display filter: requests, the check and the watchdog (docs/V3_UPSCALE.md)
  void filter_init();                                         // after the app exists: the saved / forced filter
  void apply_filter(DisplayFilter f, bool check, const char* why);
  void filter_after_present(const UiFrameInput& in);          // FilterGuard sample, results, the deferred mode switch
  void filter_report(app::DisplayFilterReport::Kind k, DisplayFilter f, double fps, const std::string& detail = {});
  std::string filter_json() const;                            // the `filter` port verb and state.display
  std::string filter_command(const std::vector<std::string>& w);
  // [B1] menu sounds: the own output device (outside a session) and the events ui::draw raised, played after the actions
  void sfx_init(const HostOptions& o);
  void sfx_play(const UiSfxEvent* ev, int n);
  std::string sfx_json() const;

  HostOptions opt_;
  SdlHost sdl_;
  InputRouter router_;
  P1PadMap p1_map_;   // [3.7 T-CILASON 1] the player's own buttons in a session that reads the pad with its fixed table
  void pad_to_session(const SDL_Event& e);
  std::unique_ptr<DesktopPlatform> platform_;
  std::unique_ptr<app::LobbyClient> lobby_client_;
  std::unique_ptr<app::LobbyService> lobby_;
  std::unique_ptr<app::LanDiscovery> lan_;
  std::unique_ptr<app::RelayChild> relay_;
  std::unique_ptr<app::AppMachine> app_;
  std::unique_ptr<session::EngineSession> session_;
  std::unique_ptr<HighlightScan> hl_scan_;   // [3.6 G-ONE-CIKAN] tools only: BLT2_HIGHLIGHTS_DUMP (highlight_scan.h)
  EmuThreadSession* emu_thread_ = nullptr;   // [T2-17] session_ when it runs on the emulation thread (emu_thread.h)
  std::unique_ptr<SpeedTestJob> speed_job_;       // [3.5 HIZ-KAPI] owns the emulator while it runs (no session_ then)
  std::unique_ptr<VideoExportJob> export_job_;   // [h265] owns the emulator while it runs (no session_ then)
  unsigned export_bg_seq_ = 0;    // [3.7 Q-IOS4] iOS: ui_app_background_seq() when the job started
  bool export_hidden_ = false;
  bool export_phone_ = false;   // [3.7 P-TELEFON] a whole replay on a phone: stopped in the background on Android too
  unsigned toast_bg_seq_ = 0;   // [3.7 Q-IOS4] hold_toasts    // [3.7 Q-IOS4] iOS: the job was stopped because the app went to the background
  std::unique_ptr<AnalysisJob> analysis_job_;    // [3.7 P-ANALIZ] owns the emulator while it runs (no session_ then)
  double analysis_stop_at_ = -1;                 // [3.7 P-CILA2] when a stop that was not waited for was asked (-1: none)
  VoiceHost voice_;   // [v3-voice] the voice engine, microphone, voice output and push-to-talk
  sfx::MenuSfxDevice sfx_dev_;   // [B1] the menu sounds' own device (a session's SDL callback carries them during a match)
  // [mac-ses] V35 MAC-SES: no output device at start, a device that left or came: the menu sounds try again (host thread, no
  // session running: a match's own device carries them), 2, 4 ... 30 s apart and at once on SDL_AUDIODEVICEADDED
  bool sfx_want_ = false;
  double sfx_retry_at_ = 0;
  int sfx_retry_s_ = 2;
  void sfx_retry(double now_s);
  void sfx_release_for_session();   // [AND-FIX1] Android: the menu sounds' device goes before the session's opens
  void sfx_after_session();         // [AND-FIX1] ... and comes back (the retry) once the session is gone
  // [mac-ses] AIR1-1: no present while nobody can see the window; after a slow present (the display asleep: the layer waits for
  // a drawable) one probe per second until a present is quick again
  void present_bounded(bool skip);
  // [at1-8] AT1-8: whether this frame's present is skipped (not seen, or the hold above). frame() asks it once, BEFORE it
  // draws, and draws nothing then: SDL_Renderer batches the draws until a present, so skipped presents with draws grew the
  // batch for minutes and its flush crashed in SDL's Metal path
  bool present_skip_now(double t) const;
  double present_hold_until_ = 0;
  uint64_t presents_skipped_ = 0, presents_slow_ = 0;
  uint64_t draws_skipped_ = 0;   // [at1-8] frames whose GPU work was left out (state window.draws_skipped)
  // [at1-8] automation `window unseen|shown|seen` (tests): 1 = the probe's answer becomes not seen ("forced"), 2 = seen
  // whatever the probe says (a covered test window presents), 0 = the probe again
  int test_force_seen_ = 0;
  bool sfx_muted_ = false;       // [B1] BLT2_AUDIO_MUTE=1 in the app's own environment: nothing is raised or played
  WindowPresence window_presence_;   // [v3-voice2] V5R-P1: this frame's answer (SdlHost::presence + the test hook)
  DebugPort port_;
  std::optional<std::string> status_path_;

  bool ui_ready_ = false, running_ = false;
  uint64_t frame_ = 0;
  double last_t_ = 0, last_present_ = 0;
  UiFrameInput last_in_;
  InputDevice last_device_ = InputDevice::Mouse;
  PadWords last_pad_;           // [3.7 Y-MOBIL, Q-KOL] UiInputInfo::pad_ps / pad_family of the pad pressed last (or the only one connected)
#if defined(__ANDROID__)
  bool hw_keyboard_ = false;    // [3.7 Y-MOBIL] Android: a hardware keyboard's key was seen this run
#endif
  float chord_progress_ = 0;
  bool sonan_hide_pulse_ = false;   // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's key / R3 seen this poll; build_input hands it to the UI for one frame
  bool matris_pulse_ = false;   // [3.5 KUCUK-2] L3 / the key of "Patlatma skorları" seen this poll; build_input hands it to the UI for one frame
  std::map<SDL_JoystickID, SDL_GameController*> pads_;
  TouchPadInput touch_;                   // [MUI-2] fingers -> controller / DS touch / UI
  SDL_JoystickID touch_pad_id_ = -1;      // [MUI-2] the virtual pad of the touch controller (instance id), -1 = not attached
  SDL_GameController* touch_gc_ = nullptr;  // [MUI-2] its handle (the host drives it and keeps its controller events coming; the session opens its own)
  SDL_Joystick* touch_joy_ = nullptr;     // [MUI-2] ... and the joystick behind it
  uint64_t touch_events_ = 0;             // [MUI-2] finger events consumed (the `state` verb)
  SDL_Haptic* haptic_ = nullptr;          // [MUI-2] the device's vibrator (Android, opened on the first tick)
  bool haptic_tried_ = false;
  uint64_t haptic_ticks_ = 0;
  std::vector<SDL_JoystickID> vpads_;   // instance ids of the `vpad attach` controllers
  std::vector<SDL_JoystickID> vpads_physical_;          // [v22-polish-2] the ones attached with `physical`
  std::map<SDL_JoystickID, SDL_Joystick*> vpad_joy_;    // [v22-polish-2] their own handles (the host may not open them)
  bool test_input_only_ = false;   // [v22-polish-2] F-1: BLT2_KEY_SCRIPT set: no input from this machine's devices
  uint64_t owner_input_dropped_ = 0;
  std::vector<UiAction> actions_;

  // automation
  uint64_t event_seq_ = 0;
  std::deque<HostEvent> events_;
  std::string pending_shot_;
  std::vector<std::shared_ptr<DebugPort::Request>> shot_waiters_;
  struct Delayed {
    uint64_t at_frame;
    SDL_Event e;
  };
  std::vector<Delayed> delayed_;
  uint64_t synthetic_mouse_until_ = 0;

  // [v3-upscale] display filter
  present::FilterGuard filter_guard_;
  std::filesystem::path filter_prepare_mark() const;   // [Y-OYUNFILTRE]
  void filter_prepare_session(const session::SessionConfig& cfg, bool emu_thread);   // [3.7 Y-OYUNFILTRE]
  // [Y-OYUNFILTRE] the first frame after a window change in a session, timed in parts (the game of this thread waits for all of it)
  struct FirstFrame { bool armed = false; double change0 = 0, change1 = 0, start = 0, polled = 0, stepped = 0, drawn = 0, ui = 0; } first_frame_;
  bool filter_no_rebuild_ = false;   // [Y-OYUNFILTRE] a room plays and its emulation runs on this thread: never a window rebuild now
  double display_lock_frame(bool shown);   // [3.7 X-60HZ]
  DisplayClock display_clock_;            // runs only while a session follows the display (session/xd_lock.h)
  common::PaceMeter pace_;                // [3.7 X-AKIS] how even the pictures are, one log line a minute
  FilterPerf filter_perf_;                // [AND-15] the filter's cost in the log (+ BLT2_FILTER_PERF CSV)
  std::string filter_unfit_env_;          // [AND-15] BLT2_FILTER_UNFIT (TEST knob)
  present::FilterOffer filter_offer_now() const;   // [AND-15] what Ayarlar offers / greys on this device
  DisplayFilter filter_checking_ = DisplayFilter::Standard;   // the filter under check (drawn meanwhile)
  bool filter_forced_ = false;            // BLT2_DISPLAY_FILTER (tests): no check; no watchdog unless BLT2_FILTER_WATCHDOG=1
  int filter_scale_ = 0;                  // BLT2_FILTER_SCALE / `filter set ... SCALE`: the xBRZ factor, 0 = auto
  double filter_load_ms_ = 0;             // BLT2_FILTER_TEST_LOAD_MS / `filter load MS`: busy time per frame while a filter is drawn (tests)
  int filter_gpu_load_ = 0;               // [V3U-2] BLT2_FILTER_TEST_GPU_LOAD / `filter gpuload N`: the passes N more times (tests)
  double filter_wait_ms_ = 0;             // [V3U-2] `filter wait MS`: a wait per session frame outside its own cost (tests)
  double frame_local_ms_ = -1;            // [V3U-2] this frame's own cost: its start to the end of the present (the watchdog)
  uint64_t guard_frames_ = 0;             // [T217FIX-1] the last count handed to the guard (the `filter` verb's guard_frames)
  bool filter_rate_only_ = false;         // [V3U-2] BLT2_FILTER_WATCHDOG_RATE_ONLY (tests): the first version's rate-only rule
  struct FilterLater {
    DisplayFilter filter;
    bool check;
    std::string why;
  };
  std::optional<FilterLater> filter_later_;   // [Q-IOS5] a filter change while iOS had the app hidden: done after the return
  FilterMeasure measure_;                 // [Q-IOS5] BLT2_FILTER_MEASURE
  bool measure_session(session::SessionConfig* cfg);
  void measure_frame(const UiFrameInput& in);
  bool renderer_back_pending_ = false;    // Standard again while a session ran: back to the SDL_Renderer when it ends
  std::string filter_unavailable_;        // why Gl mode could not be opened ("" = it can)
  struct FilterFrame {
    double loop_ms, draw_ms, gpu_ms, present_ms, local_ms;
  };
  std::deque<FilterFrame> filter_frames_;  // the last 600 presented frames (the `filter` verb's statistics)
  double frame_t0_ = 0, present_t0_ = 0;
  std::vector<uint64_t> shot_frames_;     // BLT2_SHOT_AT_FRAMES (test knob)
};

}  // namespace blt2::host
