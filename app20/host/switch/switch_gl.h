// app20/host/switch/switch_gl.h -- the OpenGL side of the Switch host (SW-2D S2 on the Switch, BLT2_RENDERER=gl only;
// docs/SW2D_S2_SWITCH.md, docs/SW2D_DESIGN.md 5).
//
// One SDL window with one OpenGL context, made current once on the thread that runs the host loop and the session
// (main_switch.cpp's main thread) and never recreated: HOME, applets and focus changes leave it alone. It is shared by
// the melonDS GL 2D renderer (the session's gl_attach finds it current), the DS presenter (host/desktop/gl_present.*)
// and imgui_impl_opengl3.
//
// No libnx in here: app20/tests/gl_es_present runs this file on Mesa (desktop GL 3.3 core and OpenGL ES 3.2 through
// EGL), so the context choice, the ImGui loader set-up and the timer queries are checked off the console too.
#pragma once

#include <SDL.h>

#include <cstdint>
#include <string>

namespace blt2::switch_host::gl {

enum class Profile { Auto, Core, Es };

struct ContextInfo {
  bool es = false;             // the context is OpenGL ES (GL_VERSION starts with "OpenGL ES")
  std::string version, renderer, vendor, glsl;
  double create_ms = 0;        // window + context
};

// Creates `*window` with an OpenGL context current on this thread and swap interval 1. Profile::Auto tries desktop
// OpenGL 3.3 core first (switch-mesa/nouveau offers it; the core's shaders and the presenter are GLSL 330 core there),
// then OpenGL ES 3.2. ES asks for 3.2, not 3.0: the core's glad 0.1 reads an ES version like a desktop one and loads the
// uniform-buffer entry points the GL 2D renderer needs only from "3.1" up (docs/SW2D_DESIGN.md, S2 status, KI-4); an
// ES context below 3.1 is refused here rather than failing later in GLRenderer::Init. The window is created again for
// the second try because SDL's EGL back end picks the config (OpenGL or OpenGL ES bit) when it makes the surface.
bool open_window(const char* title, int w, int h, Uint32 flags, Profile profile, SDL_Window** window,
                 SDL_GLContext* ctx, ContextInfo* info, std::string* error);

// "Auto" | "core" | "es" (a test knob's text) -> Profile; anything else is Auto.
Profile profile_from_text(const char* s);

// The GLSL version line for imgui_impl_opengl3: "#version 330 core", or "#version 300 es" on an ES context.
const char* imgui_glsl_version(bool es);

// Loads the core tree's glad from the current context (gladLoadGLLoader + SDL_GL_GetProcAddress) and starts
// imgui_impl_sdl2 (InitForOpenGL) + imgui_impl_opengl3 with imgui_glsl_version(es). On the Switch imgui_impl_opengl3 is
// built with IMGUI_IMPL_OPENGL_LOADER_CUSTOM over that glad (its own loader needs dlopen, which Horizon does not have).
// Call after ui::init (it makes the ImGui context). `ms` = the time spent (the backend compiles its program lazily, in
// the first ImGui_ImplOpenGL3_NewFrame: see first_frame_ms in the host's log).
bool init_imgui(SDL_Window* window, SDL_GLContext ctx, bool es, double* ms, std::string* error);
void shutdown_imgui();

// The default framebuffer of the drawable cleared to an opaque colour (the soft host's SDL_RenderClear): binds
// framebuffer 0 and sets the viewport and colour mask itself, since the core leaves its own state behind.
void clear(int fb_w, int fb_h, uint8_t r, uint8_t g, uint8_t b);

// GPU time of one frame's GL work with timer queries (desktop GL 3.3 GL_TIME_ELAPSED, or GL_EXT_disjoint_timer_query
// on ES). Never waits for the GPU: a frame's time comes back some frames later through take(). Test builds only
// (the perf knob); a context without timer queries reports available() == false and the log column is -1.
class GpuTimer {
 public:
  bool init(bool es);
  void shutdown();
  bool available() const { return ok_; }
  void begin(uint64_t tag);   // tag = the caller's frame index
  void end();
  // One finished frame: true with its tag and nanoseconds (a disjoint ES period drops the pending results).
  bool take(uint64_t* tag, int64_t* ns);

 private:
  static constexpr int kRing = 8;
  bool ok_ = false, es_ = false, open_ = false;
  unsigned q_[kRing] = {};
  uint64_t tags_[kRing] = {};
  int head_ = 0, count_ = 0;   // pending queries: q_[(head_ + i) % kRing], i < count_
  void (*gen_)(int, unsigned*) = nullptr;
  void (*del_)(int, const unsigned*) = nullptr;
  void (*beginq_)(unsigned, unsigned) = nullptr;
  void (*endq_)(unsigned) = nullptr;
  void (*getuiv_)(unsigned, unsigned, unsigned*) = nullptr;
  void (*getui64v_)(unsigned, unsigned, uint64_t*) = nullptr;
  void (*getiv_)(unsigned, int*) = nullptr;
};

// The upscaling-filter cost probe (SW-2D S3, test NROs only: tokens "up2x"/"up3x" + "crt"/"xbrz" in the NRO name). One
// extra pass per frame renders both DS screens, stacked, at 2x or 3x (512x768 / 768x1152 pixels) into an offscreen
// texture with 9 ("crt") or 25 ("xbrz") texelFetch taps per output pixel plus some per-tap arithmetic: a COST PROXY for
// ruling 48's v3 filters (a CRT shader, an xBRZ-class scaler), written here from scratch, not those filters. The result is
// never shown; the picture the player sees is unchanged. Its GPU time is the perf log's probe_us column.
class UpscaleProbe {
 public:
  bool init(bool es, int scale, int taps, std::string* error);
  void shutdown();
  bool ready() const { return program_ != 0; }
  // Reads layers 0 and 1 of `src_tex_array` (the GL renderer's output); leaves framebuffer 0, no program, no vertex
  // array and no texture bound.
  void run(unsigned src_tex_array);
  int scale() const { return scale_; }
  int taps() const { return taps_; }

 private:
  unsigned program_ = 0, vao_ = 0, fbo_ = 0, tex_ = 0;
  int scale_ = 2, taps_ = 9, u_src_ = -1, u_scale_ = -1, u_radius_ = -1;
};

}  // namespace blt2::switch_host::gl
