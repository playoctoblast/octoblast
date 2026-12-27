// app20/session/gl_api.cpp -- see session/gl_api.h and session/gl_readback.h (SW-2D S2, BLT2_RENDERER=gl only).
#include "session/gl_api.h"
#include "session/gl_readback.h"

#include <SDL.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IOS
#include <SDL_syswm.h>
#endif
#endif

#include "session/gl_consts.h"   // the GL enum values; every call goes through the table

#include <atomic>
#include <cstdio>
#include <cstring>

namespace blt2::glapi {

namespace {
Api g_api;
bool g_loaded = false;
bool g_reported = false;

template <typename F>
bool load_one(F& fn, const char* name, bool* ok) {
  fn = reinterpret_cast<F>(SDL_GL_GetProcAddress(name));
  if (fn == nullptr) {
    std::fprintf(stderr, "[gl] entry point %s missing\n", name);
    *ok = false;
  }
  return fn != nullptr;
}

#if defined(__APPLE__) && TARGET_OS_IOS
// [3.7 Q-IOS5] an iOS view has no framebuffer 0: SDL draws the screen through a framebuffer object of its own. The callers (presenter, filter
// passes, readback) keep saying "framebuffer 0" / "the back buffer" as on every other platform; the two calls are translated here.
unsigned g_window_fb = 0;
decltype(Api::BindFramebuffer) g_bind_framebuffer = nullptr;
decltype(Api::ReadBuffer) g_read_buffer = nullptr;

void ios_bind_framebuffer(unsigned target, unsigned fb) { g_bind_framebuffer(target, fb == 0 ? g_window_fb : fb); }
void ios_read_buffer(unsigned mode) { g_read_buffer(mode == GL_BACK ? GL_COLOR_ATTACHMENT0 : mode); }

bool ios_window_framebuffer(Api* a) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  SDL_Window* w = SDL_GL_GetCurrentWindow();
  if (w == nullptr || !SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_UIKIT || info.info.uikit.framebuffer == 0) return false;
  g_window_fb = info.info.uikit.framebuffer;
  g_bind_framebuffer = a->BindFramebuffer;
  g_read_buffer = a->ReadBuffer;
  a->BindFramebuffer = ios_bind_framebuffer;
  a->ReadBuffer = ios_read_buffer;
  return true;
}
#endif
}  // namespace

const Api* get() {
  if (g_loaded) return &g_api;
  if (SDL_GL_GetCurrentContext() == nullptr) {
    if (!g_reported) std::fprintf(stderr, "[gl] no current GL context: app20's GL entry points are not loaded\n");
    g_reported = true;
    return nullptr;
  }
  bool ok = true;
  Api a;
#define BLT2_LOAD(member, name) load_one(a.member, name, &ok)
  BLT2_LOAD(GetError, "glGetError");
  BLT2_LOAD(GetString, "glGetString");
  BLT2_LOAD(GetIntegerv, "glGetIntegerv");
  BLT2_LOAD(Enable, "glEnable");
  BLT2_LOAD(Disable, "glDisable");
  BLT2_LOAD(BlendFuncSeparate, "glBlendFuncSeparate");
  BLT2_LOAD(BlendEquation, "glBlendEquation");
  BLT2_LOAD(Viewport, "glViewport");
  BLT2_LOAD(Scissor, "glScissor");
  BLT2_LOAD(ColorMask, "glColorMask");
  BLT2_LOAD(ClearColor, "glClearColor");
  BLT2_LOAD(Clear, "glClear");
  BLT2_LOAD(PixelStorei, "glPixelStorei");
  BLT2_LOAD(ReadPixels, "glReadPixels");
  BLT2_LOAD(ReadBuffer, "glReadBuffer");
  BLT2_LOAD(Finish, "glFinish");
  BLT2_LOAD(GenTextures, "glGenTextures");
  BLT2_LOAD(DeleteTextures, "glDeleteTextures");
  BLT2_LOAD(BindTexture, "glBindTexture");
  BLT2_LOAD(ActiveTexture, "glActiveTexture");
  BLT2_LOAD(TexParameteri, "glTexParameteri");
  BLT2_LOAD(TexImage3D, "glTexImage3D");
  BLT2_LOAD(TexSubImage3D, "glTexSubImage3D");
  BLT2_LOAD(BindSampler, "glBindSampler");
  BLT2_LOAD(GenFramebuffers, "glGenFramebuffers");
  BLT2_LOAD(DeleteFramebuffers, "glDeleteFramebuffers");
  BLT2_LOAD(BindFramebuffer, "glBindFramebuffer");
  BLT2_LOAD(FramebufferTextureLayer, "glFramebufferTextureLayer");
  BLT2_LOAD(CheckFramebufferStatus, "glCheckFramebufferStatus");
  BLT2_LOAD(CreateShader, "glCreateShader");
  BLT2_LOAD(ShaderSource, "glShaderSource");
  BLT2_LOAD(CompileShader, "glCompileShader");
  BLT2_LOAD(GetShaderiv, "glGetShaderiv");
  BLT2_LOAD(GetShaderInfoLog, "glGetShaderInfoLog");
  BLT2_LOAD(DeleteShader, "glDeleteShader");
  BLT2_LOAD(CreateProgram, "glCreateProgram");
  BLT2_LOAD(AttachShader, "glAttachShader");
  BLT2_LOAD(LinkProgram, "glLinkProgram");
  BLT2_LOAD(GetProgramiv, "glGetProgramiv");
  BLT2_LOAD(GetProgramInfoLog, "glGetProgramInfoLog");
  BLT2_LOAD(DeleteProgram, "glDeleteProgram");
  BLT2_LOAD(UseProgram, "glUseProgram");
  BLT2_LOAD(GetUniformLocation, "glGetUniformLocation");
  BLT2_LOAD(Uniform1i, "glUniform1i");
  BLT2_LOAD(Uniform4i, "glUniform4i");
  BLT2_LOAD(Uniform4f, "glUniform4f");
  BLT2_LOAD(GenVertexArrays, "glGenVertexArrays");
  BLT2_LOAD(DeleteVertexArrays, "glDeleteVertexArrays");
  BLT2_LOAD(BindVertexArray, "glBindVertexArray");
  BLT2_LOAD(DrawArrays, "glDrawArrays");
#undef BLT2_LOAD
  if (!ok) {
    g_reported = true;
    return nullptr;
  }
#if defined(__APPLE__) && TARGET_OS_IOS
  if (!ios_window_framebuffer(&a)) {
    std::fprintf(stderr, "[gl] the view's framebuffer is unknown\n");
    g_reported = true;
    return nullptr;
  }
#endif
  g_api = a;
  g_loaded = true;
  return &g_api;
}

void reset() {
  g_loaded = false;
  g_reported = false;
  g_api = Api();
}

const char* string(unsigned int name) {
  const Api* gl = get();
  if (gl == nullptr) return "";
  const unsigned char* s = gl->GetString(name);
  return s != nullptr ? reinterpret_cast<const char*>(s) : "";
}

}  // namespace blt2::glapi

namespace blt2::glrb {

namespace {
std::atomic<uint64_t> g_readbacks{0};
constexpr int kW = 256, kH = 192;
// errors left by earlier calls (the core, ImGui) must not be blamed on the readback
void drain_errors(const glapi::Api* gl) {
  for (int i = 0; i < 16 && gl->GetError() != GL_NO_ERROR; ++i) {
  }
}
}  // namespace

uint64_t readback_count() { return g_readbacks.load(); }

bool read_ds_screens(uint32_t tex_array, uint32_t* top, uint32_t* bottom) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || tex_array == 0 || top == nullptr || bottom == nullptr) return false;
  ++g_readbacks;
  drain_errors(gl);
  int prev_read_fb = 0, prev_read_buf = 0, prev_pack_align = 4, prev_pack_row = 0;
  gl->GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fb);
  gl->GetIntegerv(GL_READ_BUFFER, &prev_read_buf);
  gl->GetIntegerv(GL_PACK_ALIGNMENT, &prev_pack_align);
  gl->GetIntegerv(GL_PACK_ROW_LENGTH, &prev_pack_row);
  unsigned int fb = 0;
  gl->GenFramebuffers(1, &fb);
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, fb);
  gl->PixelStorei(GL_PACK_ALIGNMENT, 4);
  gl->PixelStorei(GL_PACK_ROW_LENGTH, 0);
  static thread_local std::vector<uint8_t> rgba;
  rgba.resize(size_t(kW) * kH * 4);
  bool ok = true;
  for (int layer = 0; layer < 2 && ok; ++layer) {
    gl->FramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex_array, 0, layer);
    gl->ReadBuffer(GL_COLOR_ATTACHMENT0);
    if (gl->CheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      ok = false;
      break;
    }
    gl->ReadPixels(0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    uint32_t* dst = layer == 0 ? top : bottom;
    // the same conversion as the core's own CPU-framebuffer path (GLRenderer::GetFramebuffers): opaque 0xAARRGGBB
    for (size_t i = 0; i < size_t(kW) * kH; ++i) {
      const uint8_t* p = &rgba[i * 4];
      dst[i] = 0xFF000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
    }
  }
  gl->FramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0);
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, unsigned(prev_read_fb));
  gl->DeleteFramebuffers(1, &fb);
  gl->ReadBuffer(unsigned(prev_read_buf));
  gl->PixelStorei(GL_PACK_ALIGNMENT, prev_pack_align);
  gl->PixelStorei(GL_PACK_ROW_LENGTH, prev_pack_row);
  if (gl->GetError() != GL_NO_ERROR) ok = false;
  return ok;
}

bool read_window(int w, int h, std::vector<uint8_t>* rgba) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || w <= 0 || h <= 0 || rgba == nullptr) return false;
  ++g_readbacks;
  drain_errors(gl);
  int prev_read_fb = 0, prev_read_buf = 0, prev_pack_align = 4, prev_pack_row = 0;
  gl->GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fb);
  gl->GetIntegerv(GL_READ_BUFFER, &prev_read_buf);
  gl->GetIntegerv(GL_PACK_ALIGNMENT, &prev_pack_align);
  gl->GetIntegerv(GL_PACK_ROW_LENGTH, &prev_pack_row);
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  gl->ReadBuffer(GL_BACK);
  gl->PixelStorei(GL_PACK_ALIGNMENT, 4);
  gl->PixelStorei(GL_PACK_ROW_LENGTH, 0);
  std::vector<uint8_t> raw(size_t(w) * size_t(h) * 4);
  gl->ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
  gl->BindFramebuffer(GL_READ_FRAMEBUFFER, unsigned(prev_read_fb));
  gl->ReadBuffer(unsigned(prev_read_buf));
  gl->PixelStorei(GL_PACK_ALIGNMENT, prev_pack_align);
  gl->PixelStorei(GL_PACK_ROW_LENGTH, prev_pack_row);
  if (gl->GetError() != GL_NO_ERROR) return false;
  rgba->resize(raw.size());
  const size_t row = size_t(w) * 4;
  for (int y = 0; y < h; ++y) {
    std::memcpy(rgba->data() + size_t(y) * row, raw.data() + size_t(h - 1 - y) * row, row);
    uint8_t* r = rgba->data() + size_t(y) * row;
    for (int x = 0; x < w; ++x) r[size_t(x) * 4 + 3] = 255;
  }
  return true;
}

}  // namespace blt2::glrb
