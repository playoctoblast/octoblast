// app20/host/desktop/gl_present.cpp -- see gl_present.h (SW-2D S2, BLT2_RENDERER=gl only; desktop and Switch hosts).
#include "host/desktop/gl_present.h"

#include "session/gl_api.h"

#include "session/gl_consts.h"   // enum values only; calls go through blt2::glapi

#include <cstring>
#include <vector>

namespace blt2::host {

namespace {

constexpr int kDsW = 256, kDsH = 192;

// The version line is chosen at run time from the context (the core's rule, OpenGLSupport.cpp ShaderPrefix): desktop GL
// 3.3 core gets "#version 330 core", OpenGL ES 3.x (the Switch when it has no desktop context, the Linux GLES test) gets
// "#version 300 es" + highp defaults. The bodies below are GLSL 330 core and GLSL ES 3.00 alike (gl_VertexID, integer
// math, texelFetch on a sampler2DArray), so desktop builds compile exactly the text they compiled before.
const char* const kPrefixCore = "#version 330 core\n";
const char* const kPrefixEs =
    "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2DArray;\n";

// the quad comes from gl_VertexID, no vertex buffer
const char* const kVs = R"(uniform vec4 uRect;   // left, top, right, bottom in NDC
void main() {
  vec2 c = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  gl_Position = vec4(mix(uRect.x, uRect.z, c.x), mix(uRect.y, uRect.w, c.y), 0.0, 1.0);
}
)";

// Nearest sampling in integers: the texel of framebuffer pixel p (from the rect's top-left corner) is
// floor((p + 0.5) * 256 / w), exactly, with texelFetch. Interpolated texture coordinates would leave the texel-edge
// ties of a non-integer scale (pixel centres that fall exactly on a texel edge, e.g. 1366x690: two columns) to each
// GPU's rounding; this picks the same texel on every GPU and driver.
const char* const kFs = R"(uniform sampler2DArray uTex;
uniform int uLayer;
uniform int uSolid;
uniform vec4 uColor;
uniform ivec4 uDst;   // x, y (from the top), w, h of the destination rect in framebuffer pixels
uniform int uFbH;     // framebuffer height (gl_FragCoord.y counts from the bottom)
out vec4 oColor;
void main() {
  if (uSolid != 0) { oColor = uColor; return; }
  ivec2 p = ivec2(int(gl_FragCoord.x) - uDst.x, (uFbH - 1 - int(gl_FragCoord.y)) - uDst.y);
  ivec2 t = ivec2(((2 * p.x + 1) * 256) / (2 * uDst.z), ((2 * p.y + 1) * 192) / (2 * uDst.w));
  t = clamp(t, ivec2(0, 0), ivec2(255, 191));
  oColor = vec4(texelFetch(uTex, ivec3(t, uLayer), 0).rgb, 1.0);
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
    *error = std::string("DS presenter shader: ") + log;
    gl->DeleteShader(s);
    return 0;
  }
  return s;
}

}  // namespace

bool GlDsPresenter::init(std::string* error) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr) {
    *error = "GL entry points not available (no current context?)";
    return false;
  }
  const char* const version = glapi::string(GL_VERSION);
  es_ = std::strncmp(version, "OpenGL ES", 9) == 0;
  const char* const prefix = es_ ? kPrefixEs : kPrefixCore;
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
    *error = std::string("DS presenter program: ") + log;
    gl->DeleteProgram(program_);
    program_ = 0;
    return false;
  }
  u_rect_ = gl->GetUniformLocation(program_, "uRect");
  u_tex_ = gl->GetUniformLocation(program_, "uTex");
  u_layer_ = gl->GetUniformLocation(program_, "uLayer");
  u_color_ = gl->GetUniformLocation(program_, "uColor");
  u_solid_ = gl->GetUniformLocation(program_, "uSolid");
  u_dst_ = gl->GetUniformLocation(program_, "uDst");
  u_fbh_ = gl->GetUniformLocation(program_, "uFbH");
  gl->GenVertexArrays(1, &vao_);

  int prev_tex = 0;
  gl->GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prev_tex);
  gl->GenTextures(1, &own_tex_);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, own_tex_);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  const std::vector<uint32_t> black(size_t(kDsW) * kDsH * 2, 0xFF000000u);   // the same bytes as BGRA and as RGBA
  gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, kDsW, kDsH, 2, 0, es_ ? GL_RGBA : GL_BGRA, GL_UNSIGNED_BYTE,
                 black.data());
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, unsigned(prev_tex));
  if (gl->GetError() != GL_NO_ERROR || vao_ == 0 || own_tex_ == 0) {
    *error = "DS presenter: GL error while creating the vertex array / texture";
    shutdown();
    return false;
  }
  return true;
}

void GlDsPresenter::shutdown() {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr) return;
  if (own_tex_ != 0) gl->DeleteTextures(1, &own_tex_);
  if (vao_ != 0) gl->DeleteVertexArrays(1, &vao_);
  if (program_ != 0) gl->DeleteProgram(program_);
  own_tex_ = vao_ = program_ = 0;
}

void GlDsPresenter::upload(const uint32_t* top, const uint32_t* bottom) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || own_tex_ == 0) return;
  int prev_tex = 0, prev_align = 4, prev_row = 0;
  gl->GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prev_tex);
  gl->GetIntegerv(GL_UNPACK_ALIGNMENT, &prev_align);
  gl->GetIntegerv(GL_UNPACK_ROW_LENGTH, &prev_row);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, own_tex_);
  gl->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
  gl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  // 0xAARRGGBB words are B,G,R,A bytes in memory (little endian): desktop GL takes them as GL_BGRA. OpenGL ES 3.0 has
  // no GL_BGRA upload into an array texture: the words are swizzled to R,G,B,A bytes first (only CPU-pixel sessions
  // upload: the stub session, ui_host and the GLES test; the GL renderer's output is drawn without an upload).
  const uint32_t* layers[2] = {top, bottom};
  for (int layer = 0; layer < 2; ++layer) {
    const uint32_t* px = layers[layer];
    if (px == nullptr) continue;
    if (es_) {
      swizzle_.resize(size_t(kDsW) * kDsH);
      for (size_t i = 0; i < swizzle_.size(); ++i) {
        const uint32_t w = px[i];
        swizzle_[i] = (w & 0xFF00FF00u) | ((w >> 16) & 0xFFu) | ((w & 0xFFu) << 16);
      }
      px = swizzle_.data();
    }
    gl->TexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, layer, kDsW, kDsH, 1, es_ ? GL_RGBA : GL_BGRA, GL_UNSIGNED_BYTE, px);
  }
  gl->PixelStorei(GL_UNPACK_ALIGNMENT, prev_align);
  gl->PixelStorei(GL_UNPACK_ROW_LENGTH, prev_row);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, unsigned(prev_tex));
}

void GlDsPresenter::quad(const UiRect& r, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  gl->Uniform4i(u_dst_, r.x, r.y, r.w > 0 ? r.w : 1, r.h > 0 ? r.h : 1);
  gl->Uniform1i(u_fbh_, fb_h);
  const float l = 2.0f * float(r.x) / float(fb_w) - 1.0f;
  const float rr = 2.0f * float(r.x + r.w) / float(fb_w) - 1.0f;
  const float t = 1.0f - 2.0f * float(r.y) / float(fb_h);
  const float b = 1.0f - 2.0f * float(r.y + r.h) / float(fb_h);
  gl->Uniform4f(u_rect_, l, t, rr, b);
  gl->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void GlDsPresenter::draw(uint32_t tex_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || program_ == 0 || fb_w <= 0 || fb_h <= 0) return;
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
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
  gl->BindSampler(0, 0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, tex_array != 0 ? tex_array : own_tex_);
  gl->Uniform1i(u_tex_, 0);
  gl->Uniform1i(u_solid_, 0);
  gl->Uniform1i(u_layer_, 0);
  quad(a, fb_w, fb_h);
  gl->Uniform1i(u_layer_, 1);
  quad(b, fb_w, fb_h);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->BindVertexArray(0);
  gl->UseProgram(0);
}

void GlDsPresenter::fill(const UiRect& r, uint32_t rgb, uint8_t alpha, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || program_ == 0 || fb_w <= 0 || fb_h <= 0) return;
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
  gl->Viewport(0, 0, fb_w, fb_h);
  gl->Disable(GL_SCISSOR_TEST);
  gl->Enable(GL_BLEND);
  gl->BlendEquation(GL_FUNC_ADD);
  gl->BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  gl->UseProgram(program_);
  gl->BindVertexArray(vao_);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, own_tex_);   // the sampler is unused here, but must see a complete texture
  gl->Uniform1i(u_tex_, 0);
  gl->Uniform1i(u_solid_, 1);
  gl->Uniform4f(u_color_, float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f,
                float(alpha) / 255.0f);
  quad(r, fb_w, fb_h);
  gl->Disable(GL_BLEND);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->BindVertexArray(0);
  gl->UseProgram(0);
}

}  // namespace blt2::host
