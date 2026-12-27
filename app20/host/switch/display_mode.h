// app20/host/switch/display_mode.h -- the Switch host's two display modes and the display-filter state around them
// ([v3-upscale] on the Switch; docs/V3_UPSCALE.md, docs/V3_SWFILTER.md).
//
// The soft Switch build draws in one of two modes:
//   Renderer  the SDL_Renderer window (SDL's opengles2 driver on Horizon): "Standart", as every 2.x build;
//   Gl        the GL present mode: the window rebuilt with an OpenGL context (switch_gl.*), the DS screens through the
//             shared presenter (host/desktop/gl_present.*) and present/filter_chain.* (xBRZ, CRT, HQx).
// Horizon has one window, so a mode switch closes the old window before the new one opens.
//
// [V3-SWFILTER] (console session 4 Nov 2026, TEST NRO 22a6207e...): every switch from the GL mode back to the SDL_Renderer
// window aborted (crash.log "abort ... caller=elf+0xcba4", main_switch.cpp set_display_mode's "the window could not be
// rebuilt"). SDL keeps the GL attributes process-wide; switch_gl.cpp's desktop 3.3 core context (the one the console's
// Mesa 20.1 gives) sets SDL_GL_CONTEXT_FLAGS = FORWARD_COMPATIBLE, nothing cleared it, SDL's opengles2 renderer then asked
// EGL for an OpenGL ES 2.0 context with that flag (EGL_CONTEXT_FLAGS_KHR) and Mesa refuses it for ES (EGL_BAD_ATTRIBUTE):
// all three SDL_CreateRenderer tries failed. So: every SDL_Renderer window here starts from SDL_GL_ResetAttributes (the
// state SDL_VideoInit leaves, the one the boot window was made with); a renderer that still does not open falls back to
// the GL mode drawing Standart through the presenter's nearest (no abort); quitting with a filter on closes the GL mode
// without rebuilding anything (main() tears down what is left).
//
// [v3.1 PRES34] (docs/v31/w1_PRES34.md): with "Standart in the GL present mode" on (NRO token "glstd",
// use_gl_for_standard) Standart is drawn through the GL present mode too (SDL_RenderCopy's geometry and sampling,
// "Doku yumuşatma" as linear: host/switch/gl_standard.*): start() opens the GL mode once, Standart never goes back to
// the SDL_Renderer window (no rebuild at a filter change, no deferred switch after a session), and the filter state is
// otherwise the same (Standart: no check, no watchdog, active() == Standard, so the clock policy holds 1224 + ladder in
// the hand). Off (the default): every rule above is unchanged.
//
// No SDL, no GL, no libnx in here: the window work goes through WindowOps (main_switch.cpp does it with SDL, ImGui and GL;
// host/switch/tests/test_display_mode.cpp with a model of the console's SDL 2.28 + Mesa 20.1), the app's side through
// AppPort (AppMachine on the console). The 59.5 FPS check and the watchdog are present/filter_guard.* (as the desktop).
#pragma once

#include <cstdint>
#include <string>

#include "app/app_api.h"            // DisplayFilterReport
#include "filter_check.h"           // [v3.1 FILTCHK] the check's frame source, load and numbers
#include "present/filter_guard.h"
#include "ui/ui_input.h"            // DisplayFilter

namespace blt2::switch_host::display {

enum class Mode : uint8_t { None, Renderer, Gl };
const char* to_string(Mode m);

// The window work of a mode switch. Each open either leaves its mode fully open (window, objects, ImGui backends) or
// nothing of it; each close is called only for the mode that is open and leaves no window.
class WindowOps {
 public:
  virtual ~WindowOps() = default;
  virtual void close_renderer() = 0;   // ImGui SDLRenderer2 + SDL2 backends, DS textures, renderer, window
  virtual void close_gl() = 0;         // filter chain, presenter, ImGui OpenGL3 + SDL2 backends, context, window
  // SDL_GL_ResetAttributes(): the GL attributes as SDL_VideoInit leaves them. Called before every open_renderer.
  virtual void reset_gl_attributes() = 0;
  virtual bool open_renderer(std::string* error) = 0;
  virtual bool open_gl(std::string* error) = 0;
};

struct Switched {
  Mode mode = Mode::None;   // what is open now; None = nothing could open (no window)
  bool as_asked = false;    // mode is the one asked for
  std::string error;        // why the asked mode did not open ("" when it did)
};

// Closes `from` (None: nothing open) and opens `to` (Renderer or Gl). When `to` does not open, the other mode opens
// instead: the SDL_Renderer window after a GL failure, the GL mode after an SDL_Renderer failure. Every open_renderer
// is preceded by reset_gl_attributes. from == to: nothing happens.
Switched switch_mode(WindowOps& ops, Mode from, Mode to);

// What the display-filter state needs from the app and the platform.
class AppPort {
 public:
  virtual ~AppPort() = default;
  virtual DisplayFilter saved_filter() const = 0;   // AppMachine::display_filter(): the current operation mode's
  virtual void set_docked(bool docked) = 0;         // AppMachine::set_display_docked
  virtual void report(app::DisplayFilterReport::Kind kind, DisplayFilter f, double fps, const std::string& detail) = 0;
  virtual bool session_running() const = 0;         // an EngineSession exists (no window rebuild into Renderer then)
  // [3.7 Y-OYUNFILTRE] ... and its picture is on screen (the match or its menu): a check is then measured on its frames, never with a load
  virtual bool session_shown() const { return false; }
  virtual double now_s() const = 0;                 // the host's monotonic clock
  // [v3.1 FILTCHK] what the 3 s check of `f` presents and adds before every present (filter_check.h plan_check); the
  // default is the 3.0 check (nothing added)
  virtual fcheck::CheckPlan plan_check(DisplayFilter f) {
    (void)f;
    fcheck::CheckPlan p;
    p.load_why = "default";
    return p;
  }
  virtual void log(const std::string& line) = 0;    // one "[blt2][switch][filter] ..." line (the host flushes it)
  // [v3.1 GPU] the clocks now (CPU, GPU read back, the GPU boost knob), appended to the check's verdict line and the
  // watchdog line, e.g. "; clocks now: cpu 1428 MHz held, gpu 768 MHz (boost 768, gpu768)"; "" = nothing appended
  virtual std::string clock_note() const { return std::string(); }
  // [3.5 CILA-SWPERF FILT-WD-GL] how Standart is drawn right now, e.g. "GL present mode, path gl-standard-nearest-sync"
  // (the host's present path); "" = nothing to say. Logged when the watchdog or a failed check puts Standart back.
  virtual std::string standard_path_note() const { return std::string(); }
  // Neither mode could open: no window is left. The host logs `why` and ends the process (std::abort -> crash.log).
  virtual void fatal(const std::string& why) = 0;
};

// One presented frame, as filter_after_present saw it.
struct Frame {
  double now_s = 0;            // the present's time
  bool docked = false;         // appletGetOperationMode() == Console
  bool visible = true;         // appletGetFocusState() == InFocus
  bool session = false;        // [3.7 Y-OYUNFILTRE] FrameSample::session: a session is on screen, live or not
  bool session_live = false;   // FrameSample::session_live (in game, not paused, relay not stalled)
  uint64_t session_frames = 0;
  double local_ms = -1;        // [V3U-2] this frame's own cost
  double own_ms = -1;          // [v3.1 FILTCHK] the same without the swap's wait for the display (GOV-2 cap); the check's log
                               // [v3.1 FILTCHK2] exactly sw1200::own_cost_ms() of the frame, the fallback ladder's own cost
  // [v3.1 FILTCHK2] a replay plays but not at 1x (2x / 4x, seeking, paused, ended): its presents do not step one DS frame
  // each (session_frames counts presents), so the watchdog does not judge it, nor the guard's grace_s after it
  bool replay_not_1x = false;
  // [3.5 KUCUK-4, ruling 261] present::NotPlay mask of a live frame that is not normal play (the round's end sequence, the
  // round-end screen with the Son An clips, a spectator's catch-up, out of focus): the watchdog does not judge it
  uint8_t not_play = 0;
};

// The display-filter state of the soft Switch host (main_switch.cpp's apply_filter / filter_after_present until 4 Nov).
class FilterState {
 public:
  FilterState(WindowOps& ops, AppPort& app, uint8_t offered, present::GuardConfig guard = present::GuardConfig())
      : ops_(ops), app_(app), offered_(offered), guard_(guard) {}

  // [v3.1 PRES34] before start(): Standart is drawn through the GL present mode ("glstd"). Off unless called: the host
  // calls it with the build default (ON since ruling 147) and the NRO tokens.
  void use_gl_for_standard(bool on) { std_gl_ = on; }
  bool standard_in_gl() const { return std_gl_; }
  // Once, after the SDL_Renderer window of main() is up and the app exists: the operation mode, then the mode's saved
  // filter (no check: it passed when it was turned on). [v3.1 PRES34] With use_gl_for_standard a saved Standart opens
  // the GL mode here (a GL mode that does not open leaves the SDL_Renderer window, logged).
  void start(bool docked);
  // The player's choice (AppRequests::display_filter), a saved filter, a revert. `check` = run the 3 s check.
  void apply(DisplayFilter f, bool check, const char* why);
  // Once per presented frame, after the swap: the operation mode, the check / watchdog, the deferred switch back.
  void after_present(const Frame& fr);
  // The app quits: the GL mode is closed without opening anything (main() tears down an SDL_Renderer window itself).
  void quit();

  Mode mode() const { return mode_; }
  bool gl() const { return mode_ == Mode::Gl; }
  DisplayFilter current() const { return cur_; }   // the filter the GL mode draws (Standard: the presenter's nearest)
  DisplayFilter active() const { return gl() ? cur_ : DisplayFilter::Standard; }
  DisplayFilter checking_filter() const { return check_; }
  bool checking() const { return guard_.checking(); }
  double check_left_s(double now_s) const { return guard_.check_left_s(now_s); }
  const present::FilterGuard& guard() const { return guard_; }
  bool docked() const { return docked_; }
  const std::string& unavailable() const { return unavail_; }   // "" = the filters can run
  bool renderer_failed() const { return renderer_failed_; }     // Standart stays in the GL mode from now on
  bool pending_renderer() const { return pending_renderer_; }
  const fcheck::CheckPlan& plan() const { return plan_; }   // [v3.1 FILTCHK] the running check's frame source and load
  const fcheck::CostStats& check_cost() const { return cost_; }
  static constexpr double kPostOffSkipS = 0.5;   // the window rebuild-free switch settles
  static constexpr double kPostOffS = 2.0;

 private:
  Switched to_mode(Mode m);   // switch_mode + the bookkeeping of a fallback / no window

  WindowOps& ops_;
  AppPort& app_;
  uint8_t offered_;
  present::FilterGuard guard_;
  Mode mode_ = Mode::Renderer;   // main() opens the SDL_Renderer window
  DisplayFilter cur_ = DisplayFilter::Standard;
  DisplayFilter check_ = DisplayFilter::Standard;
  bool pending_renderer_ = false;     // Standard came during a session: back to Renderer when it ends
  bool mode_apply_pending_ = false;   // the operation mode changed: its filter once the session allows
  bool docked_ = false;
  bool renderer_failed_ = false;
  bool std_gl_ = false;               // [v3.1 PRES34] Standart in the GL present mode ("glstd")
  bool std_gl_failed_ = false;        // [v3.1 PRES34] ... and the GL mode did not open for it: Standart stays on SDL_Renderer
  bool quit_ = false;
  std::string unavail_;
  fcheck::CheckPlan plan_;      // [v3.1 FILTCHK] of the running (or last) check
  fcheck::CostStats cost_;      // the running check's own frame cost in the guard's measured window
  double check_t0_ = 0;
  bool chk_session_ = false;    // [Y-OYUNFILTRE] Frame::session as the running check last saw it (at its start: AppPort::session_shown)
  double not_1x_until_ = -1e9;  // [v3.1 FILTCHK2] the watchdog does not judge before this (a replay not at 1x + grace_s)
  bool not_1x_logged_ = false;  // ... and said so once per such stretch
  // [3.5 CILA-SWPERF FILT-WD-GL] after the watchdog turned a filter off: the own frame cost of the next kPostOffS seconds
  // (after kPostOffSkipS), logged once, so the console log shows whether Standart (the cheap path) is within the budget
  double post_off_t0_ = -1;
  double post_off_sum_ = 0;
  int post_off_n_ = 0;
  DisplayFilter post_off_filter_ = DisplayFilter::Standard;
};

}  // namespace blt2::switch_host::display
