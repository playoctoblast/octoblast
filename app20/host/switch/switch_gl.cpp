// app20/host/switch/switch_gl.cpp -- see switch_gl.h (SW-2D S2 on the Switch, BLT2_RENDERER=gl only).
#include "frontend/glad/glad.h"   // the core tree's glad, before anything that could include a GL header

#include "switch_gl.h"

#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_sdl2.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace blt2::switch_host::gl {

namespace {

using clk = std::chrono::steady_clock;

double ms_since(clk::time_point t0) { return std::chrono::duration<double, std::milli>(clk::now() - t0).count(); }

const char* gl_text(unsigned name) {
  using GetString = const unsigned char* (*)(unsigned);
  const auto get = reinterpret_cast<GetString>(SDL_GL_GetProcAddress("glGetString"));
  const unsigned char* s = get != nullptr ? get(name) : nullptr;
  return s != nullptr ? reinterpret_cast<const char*>(s) : "";
}

constexpr unsigned kGlVendor = 0x1F00, kGlRenderer = 0x1F01, kGlVersion = 0x1F02, kGlslVersion = 0x8B8C;
constexpr unsigned kTimeElapsed = 0x88BF, kQueryResult = 0x8866, kQueryResultAvailable = 0x8867, kGpuDisjoint = 0x8FBB;

// "OpenGL ES 3.2 Mesa ..." -> 3, 2 (0, 0 when it is not an ES string)
void es_version(const char* v, int* major, int* minor) {
  *major = *minor = 0;
  if (std::strncmp(v, "OpenGL ES ", 10) == 0) std::sscanf(v + 10, "%d.%d", major, minor);
}

bool try_profile(const char* title, int w, int h, Uint32 flags, bool es, SDL_Window** window, SDL_GLContext* ctx,
                 std::string* why) {
  SDL_GL_ResetAttributes();
  if (es) {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
  } else {
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  }
  // no depth/stencil: the core renders into its own framebuffers, the window shows the DS quads and the UI
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
  *window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags | SDL_WINDOW_OPENGL);
  if (*window == nullptr) {
    *why = std::string("SDL_CreateWindow: ") + SDL_GetError();
    return false;
  }
  *ctx = SDL_GL_CreateContext(*window);
  if (*ctx == nullptr || SDL_GL_MakeCurrent(*window, *ctx) != 0) {
    *why = std::string("SDL_GL_CreateContext: ") + SDL_GetError();
  } else {
    const char* v = gl_text(kGlVersion);
    const bool got_es = std::strncmp(v, "OpenGL ES", 9) == 0;
    int major = 0, minor = 0;
    es_version(v, &major, &minor);
    if (got_es != es) {
      *why = std::string("asked for ") + (es ? "OpenGL ES" : "desktop OpenGL") + ", got \"" + v + "\"";
    } else if (es && (major < 3 || (major == 3 && minor < 1))) {
      *why = std::string("\"") + v + "\": the GL 2D renderer needs OpenGL ES 3.1 or newer (uniform buffers via glad)";
    } else {
      return true;
    }
  }
  if (*ctx != nullptr) SDL_GL_DeleteContext(*ctx);
  *ctx = nullptr;
  SDL_DestroyWindow(*window);
  *window = nullptr;
  return false;
}

// glad 0.1 reads "OpenGL ES 3.2" like desktop GL 3.2, so the entry points that OpenGL ES 3.0 has in its core but desktop
// GL only from 3.3 on stay null: the sampler objects (imgui_impl_opengl3 uses them on ES3: HasBindSampler) and
// glVertexAttribDivisor. The core's GL 2D renderer uses none of them. Measured on Mesa ES 3.2 (app20/tests/gl_es_present):
// without this, ImGui_ImplOpenGL3_CreateDeviceObjects calls a null glGenSamplers.
void load_es3_gaps() {
  auto fill = [](auto& fn, const char* name) {
    if (fn == nullptr) fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(SDL_GL_GetProcAddress(name));
  };
  fill(glad_glGenSamplers, "glGenSamplers");
  fill(glad_glDeleteSamplers, "glDeleteSamplers");
  fill(glad_glIsSampler, "glIsSampler");
  fill(glad_glBindSampler, "glBindSampler");
  fill(glad_glSamplerParameteri, "glSamplerParameteri");
  fill(glad_glSamplerParameteriv, "glSamplerParameteriv");
  fill(glad_glSamplerParameterf, "glSamplerParameterf");
  fill(glad_glSamplerParameterfv, "glSamplerParameterfv");
  fill(glad_glGetSamplerParameteriv, "glGetSamplerParameteriv");
  fill(glad_glGetSamplerParameterfv, "glGetSamplerParameterfv");
  fill(glad_glVertexAttribDivisor, "glVertexAttribDivisor");
}

}  // namespace

Profile profile_from_text(const char* s) {
  if (s == nullptr) return Profile::Auto;
  if (std::strcmp(s, "core") == 0) return Profile::Core;
  if (std::strcmp(s, "es") == 0) return Profile::Es;
  return Profile::Auto;
}

bool open_window(const char* title, int w, int h, Uint32 flags, Profile profile, SDL_Window** window,
                 SDL_GLContext* ctx, ContextInfo* info, std::string* error) {
  const clk::time_point t0 = clk::now();
  *window = nullptr;
  *ctx = nullptr;
  std::string why_core, why_es;
  bool ok = false;
  if (profile != Profile::Es) ok = try_profile(title, w, h, flags, false, window, ctx, &why_core);
  if (!ok && profile != Profile::Core) ok = try_profile(title, w, h, flags, true, window, ctx, &why_es);
  if (!ok) {
    *error = "no OpenGL context for the GL renderer:";
    if (!why_core.empty()) *error += " desktop 3.3 core: " + why_core + ";";
    if (!why_es.empty()) *error += " ES 3.2: " + why_es + ";";
    return false;
  }
  if (SDL_GL_SetSwapInterval(1) != 0) {
    std::fprintf(stderr, "[switch][gl] swap interval 1 not available: %s\n", SDL_GetError());
  }
  info->version = gl_text(kGlVersion);
  info->renderer = gl_text(kGlRenderer);
  info->vendor = gl_text(kGlVendor);
  info->glsl = gl_text(kGlslVersion);
  info->es = std::strncmp(info->version.c_str(), "OpenGL ES", 9) == 0;
  info->create_ms = ms_since(t0);
  if (!why_core.empty()) std::fprintf(stderr, "[switch][gl] desktop OpenGL 3.3 core refused (%s); using ES\n", why_core.c_str());
  return true;
}

const char* imgui_glsl_version(bool es) { return es ? "#version 300 es" : "#version 330 core"; }

bool init_imgui(SDL_Window* window, SDL_GLContext ctx, bool es, double* ms, std::string* error) {
  const clk::time_point t0 = clk::now();
  if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress)) == 0) {
    *error = "gladLoadGLLoader failed (no current context?)";
    return false;
  }
  if (es) load_es3_gaps();
  if (!ImGui_ImplSDL2_InitForOpenGL(window, ctx)) {
    *error = "ImGui_ImplSDL2_InitForOpenGL failed";
    return false;
  }
  if (!ImGui_ImplOpenGL3_Init(imgui_glsl_version(es))) {
    ImGui_ImplSDL2_Shutdown();
    *error = std::string("ImGui_ImplOpenGL3_Init(\"") + imgui_glsl_version(es) + "\") failed";
    return false;
  }
  if (ms != nullptr) *ms = ms_since(t0);
  return true;
}

void shutdown_imgui() {
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
}

void clear(int fb_w, int fb_h, uint8_t r, uint8_t g, uint8_t b) {
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, fb_w, fb_h);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(float(r) / 255.0f, float(g) / 255.0f, float(b) / 255.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

// ── GpuTimer ─────────────────────────────────────────────────────────────────────────────────────────────────────

bool GpuTimer::init(bool es) {
  shutdown();
  es_ = es;
  const char* sfx = "";
  if (es) {
    if (!SDL_GL_ExtensionSupported("GL_EXT_disjoint_timer_query")) return false;
    sfx = "EXT";
  }
  auto load = [sfx](const char* base) {
    const std::string name = std::string(base) + sfx;
    return SDL_GL_GetProcAddress(name.c_str());
  };
  gen_ = reinterpret_cast<void (*)(int, unsigned*)>(load("glGenQueries"));
  del_ = reinterpret_cast<void (*)(int, const unsigned*)>(load("glDeleteQueries"));
  beginq_ = reinterpret_cast<void (*)(unsigned, unsigned)>(load("glBeginQuery"));
  endq_ = reinterpret_cast<void (*)(unsigned)>(load("glEndQuery"));
  getuiv_ = reinterpret_cast<void (*)(unsigned, unsigned, unsigned*)>(load("glGetQueryObjectuiv"));
  getui64v_ = reinterpret_cast<void (*)(unsigned, unsigned, uint64_t*)>(load("glGetQueryObjectui64v"));
  getiv_ = reinterpret_cast<void (*)(unsigned, int*)>(SDL_GL_GetProcAddress("glGetIntegerv"));
  if (!gen_ || !del_ || !beginq_ || !endq_ || !getuiv_ || !getui64v_ || !getiv_) return false;
  gen_(kRing, q_);
  head_ = count_ = 0;
  open_ = false;
  ok_ = true;
  return true;
}

void GpuTimer::shutdown() {
  if (ok_) {
    if (open_) endq_(kTimeElapsed);
    del_(kRing, q_);
  }
  ok_ = open_ = false;
  head_ = count_ = 0;
}

void GpuTimer::begin(uint64_t tag) {
  if (!ok_ || open_ || count_ == kRing) return;   // every query still in flight: this frame goes untimed
  const int i = (head_ + count_) % kRing;
  tags_[i] = tag;
  beginq_(kTimeElapsed, q_[i]);
  open_ = true;
}

void GpuTimer::end() {
  if (!ok_ || !open_) return;
  endq_(kTimeElapsed);
  open_ = false;
  ++count_;
}

bool GpuTimer::take(uint64_t* tag, int64_t* ns) {
  if (!ok_ || count_ == 0) return false;
  if (es_) {
    int disjoint = 0;
    getiv_(kGpuDisjoint, &disjoint);
    if (disjoint != 0) {   // the GPU clock jumped: every pending result is meaningless
      head_ = (head_ + count_) % kRing;
      count_ = 0;
      return false;
    }
  }
  unsigned avail = 0;
  getuiv_(q_[head_], kQueryResultAvailable, &avail);
  if (avail == 0) return false;
  uint64_t v = 0;
  getui64v_(q_[head_], kQueryResult, &v);
  *tag = tags_[head_];
  *ns = int64_t(v);
  head_ = (head_ + 1) % kRing;
  --count_;
  return true;
}

// ── UpscaleProbe ─────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

const char* const kProbeVs = R"(void main() {
  vec2 c = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);
}
)";

// A cost proxy, not a filter of any project: (2r+1)^2 texelFetch taps around the source texel of each output pixel, each
// weighted by distance and luma and compared with the centre (the shape of an edge-aware scaler's inner loop), plus a
// CRT-like scanline/mask term. Loops with a uniform bound, integer addressing only (GLSL 330 core and GLSL ES 3.00).
const char* const kProbeFs = R"(uniform sampler2DArray uSrc;
uniform int uScale;
uniform int uRadius;
out vec4 oColor;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  int h = 192 * uScale;
  int layer = p.y >= h ? 1 : 0;
  ivec2 q = ivec2(p.x, p.y - layer * h) / uScale;
  vec3 centre = texelFetch(uSrc, ivec3(q, layer), 0).rgb;
  float cl = dot(centre, vec3(0.299, 0.587, 0.114));
  vec3 acc = vec3(0.0);
  float wsum = 0.0;
  for (int dy = -uRadius; dy <= uRadius; ++dy) {
    for (int dx = -uRadius; dx <= uRadius; ++dx) {
      ivec2 t = clamp(q + ivec2(dx, dy), ivec2(0, 0), ivec2(255, 191));
      vec3 c = texelFetch(uSrc, ivec3(t, layer), 0).rgb;
      float l = dot(c, vec3(0.299, 0.587, 0.114));
      float w = (1.0 / (1.0 + float(dx * dx + dy * dy))) * (abs(l - cl) < 0.125 ? 1.0 : 0.25);
      acc += c * w;
      wsum += w;
    }
  }
  int sub = (p.x % uScale) + (p.y % uScale);
  float scan = 0.85 + 0.15 * float(sub & 1);
  oColor = vec4(acc / wsum * scan, 1.0);
}
)";

unsigned probe_shader(unsigned kind, const char* prefix, const char* body, std::string* error) {
  const unsigned s = glCreateShader(kind);
  const char* const src[2] = {prefix, body};
  glShaderSource(s, 2, src, nullptr);
  glCompileShader(s);
  int ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024] = {};
    glGetShaderInfoLog(s, int(sizeof log), nullptr, log);
    *error = std::string("upscale probe shader: ") + log;
    glDeleteShader(s);
    return 0;
  }
  return s;
}

}  // namespace

bool UpscaleProbe::init(bool es, int scale, int taps, std::string* error) {
  shutdown();
  scale_ = scale == 3 ? 3 : 2;
  taps_ = taps == 25 ? 25 : 9;
  const char* prefix = es ? "#version 300 es\nprecision highp float;\nprecision highp int;\n"
                            "precision highp sampler2DArray;\n"
                          : "#version 330 core\n";
  const unsigned vs = probe_shader(GL_VERTEX_SHADER, prefix, kProbeVs, error);
  const unsigned fs = vs ? probe_shader(GL_FRAGMENT_SHADER, prefix, kProbeFs, error) : 0;
  if (fs == 0) {
    if (vs) glDeleteShader(vs);
    return false;
  }
  program_ = glCreateProgram();
  glAttachShader(program_, vs);
  glAttachShader(program_, fs);
  glLinkProgram(program_);
  glDeleteShader(vs);
  glDeleteShader(fs);
  int ok = 0;
  glGetProgramiv(program_, GL_LINK_STATUS, &ok);
  if (!ok) {
    *error = "upscale probe: link failed";
    shutdown();
    return false;
  }
  u_src_ = glGetUniformLocation(program_, "uSrc");
  u_scale_ = glGetUniformLocation(program_, "uScale");
  u_radius_ = glGetUniformLocation(program_, "uRadius");
  glGenVertexArrays(1, &vao_);
  glGenTextures(1, &tex_);
  glBindTexture(GL_TEXTURE_2D, tex_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256 * scale_, 384 * scale_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glBindTexture(GL_TEXTURE_2D, 0);
  glGenFramebuffers(1, &fbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_, 0);
  const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (!complete || glGetError() != GL_NO_ERROR) {
    *error = "upscale probe: framebuffer incomplete or GL error";
    shutdown();
    return false;
  }
  return true;
}

void UpscaleProbe::shutdown() {
  if (fbo_) glDeleteFramebuffers(1, &fbo_);
  if (tex_) glDeleteTextures(1, &tex_);
  if (vao_) glDeleteVertexArrays(1, &vao_);
  if (program_) glDeleteProgram(program_);
  fbo_ = tex_ = vao_ = program_ = 0;
}

void UpscaleProbe::run(unsigned src_tex_array) {
  if (program_ == 0 || src_tex_array == 0) return;
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glViewport(0, 0, 256 * scale_, 384 * scale_);
  glDisable(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_STENCIL_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(program_);
  glBindVertexArray(vao_);
  glActiveTexture(GL_TEXTURE0);
  glBindSampler(0, 0);
  glBindTexture(GL_TEXTURE_2D_ARRAY, src_tex_array);
  glUniform1i(u_src_, 0);
  glUniform1i(u_scale_, scale_);
  glUniform1i(u_radius_, taps_ == 25 ? 2 : 1);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
  glBindVertexArray(0);
  glUseProgram(0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

}  // namespace blt2::switch_host::gl
