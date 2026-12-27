// app20/host/desktop/sdl_host.h -- the SDL2 side of the desktop host (track A; U3_PLAN 2, 2.1, 3 row sdl_io).
//
// One window + SDL_Renderer + the two ImGui backends + the two DS textures. Replaces wp2/src/sdl_io's presenter:
// no SDL_RenderSetLogicalSize any more, the DS picture goes into an explicit centred rect (default_ds_rect, nearest
// filtering, not integer-only) so the UI panels fit around it. The UI works in framebuffer pixels: the host tells
// ImGui DisplaySize = framebuffer, DisplayFramebufferScale = 1 and scales the mouse by the dpi factor (Retina).
//
// Frame bracket (owned here, ui/ never calls it): begin_ui_frame() ... ui::draw ... end_ui_frame() ... present().
//
// SW-2D S2 (BLT2_RENDERER=gl, docs/SW2D_DESIGN.md 5): the same class over an SDL OpenGL 3.3 core window instead of the
// SDL_Renderer. One context, made current once on the main thread (the emulation thread on desktop) and shared by the
// melonDS GL renderer and this presenter; imgui_impl_opengl3 instead of imgui_impl_sdlrenderer2; the DS screens are
// drawn straight from the renderer's output texture array (use_ds_texture), CPU pixels only for the stub session
// (upload_ds into the presenter's own array). Screenshots read the back buffer (session/gl_readback.h). --headless:
// a hidden window on the platform's video driver (GL needs one; SDL_VIDEODRIVER=dummy is replaced) that never takes
// the focus. Everything else -- DS rect, vsync per state, Retina metrics, fullscreen, the UI frame -- is the same.
//
// [v3-upscale] display filters (docs/V3_UPSCALE.md; BLT2_PRESENT_GL, every desktop build with SDL2): a soft build has
// two PRESENT MODES. Renderer = the SDL_Renderer path above, exactly as before (Standart, the default). Gl = the S2 GL
// path over the soft core's CPU pixels (upload_ds into GlDsPresenter's array) plus the filter passes of
// present/filter_chain.* -- used only while a filter is on or being checked. Switching rebuilds the window (an SDL
// window takes an OpenGL context only when it was created for one): the windowed position and size, fullscreen, vsync,
// the ImGui backends (font atlas and UI textures re-created by ImGui 1.92's texture protocol) and the pad navigation
// carry over; the ImGui context and everything above it are untouched. BLT2_RENDERER=gl builds are always in Gl mode.
#pragma once

#include <SDL.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "host/desktop/window_presence.h"
#include "ui/ui_input.h"

// [3.7 Q-IOS5] the phones have one window: the present mode changes on it (switch_mode_same_window), with an OpenGL ES 3.0 context
#if BLT2_PRESENT_GL && (defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS))
#define BLT2_GL_SAME_WINDOW 1
#else
#define BLT2_GL_SAME_WINDOW 0
#endif

namespace blt2::present {
class FilterChain;
}

namespace blt2::host {

#if BLT2_PRESENT_GL
class GlDsPresenter;
#endif

enum class PresentMode : uint8_t { Renderer, Gl };

struct SdlHostOptions {
  int width_pt = 1280;          // opening size in window points, shrunk to the screen (U3_PLAN 2.1)
  int height_pt = 800;
  bool headless = false;        // dummy video driver + software renderer, hidden window (CI, cloud)
  bool exact_size = false;      // --size: take width/height as given (screenshots), do not shrink to the screen
  std::string title = "Bomberman Land Touch! 2 TEST";
  int tile_index = -1;          // BLT2_WINDOW_TILE: several instances side by side (flows)
  PresentMode mode = PresentMode::Renderer;   // [v3-upscale] Gl: open straight in the filter mode (a saved filter)
};

// [v3-upscale] per-frame cost of the DS picture in Gl mode (the `filter` port verb, the measurements)
struct PresentTiming {
  double draw_cpu_ms = 0;       // CPU time of the last draw_ds
  double gpu_ms = -1;           // GPU time of the last timed filter draw (timer queries; -1 = none / not available)
  int xbrz_scale = 0;           // the factor of the last xBRZ draw
  double finish_ms = -1;        // [Q-IOS5] set_gpu_finish: how long the GPU still worked on the whole frame (filter, picture, UI)
};

class SdlHost {
 public:
  bool open(const SdlHostOptions& o, std::string* error);   // SDL video/controller init, window, renderer
  bool init_imgui_backends();                                // after ui::init (it creates the ImGui context)
  void close();                                              // backends, textures, renderer, window
  SdlHost();
  ~SdlHost();   // out of line: GlDsPresenter / FilterChain are incomplete here

  SDL_Window* window() const { return window_; }
  SDL_Renderer* renderer() const { return renderer_; }
  uint32_t window_id() const { return window_id_; }

  // Window metrics of this frame (call once per frame before routing input).
  void update_metrics();
  int fb_w() const { return fb_w_; }
  int fb_h() const { return fb_h_; }
  float dpi() const { return dpi_; }
  bool focused() const;
  bool visible() const;   // [v3-upscale] shown and not minimised (the filter check cannot measure a hidden window)
  // [v3-voice2] review V5R-P1: whether anyone can see the window now (window_presence.h: hidden, minimised, the lock
  // screen, macOS occlusion / Show Desktop / another Space, a Windows virtual desktop). Main thread, once per frame.
  // --headless (and SDL_VIDEODRIVER=dummy): always seen, as ui_window().focused (a hidden window by design; finding V5R-P4).
  WindowPresence presence(double now_s);
  UiWindow ui_window() const;
  UiRect ds_rect() const { return default_ds_rect(fb_w_, fb_h_); }

  // Retina: SDL mouse events are in window points, the UI works in framebuffer pixels.
  void scale_mouse_event(SDL_Event& e) const;

  // vsync outside a session, off inside it (the session paces itself). Software renderers ignore it, so the
  // host caps the UI loop itself (frame_limit) when vsync is not really there.
  void set_vsync(bool on);
  // GL: also false while the window is hidden or minimised (a swap there may not wait for a refresh)
  bool vsync_effective() const;

  // Fullscreen: Off; Borderless = SDL_WINDOW_FULLSCREEN_DESKTOP (macOS: a Space, the green button's mode;
  // Windows: a borderless window over the monitor, one taskbar entry); Exclusive = SDL_WINDOW_FULLSCREEN (Gelişmiş).
  bool set_fullscreen(FullscreenMode m);
  FullscreenMode fullscreen() const { return fullscreen_; }
  // ui_size W H: the window in points (design size). Leaves fullscreen first.
  void set_window_size(int w_pt, int h_pt);

  // ImGui frame bracket. `requeue_cursor`: queue the dpi-scaled OS cursor after the backend's NewFrame (the backend
  // re-queues it in window points every frame while focused, which undoes the scaling); false while an injected
  // (automation) mouse position must win.
  void begin_ui_frame(float dt_s, bool requeue_cursor = true);
  // [at1-8] draw = false (a frame that is not presented, host_loop.cpp present_skip_now): ImGui::Render and the backend's
  // texture requests (create / update / destroy) only; no geometry goes into the renderer's batch
  void end_ui_frame(bool draw = true);   // ImGui::Render + RenderDrawData

  // The two DS screens (0xAARRGGBB 256x192 each) into the DS rect. nullptr = keep the last upload.
  void upload_ds(const uint32_t* top, const uint32_t* bottom);
#if BLT2_RENDERER_GL
  // SW-2D S2: the GL renderer's output texture array (layer 0 top, layer 1 bottom) is drawn as it is, no CPU pixels
  void use_ds_texture(uint32_t gl_texture_array);
#endif
#if BLT2_PRESENT_GL
  SDL_GLContext gl_context() const { return gl_ctx_; }
#endif
  void clear();
  void draw_ds();
  void present();
  // [AND-3] SDL_RENDER_DEVICE_RESET (Android: the GL context was lost while the app was in the background): every texture
  // of the old renderer is gone. Renderer mode makes the renderer, the DS textures and the ImGui backends again on the
  // same window (vsync as it was); the next upload brings the DS picture back.
  bool reset_renderer(std::string* error);

  // RGBA of the current back buffer (before present) -> PNG.
  bool screenshot(const std::string& path, std::string* error);

  // 0 = none, 1 = first pad, 2 = every pad (ImGui_ImplSDL2_SetGamepadMode). `only` non-null ([v22-polish-2] F-1, a
  // key-scripted test run): ImGui reads just these pads (the test's virtual ones), in Manual mode, so the backend never
  // opens a physical pad by itself; the list must be passed again whenever a pad in it closes (before the next frame).
  void set_gamepad_nav(int mode, const std::vector<SDL_GameController*>* only = nullptr);

  // ── [v3-upscale] present mode and display filter ──
  PresentMode present_mode() const { return mode_; }
  bool gl_mode() const { return mode_ == PresentMode::Gl; }
  // Filters can run in this build and process at all (BLT2_PRESENT_GL, a real video driver). Gl mode may still fail
  // to open (no OpenGL 3.3 core): set_present_mode says so.
  bool filters_possible() const;
  // Rebuild the window in mode `m` (see the header comment). False + `error` when Gl cannot be opened: the window is
  // then rebuilt in Renderer mode, so the app always has one.
  bool set_present_mode(PresentMode m, std::string* error);
  // [3.7 Y-OYUNFILTRE] ruling 379: a filter chosen in the middle of a match. park_gl makes the Gl mode's window (hidden, the same size) with its
  // context and every filter program beside the Renderer window, before the match; the next set_present_mode(Gl) only shows it and hides the
  // old one (nothing is compiled, the old window goes with release_retired() once the match is over). warm_filters builds the same programs in
  // an open Gl mode. Both: ms spent, `filters` = the bits to build. Not on Android (one window; its emulation never waits for this thread).
  bool park_gl(uint8_t filters, double* ms, std::string* error);
  bool gl_parked() const;
  uint8_t warm_filters(uint8_t filters, double* ms);   // returns the bits that did not build
  void release_retired();                              // the Renderer window a shown parked window replaced
  double last_switch_ms() const { return last_switch_ms_; }   // how long the last set_present_mode took (the main thread)
  // What draw_ds draws in Gl mode (Standard = the presenter's nearest). `xbrz_scale` 0 = auto.
  void set_display_filter(DisplayFilter f, int xbrz_scale = 0);
  void set_filter_test_gpu_load(int repeat) { gpu_load_ = repeat; }   // [V3U-2] test knob: FilterChain::set_test_repeat
  DisplayFilter display_filter() const { return filter_; }
  // [CILA-MAC HQX-3] true once after a draw whose filter programs did not build (the screen showed the plain picture);
  // `why` (optional) = the compile / link message. The host then turns the filter off and tells the app.
  bool take_filter_build_failed(std::string* why = nullptr);
  // The check outside a match: the filter is drawn every frame into the DS rect behind the UI (the board's painting
  // covers it) with the last DS frame, or a deterministic pixel-art test pattern when no frame was ever uploaded.
  void draw_ds_for_check();
  const PresentTiming& present_timing() const { return timing_; }
  int64_t rebuilds() const { return rebuilds_; }
  // [AND-15] GL_RENDERER of this device when it is known (Android: from the first window on; desktop: "" in Renderer mode,
  // the filter context's after Gl mode was opened once): present/filter_offer.h's table key
  const std::string& gl_renderer() const { return gl_renderer_; }
  // [3.7 Q-IOS5] iOS ends an app that uses OpenGL ES while it is hidden. From the system's "background" notice until its "foreground" one
  // the Gl mode has no current context and every GL path of this class returns at once; a mode change waits (host_loop.cpp apply_filter).
  // Always false elsewhere.
  bool gl_suspended() const { return gl_suspended_; }
  // [3.7 Q-IOS5] the measurement (host/desktop/filter_measure.h) on a GPU without timer queries: wait for the GPU before the swap; the wait
  // is present_timing().finish_ms
  void set_gpu_finish(bool on) { gpu_finish_ = on; }

 private:
  struct Geometry {
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED, w = 1280, h = 800;
    FullscreenMode fullscreen = FullscreenMode::Off;
    bool hidden = false;
  };
  bool create_window(const Geometry& g, bool gl, std::string* error);
  bool create_renderer(std::string* error);
  bool create_gl(std::string* error);
  bool create_gl_objects(std::string* error);   // [AND-15] presenter + filter passes on the current context
#if BLT2_PRESENT_GL
  bool reset_gl(std::string* error);            // [AND-15] SDL_RENDER_DEVICE_RESET in the Gl mode
#endif
#if BLT2_GL_SAME_WINDOW
  bool switch_mode_same_window(PresentMode m, std::string* error);   // [AND-15]
  void destroy_gl_objects();                                        // presenter, filter passes, context; the window stays
  void probe_gles();                                                // [AND-15] GL_RENDERER / GL_VERSION -> log, gles3_failed_
#endif
  bool gl_off() const { return gl_suspended_ && mode_ == PresentMode::Gl; }   // [Q-IOS5] no GL call now
  void suspend_gl(bool on);
  static int SDLCALL app_event_watch(void* self, SDL_Event* e);
  uint8_t warm_current(uint8_t filters);       // [Y-OYUNFILTRE] on the current context, gl_ / filters_ / window_
  bool show_parked(std::string* error);        // [Y-OYUNFILTRE]
  void drop_parked();                          // [Y-OYUNFILTRE]
  void destroy_window_objects();   // DS textures + renderer, or presenter + filters + GL context; then the window
  void shutdown_imgui_backends();
  void reapply_gamepad_nav();
  void poll_gpu_timer();

  SDL_Window* window_ = nullptr;
  SDL_Renderer* renderer_ = nullptr;
  SDL_Texture* ds_[2] = {nullptr, nullptr};
  bool ds_valid_ = false;
  uint32_t window_id_ = 0;
  int fb_w_ = 1280, fb_h_ = 800, win_w_ = 1280, win_h_ = 800;
  float dpi_ = 1.0f;
  bool headless_ = false, accelerated_ = false, vsync_on_ = false, backends_ = false;
  FullscreenMode fullscreen_ = FullscreenMode::Off;
  int gamepad_mode_ = -1;
  bool gamepad_manual_ = false;                       // [v22-polish-2] F-1: Manual mode with gamepad_list_
  std::vector<SDL_GameController*> gamepad_list_;
  int vsync_applied_ = -1;
  // [v3-upscale]
  PresentMode mode_ = PresentMode::Renderer;
  std::string title_;
  int win_x_ = SDL_WINDOWPOS_CENTERED, win_y_ = SDL_WINDOWPOS_CENTERED;   // last windowed position / size (points)
  int windowed_w_ = 1280, windowed_h_ = 800;
  DisplayFilter filter_ = DisplayFilter::Standard;
  int xbrz_scale_ = 0;
  bool filter_build_failed_ = false;   // [CILA-MAC HQX-3]
  std::string filter_build_error_;
  int gpu_load_ = 0;
  PresentTiming timing_;
  int64_t rebuilds_ = 0;
  std::vector<uint32_t> pattern_;   // the check's test pattern (two screens)
  WindowPresenceProbe presence_;    // [v3-voice2] V5R-P1
  std::string gl_renderer_;         // [AND-15]
  double last_switch_ms_ = 0;       // [Y-OYUNFILTRE]
  struct Retired {                  // [Y-OYUNFILTRE] the Renderer window behind a shown parked one, kept until the match is over
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* ds[2] = {nullptr, nullptr};
  } retired_;
  bool gl_suspended_ = false;       // [Q-IOS5] iOS: hidden
  bool gpu_finish_ = false;
  bool gles3_failed_ = false;       // [AND-15] Android, iOS: no OpenGL ES 3.0 window / context on this device (filters greyed)
#if BLT2_PRESENT_GL
  SDL_GLContext gl_ctx_ = nullptr;
  std::unique_ptr<GlDsPresenter> gl_;
  std::unique_ptr<present::FilterChain> filters_;
  struct ParkedGl;                        // [Y-OYUNFILTRE] sdl_host.cpp
  std::unique_ptr<ParkedGl> parked_;
  uint32_t ds_tex_ = 0;   // 0 = the presenter's own array (upload_ds)
#endif
};

}  // namespace blt2::host
