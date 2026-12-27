// app20/host/desktop/sdl_host.cpp -- see sdl_host.h (track A; [v3-upscale] present modes).
#include "host/desktop/sdl_host.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace {
// [3.7 T-CILA6] ruling 361: the smallest window on Mac, Windows and Linux is 960x540 points (a smaller --size or ui_size opens / turns
// at it; fullscreen is the screen). A phone's or a tablet's window is the whole screen: its floor stays as it was.
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS)
constexpr int kMinWinW = 640, kMinWinH = 400;
#else
constexpr int kMinWinW = 960, kMinWinH = 540;
#endif
}  // namespace

#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#if BLT2_PRESENT_GL
#include "backends/imgui_impl_opengl3.h"
#include "host/desktop/gl_present.h"
#include "present/filter_chain.h"
#include "session/gl_api.h"
#include "session/gl_readback.h"
#include "session/gl_consts.h"   // enum values only; calls go through blt2::glapi
#endif
#include "host/desktop/png_write.h"
#include "imgui.h"

#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)   // [3.7 Q-IOS5] ios/app/src
extern "C" int octo_sdl_window_for_gl(SDL_Window* window);   // ios_sdl_window.c: SDL's window takes an OpenGL ES view
void octo_ios_view_changes();                               // ios_screen.mm: SDL is about to put another view into the window
void octo_ios_view_changed();                               // ios_screen.mm
void octo_ios_gl_hidden(bool hidden);                       // ios_screen.mm
#define BLT2_GLES_OS "ios"
#elif defined(__ANDROID__)
#define BLT2_GLES_OS "android"
#endif

namespace blt2::host {

namespace {
constexpr int kDsW = 256, kDsH = 192;

// [v3-upscale] the filter check's picture when no DS frame was ever shown: deterministic pixel art (diagonals, round
// shapes, a checkerboard, a few flat areas) so the xBRZ passes take their blend branches as on a real screen
void make_pattern(std::vector<uint32_t>* out) {
  static const uint32_t pal[8] = {0xFF101820u, 0xFFF8F8F8u, 0xFFE83838u, 0xFF3870E8u,
                                  0xFF38C048u, 0xFFF8C830u, 0xFF905828u, 0xFF60D8E8u};
  out->resize(size_t(kDsW) * kDsH * 2);
  for (int s = 0; s < 2; ++s) {
    for (int y = 0; y < kDsH; ++y) {
      for (int x = 0; x < kDsW; ++x) {
        int c = ((x / 8 + y / 8) & 1) ? 6 : 4;
        if ((x + 2 * y + 31 * s) % 40 < 6) c = 1;
        const int cx = (x % 64) - 32, cy = (y % 48) - 24;
        if (cx * cx + cy * cy < 18 * 18) c = 2 + ((x / 64 + y / 48 + s) % 4);
        if (cx * cx + cy * cy < 6 * 6) c = 0;
        if (y > 160 && (x / 4) % 3 == 0) c = 7;
        (*out)[size_t(s) * kDsW * kDsH + size_t(y) * kDsW + size_t(x)] = pal[c & 7];
      }
    }
  }
}
#if BLT2_GL_SAME_WINDOW
// [AND-15] the attributes of the phone's one window: OpenGL ES, 3.0 (2.0 after a failed 3.0). SDL's EGL back end picks the
// EGL config (the ES 2 or ES 3 bit) when it makes the window's surface, so both present modes share them from the start:
// SDL's GLES2 renderer (Standart) takes the window as it is (an ES profile of major >= 2 needs no window rebuild) and
// gets an ES 3 context, the filter mode makes its own ES 3.0 context on the same surface. The colour / depth sizes stay
// SDL's defaults, as the renderer had them before AND-15.
// [3.7 Q-IOS5] iOS: the renderer is Metal, only the filter mode's context reads them; 8 bits a colour (SDL's default is RGB565 there), no depth.
void gles_attributes(int major) {
  SDL_GL_ResetAttributes();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
#if !defined(__ANDROID__)
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
#endif
}

// GL_RENDERER / GL_VERSION of the context current on this thread (the SDL renderer's or ours), without blt2::glapi
std::string current_gl_string(unsigned name) {
  using GetStringFn = const unsigned char* (*)(unsigned);
  auto fn = reinterpret_cast<GetStringFn>(SDL_GL_GetProcAddress("glGetString"));
  if (fn == nullptr || SDL_GL_GetCurrentContext() == nullptr) return std::string();
  const unsigned char* v = fn(name);
  return v != nullptr ? std::string(reinterpret_cast<const char*>(v)) : std::string();
}
#endif
}  // namespace

#if BLT2_PRESENT_GL
// [3.7 Y-OYUNFILTRE] the Gl mode made before a match, hidden (park_gl)
struct SdlHost::ParkedGl {
  SDL_Window* window = nullptr;
  SDL_GLContext ctx = nullptr;
  std::unique_ptr<GlDsPresenter> gl;
  std::unique_ptr<present::FilterChain> filters;
  bool accelerated = false;
};
#endif

SdlHost::SdlHost() = default;
SdlHost::~SdlHost() = default;

bool SdlHost::filters_possible() const {
#if defined(__ANDROID__)
#if BLT2_PRESENT_GL
  return !gles3_failed_;   // [AND-15] the filter mode is an OpenGL ES 3.0 context on the same window (gles_attributes)
#else
  return false;
#endif
#endif
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
  if (gles3_failed_) return false;   // [Q-IOS5]
#endif
#if BLT2_PRESENT_GL
#if BLT2_RENDERER_GL
  return true;
#else
  if (headless_) return false;   // soft --headless = the dummy video driver: no GL
  const char* vd = SDL_GetCurrentVideoDriver();
  return vd == nullptr || std::string(vd) != "dummy";
#endif
#else
  return false;
#endif
}

bool SdlHost::open(const SdlHostOptions& o, std::string* error) {
  headless_ = o.headless;
  title_ = o.title;
#if BLT2_RENDERER_GL
  // GL needs a real video driver: --headless (and a test environment's SDL_VIDEODRIVER=dummy) means a hidden window
  // that never takes the focus (macOS: an accessory app, no Dock icon, no activation)
  if (const char* vd = std::getenv("SDL_VIDEODRIVER"); vd != nullptr && std::string(vd) == "dummy") {
    SDL_setenv("SDL_VIDEODRIVER", "", 1);
    headless_ = true;
  }
  if (headless_) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#else
  if (o.headless && std::getenv("SDL_VIDEODRIVER") == nullptr) SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
#endif
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   // the party pad hints (app_api kPadSdlHints)
#if defined(__APPLE__) && TARGET_OS_OSX   // [IOS-OS] a Mac window setting
  SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "1");         // FULLSCREEN_DESKTOP = a Space, like the green button
#endif
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
    *error = std::string("SDL_Init: ") + SDL_GetError();
    return false;
  }
  if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
    std::fprintf(stderr, "[host] no game controller subsystem: %s\n", SDL_GetError());   // pads optional
  }

  int w = o.width_pt, h = o.height_pt;
  if (!o.exact_size && !headless_) {
    // 1280x800 points, shrunk to the screen's usable area (keeping 16:10)
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0 && usable.h > 0) {
      const float k = std::min({1.0f, float(usable.w) * 0.95f / float(w), float(usable.h) * 0.92f / float(h)});
      w = std::max(kMinWinW, int(float(w) * k));
      h = std::max(kMinWinH, int(float(h) * k));
    }
  }
  w = std::max(kMinWinW, w);   // [3.7 T-CILA6] an exact size below the minimum opens at the minimum
  h = std::max(kMinWinH, h);
  Geometry g;
  g.w = w;
  g.h = h;
  if (o.tile_index >= 0) {   // flows with several instances on one screen (wp2's BLT2_WINDOW_TILE)
    g.x = 20 + (o.tile_index % 2) * (w + 16);
    g.y = 40;
  }
  g.hidden = headless_;
  windowed_w_ = w;
  windowed_h_ = h;
#if BLT2_RENDERER_GL
  mode_ = PresentMode::Gl;
#else
  mode_ = (o.mode == PresentMode::Gl && filters_possible()) ? PresentMode::Gl : PresentMode::Renderer;
#endif
  bool ok = create_window(g, mode_ == PresentMode::Gl, error) &&
            (mode_ == PresentMode::Gl ? create_gl(error) : create_renderer(error));
#if !BLT2_RENDERER_GL
  if (!ok && mode_ == PresentMode::Gl) {
    // a saved display filter, but no OpenGL here: the standard presenter (the app reports it to the player)
    std::fprintf(stderr, "[host] display filter: GL present mode not available (%s); standard presenter\n", error->c_str());
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
    if (gl_ctx_ == nullptr) gles3_failed_ = true;
    destroy_gl_objects();
    mode_ = PresentMode::Renderer;
    error->clear();
    ok = create_renderer(error);   // [Q-IOS5] on the same window
#else
    destroy_window_objects();
    mode_ = PresentMode::Renderer;
    error->clear();
    ok = create_window(g, false, error) && create_renderer(error);
#endif
  }
#endif
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
  if (ok) {
    SDL_AddEventWatch(&SdlHost::app_event_watch, this);
    probe_gles();
  }
#endif
#if defined(__ANDROID__) && BLT2_PRESENT_GL
  if (!ok && !gles3_failed_) {
    // [AND-15] no OpenGL ES 3.0 on this device: the window again with ES 2.0 for the SDL renderer; the filters are greyed
    std::fprintf(stderr, "[host] android GLES: no OpenGL ES 3.0 window / context (%s); OpenGL ES 2.0, display filters off\n",
                 error->c_str());
    destroy_window_objects();
    gles3_failed_ = true;
    mode_ = PresentMode::Renderer;
    error->clear();
    ok = create_window(g, false, error) && create_renderer(error);
  }
  if (ok) probe_gles();
#endif
  if (!ok) return false;
  set_vsync(true);
  update_metrics();
  return true;
}

#if BLT2_GL_SAME_WINDOW
void SdlHost::probe_gles() {
  // [AND-15] what the device gave (the renderer's context in Standart, ours in the filter mode): logged once per window,
  // GL_RENDERER keys present/filter_offer.cpp's table of measured filters
  const std::string r = current_gl_string(0x1F01 /* GL_RENDERER */), v = current_gl_string(0x1F02 /* GL_VERSION */);
  if (!r.empty()) gl_renderer_ = r;
  if (!v.empty() && v.rfind("OpenGL ES 2", 0) == 0 && !gles3_failed_) gles3_failed_ = true;   // an ES 2 context: no ES 3.00 shaders
#if !defined(__ANDROID__)
  if (r.empty()) return;   // [Q-IOS5] Standart draws with Metal: nothing to read before a filter is on
#endif
  std::fprintf(stderr, "[host] " BLT2_GLES_OS " GLES: renderer \"%s\", version \"%s\"; display filters %s\n", r.c_str(), v.c_str(),
               gles3_failed_ ? "not possible (no OpenGL ES 3.0)" : "possible (OpenGL ES 3.0 present mode)");
}
#endif

bool SdlHost::create_window(const Geometry& g, bool gl, std::string* error) {
  Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
  if (headless_ || g.hidden) flags |= SDL_WINDOW_HIDDEN;
#if defined(__ANDROID__)
  // [AND-3] the phone's one window is always the whole screen: SDL's immersive window style (system bars hidden);
  // the Java activity keeps the surface out of the display cutout (android/app/.../OctoblastActivity.java)
  flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#if BLT2_PRESENT_GL
  // [AND-15] one OpenGL ES window for both present modes (gles_attributes); BLT2_TEST_GLES3_FAIL=1 (TEST knob) acts as
  // a device without ES 3.0
  if (!gles3_failed_ && std::getenv("BLT2_TEST_GLES3_FAIL") != nullptr) {
    *error = "BLT2_TEST_GLES3_FAIL";
    return false;
  }
  gles_attributes(gles3_failed_ ? 2 : 3);
  flags |= SDL_WINDOW_OPENGL;
  (void)gl;
#endif
#endif
#if BLT2_PRESENT_GL && !BLT2_GL_SAME_WINDOW   // [Q-IOS5] iOS: a plain window; the present mode decides what draws on it (create_gl)
  if (gl) {
    // one OpenGL 3.3 core context (macOS: forward-compatible, i.e. the 4.1 core profile), no depth/stencil: the core
    // renders into its own framebuffers, the window only shows the DS quads and the UI
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    flags |= SDL_WINDOW_OPENGL;
    // headless: a 1x backing store, so the framebuffer is the requested size (as the dummy driver's in soft builds)
    if (headless_) flags &= ~Uint32(SDL_WINDOW_ALLOW_HIGHDPI);
  } else {
    // [CILA-MAC SWF-1] an SDL_Renderer window must not inherit the 3.3 core / forward-compatible attributes of an earlier GL window
    // of this process (Metal and Direct3D ignore them; an SDL fall-back to its OpenGL renderer would not)
    SDL_GL_ResetAttributes();
  }
#else
  (void)gl;
#endif
  window_ = SDL_CreateWindow(title_.c_str(), g.x, g.y, g.w, g.h, flags);
  if (window_ == nullptr) {
    *error = std::string("SDL_CreateWindow: ") + SDL_GetError();
    return false;
  }
  SDL_SetWindowMinimumSize(window_, kMinWinW, kMinWinH);   // [3.7 T-CILA6] ruling 361 (was 640x400)
  window_id_ = SDL_GetWindowID(window_);
  return true;
}

bool SdlHost::create_renderer(std::string* error) {
  if (!headless_) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE);
  if (renderer_ == nullptr) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
  if (renderer_ == nullptr) {
    *error = std::string("SDL_CreateRenderer: ") + SDL_GetError();
    return false;
  }
  SDL_RendererInfo info{};
  if (SDL_GetRendererInfo(renderer_, &info) == 0) {
    accelerated_ = (info.flags & SDL_RENDERER_ACCELERATED) != 0;
    std::fprintf(stderr, "[host] render driver: %s%s, video driver: %s\n", info.name ? info.name : "?",
                 accelerated_ ? "" : " (software)", SDL_GetCurrentVideoDriver());
  }
  for (auto& t : ds_) {
    t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kDsW, kDsH);
    if (t == nullptr) {
      *error = std::string("DS texture: ") + SDL_GetError();
      return false;
    }
    SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
  }
  return true;
}

bool SdlHost::create_gl(std::string* error) {
#if BLT2_PRESENT_GL
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
  if (std::getenv("BLT2_TEST_GLES3_FAIL") != nullptr) {
    *error = "BLT2_TEST_GLES3_FAIL";
    return false;
  }
  gles_attributes(3);
  if (octo_sdl_window_for_gl(window_) != 0) {
    *error = std::string("SDL_GL_LoadLibrary: ") + SDL_GetError();
    return false;
  }
#endif
  gl_ctx_ = SDL_GL_CreateContext(window_);
  if (gl_ctx_ == nullptr) {
#if BLT2_GL_SAME_WINDOW
    *error = std::string("SDL_GL_CreateContext (OpenGL ES 3.0): ") + SDL_GetError();
#else
    *error = std::string("SDL_GL_CreateContext (OpenGL 3.3 core): ") + SDL_GetError();
#endif
    return false;
  }
  if (SDL_GL_MakeCurrent(window_, gl_ctx_) != 0) {
    *error = std::string("SDL_GL_MakeCurrent: ") + SDL_GetError();
    return false;
  }
  return create_gl_objects(error);
#else
  *error = "this build has no GL present mode";
  return false;
#endif
}

bool SdlHost::create_gl_objects(std::string* error) {
#if BLT2_PRESENT_GL
  glapi::reset();   // [v3-upscale] a new context (a rebuilt window): load the entry points from it
  if (glapi::get() == nullptr) {
    *error = "OpenGL entry points missing (OpenGL 3.3 core needed)";
    return false;
  }
  gl_ = std::make_unique<GlDsPresenter>();
  if (!gl_->init(error)) return false;
  filters_ = std::make_unique<present::FilterChain>();
  if (const char* t = std::getenv("BLT2_XBRZ_TUNE"); t != nullptr && std::string(t) == "lut") {
    present::FilterTune ft;   // [MAC-60SLOW] test knob (XD-DESKAC): xBRZ's table scaler, pixel-identical to the 3.1 passes
    ft.lut = true;
    filters_->set_tune(ft);
    std::fprintf(stderr, "[host] xBRZ passes: %s (BLT2_XBRZ_TUNE)\n", present::describe(ft).c_str());
  }
  std::string ferr;
  if (!filters_->init(&ferr)) {
    filters_.reset();
#if !BLT2_RENDERER_GL
    *error = ferr;   // a soft build opens Gl mode only for the filters
    return false;
#else
    std::fprintf(stderr, "[host] display filters off: %s\n", ferr.c_str());
#endif
  }
  {
    const std::string gr = glapi::string(GL_RENDERER);
    if (!gr.empty()) gl_renderer_ = gr;   // [AND-15]
    // a software rasteriser cannot vsync for real: the UI loop caps itself at 60 Hz then (as the SDL software renderer)
    accelerated_ = gr.find("llvmpipe") == std::string::npos && gr.find("Software") == std::string::npos &&
                   gr.find("softpipe") == std::string::npos;
    std::fprintf(stderr, "[host] render driver: opengl (%s | %s)%s, video driver: %s%s\n", gr.c_str(),
                 glapi::string(GL_VERSION), accelerated_ ? "" : " (software)", SDL_GetCurrentVideoDriver(),
                 filters_ ? (filters_->timer_available() ? ", display filters + GPU timer" : ", display filters") : "");
  }
  return true;
#else
  *error = "this build has no GL present mode";
  return false;
#endif
}

void SdlHost::destroy_window_objects() {
#if BLT2_PRESENT_GL
  if (filters_) filters_->shutdown();
  filters_.reset();
  if (gl_) gl_->shutdown();
  gl_.reset();
  ds_tex_ = 0;
  if (gl_ctx_ != nullptr) SDL_GL_DeleteContext(gl_ctx_);
  gl_ctx_ = nullptr;
#endif
  for (auto& t : ds_) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = nullptr;
  }
  if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
  renderer_ = nullptr;
  if (window_ != nullptr) SDL_DestroyWindow(window_);
  window_ = nullptr;
  ds_valid_ = false;
}

bool SdlHost::init_imgui_backends() {
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) {
    if (!ImGui_ImplSDL2_InitForOpenGL(window_, gl_ctx_)) return false;
    // [AND-15] an OpenGL ES context (Android) takes the ES 3.00 shaders
    const bool es = std::string(glapi::string(GL_VERSION)).rfind("OpenGL ES", 0) == 0;
    if (!ImGui_ImplOpenGL3_Init(es ? "#version 300 es" : "#version 330 core")) return false;
  } else
#endif
  {
    if (!ImGui_ImplSDL2_InitForSDLRenderer(window_, renderer_)) return false;
    if (!ImGui_ImplSDLRenderer2_Init(renderer_)) return false;
  }
  backends_ = true;
  if (gamepad_mode_ < 0) set_gamepad_nav(1);
  else reapply_gamepad_nav();   // [v3-upscale] a rebuilt window: the mode the host had set
  return true;
}

void SdlHost::shutdown_imgui_backends() {
  if (!backends_) return;
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) ImGui_ImplOpenGL3_Shutdown();
  else
#endif
    ImGui_ImplSDLRenderer2_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  backends_ = false;
}

void SdlHost::close() {
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
  SDL_DelEventWatch(&SdlHost::app_event_watch, this);
#endif
  shutdown_imgui_backends();
  release_retired();
  drop_parked();
  destroy_window_objects();
}

bool SdlHost::reset_renderer(std::string* error) {
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl && window_ != nullptr) return reset_gl(error);
#endif
  if (mode_ != PresentMode::Renderer || window_ == nullptr) return true;
  shutdown_imgui_backends();
  for (auto& t : ds_) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = nullptr;
  }
  if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
  renderer_ = nullptr;
  ds_valid_ = false;
  const bool vsync = vsync_on_;
  vsync_applied_ = -1;
  if (!create_renderer(error)) return false;
  set_vsync(vsync);
  ++rebuilds_;
  update_metrics();
  if (!init_imgui_backends()) {
    *error = "ImGui SDL backends failed";
    return false;
  }
  return true;
}

#if BLT2_PRESENT_GL
// [AND-15] SDL_RENDER_DEVICE_RESET in the filter mode (Android: the EGL context was lost in the background; SDL made a new
// one current when the app came back): every GL object is gone. The presenter, the filter passes and the ImGui GL backend
// are made again on the context that is current now; the next upload brings the DS picture back. With the context still
// alive (the `render_reset` test verb) the same steps rebuild everything on it.
bool SdlHost::reset_gl(std::string* error) {
  shutdown_imgui_backends();
  if (filters_) filters_->shutdown();
  filters_.reset();
  if (gl_) gl_->shutdown();
  gl_.reset();
  ds_tex_ = 0;
  ds_valid_ = false;
  SDL_GLContext cur = SDL_GL_GetCurrentContext();
  if (cur != nullptr && cur != gl_ctx_) {
    if (gl_ctx_ != nullptr) SDL_GL_DeleteContext(gl_ctx_);
    gl_ctx_ = cur;
  }
  if (gl_ctx_ == nullptr || SDL_GL_MakeCurrent(window_, gl_ctx_) != 0) {
    *error = std::string("no GL context after the reset: ") + SDL_GetError();
    return false;
  }
  if (const glapi::Api* gl = glapi::get(); gl != nullptr) {
    for (int i = 0; i < 16 && gl->GetError() != GL_NO_ERROR; ++i) {   // the deletes of names the lost context had
    }
  }
  const bool vsync = vsync_on_;
  vsync_applied_ = -1;
  if (!create_gl_objects(error)) return false;
  set_vsync(vsync);
  ++rebuilds_;
  update_metrics();
  if (!init_imgui_backends()) {
    *error = "ImGui OpenGL backends failed";
    return false;
  }
  return true;
}
#endif

void SdlHost::update_metrics() {
  SDL_GetWindowSize(window_, &win_w_, &win_h_);
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) SDL_GL_GetDrawableSize(window_, &fb_w_, &fb_h_);   // Retina: the drawable in pixels
  else
#endif
    SDL_GetRendererOutputSize(renderer_, &fb_w_, &fb_h_);
  dpi_ = win_w_ > 0 ? float(fb_w_) / float(win_w_) : 1.0f;
  if (dpi_ <= 0) dpi_ = 1.0f;
  // [v3-upscale] the windowed geometry a present-mode switch restores
  if (fullscreen_ == FullscreenMode::Off &&
      (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) == 0) {
    SDL_GetWindowPosition(window_, &win_x_, &win_y_);
    windowed_w_ = win_w_;
    windowed_h_ = win_h_;
  }
}

bool SdlHost::focused() const { return window_ != nullptr && (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0; }

bool SdlHost::visible() const {
  return window_ != nullptr && (SDL_GetWindowFlags(window_) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) == 0;
}

WindowPresence SdlHost::presence(double now_s) {
  if (headless_) return WindowPresence{};
  return presence_.probe(window_, now_s);
}

UiWindow SdlHost::ui_window() const {
  UiWindow w;
  w.fb_w = fb_w_;
  w.fb_h = fb_h_;
  w.dpi_scale = dpi_;
  w.fullscreen = fullscreen_ != FullscreenMode::Off;
  w.focused = headless_ || focused();
  return w;
}

void SdlHost::scale_mouse_event(SDL_Event& e) const {
  if (dpi_ == 1.0f) return;
  if (e.type == SDL_MOUSEMOTION) {
    e.motion.x = int(float(e.motion.x) * dpi_);
    e.motion.y = int(float(e.motion.y) * dpi_);
    e.motion.xrel = int(float(e.motion.xrel) * dpi_);
    e.motion.yrel = int(float(e.motion.yrel) * dpi_);
  } else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
    e.button.x = int(float(e.button.x) * dpi_);
    e.button.y = int(float(e.button.y) * dpi_);
  }
}

void SdlHost::set_vsync(bool on) {
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) {
    if (gl_ctx_ == nullptr || vsync_applied_ == int(on)) return;
    vsync_applied_ = int(on);
    vsync_on_ = on;
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
    return;   // [Q-IOS5] iOS always shows a swapped frame at the display's next refresh; there is no switch
#endif
    if (SDL_GL_SetSwapInterval(on ? 1 : 0) != 0) {
      std::fprintf(stderr, "[host] vsync %s not available: %s\n", on ? "on" : "off", SDL_GetError());
    }
    return;
  }
#endif
  if (renderer_ == nullptr || vsync_applied_ == int(on)) return;
  vsync_applied_ = int(on);
  vsync_on_ = on;
  if (SDL_RenderSetVSync(renderer_, on ? 1 : 0) != 0) {
    std::fprintf(stderr, "[host] vsync %s not available: %s\n", on ? "on" : "off", SDL_GetError());
  }
}

bool SdlHost::vsync_effective() const {
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) {
    if (!(vsync_on_ && accelerated_) || headless_ || window_ == nullptr) return false;
    return (SDL_GetWindowFlags(window_) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) == 0;
  }
#endif
  return vsync_on_ && accelerated_;
}

bool SdlHost::set_fullscreen(FullscreenMode m) {
#if defined(__ANDROID__)
  (void)m;   // [AND-3] always full screen (create_window): a windowed style would bring the system bars back
  update_metrics();
  return true;
#endif
  Uint32 flags = 0;
  if (m == FullscreenMode::Borderless) flags = SDL_WINDOW_FULLSCREEN_DESKTOP;
  if (m == FullscreenMode::Exclusive) flags = SDL_WINDOW_FULLSCREEN;
  if (SDL_SetWindowFullscreen(window_, flags) != 0) {
    std::fprintf(stderr, "[host] fullscreen failed: %s\n", SDL_GetError());
    return false;
  }
  fullscreen_ = m;
  update_metrics();
  return true;
}

void SdlHost::set_window_size(int w_pt, int h_pt) {
  if (fullscreen_ != FullscreenMode::Off) set_fullscreen(FullscreenMode::Off);
  SDL_SetWindowSize(window_, std::max(kMinWinW, w_pt), std::max(kMinWinH, h_pt));   // [3.7 T-CILA6] never below the minimum
  update_metrics();
}

void SdlHost::set_gamepad_nav(int mode, const std::vector<SDL_GameController*>* only) {
  if (!backends_) return;
  if (only != nullptr) {
    std::vector<SDL_GameController*> list;
    if (mode == 1 && !only->empty()) list.push_back(only->front());
    if (mode == 2) list = *only;
    if (gamepad_manual_ && mode == gamepad_mode_ && list == gamepad_list_) return;
    gamepad_manual_ = true;
    gamepad_mode_ = mode;
    gamepad_list_ = std::move(list);
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, gamepad_list_.empty() ? nullptr : gamepad_list_.data(),
                                  int(gamepad_list_.size()));
    return;
  }
  if (!gamepad_manual_ && mode == gamepad_mode_) return;
  gamepad_manual_ = false;
  gamepad_list_.clear();
  gamepad_mode_ = mode;
  if (mode == 0) ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
  else if (mode == 1) ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoFirst);
  else ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoAll);
}

void SdlHost::reapply_gamepad_nav() {
  if (!backends_) return;
  if (gamepad_manual_) {
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, gamepad_list_.empty() ? nullptr : gamepad_list_.data(),
                                  int(gamepad_list_.size()));
  } else if (gamepad_mode_ == 0) {
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
  } else if (gamepad_mode_ == 1) {
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoFirst);
  } else {
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_AutoAll);
  }
}

void SdlHost::begin_ui_frame(float dt_s, bool requeue_cursor) {
#if BLT2_PRESENT_GL
  if (gl_off()) {
  } else if (mode_ == PresentMode::Gl) ImGui_ImplOpenGL3_NewFrame();
  else
#endif
    ImGui_ImplSDLRenderer2_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(float(fb_w_), float(fb_h_));   // framebuffer pixels: the UI's unit
  io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
  if (dt_s > 0) io.DeltaTime = dt_s;
  // HOST GOTCHA (ui_host): imgui_impl_sdl2's NewFrame re-queues the OS cursor position in window POINTS every frame
  // while focused, undoing the dpi scaling of the events. Queue the scaled position again, last, so it wins.
  if (requeue_cursor && !headless_ && SDL_GetMouseFocus() == window_) {
    int mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    io.AddMousePosEvent(float(mx) * dpi_, float(my) * dpi_);
  }
  ImGui::NewFrame();
}

void SdlHost::end_ui_frame(bool draw) {
  ImGui::Render();
  if (gl_off()) return;   // [Q-IOS5] ImGui keeps its texture requests until they are served
  if (!draw) {   // [at1-8] as the backends' RenderDrawData does first, without the geometry (the batch stays empty)
    ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr || dd->Textures == nullptr) return;
    for (ImTextureData* tex : *dd->Textures) {
      if (tex->Status == ImTextureStatus_OK) continue;
#if BLT2_PRESENT_GL
      if (mode_ == PresentMode::Gl) {
        ImGui_ImplOpenGL3_UpdateTexture(tex);
        continue;
      }
#endif
      ImGui_ImplSDLRenderer2_UpdateTexture(tex);
    }
    return;
  }
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) {
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    return;
  }
#endif
  ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer_);
}

void SdlHost::upload_ds(const uint32_t* top, const uint32_t* bottom) {
#if BLT2_PRESENT_GL
  if (gl_off()) return;
  if (mode_ == PresentMode::Gl) {
    if (gl_) gl_->upload(top, bottom);
    ds_tex_ = 0;
    if (top != nullptr && bottom != nullptr) ds_valid_ = true;
    return;
  }
#endif
  if (top != nullptr) SDL_UpdateTexture(ds_[0], nullptr, top, kDsW * int(sizeof(uint32_t)));
  if (bottom != nullptr) SDL_UpdateTexture(ds_[1], nullptr, bottom, kDsW * int(sizeof(uint32_t)));
  if (top != nullptr && bottom != nullptr) ds_valid_ = true;
}

#if BLT2_RENDERER_GL
void SdlHost::use_ds_texture(uint32_t gl_texture_array) {
  ds_tex_ = gl_texture_array;
  ds_valid_ = gl_texture_array != 0;
}
#endif

void SdlHost::clear() {
#if BLT2_PRESENT_GL
  if (gl_off()) return;
  if (mode_ == PresentMode::Gl) {
    const glapi::Api* gl = glapi::get();
    if (gl == nullptr) return;
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->Viewport(0, 0, fb_w_, fb_h_);
    gl->Disable(GL_SCISSOR_TEST);
    gl->ColorMask(1, 1, 1, 1);
    gl->ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl->Clear(GL_COLOR_BUFFER_BIT);
    return;
  }
#endif
  SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
  SDL_RenderClear(renderer_);
}

void SdlHost::poll_gpu_timer() {
#if BLT2_PRESENT_GL
  int64_t ns = 0;
  while (filters_ && filters_->take_gpu_ns(&ns)) timing_.gpu_ms = double(ns) / 1e6;
#endif
}

void SdlHost::draw_ds() {
  if (!ds_valid_ || gl_off()) return;
  const UiRect d = ds_rect();
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl) {
    if (!gl_) return;
    const UiRect a{d.x, d.y, d.w, d.h / 2};
    const UiRect b{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
    const uint64_t t0 = SDL_GetPerformanceCounter();
    bool drawn = false;
    if (filter_ != DisplayFilter::Standard && filters_) {
      filters_->set_test_repeat(gpu_load_);
      drawn = filters_->draw(filter_, ds_tex_ != 0 ? ds_tex_ : gl_->own_texture(), a, b, fb_w_, fb_h_, xbrz_scale_);
      timing_.xbrz_scale = filters_->last_scale();
      if (!drawn && filters_->build_failed() && !filter_build_failed_) {   // [CILA-MAC HQX-3] a shader that does not build
        filter_build_failed_ = true;
        filter_build_error_ = filters_->last_error();
      }
    }
    if (!drawn) gl_->draw(ds_tex_, a, b, fb_w_, fb_h_);
    timing_.draw_cpu_ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    poll_gpu_timer();
    return;
  }
#endif
  const SDL_Rect a{d.x, d.y, d.w, d.h / 2};
  const SDL_Rect b{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
  SDL_RenderCopy(renderer_, ds_[0], nullptr, &a);
  SDL_RenderCopy(renderer_, ds_[1], nullptr, &b);
}

void SdlHost::draw_ds_for_check() {
  if (!ds_valid_) {
    if (pattern_.empty()) make_pattern(&pattern_);
    upload_ds(pattern_.data(), pattern_.data() + size_t(kDsW) * kDsH);
  }
  draw_ds();
}

void SdlHost::present() {
#if BLT2_PRESENT_GL
  if (gl_off()) return;
  if (mode_ == PresentMode::Gl) {
    if (const glapi::Api* gl = gpu_finish_ ? glapi::get() : nullptr; gl != nullptr) {   // [Q-IOS5]
      const uint64_t t0 = SDL_GetPerformanceCounter();
      gl->Finish();
      timing_.finish_ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    } else {
      timing_.finish_ms = -1;
    }
    SDL_GL_SwapWindow(window_);
    return;
  }
#endif
  SDL_RenderPresent(renderer_);
}

bool SdlHost::screenshot(const std::string& path, std::string* error) {
#if BLT2_PRESENT_GL
  if (gl_off()) {
    *error = "the app is hidden";
    return false;
  }
  if (mode_ == PresentMode::Gl) {
    std::vector<uint8_t> px;
    if (!glrb::read_window(fb_w_, fb_h_, &px)) {
      *error = "glReadPixels of the back buffer failed";
      return false;
    }
    if (!write_png_rgba(path, fb_w_, fb_h_, px.data())) {
      *error = "cannot write " + path;
      return false;
    }
    return true;
  }
#endif
  std::vector<uint8_t> px(size_t(fb_w_) * size_t(fb_h_) * 4);
  if (SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_RGBA32, px.data(), fb_w_ * 4) != 0) {
    *error = std::string("SDL_RenderReadPixels: ") + SDL_GetError();
    return false;
  }
  if (!write_png_rgba(path, fb_w_, fb_h_, px.data())) {
    *error = "cannot write " + path;
    return false;
  }
  return true;
}

// ───────────────────────────── [v3-upscale] present mode and display filter ─────────────────────────────

bool SdlHost::take_filter_build_failed(std::string* why) {
  if (!filter_build_failed_) return false;
  filter_build_failed_ = false;
  if (why != nullptr) *why = filter_build_error_;
  return true;
}

void SdlHost::set_display_filter(DisplayFilter f, int xbrz_scale) {
  filter_build_failed_ = false;
  filter_ = f;
  xbrz_scale_ = xbrz_scale;
  timing_.gpu_ms = -1;
  if (f != DisplayFilter::Xbrz) timing_.xbrz_scale = 0;
}

#if BLT2_GL_SAME_WINDOW
void SdlHost::destroy_gl_objects() {
  if (filters_) filters_->shutdown();
  filters_.reset();
  if (gl_) gl_->shutdown();
  gl_.reset();
  ds_tex_ = 0;
#if !defined(__ANDROID__)
  if (gl_ctx_ != nullptr) octo_ios_view_changes();   // SDL takes the context's view away with it
#endif
  if (gl_ctx_ != nullptr) SDL_GL_DeleteContext(gl_ctx_);
  gl_ctx_ = nullptr;
}

// [AND-15] Android has one SDL window (SDL refuses a second): the present mode changes on it. Renderer -> Gl: the SDL
// renderer (and its context) goes, an OpenGL ES 3.0 context is made on the same surface; Gl -> Renderer the other way.
// The ImGui backends follow; the window, its size and the immersive full screen stay. If the ES 3.0 context cannot be made
// the renderer comes back and the filters are greyed from then on (filters_possible).
// [3.7 Q-IOS5] iOS the same way: SDL's Metal renderer and its view go, SDL's OpenGL ES view takes their place in the same window, and back.
bool SdlHost::switch_mode_same_window(PresentMode m, std::string* error) {
  const bool had_backends = backends_;
  const bool vsync = vsync_on_;
  const PresentMode old_mode = mode_;
  shutdown_imgui_backends();
  destroy_gl_objects();
  for (auto& t : ds_) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = nullptr;
  }
  if (renderer_ != nullptr) SDL_DestroyRenderer(renderer_);
  renderer_ = nullptr;
  ds_valid_ = false;
  mode_ = m;
#if !defined(__ANDROID__)
  octo_ios_view_changes();
#endif
  bool ok = m == PresentMode::Gl ? create_gl(error) : create_renderer(error);
  if (!ok && m == PresentMode::Gl) {
    std::fprintf(stderr, "[host] display filter: GL present mode not available (%s); standard presenter\n", error->c_str());
    if (gl_ctx_ == nullptr) gles3_failed_ = true;   // the context itself: no ES 3.0 here (a shader failure keeps it possible)
    destroy_gl_objects();
    mode_ = PresentMode::Renderer;
    std::string e2;
    if (!create_renderer(&e2)) {
      std::fprintf(stderr, "[host] FATAL: the renderer could not be made again: %s\n", e2.c_str());
      std::abort();   // no way to draw: nothing the player could do
    }
  }
  probe_gles();
#if !defined(__ANDROID__)
  octo_ios_view_changed();   // the new view inside the safe area before its first frame
#endif
  ++rebuilds_;
  if (had_backends) init_imgui_backends();
  vsync_applied_ = -1;
  set_vsync(vsync);
  update_metrics();
  std::fprintf(stderr, "[host] present mode %s -> %s (same window, %dx%d px)\n", old_mode == PresentMode::Gl ? "gl" : "renderer",
               mode_ == PresentMode::Gl ? "gl" : "renderer", fb_w_, fb_h_);
  return ok;
}
#endif

// [3.7 Q-IOS5] iOS: the system's notices reach SDL's event watchers at the moment they happen (between two frames, on the main thread).
// Hidden: what was sent to the GPU is finished and the context is put away, so that no call, ours or SDL's, can reach the GPU; back: it is
// current again before the next frame.
static void hide_gl_view([[maybe_unused]] bool on) {
#if BLT2_GL_SAME_WINDOW && !defined(__ANDROID__)
  octo_ios_gl_hidden(on);
#endif
}

int SDLCALL SdlHost::app_event_watch(void* self, SDL_Event* e) {
  if (e->type == SDL_APP_DIDENTERBACKGROUND) static_cast<SdlHost*>(self)->suspend_gl(true);
  if (e->type == SDL_APP_WILLENTERFOREGROUND || e->type == SDL_APP_DIDENTERFOREGROUND) static_cast<SdlHost*>(self)->suspend_gl(false);
  return 0;
}

void SdlHost::suspend_gl(bool on) {
  if (gl_suspended_ == on) return;
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl && gl_ctx_ != nullptr) {
    if (on) {
      if (const glapi::Api* gl = glapi::get(); gl != nullptr) gl->Finish();
      SDL_GL_MakeCurrent(window_, nullptr);
      hide_gl_view(true);
    } else if (SDL_GL_MakeCurrent(window_, gl_ctx_) != 0) {
      std::fprintf(stderr, "[host] the filter mode's context did not come back: %s\n", SDL_GetError());
    }
    std::fprintf(stderr, "[host] display filter: OpenGL ES %s\n", on ? "put away (the app is hidden)" : "current again");
  }
#endif
  gl_suspended_ = on;
  if (!on) hide_gl_view(false);
}

// ───────────────────────────── [3.7 Y-OYUNFILTRE] the Gl mode prepared before a match ─────────────────────────────

uint8_t SdlHost::warm_current(uint8_t filters) {
#if BLT2_PRESENT_GL
  if (!gl_ || !filters_ || gl_off()) return filters;
  int fw = 0, fh = 0;
  SDL_GL_GetDrawableSize(window_, &fw, &fh);
  const UiRect d = default_ds_rect(fw, fh);
  if (!ds_valid_) {   // any two screens: the next frame's upload replaces them (ds_valid_ stays false: nothing of it is shown)
    if (pattern_.empty()) make_pattern(&pattern_);
    gl_->upload(pattern_.data(), pattern_.data() + size_t(kDsW) * kDsH);
  }
  const uint8_t bad = filters_->warm(filters, ds_tex_ != 0 ? ds_tex_ : gl_->own_texture(), UiRect{d.x, d.y, d.w, d.h / 2},
                                     UiRect{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2}, fw, fh, xbrz_scale_);
  gl_->draw(0, UiRect{d.x, d.y, d.w, d.h / 2}, UiRect{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2}, fw, fh);   // Standart's own program too
  return bad;
#else
  return filters;
#endif
}

uint8_t SdlHost::warm_filters(uint8_t filters, double* ms) {
  const uint64_t t0 = SDL_GetPerformanceCounter();
  const uint8_t bad = mode_ == PresentMode::Gl ? warm_current(filters) : filters;
  if (ms != nullptr) *ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
  return bad;
}

bool SdlHost::gl_parked() const {
#if BLT2_PRESENT_GL
  return parked_ != nullptr;
#else
  return false;
#endif
}

bool SdlHost::park_gl(uint8_t filters, double* ms, std::string* error) {
  if (ms != nullptr) *ms = 0;
#if BLT2_PRESENT_GL && !BLT2_RENDERER_GL && !BLT2_GL_SAME_WINDOW
  if (mode_ == PresentMode::Gl) return true;
  if (!filters_possible()) {
    *error = "no GL with this video driver (dummy / headless)";
    return false;
  }
  const uint64_t t0 = SDL_GetPerformanceCounter();
  // the creation code below works on the members: the live Renderer window steps aside meanwhile
  SDL_Window* const window = std::exchange(window_, nullptr);
  const uint32_t window_id = window_id_;
  const bool accelerated = accelerated_, ds_valid = std::exchange(ds_valid_, false);
  bool ok = true;
  if (parked_) {   // made before an earlier match and not used since: the window may have another size now
    window_ = parked_->window;
    gl_ctx_ = parked_->ctx;
    gl_ = std::move(parked_->gl);
    filters_ = std::move(parked_->filters);
    accelerated_ = parked_->accelerated;
    SDL_SetWindowSize(window_, windowed_w_, windowed_h_);
    ok = SDL_GL_MakeCurrent(window_, gl_ctx_) == 0;
    if (!ok) *error = std::string("SDL_GL_MakeCurrent: ") + SDL_GetError();
  } else {
    parked_ = std::make_unique<ParkedGl>();
    Geometry g;
    g.x = win_x_;
    g.y = win_y_;
    g.w = windowed_w_;
    g.h = windowed_h_;
    g.hidden = true;
    ok = create_window(g, true, error) && create_gl(error);
  }
  if (ok) {
    const uint8_t bad = warm_current(filters);
    if (bad != 0) std::fprintf(stderr, "[host] display filters: 0x%02x did not build beside the window\n", unsigned(bad));
    SDL_GL_SetSwapInterval(0);
  }
  parked_->window = std::exchange(window_, window);
  parked_->ctx = std::exchange(gl_ctx_, nullptr);
  parked_->gl = std::move(gl_);
  parked_->filters = std::move(filters_);
  parked_->accelerated = accelerated_;
  window_id_ = window_id;
  accelerated_ = accelerated;
  ds_valid_ = ds_valid;
  if (!ok) drop_parked();
  if (ms != nullptr) *ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
  return ok;
#else
  (void)filters;
  *error = "this build does not prepare a second window";
  return false;
#endif
}

void SdlHost::drop_parked() {
#if BLT2_PRESENT_GL
  if (!parked_) return;
  if (parked_->ctx != nullptr && SDL_GL_MakeCurrent(parked_->window, parked_->ctx) == 0) {   // GL names belong to their own context
    if (parked_->filters) parked_->filters->shutdown();
    if (parked_->gl) parked_->gl->shutdown();
  }
  if (parked_->ctx != nullptr) SDL_GL_DeleteContext(parked_->ctx);
  if (parked_->window != nullptr) SDL_DestroyWindow(parked_->window);
  parked_.reset();
  if (mode_ == PresentMode::Gl && gl_ctx_ != nullptr) {
    SDL_GL_MakeCurrent(window_, gl_ctx_);
    glapi::reset();
  }
#endif
}

void SdlHost::release_retired() {
  for (SDL_Texture*& t : retired_.ds) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = nullptr;
  }
  if (retired_.renderer != nullptr) SDL_DestroyRenderer(retired_.renderer);
  retired_.renderer = nullptr;
  if (retired_.window == nullptr) return;
  SDL_DestroyWindow(retired_.window);
  retired_.window = nullptr;
#if BLT2_PRESENT_GL
  if (mode_ == PresentMode::Gl && gl_ctx_ != nullptr) SDL_GL_MakeCurrent(window_, gl_ctx_);
#endif
}

// Renderer -> Gl with the window made by park_gl: no context, program or window is created here.
bool SdlHost::show_parked(std::string* error) {
#if BLT2_PRESENT_GL
  release_retired();
  const bool had_backends = backends_, vsync = vsync_on_;
  const bool was_minimized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
  const FullscreenMode fs = fullscreen_;
  if (SDL_GL_MakeCurrent(parked_->window, parked_->ctx) != 0) {
    *error = std::string("SDL_GL_MakeCurrent: ") + SDL_GetError();
    drop_parked();
    return false;
  }
  shutdown_imgui_backends();
  retired_.window = window_;
  retired_.renderer = renderer_;
  retired_.ds[0] = ds_[0];
  retired_.ds[1] = ds_[1];
  renderer_ = nullptr;
  ds_[0] = ds_[1] = nullptr;
  ds_valid_ = false;
  window_ = parked_->window;
  window_id_ = SDL_GetWindowID(window_);
  gl_ctx_ = parked_->ctx;
  gl_ = std::move(parked_->gl);
  filters_ = std::move(parked_->filters);
  accelerated_ = parked_->accelerated;
  parked_.reset();
  mode_ = PresentMode::Gl;
  fullscreen_ = FullscreenMode::Off;
  SDL_SetWindowSize(window_, windowed_w_, windowed_h_);
  SDL_SetWindowPosition(window_, win_x_, win_y_);
  if (!headless_) {
    SDL_ShowWindow(window_);
    if (fs != FullscreenMode::Off) set_fullscreen(fs);
    SDL_RaiseWindow(window_);
    SDL_HideWindow(retired_.window);
    if (was_minimized) SDL_MinimizeWindow(window_);
  }
  if (had_backends) init_imgui_backends();
  vsync_applied_ = -1;
  set_vsync(vsync);
  ++rebuilds_;
  update_metrics();
  return true;
#else
  *error = "this build has no GL present mode";
  return false;
#endif
}

bool SdlHost::set_present_mode(PresentMode m, std::string* error) {
  if (m == mode_) return true;
  const uint64_t t_switch0 = SDL_GetPerformanceCounter();   // [Y-OYUNFILTRE]
  auto switch_ms = [this, t_switch0] {
    last_switch_ms_ = double(SDL_GetPerformanceCounter() - t_switch0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    return last_switch_ms_;
  };
  if (m == PresentMode::Gl && gl_parked() && show_parked(error)) {
    std::fprintf(stderr, "[host] present mode renderer -> gl (the window prepared before the match, %dx%d pt, %.1f ms)\n", win_w_, win_h_, switch_ms());
    return true;
  }
#if BLT2_RENDERER_GL
  (void)switch_ms;
  *error = "a BLT2_RENDERER=gl build has only the GL present mode";
  return false;
#else
  if (m == PresentMode::Gl && !filters_possible()) {
    *error = "no GL with this video driver (dummy / headless)";
    return false;
  }
#if BLT2_GL_SAME_WINDOW
  const bool same_window_ok = switch_mode_same_window(m, error);
  (void)switch_ms();
  return same_window_ok;
#endif
  release_retired();   // [Y-OYUNFILTRE]
  Geometry g;
  g.x = win_x_;
  g.y = win_y_;
  g.w = windowed_w_;
  g.h = windowed_h_;
  g.fullscreen = fullscreen_;
  g.hidden = headless_;
  const bool had_backends = backends_;
  const bool vsync = vsync_on_;
  const PresentMode old_mode = mode_;
  const bool was_minimized = (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;   // a new window opens restored
  // 1. the old backend objects go with the old renderer / context; fullscreen is left on the old window first (macOS:
  //    its own Space), so the new window opens where a window belongs
  shutdown_imgui_backends();
  if (fullscreen_ != FullscreenMode::Off) SDL_SetWindowFullscreen(window_, 0);
  fullscreen_ = FullscreenMode::Off;
#if BLT2_PRESENT_GL
  if (filters_) filters_->shutdown();   // GL objects need their own context current: before any other context exists
  filters_.reset();
  if (gl_) gl_->shutdown();
  gl_.reset();
  ds_tex_ = 0;
  SDL_GLContext old_ctx = gl_ctx_;
  gl_ctx_ = nullptr;
#endif
  // 2. the new window before the old one goes: the process never has zero windows
  SDL_Window* old_window = window_;
  SDL_Renderer* old_renderer = renderer_;
  SDL_Texture* old_tex[2] = {ds_[0], ds_[1]};
  window_ = nullptr;
  renderer_ = nullptr;
  ds_[0] = ds_[1] = nullptr;
  ds_valid_ = false;
  mode_ = m;
  bool ok = create_window(g, m == PresentMode::Gl, error) && (m == PresentMode::Gl ? create_gl(error) : create_renderer(error));
  if (!ok && m == PresentMode::Gl) {
    std::fprintf(stderr, "[host] display filter: GL present mode not available (%s); standard presenter\n", error->c_str());
    destroy_window_objects();
    mode_ = PresentMode::Renderer;
    std::string e2;
    if (!create_window(g, false, &e2) || !create_renderer(&e2)) {
      std::fprintf(stderr, "[host] FATAL: the window could not be rebuilt: %s\n", e2.c_str());
      std::abort();   // no window left: nothing the player could do
    }
  }
  // 3. the old window objects
  for (SDL_Texture* t : old_tex) {
    if (t != nullptr) SDL_DestroyTexture(t);
  }
  if (old_renderer != nullptr) SDL_DestroyRenderer(old_renderer);
#if BLT2_PRESENT_GL
  if (old_ctx != nullptr) SDL_GL_DeleteContext(old_ctx);
  if (mode_ == PresentMode::Gl && gl_ctx_ != nullptr) SDL_GL_MakeCurrent(window_, gl_ctx_);
#endif
  if (old_window != nullptr) SDL_DestroyWindow(old_window);
  ++rebuilds_;
  if (had_backends) init_imgui_backends();
  vsync_applied_ = -1;
  set_vsync(vsync);
  if (g.fullscreen != FullscreenMode::Off) set_fullscreen(g.fullscreen);
  if (was_minimized) SDL_MinimizeWindow(window_);   // e.g. a session that ends while minimised returns to the Renderer
  update_metrics();
  std::fprintf(stderr, "[host] present mode %s -> %s (window rebuilt, %dx%d pt, %.1f ms)\n", old_mode == PresentMode::Gl ? "gl" : "renderer",
               mode_ == PresentMode::Gl ? "gl" : "renderer", win_w_, win_h_, switch_ms());
  return ok;
#endif
}

}  // namespace blt2::host
