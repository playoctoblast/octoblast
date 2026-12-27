// app20/host/switch/gl_standard.cpp -- see gl_standard.h ([v3.1 PRES34], the soft Switch build's GL present mode).
#include "gl_standard.h"

#include <SDL.h>

#include <cstring>

#include "session/gl_api.h"
#include "session/gl_consts.h"   // enum values only; calls go through blt2::glapi (as gl_present.cpp)

#ifndef GL_LINEAR
#define GL_LINEAR 0x2601
#endif
#ifndef GL_TRIANGLES
#define GL_TRIANGLES 0x0004
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif

namespace blt2::switch_host::glstd {

namespace {

// The version line follows the context (gl_present.cpp's rule): desktop GL 3.3 core or OpenGL ES 3.x.
const char* const kPrefixCore = "#version 330 core\n";
const char* const kPrefixEs =
    "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2DArray;\n";

// SDL_RenderCopy's geometry (SDL 2.28 SDL_render.c, a copy queued as geometry): the corners TL, TR, BR, BL, the
// triangles (TL, TR, BR) and (TL, BR, BL), texture coordinates (0,0) (1,0) (1,1) (0,1). From gl_VertexID, no buffer.
const char* const kVs = R"(uniform vec4 uRect;   // left, top, right, bottom in NDC
out vec2 vUv;
void main() {
  int k = gl_VertexID < 3 ? gl_VertexID : (gl_VertexID == 3 ? 0 : gl_VertexID - 2);   // 0 1 2 0 2 3
  vec2 c = vec2((k == 1 || k == 2) ? 1.0 : 0.0, k >= 2 ? 1.0 : 0.0);
  vUv = c;
  gl_Position = vec4(mix(uRect.x, uRect.z, c.x), mix(uRect.y, uRect.w, c.y), 0.0, 1.0);
}
)";

// the bound sampler object filters (NEAREST or LINEAR, CLAMP_TO_EDGE: the SDL texture's scale mode); opaque, as an
// SDL_RenderCopy of the core's 0xFF-alpha pixels
const char* const kFs = R"(uniform sampler2DArray uTex;
uniform int uLayer;
in vec2 vUv;
out vec4 oColor;
void main() {
  oColor = vec4(texture(uTex, vec3(vUv, float(uLayer))).rgb, 1.0);
}
)";

unsigned compile(const glapi::Api* gl, unsigned kind, const char* prefix, const char* body, std::string* error) {
  const unsigned s = gl->CreateShader(kind);
  const char* const src[2] = {prefix, body};
  gl->ShaderSource(s, 2, src, nullptr);
  gl->CompileShader(s);
  int ok = 0;
  gl->GetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024] = {};
    gl->GetShaderInfoLog(s, int(sizeof log), nullptr, log);
    *error = std::string("Standart shader: ") + log;
    gl->DeleteShader(s);
    return 0;
  }
  return s;
}

}  // namespace

bool StandardDraw::init(std::string* error) {
  shutdown();
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr) {
    *error = "GL entry points not available (no current context?)";
    return false;
  }
  // sampler objects: desktop GL 3.3 core and OpenGL ES 3.0 both have them; app20's table has only glBindSampler
  gen_samplers_ = reinterpret_cast<void (*)(int, unsigned*)>(SDL_GL_GetProcAddress("glGenSamplers"));
  del_samplers_ = reinterpret_cast<void (*)(int, const unsigned*)>(SDL_GL_GetProcAddress("glDeleteSamplers"));
  sampler_i_ = reinterpret_cast<void (*)(unsigned, unsigned, int)>(SDL_GL_GetProcAddress("glSamplerParameteri"));
  flush_ = reinterpret_cast<void (*)()>(SDL_GL_GetProcAddress("glFlush"));   // [v3.1 CILA3] may be null: early_flush() does nothing
  if (gen_samplers_ == nullptr || del_samplers_ == nullptr || sampler_i_ == nullptr || gl->BindSampler == nullptr) {
    *error = "no sampler objects (glGenSamplers / glSamplerParameteri / glBindSampler)";
    return false;
  }
  const char* const version = glapi::string(GL_VERSION);
  const char* const prefix = std::strncmp(version, "OpenGL ES", 9) == 0 ? kPrefixEs : kPrefixCore;
  const unsigned vs = compile(gl, GL_VERTEX_SHADER, prefix, kVs, error);
  if (vs == 0) return false;
  const unsigned fs = compile(gl, GL_FRAGMENT_SHADER, prefix, kFs, error);
  if (fs == 0) {
    gl->DeleteShader(vs);
    return false;
  }
  program_ = gl->CreateProgram();
  gl->AttachShader(program_, vs);
  gl->AttachShader(program_, fs);
  gl->LinkProgram(program_);
  gl->DeleteShader(vs);
  gl->DeleteShader(fs);
  int ok = 0;
  gl->GetProgramiv(program_, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[1024] = {};
    gl->GetProgramInfoLog(program_, int(sizeof log), nullptr, log);
    *error = std::string("Standart program: ") + log;
    gl->DeleteProgram(program_);
    program_ = 0;
    return false;
  }
  u_rect_ = gl->GetUniformLocation(program_, "uRect");
  u_tex_ = gl->GetUniformLocation(program_, "uTex");
  u_layer_ = gl->GetUniformLocation(program_, "uLayer");
  gl->GenVertexArrays(1, &vao_);
  unsigned s[2] = {0, 0};
  gen_samplers_(2, s);
  nearest_ = s[0];
  linear_ = s[1];
  for (int i = 0; i < 2; ++i) {
    if (s[i] == 0) continue;
    const int filter = i == 0 ? GL_NEAREST : GL_LINEAR;
    sampler_i_(s[i], GL_TEXTURE_MIN_FILTER, filter);
    sampler_i_(s[i], GL_TEXTURE_MAG_FILTER, filter);
    sampler_i_(s[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    sampler_i_(s[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    sampler_i_(s[i], GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
  }
  if (gl->GetError() != GL_NO_ERROR || vao_ == 0 || !ready()) {
    *error = "Standart: GL error while creating the vertex array / samplers";
    shutdown();
    return false;
  }
  return true;
}

void StandardDraw::shutdown() {
  const glapi::Api* gl = glapi::get();
  if (gl != nullptr) {
    const unsigned s[2] = {nearest_, linear_};
    if ((s[0] != 0 || s[1] != 0) && del_samplers_ != nullptr) del_samplers_(2, s);   // 0 names are ignored
    if (vao_ != 0) gl->DeleteVertexArrays(1, &vao_);
    if (program_ != 0) gl->DeleteProgram(program_);
  }
  nearest_ = linear_ = vao_ = program_ = 0;
}

void StandardDraw::early_flush() const {   // [v3.1 CILA3]
  if (flush_ != nullptr) flush_();
}

void StandardDraw::draw_rect(const UiRect& r, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  const float l = 2.0f * float(r.x) / float(fb_w) - 1.0f;
  const float rr = 2.0f * float(r.x + r.w) / float(fb_w) - 1.0f;
  const float t = 1.0f - 2.0f * float(r.y) / float(fb_h);
  const float b = 1.0f - 2.0f * float(r.y + r.h) / float(fb_h);
  gl->Uniform4f(u_rect_, l, t, rr, b);
  gl->DrawArrays(GL_TRIANGLES, 0, 6);
}

void StandardDraw::draw(uint32_t tex_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h, bool linear,
                        uint32_t fbo) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || !ready() || tex_array == 0 || fb_w <= 0 || fb_h <= 0) return;
  gl->BindFramebuffer(GL_FRAMEBUFFER, fbo);
  gl->Viewport(0, 0, fb_w, fb_h);
  gl->Disable(GL_BLEND);
  gl->Disable(GL_SCISSOR_TEST);
  gl->Disable(GL_DEPTH_TEST);
  gl->Disable(GL_STENCIL_TEST);
  gl->Disable(GL_CULL_FACE);
  gl->ColorMask(1, 1, 1, 1);
  gl->UseProgram(program_);
  gl->BindVertexArray(vao_);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindSampler(0, linear ? linear_ : nearest_);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, tex_array);
  gl->Uniform1i(u_tex_, 0);
  gl->Uniform1i(u_layer_, 0);
  draw_rect(a, fb_w, fb_h);
  gl->Uniform1i(u_layer_, 1);
  draw_rect(b, fb_w, fb_h);
  gl->BindSampler(0, 0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->BindVertexArray(0);
  gl->UseProgram(0);
}

}  // namespace blt2::switch_host::glstd
