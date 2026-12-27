// app20/present/filter_chain.cpp -- see filter_chain.h (V3-UPSCALE).
#include "present/filter_chain.h"

#include <SDL.h>   // SDL_GL_GetProcAddress (timer queries only)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "present/hqx.h"
#include "present/pass_prof.h"
#include "present/xbrz.h"
#include "session/gl_api.h"
#include "session/gl_consts.h"   // enum values only; calls go through blt2::glapi

namespace blt2::present {

namespace {

constexpr int kDsW = 256, kDsH = 192;
constexpr int kInfoW = kDsW + 1, kInfoH = kDsH + 1;   // kernel results for F = (-1..255, -1..191)
constexpr unsigned kGlLinear = 0x2601, kGlTimeElapsed = 0x88BF, kGlQueryResult = 0x8866, kGlQueryResultAvailable = 0x8867;
constexpr unsigned kGlGpuDisjoint = 0x8FBB;   // [AND-15] GL_GPU_DISJOINT_EXT

const char* const kPrefixCore = "#version 330 core\n";
const char* const kPrefixEs =
    "#version 300 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2DArray;\n";

// the quad from gl_VertexID (as gl_present.cpp), uRect = left, top, right, bottom in NDC
const char* const kVs = R"(uniform vec4 uRect;
void main() {
  vec2 c = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  gl_Position = vec4(mix(uRect.x, uRect.z, c.x), mix(uRect.y, uRect.w, c.y), 0.0, 1.0);
}
)";

// xBRZ colour helpers (present/xbrz.h; the same arithmetic as xbrz_cpu): colours as 0..255 integers
const char* const kXbrzCommon = R"(uniform sampler2DArray uSrc;
uniform int uLayer;
ivec3 px(ivec2 p) {
  p = clamp(p, ivec2(0, 0), ivec2(255, 191));
  return ivec3(texelFetch(uSrc, ivec3(p, uLayer), 0).rgb * 255.0 + 0.5);
}
float dist(ivec3 a, ivec3 b) {
  vec3 d = vec3(a - b);
  const float kb = 0.0593;
  const float kr = 0.2627;
  const float kg = 1.0 - kb - kr;
  float y = kr * d.r + kg * d.g + kb * d.b;
  float cb = (0.5 / (1.0 - kb)) * (d.b - y);
  float cr = (0.5 / (1.0 - kr)) * (d.r - y);
  return sqrt(y * y + cb * cb + cr * cr);
}
bool eqc(ivec3 a, ivec3 b) { return dist(a, b) < 30.0; }
bool same(ivec3 a, ivec3 b) { return a == b; }
)";

// pass 1: preProcessCorners for the 4x4 kernel around F = (x - 1, y - 1) -> (blend_f, blend_g, blend_j, blend_k)
const char* const kFsPre = R"(out vec4 oInfo;
void main() {
  ivec2 F = ivec2(gl_FragCoord.xy) - ivec2(1, 1);
  ivec4 r = ivec4(0, 0, 0, 0);
  if (F.y >= 0) {   // xBRZ starts pre-processing at the first row: the top corners of row 0 never blend
    ivec3 b = px(F + ivec2(0, -1)), c = px(F + ivec2(1, -1));
    ivec3 e = px(F + ivec2(-1, 0)), f = px(F), g = px(F + ivec2(1, 0)), h = px(F + ivec2(2, 0));
    ivec3 i = px(F + ivec2(-1, 1)), j = px(F + ivec2(0, 1)), k = px(F + ivec2(1, 1)), l = px(F + ivec2(2, 1));
    ivec3 n = px(F + ivec2(0, 2)), o = px(F + ivec2(1, 2));
    if (!((same(f, g) && same(j, k)) || (same(f, j) && same(g, k)))) {
      float jg = dist(i, f) + dist(f, c) + dist(n, k) + dist(k, h) + 4.0 * dist(j, g);
      float fk = dist(e, j) + dist(j, o) + dist(b, g) + dist(g, l) + 4.0 * dist(f, k);
      if (jg < fk) {
        int t = (3.6 * jg < fk) ? 2 : 1;
        if (!same(f, g) && !same(f, j)) r.x = t;
        if (!same(k, j) && !same(k, g)) r.w = t;
      } else if (fk < jg) {
        int t = (3.6 * fk < jg) ? 2 : 1;
        if (!same(j, f) && !same(j, k)) r.z = t;
        if (!same(g, f) && !same(g, k)) r.y = t;
      }
    }
  }
  oInfo = vec4(r) / 255.0;
}
)";

// pass 2: the blend decisions per SOURCE pixel (256x192): for each of the four rotations the pattern and which neighbour
// is the blend colour, packed as code = 1 + pattern (0 = no blend) + 8 * (the colour is "h"), one channel per rotation.
// The per-output-pixel pass then only applies the tables; the decisions are made once per source pixel, not k*k times.
const char* const kFsDecide = R"(uniform sampler2DArray uInfo;
out vec4 oCode;
ivec4 info(ivec2 F) { return ivec4(texelFetch(uInfo, ivec3(F + ivec2(1, 1), uLayer), 0) * 255.0 + 0.5); }
void main() {
  ivec2 s = ivec2(gl_FragCoord.xy);
  int cor[4] = int[4](info(s - ivec2(1, 1)).w, info(s - ivec2(0, 1)).z, info(s).x, info(s - ivec2(1, 0)).y);
  ivec4 code = ivec4(0, 0, 0, 0);
  if (cor[0] + cor[1] + cor[2] + cor[3] != 0) {
    ivec3 e = px(s);
    ivec3 k0 = px(s + ivec2(-1, -1)), k1 = px(s + ivec2(0, -1)), k2 = px(s + ivec2(1, -1));
    ivec3 k3 = px(s + ivec2(-1, 0)), k5 = px(s + ivec2(1, 0));
    ivec3 k6 = px(s + ivec2(-1, 1)), k7 = px(s + ivec2(0, 1)), k8 = px(s + ivec2(1, 1));
    for (int rot = 0; rot < 4; ++rot) {
      int br = cor[(6 - rot) % 4];
      if (br == 0) continue;
      int tr = cor[(5 - rot) % 4];
      int bl = cor[(7 - rot) % 4];
      ivec3 b, c, d, f, g, h, i;
      if (rot == 0) { b = k1; c = k2; d = k3; f = k5; g = k6; h = k7; i = k8; }
      else if (rot == 1) { b = k3; c = k0; d = k7; f = k1; g = k8; h = k5; i = k2; }
      else if (rot == 2) { b = k7; c = k6; d = k5; f = k3; g = k2; h = k1; i = k0; }
      else { b = k5; c = k8; d = k1; f = k7; g = k0; h = k3; i = k6; }
      bool line = true;
      if (br < 2) {
        if (tr != 0 && !eqc(e, g)) line = false;
        else if (bl != 0 && !eqc(e, c)) line = false;
        else if (!eqc(e, i) && eqc(g, h) && eqc(h, f) && eqc(f, c)) line = false;
      }
      int use_h = dist(e, f) <= dist(e, h) ? 0 : 1;
      int pat = 4;   // corner
      if (line) {
        float fg = dist(f, g);
        float hc = dist(h, c);
        bool shallow = 2.2 * fg <= hc && !same(e, g) && !same(d, g);
        bool steep = 2.2 * hc <= fg && !same(e, c) && !same(b, c);
        pat = shallow ? (steep ? 2 : 0) : (steep ? 1 : 3);
      }
      int v = 1 + pat + 8 * use_h;
      if (rot == 0) code.x = v; else if (rot == 1) code.y = v; else if (rot == 2) code.z = v; else code.w = v;
    }
  }
  oCode = vec4(code) / 255.0;
}
)";

// pass 3: the scaler per output pixel (XBRZ_SCALE and xbrz_w() are put in front at compile time): the source colour,
// then the four rotations' table weights with their blend colours, in order
const char* const kFsScale = R"(uniform sampler2DArray uCode;
out vec4 oColor;
ivec3 grad(ivec3 front, ivec3 back, ivec2 w) { return (front * w.x + back * (w.y - w.x)) / w.y; }
ivec3 rot_blend(ivec3 res, int v, ivec2 s, ivec2 f_off, ivec2 h_off, int Ir, int Jr) {
  if (v == 0) return res;
  int pat = (v - 1) & 7;
  ivec2 w = xbrz_w(pat, Ir, Jr);
  if (w.x == 0) return res;
  return grad(px(s + ((v >= 8) ? h_off : f_off)), res, w);
}
void main() {
  const int N = XBRZ_SCALE;
  const int N1 = XBRZ_SCALE - 1;
  ivec2 o = ivec2(gl_FragCoord.xy);
  ivec2 s = o / N;
  int Io = o.y - s.y * N;   // row in the block
  int Jo = o.x - s.x * N;   // column
  ivec3 res = px(s);
  ivec4 code = ivec4(texelFetch(uCode, ivec3(s, uLayer), 0) * 255.0 + 0.5);
  if (code != ivec4(0, 0, 0, 0)) {
    // rotated "f" (right) and "h" (below) of each rotation, and this pixel's place in the rotated block
    res = rot_blend(res, code.x, s, ivec2(1, 0), ivec2(0, 1), Io, Jo);
    res = rot_blend(res, code.y, s, ivec2(0, -1), ivec2(1, 0), Jo, N1 - Io);
    res = rot_blend(res, code.z, s, ivec2(-1, 0), ivec2(0, -1), N1 - Io, N1 - Jo);
    res = rot_blend(res, code.w, s, ivec2(0, 1), ivec2(-1, 0), N1 - Jo, Io);
  }
  oColor = vec4(vec3(res) / 255.0, 1.0);
}
)";

// [v3.1 XBRZPERF] (a) pass 3 without the generated xbrz_w(): the weights from uW (xbrz_weight_table), the four neighbours
// fetched up front, every rotation applied without a branch (v == 0 or a pixel outside the pattern = weights (0, 1, 1):
// the colour stays). The colours are integer-valued floats; floor((front * m + back * (d - m) + 0.5) / d) is the integer
// division of the 3.1 pass exactly (the sum is an integer below 2^24, the fraction of (N + 0.5) / d keeps 0.5 / d >= 0.005
// from an integer, the float error is under 1e-4).
// [v3.1 XBRZDEF] XR-LUTOOB: the pattern index is clamped to 0..4 (v == 0 gives (-1) & 7 = 7, outside the 5 patterns of uW,
// in the unselected operand; a code pass 2 never writes, 6..8 or 14..16, too), so the read is always in range. Pass 2's
// codes give 0..4 unchanged, and v == 0 still selects (0, 1, 1): no pixel changes.
const char* const kFsScaleLut = R"(uniform sampler2DArray uCode;
uniform vec4 uW[5 * XBRZ_SCALE * XBRZ_SCALE];
out vec4 oColor;
vec3 fpx(ivec2 p) {
  p = clamp(p, ivec2(0, 0), ivec2(255, 191));
  return floor(texelFetch(uSrc, ivec3(p, uLayer), 0).rgb * 255.0 + 0.5);
}
vec3 rot_blend_lut(vec3 res, int v, vec3 fc, vec3 hc, int i, int j) {
  int pat = min((v - 1) & 7, 4);
  vec4 w = (v == 0) ? vec4(0.0, 1.0, 1.0, 0.0) : uW[(pat * XBRZ_SCALE + i) * XBRZ_SCALE + j];
  vec3 blend = (v >= 8) ? hc : fc;
  return floor((blend * w.x + res * w.y + 0.5) * w.z);
}
void main() {
  const int N = XBRZ_SCALE;
  const int N1 = XBRZ_SCALE - 1;
  ivec2 o = ivec2(gl_FragCoord.xy);
  ivec2 s = o / N;
  int Io = o.y - s.y * N;
  int Jo = o.x - s.x * N;
  ivec4 code = ivec4(texelFetch(uCode, ivec3(s, uLayer), 0) * 255.0 + 0.5);
  vec3 res = fpx(s);
  vec3 r = fpx(s + ivec2(1, 0)), d = fpx(s + ivec2(0, 1)), l = fpx(s + ivec2(-1, 0)), u = fpx(s + ivec2(0, -1));
  res = rot_blend_lut(res, code.x, r, d, Io, Jo);
  res = rot_blend_lut(res, code.y, u, r, Jo, N1 - Io);
  res = rot_blend_lut(res, code.z, l, u, N1 - Io, N1 - Jo);
  res = rot_blend_lut(res, code.w, d, l, N1 - Jo, Io);
  oColor = vec4(res / 255.0, 1.0);
}
)";

// [v3.1 XBRZPERF] (b) passes 1 and 2 in one: per source pixel the corner results of the four 4x4 kernels around it, each
// kernel with its own 12 fetches and the body of pass 1 verbatim (the same arithmetic), then the decisions of pass 2 with
// the four rotations written out (no loop, no dynamic index, no %). 4x pass 1's arithmetic per source pixel: on an M1 Pro
// this pass costs ~0.9-1.0 ms against ~0.11 ms for passes 1 + 2 (a version that fetched the shared 5x5 neighbourhood once
// was as slow), so it pays only where a pass and its target switch cost more than that (the console decides)
const char* const kFsFused = R"(out vec4 oCode;
ivec4 pre_k(ivec2 F) {
  ivec4 r = ivec4(0, 0, 0, 0);
  if (F.y >= 0) {   // xBRZ starts pre-processing at the first row: the top corners of row 0 never blend
    ivec3 b = px(F + ivec2(0, -1)), c = px(F + ivec2(1, -1));
    ivec3 e = px(F + ivec2(-1, 0)), f = px(F), g = px(F + ivec2(1, 0)), h = px(F + ivec2(2, 0));
    ivec3 i = px(F + ivec2(-1, 1)), j = px(F + ivec2(0, 1)), k = px(F + ivec2(1, 1)), l = px(F + ivec2(2, 1));
    ivec3 n = px(F + ivec2(0, 2)), o = px(F + ivec2(1, 2));
    if (!((same(f, g) && same(j, k)) || (same(f, j) && same(g, k)))) {
      float jg = dist(i, f) + dist(f, c) + dist(n, k) + dist(k, h) + 4.0 * dist(j, g);
      float fk = dist(e, j) + dist(j, o) + dist(b, g) + dist(g, l) + 4.0 * dist(f, k);
      if (jg < fk) {
        int t = (3.6 * jg < fk) ? 2 : 1;
        if (!same(f, g) && !same(f, j)) r.x = t;
        if (!same(k, j) && !same(k, g)) r.w = t;
      } else if (fk < jg) {
        int t = (3.6 * fk < jg) ? 2 : 1;
        if (!same(j, f) && !same(j, k)) r.z = t;
        if (!same(g, f) && !same(g, k)) r.y = t;
      }
    }
  }
  return r;
}
int rot_code(int br, int tr, int bl, ivec3 e, ivec3 b, ivec3 c, ivec3 d, ivec3 f, ivec3 g, ivec3 h, ivec3 i) {
  if (br == 0) return 0;
  bool line = true;
  if (br < 2) {
    if (tr != 0 && !eqc(e, g)) line = false;
    else if (bl != 0 && !eqc(e, c)) line = false;
    else if (!eqc(e, i) && eqc(g, h) && eqc(h, f) && eqc(f, c)) line = false;
  }
  int use_h = dist(e, f) <= dist(e, h) ? 0 : 1;
  int pat = 4;   // corner
  if (line) {
    float fg = dist(f, g);
    float hc = dist(h, c);
    bool shallow = 2.2 * fg <= hc && !same(e, g) && !same(d, g);
    bool steep = 2.2 * hc <= fg && !same(e, c) && !same(b, c);
    pat = shallow ? (steep ? 2 : 0) : (steep ? 1 : 3);
  }
  return 1 + pat + 8 * use_h;
}
void main() {
  ivec2 s = ivec2(gl_FragCoord.xy);
  // the corners of this pixel: TL = kernel s-(1,1) .k, TR = kernel s-(0,1) .j, BR = kernel s .f, BL = kernel s-(1,0) .g
  int c0 = pre_k(s - ivec2(1, 1)).w;
  int c1 = pre_k(s - ivec2(0, 1)).z;
  int c2 = pre_k(s).x;
  int c3 = pre_k(s - ivec2(1, 0)).y;
  ivec4 code = ivec4(0, 0, 0, 0);
  if (c0 + c1 + c2 + c3 != 0) {
    ivec3 e = px(s);
    ivec3 k0 = px(s + ivec2(-1, -1)), k1 = px(s + ivec2(0, -1)), k2 = px(s + ivec2(1, -1));
    ivec3 k3 = px(s + ivec2(-1, 0)), k5 = px(s + ivec2(1, 0));
    ivec3 k6 = px(s + ivec2(-1, 1)), k7 = px(s + ivec2(0, 1)), k8 = px(s + ivec2(1, 1));
    // rotation r: br = corner (6 - r) % 4, tr = (5 - r) % 4, bl = (7 - r) % 4; the 3x3 kernel rotated as pass 2
    code.x = rot_code(c2, c1, c3, e, k1, k2, k3, k5, k6, k7, k8);
    code.y = rot_code(c1, c0, c2, e, k3, k0, k7, k1, k8, k5, k2);
    code.z = rot_code(c0, c3, c1, e, k7, k6, k5, k3, k2, k1, k0);
    code.w = rot_code(c3, c2, c0, e, k5, k8, k1, k7, k0, k3, k6);
  }
  oCode = vec4(code) / 255.0;
}
)";

// pass 4: the k-scaled array into the DS rect, bilinear (the array is about the rect's size)
const char* const kFsPresent = R"(uniform sampler2DArray uTex;
uniform int uLayer;
uniform ivec4 uDst;   // x, y (from the top), w, h in framebuffer pixels
uniform int uFbH;
out vec4 oColor;
void main() {
  vec2 p = vec2(float(int(gl_FragCoord.x) - uDst.x) + 0.5, float((uFbH - 1 - int(gl_FragCoord.y)) - uDst.y) + 0.5);
  vec2 uv = p / vec2(uDst.zw);
  oColor = vec4(texture(uTex, vec3(uv, float(uLayer))).rgb, 1.0);
}
)";

// CRT (app20's own): antialiased nearest along the line, two Gaussian beams across, an aperture grille from 3x up
// [3.7 Y-CRT] (ruling 377, docs/v37/Y-CRT.md) level-balanced: a flat colour gives the mean light of Standart. Each beam is
// divided by its own area (sqrt(2 pi) x width = 2.5 x width), so a line gives off its own light whatever its width; the grille's
// gain is the inverse of its mean, 3 / (1 + 2m), and the grille pales towards white (room for the peaks; the mean stays). The
// beam stops widening at 0.36 so bright and white areas keep their scanlines; only the peaks near white clip (white ends 4-6 %
// below Standart's light where the scanlines are fully there). The CPU copies of this body change with it:
// present/video_frame.cpp crt(), ps4/probes/gpufilter/refs.h crt_ref, tools/crt_tie_repro.cpp there; the PS4 programs are
// regenerated (gen_shaders.py). Checked by video_frame_tests (the level curve) and present_tests --gl (this text = crt()).
const char* const kFsCrt = R"(uniform sampler2DArray uSrc;
uniform int uLayer;
uniform ivec4 uDst;
uniform int uFbH;
out vec4 oColor;
vec3 src(int x, int y) {
  vec3 c = texelFetch(uSrc, ivec3(clamp(x, 0, 255), clamp(y, 0, 191), uLayer), 0).rgb;
  return c * c;   // ~linear light (gamma 2)
}
vec3 beam(float d, vec3 c) {
  vec3 iw = 1.0 / min(0.24 + 0.18 * sqrt(c), vec3(0.36));   // 1 / width: brighter lines bloom wider (white keeps its scanlines)
  return exp(-0.5 * (d * d) * iw * iw) * iw;   // area 2.5: the light of the line, whatever the width
}
void main() {
  vec2 p = vec2(float(int(gl_FragCoord.x) - uDst.x) + 0.5, float((uFbH - 1 - int(gl_FragCoord.y)) - uDst.y) + 0.5);
  vec2 scale = vec2(uDst.zw) / vec2(256.0, 192.0);
  vec2 s = p / scale;
  float x0 = floor(s.x - 0.5);
  float fx = clamp((s.x - 0.5 - x0 - 0.5) * scale.x + 0.5, 0.0, 1.0);
  float y0 = floor(s.y - 0.5);
  float dy = s.y - (y0 + 0.5);
  int xi = int(x0), yi = int(y0);
  vec3 l0 = mix(src(xi, yi), src(xi + 1, yi), fx);
  vec3 l1 = mix(src(xi, yi + 1), src(xi + 1, yi + 1), fx);
  vec3 scan = 0.4 * (l0 * beam(dy, l0) + l1 * beam(1.0 - dy, l1));
  vec3 flat_ = mix(l0, l1, clamp((dy - 0.5) * scale.y + 0.5, 0.0, 1.0));
  float strength = clamp((scale.y - 1.5) / 1.5, 0.0, 1.0);   // no scanlines below ~2x (they would alias)
  vec3 c = mix(flat_, scan, strength);
  float m = mix(1.0, 0.72, clamp(scale.x - 2.5, 0.0, 1.0));  // the grille fades in from 3x
  int col = int(gl_FragCoord.x) % 3;
  vec3 mask = vec3(m);
  if (col == 0) mask.r = 1.0; else if (col == 1) mask.g = 1.0; else mask.b = 1.0;
  vec3 top = min(c, vec3(1.0));
  c *= mix(mask * (3.0 / (1.0 + 2.0 * m)), vec3(1.0), 0.7 * top * top);   // the grille's mean is 1; it pales towards white
  oColor = vec4(sqrt(clamp(c, 0.0, 1.0)), 1.0);
}
)";

unsigned compile(const glapi::Api* gl, unsigned kind, const std::vector<const char*>& parts, const char* name,
                 std::string* error) {
  const unsigned s = gl->CreateShader(kind);
  gl->ShaderSource(s, int(parts.size()), parts.data(), nullptr);
  gl->CompileShader(s);
  int ok = 0;
  gl->GetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[2048] = {};
    gl->GetShaderInfoLog(s, int(sizeof log), nullptr, log);
    *error = std::string("display filter shader ") + name + ": " + log;
    gl->DeleteShader(s);
    return 0;
  }
  return s;
}

void tex_array(const glapi::Api* gl, unsigned tex, int w, int h, unsigned filter) {
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, tex);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, int(filter));
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, int(filter));
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, w, h, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
}

// a one-layer RGBA8 array with `rgba` (w x h texels), nearest: the HQx tables (session/gl_api.h has no TexImage2D;
// a one-layer array works on GL 3.3 core and ES 3.0 alike). The unpack state is restored as gl_present.cpp does.
void table_array(const glapi::Api* gl, unsigned tex, int w, int h, const std::vector<uint8_t>& rgba) {
  int prev_align = 4, prev_row = 0;
  gl->GetIntegerv(GL_UNPACK_ALIGNMENT, &prev_align);
  gl->GetIntegerv(GL_UNPACK_ROW_LENGTH, &prev_row);
  gl->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
  gl->PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, tex);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, w, h, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->PixelStorei(GL_UNPACK_ALIGNMENT, prev_align);
  gl->PixelStorei(GL_UNPACK_ROW_LENGTH, prev_row);
}

}  // namespace

std::string describe(const FilterTune& t) {
  std::string s;
  if (t.lut) s += "lut";
  if (t.fuse) s += s.empty() ? "fuse" : " fuse";
  if (t.sync) s += s.empty() ? "sync" : " sync";
  if (t.hqx_sync) s += s.empty() ? "hqxsync" : " hqxsync";   // [v3.1 XBRZDEF]
  return s.empty() ? "3.1" : s;
}

uint8_t offered_filters() {
  return uint8_t((1u << unsigned(DisplayFilter::Standard)) | (1u << unsigned(DisplayFilter::Xbrz)) |
                 (1u << unsigned(DisplayFilter::Crt)) | (1u << unsigned(DisplayFilter::Hqx)));
}

int auto_xbrz_scale(int rect_w, int rect_h) {
  const double k = std::max(double(rect_w) / kDsW, double(rect_h) / kDsH);
  return std::clamp(int(std::floor(k + 0.5)), kXbrzMinScale, kXbrzMaxScale);
}

int auto_hqx_scale(int rect_w, int rect_h) {
  const double k = std::max(double(rect_w) / kDsW, double(rect_h) / kDsH);
  return std::clamp(int(std::floor(k + 0.5)), kHqxMinScale, kHqxMaxScale);
}

unsigned FilterChain::program(const char* fs_body, const char* name, std::string* error) {
  const glapi::Api* gl = glapi::get();
  const char* prefix = es_ ? kPrefixEs : kPrefixCore;
  const unsigned vs = compile(gl, GL_VERTEX_SHADER, {prefix, kVs}, name, error);
  if (vs == 0) return 0;
  std::vector<const char*> fs_parts{prefix};
  std::string scale_head;
  if (std::strncmp(name, "xbrz_scale", 10) == 0) {   // "xbrz_scaleK": the factor and its weight table up front
    const int k = name[10] - '0';
    scale_head = "#define XBRZ_SCALE " + std::to_string(k) + "\n" + kXbrzCommon + xbrz_glsl_weights(k);
    fs_parts.push_back(scale_head.c_str());
  } else if (std::strncmp(name, "xbrz_lut", 8) == 0) {   // [v3.1 XBRZPERF] "xbrz_lutK": the factor; uW is set after linking
    scale_head = "#define XBRZ_SCALE " + std::to_string(name[8] - '0') + "\n" + kXbrzCommon;
    fs_parts.push_back(scale_head.c_str());
  } else if (std::strcmp(name, "xbrz_pre") == 0 || std::strcmp(name, "xbrz_decide") == 0 ||
             std::strcmp(name, "xbrz_fused") == 0) {
    fs_parts.push_back(kXbrzCommon);
  } else if (std::strncmp(name, "hqx_scale", 9) == 0) {   // "hqx_scaleK"
    scale_head = "#define HQX_SCALE " + std::to_string(name[9] - '0') + "\n";
    fs_parts.push_back(scale_head.c_str());
    fs_parts.push_back(hqx_glsl_common());
  } else if (std::strcmp(name, "hqx_pre") == 0) {
    fs_parts.push_back(hqx_glsl_common());
  }
  fs_parts.push_back(fs_body);
  // [CILA-MAC HQX-3] test knob: BLT2_FILTER_TEST_BREAK=<program name prefix> appends a line that does not compile to that
  // program (the gate's "a shader that does not build" case); unset = no effect
  static const char kBroken[] = "\n#error BLT2_FILTER_TEST_BREAK\n";
  if (const char* br = std::getenv("BLT2_FILTER_TEST_BREAK"); br != nullptr && *br != '\0' && std::strncmp(name, br, std::strlen(br)) == 0)
    fs_parts.push_back(kBroken);
  // [AND-15] test knob BLT2_FILTER_GLSL_DUMP=<dir>: each program's two sources as they are compiled here AND with the other
  // prefix (OpenGL ES 3.00 / GLSL 330 core), <dir>/<name>.<es|core>.<vert|frag>, so an offline compiler can check the ES
  // variant on a machine without an ES context (docs/v35/AND-15.md); unset = no effect
  if (const char* dd = std::getenv("BLT2_FILTER_GLSL_DUMP"); dd != nullptr && *dd != '\0') {
    for (const bool es : {true, false}) {
      for (const bool frag : {false, true}) {
        const std::string path = std::string(dd) + "/" + name + (es ? ".es." : ".core.") + (frag ? "frag" : "vert");
        if (std::FILE* f = std::fopen(path.c_str(), "w")) {
          std::fputs(es ? kPrefixEs : kPrefixCore, f);
          if (frag) {
            for (size_t i = 1; i < fs_parts.size(); ++i) std::fputs(fs_parts[i], f);
          } else {
            std::fputs(kVs, f);
          }
          std::fclose(f);
        }
      }
    }
  }
  const unsigned fs = compile(gl, GL_FRAGMENT_SHADER, fs_parts, name, error);
  if (fs == 0) {
    gl->DeleteShader(vs);
    std::fprintf(stderr, "[present] %s\n", error->c_str());   // a filter that cannot compile draws Standart: say why
    return 0;
  }
  const unsigned p = gl->CreateProgram();
  gl->AttachShader(p, vs);
  gl->AttachShader(p, fs);
  gl->LinkProgram(p);
  gl->DeleteShader(vs);
  gl->DeleteShader(fs);
  int ok = 0;
  gl->GetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[2048] = {};
    gl->GetProgramInfoLog(p, int(sizeof log), nullptr, log);
    *error = std::string("display filter program ") + name + ": " + log;
    gl->DeleteProgram(p);
    std::fprintf(stderr, "[present] %s\n", error->c_str());
    return 0;
  }
  return p;
}

bool FilterChain::init(std::string* error) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr) {
    *error = "GL entry points not available (no current context?)";
    return false;
  }
  es_ = std::strncmp(glapi::string(GL_VERSION), "OpenGL ES", 9) == 0;
  pre_ = program(kFsPre, "xbrz_pre", error);
  decide_ = pre_ ? program(kFsDecide, "xbrz_decide", error) : 0;
  present_ = decide_ ? program(kFsPresent, "present", error) : 0;
  crt_ = present_ ? program(kFsCrt, "crt", error) : 0;
  if (crt_ == 0) {
    shutdown();
    return false;
  }
  gl->GenVertexArrays(1, &vao_);
  gl->GenFramebuffers(1, &fbo_);
  gl->GenTextures(1, &info_tex_);
  tex_array(gl, info_tex_, kInfoW, kInfoH, GL_NEAREST);
  gl->GenTextures(1, &code_tex_);
  tex_array(gl, code_tex_, kDsW, kDsH, GL_NEAREST);
  if (gl->GetError() != GL_NO_ERROR || vao_ == 0 || fbo_ == 0 || info_tex_ == 0 || code_tex_ == 0) {
    *error = "display filters: GL error while creating the vertex array / framebuffer / textures";
    shutdown();
    return false;
  }
  // timer queries: desktop GL 3.3 core has GL_TIME_ELAPSED; [AND-15] OpenGL ES 3.0 has the query objects in core and
  // GL_TIME_ELAPSED_EXT (the same enum) with GL_EXT_disjoint_timer_query (the per-frame filter cost on Android)
  es_timer_ = false;
  if (es_ && SDL_GL_ExtensionSupported("GL_EXT_disjoint_timer_query")) {
    auto proc = [](const char* core, const char* ext) {
      void* f = SDL_GL_GetProcAddress(core);
      return f != nullptr ? f : SDL_GL_GetProcAddress(ext);
    };
    gen_q_ = reinterpret_cast<decltype(gen_q_)>(proc("glGenQueries", "glGenQueriesEXT"));
    del_q_ = reinterpret_cast<decltype(del_q_)>(proc("glDeleteQueries", "glDeleteQueriesEXT"));
    begin_q_ = reinterpret_cast<decltype(begin_q_)>(proc("glBeginQuery", "glBeginQueryEXT"));
    end_q_ = reinterpret_cast<decltype(end_q_)>(proc("glEndQuery", "glEndQueryEXT"));
    get_quiv_ = reinterpret_cast<decltype(get_quiv_)>(proc("glGetQueryObjectuiv", "glGetQueryObjectuivEXT"));
    get_qui64v_ = reinterpret_cast<decltype(get_qui64v_)>(SDL_GL_GetProcAddress("glGetQueryObjectui64vEXT"));
    timer_ok_ = gen_q_ && del_q_ && begin_q_ && end_q_ && get_quiv_ && get_qui64v_;
    es_timer_ = timer_ok_;
    if (timer_ok_) {
      int disjoint = 0;
      gl->GetIntegerv(kGlGpuDisjoint, &disjoint);   // reading it clears the flag
      gen_q_(kQ, q_);
    }
  }
  if (!es_) {
    gen_q_ = reinterpret_cast<decltype(gen_q_)>(SDL_GL_GetProcAddress("glGenQueries"));
    del_q_ = reinterpret_cast<decltype(del_q_)>(SDL_GL_GetProcAddress("glDeleteQueries"));
    begin_q_ = reinterpret_cast<decltype(begin_q_)>(SDL_GL_GetProcAddress("glBeginQuery"));
    end_q_ = reinterpret_cast<decltype(end_q_)>(SDL_GL_GetProcAddress("glEndQuery"));
    get_qiv_ = reinterpret_cast<decltype(get_qiv_)>(SDL_GL_GetProcAddress("glGetQueryObjectiv"));
    get_qui64v_ = reinterpret_cast<decltype(get_qui64v_)>(SDL_GL_GetProcAddress("glGetQueryObjectui64v"));
    timer_ok_ = gen_q_ && del_q_ && begin_q_ && end_q_ && get_qiv_ && get_qui64v_;
    if (timer_ok_) gen_q_(kQ, q_);
  }
  // [v3.1 XBRZPERF] two entry points session/gl_api does not carry (it is a room identity input: not changed)
  uniform4fv_ = reinterpret_cast<decltype(uniform4fv_)>(SDL_GL_GetProcAddress("glUniform4fv"));
  flush_ = reinterpret_cast<decltype(flush_)>(SDL_GL_GetProcAddress("glFlush"));
  return true;
}

void FilterChain::shutdown() {
  const glapi::Api* gl = glapi::get();
  if (gl != nullptr) {
    for (unsigned& p : scale_) {
      if (p != 0) gl->DeleteProgram(p);
      p = 0;
    }
    for (unsigned& p : hqx_scale_) {
      if (p != 0) gl->DeleteProgram(p);
      p = 0;
    }
    for (unsigned* p : {&pre_, &decide_, &present_, &crt_, &hqx_pre_}) {
      if (*p != 0) gl->DeleteProgram(*p);
      *p = 0;
    }
    for (unsigned& t : hqx_lut_) {
      if (t != 0) gl->DeleteTextures(1, &t);
      t = 0;
    }
    // [v3.1 XBRZPERF]
    for (unsigned& p : scale_lut_) {
      if (p != 0 && p != ~0u) gl->DeleteProgram(p);
      p = 0;
    }
    if (fused_ != 0 && fused_ != ~0u) gl->DeleteProgram(fused_);
    fused_ = 0;
    for (unsigned& f : fixed_fbo_) {
      if (f != 0) gl->DeleteFramebuffers(1, &f);
      f = 0;
    }
    if (hqx_fix_tex_ != 0) gl->DeleteTextures(1, &hqx_fix_tex_);
    if (info_tex_ != 0) gl->DeleteTextures(1, &info_tex_);
    if (code_tex_ != 0) gl->DeleteTextures(1, &code_tex_);
    if (scaled_tex_ != 0) gl->DeleteTextures(1, &scaled_tex_);
    if (fbo_ != 0) gl->DeleteFramebuffers(1, &fbo_);
    if (vao_ != 0) gl->DeleteVertexArrays(1, &vao_);
    if (timer_ok_ && del_q_ != nullptr) del_q_(kQ, q_);
  }
  info_tex_ = code_tex_ = scaled_tex_ = fbo_ = vao_ = hqx_fix_tex_ = 0;
  scaled_k_ = 0;
  timer_ok_ = false;
  es_timer_ = false;
  q_head_ = q_count_ = 0;
  for (unsigned& p : scale_lut_) p = 0;   // [v3.1 XBRZPERF] (also when the context is already gone)
  fused_ = 0;
  for (unsigned& f : fixed_fbo_) f = 0;
  fixed_scaled_k_ = 0;
  fixed_failed_ = false;
  prepared_ = Prepared();
}

bool FilterChain::ensure_scale(int k) {
  if (k < kXbrzMinScale || k > kXbrzMaxScale) return false;
  if (scale_[k] != 0) return true;
  char name[16];
  std::snprintf(name, sizeof name, "xbrz_scale%d", k);
  scale_[k] = program(kFsScale, name, &error_);
  return scale_[k] != 0;
}

bool FilterChain::ensure_hqx(int k) {
  if (k < kHqxMinScale || k > kHqxMaxScale) return false;
  const glapi::Api* gl = glapi::get();
  if (hqx_pre_ == 0) {
    hqx_pre_ = program(hqx_glsl_pre(), "hqx_pre", &error_);
    if (hqx_pre_ == 0) return false;
  }
  if (hqx_fix_tex_ == 0) {
    gl->GenTextures(1, &hqx_fix_tex_);
    table_array(gl, hqx_fix_tex_, 256, 256, hqx_yuv_fix());
  }
  if (hqx_scale_[k] == 0) {
    char name[16];
    std::snprintf(name, sizeof name, "hqx_scale%d", k);
    hqx_scale_[k] = program(hqx_glsl_scale(), name, &error_);
    if (hqx_scale_[k] == 0) return false;
  }
  if (hqx_lut_[k] == 0) {
    gl->GenTextures(1, &hqx_lut_[k]);
    table_array(gl, hqx_lut_[k], 256, 16 * k * k, hqx_rule_lut(k));
  }
  if (gl->GetError() != GL_NO_ERROR) {
    error_ = "display filters: GL error while creating the HQx tables";
    return false;
  }
  return true;
}

bool FilterChain::ensure_scaled_tex(int k) {
  const glapi::Api* gl = glapi::get();
  if (scaled_tex_ != 0 && scaled_k_ == k) return true;
  if (scaled_tex_ == 0) gl->GenTextures(1, &scaled_tex_);
  tex_array(gl, scaled_tex_, kDsW * k, kDsH * k, kGlLinear);
  scaled_k_ = k;
  return gl->GetError() == GL_NO_ERROR;
}

void FilterChain::quad_ndc(int u_rect) {
  const glapi::Api* gl = glapi::get();
  gl->Uniform4f(u_rect, -1.0f, 1.0f, 1.0f, -1.0f);
  gl->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void FilterChain::quad_rect(int u_rect, int u_dst, int u_fbh, const UiRect& r, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  gl->Uniform4i(u_dst, r.x, r.y, r.w > 0 ? r.w : 1, r.h > 0 ? r.h : 1);
  gl->Uniform1i(u_fbh, fb_h);
  const float l = 2.0f * float(r.x) / float(fb_w) - 1.0f;
  const float rr = 2.0f * float(r.x + r.w) / float(fb_w) - 1.0f;
  const float t = 1.0f - 2.0f * float(r.y) / float(fb_h);
  const float b = 1.0f - 2.0f * float(r.y + r.h) / float(fb_h);
  gl->Uniform4f(u_rect, l, t, rr, b);
  gl->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// [v3.1 XBRZPERF] the factor of xBRZ / HQx for rect `a` (0 for CRT), as 3.1's draw() chose it
int FilterChain::choose_k(DisplayFilter f, const UiRect& a, int xbrz_scale) const {
  if (f == DisplayFilter::Xbrz) {
    return xbrz_scale > 0 ? std::clamp(xbrz_scale, kXbrzMinScale, kXbrzMaxScale) : auto_xbrz_scale(a.w, a.h);
  }
  if (f == DisplayFilter::Hqx) {
    return xbrz_scale > 0 ? std::clamp(xbrz_scale, kHqxMinScale, kHqxMaxScale) : auto_hqx_scale(a.w, a.h);
  }
  return 0;
}

// the programs and textures of `f` at `k` (3.1's, then the tuned ones: a candidate that does not build leaves the 3.1 pass)
bool FilterChain::ensure(DisplayFilter f, int k) {
  if (f == DisplayFilter::Xbrz) {
    if (!ensure_scale(k) || !ensure_scaled_tex(k)) return false;
    if (tune_.lut) ensure_lut(k);
    if (tune_.fuse) ensure_fused();
  } else if (f == DisplayFilter::Hqx) {
    if (!ensure_hqx(k) || !ensure_scaled_tex(k)) return false;
  } else {
    return true;
  }
  if (f == DisplayFilter::Xbrz ? tune_.sync : tune_.hqx_sync) ensure_fixed_fbos();   // [v3.1 XBRZDEF] per filter
  return true;
}

// [v3.1 XBRZDEF] per filter: xBRZ's passes with `sync`, HQx's with `hqx_sync` (CRT has no off-screen pass)
bool FilterChain::use_fixed(DisplayFilter f) const {
  const bool want = f == DisplayFilter::Xbrz ? tune_.sync : (f == DisplayFilter::Hqx && tune_.hqx_sync);
  return want && !fixed_failed_ && fixed_fbo_[0] != 0;
}

// the state every pass relies on (3.1's draw() set it once at its start)
void FilterChain::begin_state() {
  const glapi::Api* gl = glapi::get();
  gl->Disable(GL_BLEND);
  gl->Disable(GL_SCISSOR_TEST);
  gl->Disable(GL_DEPTH_TEST);
  gl->Disable(GL_STENCIL_TEST);
  gl->Disable(GL_CULL_FACE);
  gl->ColorMask(1, 1, 1, 1);
  gl->BindVertexArray(vao_);
  gl->ActiveTexture(GL_TEXTURE0 + 1);
  gl->BindSampler(1, 0);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindSampler(0, 0);
}

// a pass's render target: 3.1 attaches the layer to fbo_ (bound by the caller); (c) binds that layer's own framebuffer
// ([v3.1 XBRZDEF] fixed_now_: the passes being recorded use them, set by xbrz_passes / hqx_passes per filter)
void FilterChain::target(unsigned tex, int which, int layer) {
  const glapi::Api* gl = glapi::get();
  if (fixed_now_) {
    gl->BindFramebuffer(GL_FRAMEBUFFER, fixed_fbo_[which * 2 + layer]);
  } else {
    gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0, layer);
  }
}

// xBRZ passes 1-3 (3.1: the same GL calls in the same order); the k-times array is in scaled_tex_ afterwards
void FilterChain::xbrz_passes(int k, uint32_t src_array) {
  const glapi::Api* gl = glapi::get();
  const bool fixed = fixed_now_ = use_fixed(DisplayFilter::Xbrz);
  const bool fused = tune_.fuse && fused_ != 0 && fused_ != ~0u;
  const bool lut = tune_.lut && scale_lut_[k] != 0 && scale_lut_[k] != ~0u;
  if (!fixed) gl->BindFramebuffer(GL_FRAMEBUFFER, fbo_);
  if (!fused) {
    // pass 1: corner pre-processing (257x193 per screen)
    gl->Viewport(0, 0, kInfoW, kInfoH);
    gl->UseProgram(pre_);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
    gl->Uniform1i(gl->GetUniformLocation(pre_, "uSrc"), 0);
    const int pre_layer = gl->GetUniformLocation(pre_, "uLayer"), pre_rect = gl->GetUniformLocation(pre_, "uRect");
    for (int layer = 0; layer < 2; ++layer) {
      target(info_tex_, 0, layer);
      gl->Uniform1i(pre_layer, layer);
      quad_ndc(pre_rect);
    }
    if (prof_) prof_->mark("pre");
    // pass 2: the blend decisions per source pixel (256x192 per screen)
    gl->Viewport(0, 0, kDsW, kDsH);
    gl->UseProgram(decide_);
    gl->ActiveTexture(GL_TEXTURE0 + 1);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, info_tex_);
    gl->ActiveTexture(GL_TEXTURE0);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
    gl->Uniform1i(gl->GetUniformLocation(decide_, "uSrc"), 0);
    gl->Uniform1i(gl->GetUniformLocation(decide_, "uInfo"), 1);
    const int dc_layer = gl->GetUniformLocation(decide_, "uLayer"), dc_rect = gl->GetUniformLocation(decide_, "uRect");
    for (int layer = 0; layer < 2; ++layer) {
      target(code_tex_, 1, layer);
      gl->Uniform1i(dc_layer, layer);
      quad_ndc(dc_rect);
    }
    if (prof_) prof_->mark("decide");
  } else {
    // (b) passes 1 + 2 in one, into the code array (256x192 per screen)
    gl->Viewport(0, 0, kDsW, kDsH);
    gl->UseProgram(fused_);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
    gl->Uniform1i(gl->GetUniformLocation(fused_, "uSrc"), 0);
    const int fu_layer = gl->GetUniformLocation(fused_, "uLayer"), fu_rect = gl->GetUniformLocation(fused_, "uRect");
    for (int layer = 0; layer < 2; ++layer) {
      target(code_tex_, 1, layer);
      gl->Uniform1i(fu_layer, layer);
      quad_ndc(fu_rect);
    }
    if (prof_) prof_->mark("pre+decide");
  }
  // pass 3: the k-times scaler ((a): the table program)
  const unsigned sp = lut ? scale_lut_[k] : scale_[k];
  gl->Viewport(0, 0, kDsW * k, kDsH * k);
  gl->UseProgram(sp);
  gl->ActiveTexture(GL_TEXTURE0 + 1);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, code_tex_);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
  gl->Uniform1i(gl->GetUniformLocation(sp, "uSrc"), 0);
  gl->Uniform1i(gl->GetUniformLocation(sp, "uCode"), 1);
  const int sp_layer = gl->GetUniformLocation(sp, "uLayer"), sp_rect = gl->GetUniformLocation(sp, "uRect");
  for (int layer = 0; layer < 2; ++layer) {
    target(scaled_tex_, 2, layer);
    gl->Uniform1i(sp_layer, layer);
    quad_ndc(sp_rect);
  }
  if (prof_) prof_->mark(lut ? "scale_lut" : "scale");
  if (!fixed) gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0);
  gl->ActiveTexture(GL_TEXTURE0 + 1);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->ActiveTexture(GL_TEXTURE0);
}

// HQx passes 1-2 (3.1: the same GL calls in the same order)
void FilterChain::hqx_passes(int k, uint32_t src_array) {
  const glapi::Api* gl = glapi::get();
  const bool fixed = fixed_now_ = use_fixed(DisplayFilter::Hqx);
  gl->ActiveTexture(GL_TEXTURE0 + 2);
  gl->BindSampler(2, 0);
  if (!fixed) gl->BindFramebuffer(GL_FRAMEBUFFER, fbo_);
  // pass 1: pattern and edge tests per source pixel (256x192 per screen), into the code array
  gl->Viewport(0, 0, kDsW, kDsH);
  gl->UseProgram(hqx_pre_);
  gl->ActiveTexture(GL_TEXTURE0 + 2);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, hqx_fix_tex_);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
  gl->Uniform1i(gl->GetUniformLocation(hqx_pre_, "uSrc"), 0);
  gl->Uniform1i(gl->GetUniformLocation(hqx_pre_, "uFix"), 2);
  const int hp_layer = gl->GetUniformLocation(hqx_pre_, "uLayer"), hp_rect = gl->GetUniformLocation(hqx_pre_, "uRect");
  for (int layer = 0; layer < 2; ++layer) {
    target(code_tex_, 1, layer);
    gl->Uniform1i(hp_layer, layer);
    quad_ndc(hp_rect);
  }
  if (prof_) prof_->mark("hqx_pre");
  // pass 2: the k-times scaler
  const unsigned sp = hqx_scale_[k];
  gl->Viewport(0, 0, kDsW * k, kDsH * k);
  gl->UseProgram(sp);
  gl->ActiveTexture(GL_TEXTURE0 + 1);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, code_tex_);
  gl->ActiveTexture(GL_TEXTURE0 + 2);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, hqx_lut_[k]);
  gl->ActiveTexture(GL_TEXTURE0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
  gl->Uniform1i(gl->GetUniformLocation(sp, "uSrc"), 0);
  gl->Uniform1i(gl->GetUniformLocation(sp, "uCode"), 1);
  gl->Uniform1i(gl->GetUniformLocation(sp, "uRules"), 2);
  const int hs_layer = gl->GetUniformLocation(sp, "uLayer"), hs_rect = gl->GetUniformLocation(sp, "uRect");
  for (int layer = 0; layer < 2; ++layer) {
    target(scaled_tex_, 2, layer);
    gl->Uniform1i(hs_layer, layer);
    quad_ndc(hs_rect);
  }
  if (prof_) prof_->mark("hqx_scale");
  if (!fixed) gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0);
  gl->ActiveTexture(GL_TEXTURE0 + 2);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->ActiveTexture(GL_TEXTURE0 + 1);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->ActiveTexture(GL_TEXTURE0);
}

bool FilterChain::draw(DisplayFilter f, uint32_t src_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h,
                       int xbrz_scale) {
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || vao_ == 0 || src_array == 0 || fb_w <= 0 || fb_h <= 0) return false;
  if (f != DisplayFilter::Xbrz && f != DisplayFilter::Crt && f != DisplayFilter::Hqx) return false;
  const int k = choose_k(f, a, xbrz_scale);
  build_failed_ = !ensure(f, k);   // [CILA-MAC HQX-3]
  if (build_failed_) return false;
  last_scale_ = k;
  // [v3.1 XBRZPERF] (c) prepare() ran this frame's off-screen passes already: only the present here
  const bool prepared = prepared_.valid && prepared_.f == f && prepared_.src == src_array && prepared_.k == k;
  prepared_ = Prepared();
  last_ran_ = Ran();
  if (f == DisplayFilter::Xbrz) {
    last_ran_.lut = tune_.lut && scale_lut_[k] != 0 && scale_lut_[k] != ~0u;
    last_ran_.fused = tune_.fuse && fused_ != 0 && fused_ != ~0u;
  }
  last_ran_.fixed = use_fixed(f);
  last_ran_.prepared = prepared;
  const bool timed = timer_ok_ && q_count_ < kQ && prof_ == nullptr;   // the profiler's marks replace it
  if (timed) begin_q_(kGlTimeElapsed, q_[(q_head_ + q_count_) % kQ]);

  begin_state();
  const UiRect rects[2] = {a, b};

  for (int rep = 0; rep <= test_repeat_; ++rep) {   // [V3U-2] test_repeat_ = 0 outside the watchdog gate: one pass set
  if (f == DisplayFilter::Xbrz) {
    if (!prepared || rep > 0) xbrz_passes(k, src_array);
    // pass 4: into the DS rects
    present_scaled(rects, fb_w, fb_h);
  } else if (f == DisplayFilter::Hqx) {
    if (!prepared || rep > 0) hqx_passes(k, src_array);
    // pass 3: into the DS rects (as xBRZ)
    present_scaled(rects, fb_w, fb_h);
  } else {
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->Viewport(0, 0, fb_w, fb_h);
    gl->UseProgram(crt_);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, src_array);
    gl->Uniform1i(gl->GetUniformLocation(crt_, "uSrc"), 0);
    const int cl = gl->GetUniformLocation(crt_, "uLayer"), cr = gl->GetUniformLocation(crt_, "uRect"),
              cd = gl->GetUniformLocation(crt_, "uDst"), cf = gl->GetUniformLocation(crt_, "uFbH");
    for (int layer = 0; layer < 2; ++layer) {
      gl->Uniform1i(cl, layer);
      quad_rect(cr, cd, cf, rects[layer], fb_w, fb_h);
    }
    if (prof_) prof_->mark("crt");
  }
  }   // test_repeat_
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->BindVertexArray(0);
  gl->UseProgram(0);
  if (timed) {
    end_q_(kGlTimeElapsed);
    ++q_count_;
  }
  return true;
}

uint8_t FilterChain::warm(uint8_t filters, uint32_t src_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h, int xbrz_scale,
                          bool all_scales) {
  const glapi::Api* gl = glapi::get();
  const uint8_t all = uint8_t(filters & ~(1u << unsigned(DisplayFilter::Standard)));
  if (gl == nullptr || vao_ == 0) return all;
  auto drain = [gl] {   // a hidden window's framebuffer may refuse a draw: that is not a build error of the next filter
    for (int i = 0; i < 16 && gl->GetError() != GL_NO_ERROR; ++i) {
    }
  };
  PassProfiler* const prof = prof_;
  const int repeat = test_repeat_, last = last_scale_;
  const bool failed_before = build_failed_;
  const std::string error_before = error_;
  prof_ = nullptr;
  test_repeat_ = 0;
  uint8_t bad = 0;
  drain();
  for (DisplayFilter f : {DisplayFilter::Xbrz, DisplayFilter::Hqx, DisplayFilter::Crt}) {
    const uint8_t bit = uint8_t(1u << unsigned(f));
    if ((all & bit) == 0) continue;
    if (all_scales && f != DisplayFilter::Crt) {
      const int lo = f == DisplayFilter::Xbrz ? kXbrzMinScale : kHqxMinScale, hi = f == DisplayFilter::Xbrz ? kXbrzMaxScale : kHqxMaxScale;
      for (int k = lo; k <= hi; ++k) {
        const bool ok = f == DisplayFilter::Xbrz ? ensure_scale(k) : ensure_hqx(k);
        if (ok && f == DisplayFilter::Xbrz && tune_.lut) ensure_lut(k);
        drain();
      }
    }
    if (!draw(f, src_array, a, b, fb_w, fb_h, xbrz_scale) && build_failed_) bad = uint8_t(bad | bit);
    drain();
  }
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
  if (gl->Finish != nullptr) gl->Finish();
  prof_ = prof;
  test_repeat_ = repeat;
  last_scale_ = last;
  build_failed_ = failed_before;
  error_ = error_before;
  prepared_ = Prepared();
  return bad;
}

bool FilterChain::prepare(DisplayFilter f, uint32_t src_array, const UiRect& a, int xbrz_scale) {
  prepared_ = Prepared();
  const glapi::Api* gl = glapi::get();
  if (gl == nullptr || vao_ == 0 || src_array == 0) return false;
  if (f != DisplayFilter::Xbrz && f != DisplayFilter::Hqx) return false;
  const int k = choose_k(f, a, xbrz_scale);
  if (!ensure(f, k)) return false;
  begin_state();
  if (f == DisplayFilter::Xbrz) {
    xbrz_passes(k, src_array);
  } else {
    hqx_passes(k, src_array);
  }
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
  gl->BindVertexArray(0);
  gl->UseProgram(0);
  if (flush_ != nullptr) flush_();   // the GPU starts on them now, not at the frame's swap
  if (prof_) prof_->cpu_mark("flush");
  prepared_.valid = true;
  prepared_.f = f;
  prepared_.src = src_array;
  prepared_.k = k;
  return true;
}

// (c) one framebuffer object per target layer: info and code attached once, the scaled layers again when the scaled
// array is made at another k. Any incomplete one: (c) stays off for this chain (said once), the 3.1 attachment swaps.
bool FilterChain::ensure_fixed_fbos() {
  if (fixed_failed_) return false;
  const glapi::Api* gl = glapi::get();
  bool attached = false;
  if (fixed_fbo_[0] == 0) {
    gl->GenFramebuffers(6, fixed_fbo_);
    const unsigned texs[2] = {info_tex_, code_tex_};
    for (int w = 0; w < 2; ++w) {
      for (int layer = 0; layer < 2; ++layer) {
        gl->BindFramebuffer(GL_FRAMEBUFFER, fixed_fbo_[w * 2 + layer]);
        gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texs[w], 0, layer);
      }
    }
    fixed_scaled_k_ = 0;
    attached = true;
  }
  if (scaled_tex_ != 0 && fixed_scaled_k_ != scaled_k_) {
    for (int layer = 0; layer < 2; ++layer) {
      gl->BindFramebuffer(GL_FRAMEBUFFER, fixed_fbo_[4 + layer]);
      gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, scaled_tex_, 0, layer);
    }
    fixed_scaled_k_ = scaled_k_;
    attached = true;
  }
  if (!attached) return true;
  bool ok = fixed_fbo_[0] != 0;
  for (int i = 0; i < 6 && ok; ++i) {
    if (i >= 4 && scaled_tex_ == 0) break;
    gl->BindFramebuffer(GL_FRAMEBUFFER, fixed_fbo_[i]);
    ok = gl->CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  }
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
  if (!ok) {
    fixed_failed_ = true;
    error_ = "display filters (xbrzsync): a fixed framebuffer is incomplete; the 3.1 attachment swaps stay";
    std::fprintf(stderr, "[present] %s\n", error_.c_str());
  }
  return ok;
}

// (a) the table scaler for k; uW is a uniform of the program, set once after linking
bool FilterChain::ensure_lut(int k) {
  if (k < kXbrzMinScale || k > kXbrzMaxScale) return false;
  if (scale_lut_[k] == ~0u) return false;
  if (scale_lut_[k] != 0) return true;
  const glapi::Api* gl = glapi::get();
  if (uniform4fv_ == nullptr) {
    scale_lut_[k] = ~0u;
    error_ = "display filters (xbrzlut): no glUniform4fv; the 3.1 scaler stays";
    std::fprintf(stderr, "[present] %s\n", error_.c_str());
    return false;
  }
  char name[16];
  std::snprintf(name, sizeof name, "xbrz_lut%d", k);
  std::string err;
  const unsigned p = program(kFsScaleLut, name, &err);
  if (p == 0) {
    scale_lut_[k] = ~0u;
    error_ = err;
    return false;
  }
  while (gl->GetError() != GL_NO_ERROR) {
  }
  const std::vector<float> t = xbrz_weight_table(k);
  gl->UseProgram(p);
  const int loc = gl->GetUniformLocation(p, "uW");
  if (loc >= 0) uniform4fv_(loc, int(t.size() / 4), t.data());
  gl->UseProgram(0);
  if (loc < 0 || gl->GetError() != GL_NO_ERROR) {
    gl->DeleteProgram(p);
    scale_lut_[k] = ~0u;
    error_ = std::string("display filters (xbrzlut): the weight table of ") + name + " could not be set; the 3.1 scaler stays";
    std::fprintf(stderr, "[present] %s\n", error_.c_str());
    return false;
  }
  scale_lut_[k] = p;
  return true;
}

// (b) the fused decision program
bool FilterChain::ensure_fused() {
  if (fused_ == ~0u) return false;
  if (fused_ != 0) return true;
  std::string err;
  const unsigned p = program(kFsFused, "xbrz_fused", &err);
  if (p == 0) {
    fused_ = ~0u;
    error_ = err;
    return false;
  }
  fused_ = p;
  return true;
}

// the k-scaled array (scaled_tex_) into the DS rects of framebuffer 0, bilinear (xBRZ pass 4, HQx pass 3)
void FilterChain::present_scaled(const UiRect* rects, int fb_w, int fb_h) {
  const glapi::Api* gl = glapi::get();
  gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
  gl->Viewport(0, 0, fb_w, fb_h);
  gl->UseProgram(present_);
  gl->BindTexture(GL_TEXTURE_2D_ARRAY, scaled_tex_);
  gl->Uniform1i(gl->GetUniformLocation(present_, "uTex"), 0);
  const int pl = gl->GetUniformLocation(present_, "uLayer"), pr = gl->GetUniformLocation(present_, "uRect"),
            pd = gl->GetUniformLocation(present_, "uDst"), pf = gl->GetUniformLocation(present_, "uFbH");
  for (int layer = 0; layer < 2; ++layer) {
    gl->Uniform1i(pl, layer);
    quad_rect(pr, pd, pf, rects[layer], fb_w, fb_h);
  }
  if (prof_) prof_->mark("present");
}

bool FilterChain::take_gpu_ns(int64_t* ns) {
  if (!timer_ok_ || q_count_ == 0) return false;
  const unsigned q = q_[q_head_];
  int avail = 0;
  if (es_timer_) {   // [AND-15]
    unsigned ua = 0;
    get_quiv_(q, kGlQueryResultAvailable, &ua);
    avail = int(ua);
  } else {
    get_qiv_(q, kGlQueryResultAvailable, &avail);
  }
  if (!avail) return false;
  uint64_t v = 0;
  get_qui64v_(q, kGlQueryResult, &v);
  q_head_ = (q_head_ + 1) % kQ;
  --q_count_;
  if (es_timer_) {
    int disjoint = 0;
    glapi::get()->GetIntegerv(kGlGpuDisjoint, &disjoint);
    if (disjoint) return false;   // the GPU's clock jumped (frequency change, context switch): this result means nothing
  }
  *ns = int64_t(v);
  return true;
}

}  // namespace blt2::present
