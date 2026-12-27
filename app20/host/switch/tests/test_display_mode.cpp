// app20/host/switch/tests/test_display_mode.cpp -- [V3-SWFILTER] the Switch host's display modes and filter state
// (display_mode.*) against a model of the console (docs/V3_SWFILTER.md).
//
// ConsoleModel stands for what main_switch.cpp's WindowOps calls reach on the console: SDL 2.28.5 for Horizon (one
// window; the GL attributes are process-wide; switch_gl.cpp's try_profile; SDL's opengles2 renderer, the only render
// driver, which sets the ES profile and version 2.0 but not the context flags, and whose EGL context passes non-zero
// flags as EGL_CONTEXT_FLAGS_KHR) and Mesa 20.1 (EGL_BAD_ATTRIBUTE for the forward-compatible flag on an OpenGL ES
// context). Each rule is what the crashed TEST NRO's ELF does (docs/V3_SWFILTER.md section 2). On top of that the model
// checks the host's own rules: never two windows, ImGui backends paired, GL objects deleted with their context current.
//
// The first test shows the model fails the way the console did when an SDL_Renderer window is opened after the GL mode
// without resetting the attributes (the code of 4 Nov); the others run the owner's sequences and the rest of the matrix
// through display::FilterState: all four filters, repeated switching, switching during the 3 s check and right after a
// guard revert, docked <-> handheld with a filter saved, sessions, the watchdog, quitting, and the fallbacks.
#include "display_mode.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace {

using blt2::DisplayFilter;
using blt2::app::DisplayFilterReport;
namespace display = blt2::switch_host::display;
using display::Mode;

// SDL 2.28 values (SDL_video.h)
constexpr int kProfileCore = 0x1, kProfileEs = 0x4;
constexpr int kFlagForwardCompatible = 0x2;

struct GlAttrs {
  int profile = 0, major = 2, minor = 1, flags = 0;   // what SDL_GL_ResetAttributes leaves (flags: always 0)
};

class ConsoleModel final : public display::WindowOps {
 public:
  // knobs
  bool core_ok = true;          // the console's Mesa offers desktop 3.3 core (22 Oct log: 4.3 Core Profile, NV120)
  bool es_ok = true;
  bool gl_objects_ok = true;    // ImGui's GL backend, the presenter and the filter chain initialise
  bool renderer_ok = true;      // anything else that could stop SDL_CreateRenderer (not seen on the console)
  bool mesa_rejects_fc_es = true;

  // state
  GlAttrs attrs;
  int windows = 0;
  bool renderer_open = false, gl_open = false;
  bool imgui_renderer = false, imgui_gl = false;
  int opens_renderer = 0, opens_gl = 0, closes_renderer = 0, closes_gl = 0, resets = 0;
  int failed_renderer = 0, failed_gl = 0;
  std::string last_error;
  std::vector<std::string> violations;

  // main()'s boot window: SDL_VideoInit's attributes, then SDL_CreateWindow + SDL_CreateRenderer
  void boot() {
    attrs = GlAttrs();
    std::string e;
    CHECK(open_renderer_raw(&e), "the boot window opens");
  }

  void close_renderer() override {
    if (!renderer_open || !imgui_renderer) violations.push_back("close_renderer without an open SDL_Renderer window");
    imgui_renderer = false;
    renderer_open = false;
    --windows;
    ++closes_renderer;
  }
  void close_gl() override {
    if (!gl_open || !imgui_gl) violations.push_back("close_gl without an open GL mode");
    imgui_gl = false;   // GL objects + ImGui's OpenGL3 backend go while the context is current, then the context
    gl_open = false;
    --windows;
    ++closes_gl;
  }
  void reset_gl_attributes() override {
    attrs = GlAttrs();
    ++resets;
  }
  bool open_renderer(std::string* error) override { return open_renderer_raw(error); }
  bool open_gl(std::string* error) override {
    if (windows != 0) violations.push_back("open_gl while a window exists (Horizon has one)");
    ++windows;   // try_profile's SDL_CreateWindow(OPENGL)
    bool ctx = false;
    if (core_ok) {   // try_profile(core): SDL_GL_ResetAttributes, core 3.3, FORWARD_COMPATIBLE
      attrs = GlAttrs();
      attrs.profile = kProfileCore;
      attrs.major = 3;
      attrs.minor = 3;
      attrs.flags = kFlagForwardCompatible;
      ctx = true;   // desktop GL API: Mesa accepts the flag
    }
    if (!ctx && es_ok) {   // try_profile(es): reset, ES 3.2, no flags
      attrs = GlAttrs();
      attrs.profile = kProfileEs;
      attrs.major = 3;
      attrs.minor = 2;
      ctx = true;
    }
    if (!ctx || !gl_objects_ok) {
      // open_window / init_imgui / the presenter failed: everything of it goes, the attributes stay as try_profile set
      --windows;
      ++failed_gl;
      *error = ctx ? "presenter: program link failed" : "no OpenGL context for the GL renderer";
      last_error = *error;
      return false;
    }
    gl_open = true;
    imgui_gl = true;
    ++opens_gl;
    return true;
  }

  bool any_window() const { return windows > 0; }

 private:
  // SDL_CreateWindow (no OPENGL flag) + SDL_CreateRenderer x3 as main() / open_renderer do it
  bool open_renderer_raw(std::string* error) {
    if (windows != 0) violations.push_back("open_renderer while a window exists (Horizon has one)");
    ++windows;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {   // ACCELERATED|TARGET|VSYNC, ACCELERATED, SOFTWARE
      // SOFTWARE: SDL_GetWindowSurface -> SDL_CreateWindowTexture -> another opengles2 renderer: the same path
      const GlAttrs saved = attrs;
      // GLES2_CreateRenderer: the window is not OPENGL yet -> ES profile 2.0 (flags untouched), SDL_RecreateWindow
      attrs.profile = kProfileEs;
      attrs.major = 2;
      attrs.minor = 0;
      // SDL_EGL_CreateContext: flags != 0 -> EGL_KHR_create_context with EGL_CONTEXT_FLAGS_KHR = flags;
      // Mesa _eglInitContext: the forward-compatible bit on an OpenGL ES context -> EGL_BAD_ATTRIBUTE
      const bool egl_ok = !(mesa_rejects_fc_es && (attrs.flags & kFlagForwardCompatible) != 0);
      ok = egl_ok && renderer_ok;
      if (!ok) attrs = saved;   // GLES2_CreateRenderer's error path puts the attributes back
    }
    if (!ok) {
      --windows;   // open_renderer destroys the window it made
      ++failed_renderer;
      *error = renderer_ok ? "SDL_CreateRenderer: Could not create EGL context (call to eglCreateContext failed, "
                             "reporting an error of EGL_BAD_ATTRIBUTE)"
                           : "SDL_CreateRenderer: no render driver";
      last_error = *error;
      return false;
    }
    renderer_open = true;
    imgui_renderer = true;
    ++opens_renderer;
    return true;
  }
};

// AppMachine's side as app/app_state.cpp does it: Standard is saved when the player picks it, a filter only when its
// check passes; a failed check keeps the old setting; the watchdog saves Standard. One setting per operation mode.
class FakeApp final : public display::AppPort {
 public:
  DisplayFilter saved[2] = {DisplayFilter::Standard, DisplayFilter::Standard};   // [0] handheld, [1] docked
  bool docked = false;
  bool session = false;
  double now = 100.0;
  int fatals = 0;
  struct Rep {
    DisplayFilterReport::Kind kind;
    DisplayFilter filter;
    double fps;
    std::string detail;
  };
  std::vector<Rep> reports;
  std::vector<std::string> lines;
  bool verbose = false;
  std::string path_note;   // [3.5 CILA-SWPERF FILT-WD-GL] what the host says Standart draws on ("" = nothing)

  std::string standard_path_note() const override { return path_note; }
  DisplayFilter saved_filter() const override { return saved[docked ? 1 : 0]; }
  void set_docked(bool d) override { docked = d; }
  void report(DisplayFilterReport::Kind kind, DisplayFilter f, double fps, const std::string& detail) override {
    reports.push_back({kind, f, fps, detail});
    if (kind == DisplayFilterReport::Kind::CheckPassed) saved[docked ? 1 : 0] = f;
    if (kind == DisplayFilterReport::Kind::WatchdogOff) saved[docked ? 1 : 0] = DisplayFilter::Standard;
  }
  bool session_running() const override { return session; }
  bool shown = false;   // [3.7 Y-OYUNFILTRE] the session's picture is on screen
  bool session_shown() const override { return shown; }
  int plans = 0;
  blt2::switch_host::fcheck::CheckPlan plan_check(DisplayFilter f) override {
    ++plans;
    return display::AppPort::plan_check(f);
  }
  double now_s() const override { return now; }
  void log(const std::string& line) override {
    lines.push_back(line);
    if (verbose) std::printf("    [filter] %s\n", line.c_str());
  }
  void fatal(const std::string& why) override {
    ++fatals;
    lines.push_back("FATAL " + why);
  }
  int count(DisplayFilterReport::Kind k) const {
    int n = 0;
    for (const Rep& r : reports) n += r.kind == k ? 1 : 0;
    return n;
  }
};

struct Rig {
  ConsoleModel con;
  FakeApp app;
  display::FilterState st{con, app, uint8_t(0xF)};   // Standard, xBRZ, CRT and HQx (present::offered_filters)
  uint64_t ds_frames = 0;

  explicit Rig(bool docked = false, DisplayFilter saved_handheld = DisplayFilter::Standard,
               DisplayFilter saved_docked = DisplayFilter::Standard, bool glstd = false) {
    app.saved[0] = saved_handheld;
    app.saved[1] = saved_docked;
    con.boot();
    st.use_gl_for_standard(glstd);   // [v3.1 PRES34]
    st.start(docked);
    invariants("start");
  }

  // The player picks a filter in Ayarlar > Ekran (AppMachine: Standard saved at once, the rest after the check)
  void pick(DisplayFilter f) {
    if (f == DisplayFilter::Standard) app.saved[app.docked ? 1 : 0] = f;
    st.apply(f, f != DisplayFilter::Standard, "player");
    invariants("pick");
  }

  // `secs` of presented frames at `fps`; in a session the DS frames advance with them (`live`), `local_ms` = the frame's
  // own cost
  void frames(double secs, double fps, bool docked, bool live = false, double local_ms = -1, bool visible = true) {
    const int n = int(std::lround(secs * fps));
    for (int i = 0; i < n; ++i) {
      app.now += 1.0 / fps;
      display::Frame fr;
      fr.now_s = app.now;
      fr.docked = docked;
      fr.visible = visible;
      fr.session_live = live;
      if (live) ++ds_frames;
      fr.session_frames = ds_frames;
      fr.local_ms = local_ms;
      st.after_present(fr);
      invariants("frame");
    }
  }

  void invariants(const char* where) {
    for (const std::string& v : con.violations) std::fprintf(stderr, "  model violation (%s): %s\n", where, v.c_str());
    CHECK(con.violations.empty(), "the console model's rules hold (one window, paired ImGui backends)");
    CHECK(con.windows >= 0 && con.windows <= 1, "never two windows");
    if (st.mode() == Mode::Renderer) CHECK(con.renderer_open && !con.gl_open, "Renderer mode = the SDL_Renderer window");
    if (st.mode() == Mode::Gl) CHECK(con.gl_open && !con.renderer_open, "Gl mode = the GL window");
    if (st.mode() != Mode::None) CHECK(con.windows == 1, "an open mode has its window");
  }
};

const double k30 = 30.0, k60 = 60.0;

// ── 1. the model reproduces 4 Nov ────────────────────────────────────────────────────────────────────────────────────

void model_fails_like_the_console_without_the_reset() {
  ConsoleModel con;
  con.boot();
  std::string e;
  con.close_renderer();
  CHECK(con.open_gl(&e), "boot -> GL works (CRT and HQx opened on the console)");
  CHECK(con.attrs.flags == kFlagForwardCompatible, "the core context leaves FORWARD_COMPATIBLE behind");
  con.close_gl();
  CHECK(!con.open_renderer(&e), "the 4 Nov order (no reset) cannot open the SDL_Renderer window");
  CHECK(e.find("EGL_BAD_ATTRIBUTE") != std::string::npos, "for the console's reason");
  CHECK(!con.any_window(), "and leaves no window (main_switch.cpp then aborted)");
  con.reset_gl_attributes();
  CHECK(con.open_renderer(&e), "after SDL_GL_ResetAttributes it opens");
  CHECK(con.attrs.flags == 0 && con.attrs.profile == kProfileEs && con.attrs.major == 2, "ES 2.0 without flags");
  // and switch_mode itself never takes the old order
  con.close_renderer();
  CHECK(con.open_gl(&e), "GL again");
  const display::Switched s = display::switch_mode(con, Mode::Gl, Mode::Renderer);
  CHECK(s.mode == Mode::Renderer && s.as_asked && s.error.empty(), "switch_mode gl -> renderer opens the renderer");
  std::printf("PASS model_fails_like_the_console_without_the_reset\n");
}

// ── 2. the owner's two crashes ───────────────────────────────────────────────────────────────────────────────────────

void owner_crash1_first_xbrz_check_fails_back_to_standard() {
  Rig r;
  r.pick(DisplayFilter::Xbrz);
  CHECK(r.st.gl() && r.st.checking() && r.st.checking_filter() == DisplayFilter::Xbrz, "xBRZ is checked in the GL mode");
  r.frames(4.0, k30, false);   // the console's ~30 FPS
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 1, "check failed once (the red note)");
  CHECK(r.app.reports.back().filter == DisplayFilter::Xbrz && r.app.reports.back().fps < 31, "for xBRZ at ~30 FPS");
  CHECK(r.app.fatals == 0, "no abort");
  CHECK(r.st.mode() == Mode::Renderer && r.st.active() == DisplayFilter::Standard, "back to Standart");
  CHECK(r.app.saved[0] == DisplayFilter::Standard, "the saved setting stays Standart");
  CHECK(r.con.opens_renderer == 2 && r.con.resets >= 1, "the SDL_Renderer window was rebuilt from reset attributes");
  std::printf("PASS owner_crash1_first_xbrz_check_fails_back_to_standard\n");
}

void owner_crash2_standard_after_crt_and_hqx() {
  Rig r;
  r.pick(DisplayFilter::Crt);
  r.frames(4.0, k60, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckPassed) == 1 && r.app.saved[0] == DisplayFilter::Crt, "CRT passed");
  r.pick(DisplayFilter::Hqx);
  const int opens_gl = r.con.opens_gl;
  r.frames(4.0, k60, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckPassed) == 2 && r.app.saved[0] == DisplayFilter::Hqx, "HQx passed");
  CHECK(r.con.opens_gl == opens_gl && r.st.gl(), "CRT -> HQx kept the GL window");
  r.pick(DisplayFilter::Standard);
  CHECK(r.app.fatals == 0 && r.st.mode() == Mode::Renderer, "Standart opens the SDL_Renderer window, no abort");
  r.frames(1.0, k60, false);
  CHECK(r.st.mode() == Mode::Renderer && r.app.reports.size() == 2, "and stays there");
  std::printf("PASS owner_crash2_standard_after_crt_and_hqx\n");
}

void xbrz_fails_over_hqx_keeps_hqx() {
  Rig r(false, DisplayFilter::Hqx);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Hqx && !r.st.checking(), "boot: the saved HQx, no check");
  const int opens_gl = r.con.opens_gl, opens_r = r.con.opens_renderer;
  r.pick(DisplayFilter::Xbrz);
  r.frames(4.0, k30, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 1, "xBRZ failed");
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Hqx && r.st.guard().watching(), "back to the saved HQx (watched)");
  CHECK(r.con.opens_gl == opens_gl && r.con.opens_renderer == opens_r, "no window rebuilt");
  std::printf("PASS xbrz_fails_over_hqx_keeps_hqx\n");
}

// ── 3. the matrix ────────────────────────────────────────────────────────────────────────────────────────────────────

void repeated_switching_all_four_filters() {
  Rig r;
  const DisplayFilter seq[] = {DisplayFilter::Crt,  DisplayFilter::Xbrz,     DisplayFilter::Hqx, DisplayFilter::Standard,
                               DisplayFilter::Xbrz, DisplayFilter::Standard, DisplayFilter::Hqx, DisplayFilter::Crt,
                               DisplayFilter::Standard};
  int rounds = 0;
  for (int round = 0; round < 20; ++round) {
    for (DisplayFilter f : seq) {
      r.pick(f);
      // xBRZ runs ~30 FPS on the console, CRT and HQx 60
      r.frames(f == DisplayFilter::Standard ? 0.2 : 4.0, f == DisplayFilter::Xbrz ? k30 : k60, false);
      const DisplayFilter want = f == DisplayFilter::Xbrz ? r.app.saved[0] : f;
      CHECK(r.st.active() == want, "the screen shows the chosen filter, or the saved one after a failed xBRZ");
      CHECK(r.app.fatals == 0, "never an abort");
    }
    ++rounds;
  }
  CHECK(r.con.opens_renderer > 20 && r.con.opens_gl > 20, "many rebuilds both ways");
  CHECK(r.con.failed_renderer == 0 && r.con.failed_gl == 0, "every rebuild opened");
  std::printf("PASS repeated_switching_all_four_filters (%d rounds, %d renderer + %d GL windows)\n", rounds,
              r.con.opens_renderer, r.con.opens_gl);
}

void switching_during_the_check() {
  Rig r;
  r.pick(DisplayFilter::Xbrz);
  r.frames(1.0, k30, false);
  CHECK(r.st.checking(), "xBRZ check running");
  r.pick(DisplayFilter::Standard);   // mid-check
  CHECK(r.st.mode() == Mode::Renderer && !r.st.checking(), "Standart mid-check: SDL_Renderer window, check gone");
  r.frames(4.0, k60, false);
  CHECK(r.app.reports.empty(), "no late report for the cancelled check");

  r.pick(DisplayFilter::Crt);
  r.frames(1.5, k60, false);
  r.pick(DisplayFilter::Hqx);   // another filter mid-check: the check starts again for HQx
  CHECK(r.st.checking() && r.st.checking_filter() == DisplayFilter::Hqx && r.st.gl(), "HQx checked now");
  r.frames(4.0, k60, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckPassed) == 1 && r.app.reports.back().filter == DisplayFilter::Hqx,
        "one result, for HQx");

  r.pick(DisplayFilter::Xbrz);
  r.frames(1.0, k30, false);
  r.pick(DisplayFilter::Crt);   // xBRZ -> CRT mid-check, GL to GL
  r.frames(4.0, k60, false);
  CHECK(r.app.saved[0] == DisplayFilter::Crt && r.st.current() == DisplayFilter::Crt, "CRT passed");

  r.pick(DisplayFilter::Hqx);
  r.frames(1.0, k60, false, false, -1, false);   // HOME during the check: the window hidden
  r.frames(3.0, k60, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::NotMeasured) == 1, "a hidden check is not measured");
  CHECK(r.st.current() == DisplayFilter::Crt && r.st.gl(), "back to the saved CRT");
  CHECK(r.app.fatals == 0, "no abort");
  std::printf("PASS switching_during_the_check\n");
}

void right_after_a_guard_revert() {
  Rig r;
  for (int i = 0; i < 5; ++i) {   // the owner tried xBRZ again and again
    r.pick(DisplayFilter::Xbrz);
    r.frames(4.0, k30, false);
    CHECK(r.st.mode() == Mode::Renderer, "reverted to Standart");
  }
  r.pick(DisplayFilter::Xbrz);
  r.frames(3.6, k30, false);   // the check fails on one of these frames...
  r.pick(DisplayFilter::Crt);  // ...and the player picks CRT the very next moment
  r.frames(4.0, k60, false);
  CHECK(r.st.gl() && r.app.saved[0] == DisplayFilter::Crt, "CRT on right after the revert");
  // a revert to the saved CRT, then Standart at once
  r.pick(DisplayFilter::Xbrz);
  r.frames(3.5, k30, false);
  while (r.st.checking()) r.frames(1.0 / k30, k30, false);
  r.pick(DisplayFilter::Standard);
  CHECK(r.st.mode() == Mode::Renderer && r.app.fatals == 0, "Standart right after a revert to CRT");
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 7, "seven failed xBRZ checks");
  std::printf("PASS right_after_a_guard_revert\n");
}

void docked_handheld_with_a_filter_saved() {
  // handheld CRT, docked Standart (the owner's settings file after the session: both standard; this is the next one)
  Rig r(false, DisplayFilter::Crt, DisplayFilter::Standard);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Crt, "handheld boot: CRT");
  r.frames(0.5, k60, true);   // docked
  CHECK(r.app.docked && r.st.mode() == Mode::Renderer, "docked: its Standart, the SDL_Renderer window");
  r.frames(0.5, k60, false);   // handheld again
  CHECK(!r.app.docked && r.st.gl() && r.st.current() == DisplayFilter::Crt, "handheld: CRT again");
  r.app.saved[1] = DisplayFilter::Hqx;   // docked HQx saved
  const int opens_gl = r.con.opens_gl;
  r.frames(0.5, k60, true);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Hqx && r.con.opens_gl == opens_gl, "docked HQx: GL kept");
  // a mode change during a check
  r.pick(DisplayFilter::Xbrz);   // docked
  r.frames(1.0, k30, true);
  r.frames(0.5, k60, false);     // undock mid-check: handheld's CRT
  CHECK(r.st.current() == DisplayFilter::Crt && !r.st.checking() && r.st.gl(), "undock mid-check: CRT, check dropped");
  r.app.saved[1] = DisplayFilter::Standard;
  r.pick(DisplayFilter::Xbrz);   // handheld
  r.frames(1.0, k30, false);
  r.frames(0.5, k60, true);      // dock mid-check: docked Standart
  CHECK(r.st.mode() == Mode::Renderer && !r.st.checking(), "dock mid-check: Standart");
  CHECK(r.app.fatals == 0, "no abort");
  // boot docked
  Rig d(true, DisplayFilter::Standard, DisplayFilter::Crt);
  CHECK(d.app.docked && d.st.gl() && d.st.current() == DisplayFilter::Crt, "docked boot: docked CRT");
  d.frames(0.5, k60, false);
  CHECK(d.st.mode() == Mode::Renderer, "undocked: handheld Standart");
  std::printf("PASS docked_handheld_with_a_filter_saved\n");
}

void sessions_defer_the_switch_back() {
  Rig r(false, DisplayFilter::Crt, DisplayFilter::Standard);
  r.app.session = true;   // a match runs
  r.pick(DisplayFilter::Standard);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && r.st.pending_renderer(),
        "Standart in a session: the presenter's nearest, no rebuild yet");
  r.frames(2.0, k60, false, true, 8.0);
  CHECK(r.st.gl(), "still no rebuild in the session");
  r.app.session = false;
  r.frames(0.1, k60, false);
  CHECK(r.st.mode() == Mode::Renderer && !r.st.pending_renderer(), "rebuilt when the session ended");
  // a mode change in a session: Standart waits for the session, a filter waits too
  r.pick(DisplayFilter::Crt);
  r.frames(4.0, k60, false);
  r.app.session = true;
  r.frames(0.5, k60, true, true, 8.0);   // docked (Standart) in the match
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && r.st.pending_renderer(), "docked Standart deferred");
  r.app.session = false;
  r.frames(0.1, k60, true);
  CHECK(r.st.mode() == Mode::Renderer, "after the match: the SDL_Renderer window");
  r.app.saved[1] = DisplayFilter::Hqx;
  r.app.session = true;
  r.frames(0.5, k60, false, true, 8.0);   // undocked in a match: handheld CRT waits for the session
  CHECK(r.st.mode() == Mode::Renderer, "a filter is not turned on in the middle of a session by a mode change");
  r.app.session = false;
  r.frames(0.1, k60, false);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Crt, "after it: handheld CRT");
  CHECK(r.app.fatals == 0, "no abort");
  std::printf("PASS sessions_defer_the_switch_back\n");
}

void watchdog_in_a_session() {
  Rig r(false, DisplayFilter::Xbrz);   // say xBRZ was saved on a faster day
  r.app.session = true;
  r.frames(20.0, k30, false, true, 33.0);   // the match runs at 30 FPS and this console is the slow one
  CHECK(r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 1, "the watchdog turned it off");
  CHECK(r.app.saved[0] == DisplayFilter::Standard, "and the app saved Standart");
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard, "Standart through the presenter until the match ends");
  r.app.session = false;
  r.frames(0.1, k60, false);
  CHECK(r.st.mode() == Mode::Renderer && r.app.fatals == 0, "then the SDL_Renderer window, no abort");
  std::printf("PASS watchdog_in_a_session\n");
}

void quit_with_a_filter_on_rebuilds_nothing() {
  Rig r(false, DisplayFilter::Crt);
  const int opens_r = r.con.opens_renderer;
  r.st.quit();
  CHECK(r.st.mode() == Mode::None && !r.con.any_window() && r.con.closes_gl == 1, "GL closed, no window left");
  CHECK(r.con.opens_renderer == opens_r, "no SDL_Renderer window rebuilt on the way out");
  r.st.quit();
  r.st.apply(DisplayFilter::Hqx, true, "player");
  r.frames(1.0, k60, false);
  CHECK(!r.con.any_window() && r.con.violations.empty(), "nothing opens after the quit");
  Rig s;   // Standart: the SDL_Renderer window stays for main()'s teardown
  s.st.quit();
  CHECK(s.st.mode() == Mode::Renderer && s.con.renderer_open && s.con.closes_renderer == 0, "Renderer left to main()");
  std::printf("PASS quit_with_a_filter_on_rebuilds_nothing\n");
}

// ── 4. fallbacks ─────────────────────────────────────────────────────────────────────────────────────────────────────

void renderer_that_cannot_open_keeps_the_gl_mode() {
  Rig r;
  r.pick(DisplayFilter::Crt);
  r.frames(4.0, k60, false);
  r.con.renderer_ok = false;   // some other reason SDL_CreateRenderer fails
  r.pick(DisplayFilter::Standard);
  CHECK(r.app.fatals == 0, "no abort");
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && r.st.renderer_failed(), "Standart in the GL mode");
  const int failed = r.con.failed_renderer;
  r.pick(DisplayFilter::Standard);
  r.frames(1.0, k60, false);
  CHECK(r.con.failed_renderer == failed, "not tried again every time");
  r.pick(DisplayFilter::Hqx);
  r.frames(4.0, k60, false);
  CHECK(r.st.current() == DisplayFilter::Hqx && r.app.saved[0] == DisplayFilter::Hqx, "filters still work");
  r.pick(DisplayFilter::Xbrz);
  r.frames(4.0, k30, false);
  CHECK(r.st.current() == DisplayFilter::Hqx, "a failed check reverts as usual");
  r.app.saved[0] = DisplayFilter::Standard;
  r.st.apply(DisplayFilter::Standard, false, "player");
  CHECK(r.st.gl() && r.st.active() == DisplayFilter::Standard, "Standart stays in the GL mode");
  std::printf("PASS renderer_that_cannot_open_keeps_the_gl_mode\n");
}

void no_gl_reports_unavailable() {
  Rig r;
  r.con.core_ok = r.con.es_ok = false;
  r.pick(DisplayFilter::Crt);
  CHECK(r.app.count(DisplayFilterReport::Kind::Unavailable) == 1 && !r.st.unavailable().empty(), "Unavailable reported");
  CHECK(r.st.mode() == Mode::Renderer && r.app.fatals == 0, "the SDL_Renderer window again");
  r.pick(DisplayFilter::Standard);
  CHECK(r.st.mode() == Mode::Renderer, "Standart");
  std::printf("PASS no_gl_reports_unavailable\n");
}

void gl_objects_failing_after_the_core_context() {
  // the core context opened (FORWARD_COMPATIBLE set), then ImGui / the presenter / the chain failed: the fallback window
  // must start from reset attributes as well
  Rig r;
  r.con.gl_objects_ok = false;
  r.pick(DisplayFilter::Hqx);
  CHECK(r.con.attrs.flags == 0 && r.con.failed_renderer == 0, "the fallback renderer was not refused");
  CHECK(r.st.mode() == Mode::Renderer && r.app.count(DisplayFilterReport::Kind::Unavailable) == 1 && r.app.fatals == 0,
        "Unavailable, SDL_Renderer window, no abort");
  r.con.gl_objects_ok = true;
  r.pick(DisplayFilter::Hqx);
  r.frames(4.0, k60, false);
  CHECK(r.st.gl() && r.st.unavailable().empty() && r.app.saved[0] == DisplayFilter::Hqx, "works once GL does");
  std::printf("PASS gl_objects_failing_after_the_core_context\n");
}

void nothing_opens_is_one_fatal() {
  Rig r;
  r.con.core_ok = r.con.es_ok = false;
  r.con.renderer_ok = false;
  r.pick(DisplayFilter::Crt);
  CHECK(r.app.fatals == 1 && r.st.mode() == Mode::None && !r.con.any_window(), "one fatal, no window");
  r.frames(1.0, k60, false);
  CHECK(r.app.fatals == 1, "nothing more after it");
  std::printf("PASS nothing_opens_is_one_fatal\n");
}

void es_only_console_also_works() {
  // a context that refuses desktop core (the ES 3.2 path of switch_gl.cpp): no flag is left, both ways work
  Rig r;
  r.con.core_ok = false;
  r.pick(DisplayFilter::Crt);
  r.frames(4.0, k60, false);
  r.pick(DisplayFilter::Standard);
  CHECK(r.st.mode() == Mode::Renderer && r.app.fatals == 0, "ES path: both ways");
  std::printf("PASS es_only_console_also_works\n");
}

// ── 5. [v3.1 PRES34] Standart in the GL present mode ("glstd") ──────────────────────────────────────────────────────────

void glstd_boot_opens_the_gl_mode_once() {
  Rig r(false, DisplayFilter::Standard, DisplayFilter::Standard, true);
  CHECK(r.st.standard_in_gl(), "the knob is on");
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && r.st.active() == DisplayFilter::Standard,
        "boot: Standart in the GL mode");
  CHECK(!r.st.checking() && !r.st.guard().watching() && r.app.reports.empty(), "Standart: no check, no watchdog, no report");
  CHECK(r.con.closes_renderer == 1 && r.con.opens_gl == 1 && r.con.opens_renderer == 1, "main()'s window closed once");
  r.frames(2.0, k60, false);
  r.pick(DisplayFilter::Standard);
  r.frames(0.5, k60, false);
  CHECK(r.st.gl() && r.con.opens_gl == 1 && r.con.opens_renderer == 1, "stays: no rebuild for Standart");
  Rig s(false, DisplayFilter::Standard, DisplayFilter::Standard, false);
  CHECK(!s.st.standard_in_gl() && s.st.mode() == Mode::Renderer && s.con.opens_gl == 0, "off: the SDL_Renderer window");
  std::printf("PASS glstd_boot_opens_the_gl_mode_once\n");
}

void glstd_filters_switch_without_rebuilds() {
  Rig r(false, DisplayFilter::Standard, DisplayFilter::Standard, true);
  const DisplayFilter seq[] = {DisplayFilter::Crt,  DisplayFilter::Xbrz,     DisplayFilter::Hqx, DisplayFilter::Standard,
                               DisplayFilter::Xbrz, DisplayFilter::Standard, DisplayFilter::Hqx, DisplayFilter::Crt,
                               DisplayFilter::Standard};
  for (int round = 0; round < 20; ++round) {
    for (DisplayFilter f : seq) {
      r.pick(f);
      r.frames(f == DisplayFilter::Standard ? 0.2 : 4.0, f == DisplayFilter::Xbrz ? k30 : k60, false);
      const DisplayFilter want = f == DisplayFilter::Xbrz ? r.app.saved[0] : f;
      CHECK(r.st.active() == want && r.st.gl(), "the chosen filter (or the saved one after xBRZ), always in the GL mode");
      CHECK(r.app.fatals == 0, "never an abort");
    }
  }
  CHECK(r.con.opens_gl == 1 && r.con.opens_renderer == 1, "20 rounds of switching: no window rebuilt after the boot");
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 40, "xBRZ still fails its check (twice a round)");
  std::printf("PASS glstd_filters_switch_without_rebuilds\n");
}

void glstd_sessions_need_no_switch_back() {
  Rig r(false, DisplayFilter::Crt, DisplayFilter::Standard, true);   // handheld CRT, docked Standart
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Crt, "boot: the saved CRT");
  r.app.session = true;
  r.pick(DisplayFilter::Standard);
  CHECK(r.st.gl() && r.st.active() == DisplayFilter::Standard && !r.st.pending_renderer(), "Standart in a session: nothing deferred");
  r.frames(2.0, k60, false, true, 8.0);
  r.app.session = false;
  r.frames(0.2, k60, false);
  CHECK(r.st.gl() && r.con.opens_renderer == 1 && r.con.opens_gl == 1, "after the session: still the GL mode, no rebuild");
  r.pick(DisplayFilter::Crt);
  r.frames(4.0, k60, false);
  r.app.session = true;
  r.frames(0.5, k60, true, true, 8.0);   // docked in the match: its Standart at once (no window work in a session)
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && !r.st.pending_renderer(), "docked Standart at once");
  r.frames(0.5, k60, false, true, 8.0);   // undocked in the match: handheld CRT waits for the session, as before
  CHECK(r.st.active() == DisplayFilter::Standard, "a filter is not turned on in the middle of a session by a mode change");
  r.app.session = false;
  r.frames(0.1, k60, false);
  CHECK(r.st.gl() && r.st.current() == DisplayFilter::Crt && r.con.opens_gl == 1 && r.con.opens_renderer == 1,
        "after it: handheld CRT, still no rebuild");
  std::printf("PASS glstd_sessions_need_no_switch_back\n");
}

void glstd_watchdog_and_failed_check_stay_in_gl() {
  Rig r(false, DisplayFilter::Xbrz, DisplayFilter::Standard, true);
  r.app.session = true;
  r.frames(20.0, k30, false, true, 33.0);
  CHECK(r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 1 && r.app.saved[0] == DisplayFilter::Standard, "watchdog");
  CHECK(r.st.gl() && r.st.active() == DisplayFilter::Standard && !r.st.pending_renderer(), "Standart in the GL mode");
  r.app.session = false;
  r.frames(0.2, k60, false);
  r.pick(DisplayFilter::Xbrz);
  r.frames(4.0, k30, false);
  CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 1 && r.st.gl() && r.st.active() == DisplayFilter::Standard,
        "a failed check goes back to Standart in the GL mode");
  CHECK(r.con.opens_renderer == 1 && r.con.opens_gl == 1 && r.app.fatals == 0, "no rebuild at all");
  std::printf("PASS glstd_watchdog_and_failed_check_stay_in_gl\n");
}

// [3.5 CILA-SWPERF FILT-WD-GL] when the watchdog turns xBRZ off in a session, Standart is on the GL mode's own cheap path from
// that very frame (no window work in a session, the filter chain is not drawn any more: current() is Standard), the log line
// names the path, and the 2 s after it report Standart's own frame cost against the budget (inside: the cheap path works;
// over: the cost was not only the filter's)
int count_lines(const FakeApp& a, const char* needle) {
  int n = 0;
  for (const std::string& l : a.lines) n += l.find(needle) != std::string::npos ? 1 : 0;
  return n;
}

void watchdog_puts_standart_on_the_cheap_path_at_once() {
  for (int glstd = 0; glstd <= 1; ++glstd) {
    Rig r(false, DisplayFilter::Xbrz, DisplayFilter::Standard, glstd != 0);
    r.app.path_note = glstd ? "gl mode, path gl-standard-nearest-sync" : "gl mode, path gl-presenter-nearest";
    r.app.session = true;
    const int opens_gl = r.con.opens_gl, opens_r = r.con.opens_renderer;
    for (int i = 0; i < 2000 && r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 0; ++i) r.frames(1.0 / k30, k30, false, true, 33.0);
    CHECK(r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 1, "the watchdog fired");
    // from the firing frame on: the GL mode draws Standart (no filter pass), no window work in the session
    CHECK(r.st.gl() && r.st.current() == DisplayFilter::Standard && r.st.active() == DisplayFilter::Standard,
          "the GL mode draws Standart at once (no filter chain draw)");
    CHECK(r.con.opens_gl == opens_gl && r.con.opens_renderer == opens_r, "no window work in the session");
    CHECK(r.st.pending_renderer() == (glstd == 0), "only the no-glstd path waits for the SDL_Renderer window after the session");
    CHECK(count_lines(r.app, glstd ? "draws on: gl mode, path gl-standard-nearest-sync" : "draws on: gl mode, path gl-presenter-nearest") == 1,
          "the standard (watchdog ...) line names the path Standart draws on");
    r.frames(4.0, k60, false, true, 8.0);   // Standart's frames: well inside 16.81 ms
    CHECK(count_lines(r.app, "Standart's own frame cost 8.0 ms") == 1 && count_lines(r.app, "inside the budget (the cheap path works)") == 1,
          "the 2 s after the watchdog are reported once, inside the budget");
    r.frames(4.0, k60, false, true, 8.0);
    CHECK(count_lines(r.app, "Standart's own frame cost") == 1, "only once");
  }
  {   // the cost stays over the budget although the filter is off: said so (the console log's honest answer)
    Rig r(false, DisplayFilter::Xbrz, DisplayFilter::Standard, true);
    r.app.session = true;
    for (int i = 0; i < 2000 && r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 0; ++i) r.frames(1.0 / k30, k30, false, true, 33.0);
    r.frames(4.0, k30, false, true, 33.0);
    CHECK(count_lines(r.app, "STILL OVER the budget") == 1, "a Standart frame over the budget is reported as such");
  }
  {   // the session ends (or pauses) inside the window: nothing is reported from frames that are not the game's
    Rig r(false, DisplayFilter::Xbrz, DisplayFilter::Standard, true);
    r.app.session = true;
    for (int i = 0; i < 2000 && r.app.count(DisplayFilterReport::Kind::WatchdogOff) == 0; ++i) r.frames(1.0 / k30, k30, false, true, 33.0);
    r.frames(0.3, k60, false, true, 8.0);
    r.app.session = false;
    r.frames(5.0, k60, false, false, 8.0);   // the menu: not live
    CHECK(count_lines(r.app, "Standart's own frame cost") == 0 && count_lines(r.app, "no frame cost reported") == 0,
          "the menu's frames are not Standart's play cost");
  }
  {   // a failed check also names the path; a player's own choice of Standart does not
    Rig r(false);
    r.app.path_note = "gl mode, path gl-standard-nearest";
    r.pick(DisplayFilter::Xbrz);
    r.frames(4.0, k30, false);
    CHECK(r.app.count(DisplayFilterReport::Kind::CheckFailed) == 1, "the check failed");
    CHECK(count_lines(r.app, "standard (check_failed") == 1, "...the Standart line is there");
    r.pick(DisplayFilter::Crt);
    r.pick(DisplayFilter::Standard);
    CHECK(count_lines(r.app, "standard (player") >= 1, "the player's choice is logged as before");
    bool path_on_player_line = false;
    for (const std::string& l : r.app.lines) path_on_player_line |= l.find("standard (player") != std::string::npos && l.find("draws on:") != std::string::npos;
    CHECK(!path_on_player_line, "no path note on a player's choice");
  }
  std::printf("PASS watchdog_puts_standart_on_the_cheap_path_at_once\n");
}

void glstd_gl_that_cannot_open_keeps_the_renderer() {
  ConsoleModel con;
  FakeApp app;
  display::FilterState st{con, app, uint8_t(0xF)};
  con.core_ok = con.es_ok = false;   // no GL context at all
  con.boot();
  st.use_gl_for_standard(true);
  st.start(false);
  CHECK(st.mode() == Mode::Renderer && app.fatals == 0 && con.failed_gl == 1 && con.windows == 1,
        "boot: the GL mode did not open, the SDL_Renderer window again, no abort");
  CHECK(app.reports.empty() && st.unavailable().empty(), "nothing reported for Standart");
  st.apply(DisplayFilter::Standard, false, "player");
  CHECK(con.failed_gl == 1 && st.mode() == Mode::Renderer, "Standart does not try the GL mode again");
  con.core_ok = true;   // a later filter opens it (as without glstd)
  st.apply(DisplayFilter::Crt, true, "player");
  CHECK(st.gl() && st.checking(), "CRT opens the GL mode");
  st.apply(DisplayFilter::Standard, false, "player");
  CHECK(st.gl() && st.active() == DisplayFilter::Standard && con.opens_renderer == 2, "Standart then stays in it");
  st.quit();
  CHECK(st.mode() == Mode::None && !con.any_window() && con.violations.empty(), "quit: the GL mode closed, no window");
  std::printf("PASS glstd_gl_that_cannot_open_keeps_the_renderer\n");
}

// [3.7 Y-OYUNFILTRE] ruling 379: a filter chosen from the in-game menu
void in_game_menu_choice() {
  Rig r(false, DisplayFilter::Standard, DisplayFilter::Standard, true);
  r.app.session = r.app.shown = true;
  auto game = [&r](double secs, double fps, bool live, double local_ms, uint8_t not_play = 0) {
    for (int i = 0; i < int(std::lround(secs * fps)); ++i) {
      r.app.now += 1.0 / fps;
      display::Frame fr;
      fr.now_s = r.app.now;
      fr.session = true;
      fr.session_live = live;
      fr.not_play = not_play;
      if (live) ++r.ds_frames;
      fr.session_frames = r.ds_frames;
      fr.local_ms = fr.own_ms = local_ms;
      r.st.after_present(fr);
      r.invariants("game frame");
    }
  };
  const int opens = r.con.opens_gl;
  for (DisplayFilter f : {DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx}) {
    r.pick(f);
    game(4.0, 59.83, true, 9.0);
    CHECK(r.st.active() == f && !r.st.checking() && r.app.saved[0] == f, "a played game: the check passes on its frames and the choice is saved");
  }
  CHECK(r.con.opens_gl == opens && r.con.opens_renderer == 1, "no window is rebuilt in the game");
  // paused behind the menu: the check waits and decides nothing; the game goes on and is too slow by this console's own cost: HQx again
  r.pick(DisplayFilter::Xbrz);
  game(30.0, 60.0, false, 3.0);
  CHECK(r.st.checking() && r.st.guard().check_held(), "paused: the check waits");
  game(4.5, 50.0, true, 20.0);
  CHECK(!r.st.checking() && r.st.active() == DisplayFilter::Hqx && r.app.count(DisplayFilterReport::Kind::CheckFailed) == 1,
        "a failed check goes back to the filter before it");
  // a room slowed by another console: this one's own frames are cheap, so the filter stays on
  r.pick(DisplayFilter::Crt);
  game(4.5, 50.0, true, 8.0);
  CHECK(r.st.active() == DisplayFilter::Crt, "a slow room is not this console's fault");
  // a check begun in a menu goes on into the game: planned again (the host asks for what is on screen now)
  r.app.session = r.app.shown = false;
  r.pick(DisplayFilter::Hqx);
  r.frames(2.0, 60.0, false);
  const int plans = r.app.plans;
  r.app.session = r.app.shown = true;
  game(4.0, 59.83, true, 9.0);
  CHECK(r.app.plans == plans + 1 && r.st.active() == DisplayFilter::Hqx && !r.st.checking(), "the game's frames decide");
  // the GL mode did not open at the start: nothing tries it again beside a game
  ConsoleModel con;
  FakeApp app;
  display::FilterState st{con, app, uint8_t(0xF)};
  con.core_ok = con.es_ok = false;
  con.boot();
  st.use_gl_for_standard(true);
  st.start(false);
  app.session = app.shown = true;
  con.core_ok = true;
  st.apply(DisplayFilter::Crt, true, "player");
  CHECK(st.mode() == Mode::Renderer && con.failed_gl == 1 && app.count(DisplayFilterReport::Kind::Unavailable) == 1, "no window rebuild in a game");
  std::printf("PASS in_game_menu_choice\n");
}

void glstd_quit_rebuilds_nothing() {
  Rig r(false, DisplayFilter::Standard, DisplayFilter::Standard, true);
  r.st.quit();
  CHECK(r.st.mode() == Mode::None && !r.con.any_window() && r.con.closes_gl == 1 && r.con.opens_renderer == 1,
        "the GL mode closed, no SDL_Renderer window rebuilt on the way out");
  std::printf("PASS glstd_quit_rebuilds_nothing\n");
}

}  // namespace

int main() {
  model_fails_like_the_console_without_the_reset();
  owner_crash1_first_xbrz_check_fails_back_to_standard();
  owner_crash2_standard_after_crt_and_hqx();
  xbrz_fails_over_hqx_keeps_hqx();
  repeated_switching_all_four_filters();
  switching_during_the_check();
  right_after_a_guard_revert();
  docked_handheld_with_a_filter_saved();
  sessions_defer_the_switch_back();
  watchdog_in_a_session();
  quit_with_a_filter_on_rebuilds_nothing();
  renderer_that_cannot_open_keeps_the_gl_mode();
  no_gl_reports_unavailable();
  gl_objects_failing_after_the_core_context();
  nothing_opens_is_one_fatal();
  es_only_console_also_works();
  glstd_boot_opens_the_gl_mode_once();
  glstd_filters_switch_without_rebuilds();
  glstd_sessions_need_no_switch_back();
  glstd_watchdog_and_failed_check_stay_in_gl();
  watchdog_puts_standart_on_the_cheap_path_at_once();
  glstd_gl_that_cannot_open_keeps_the_renderer();
  glstd_quit_rebuilds_nothing();
  in_game_menu_choice();
  std::printf("test_display_mode: all checks passed.\n");
  return 0;
}
