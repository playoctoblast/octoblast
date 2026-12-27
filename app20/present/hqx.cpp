// app20/present/hqx.cpp -- see hqx.h (hqx by Maxim Stepin / Cameron Zemek, LGPL-2.1-or-later; this port
// LGPL-2.1-or-later, the notice is in hqx.h).
#include "present/hqx.h"

#include <cstdlib>

namespace blt2::present {

namespace {

#include "present/hqx_rules.h"

struct Tables {
  const HqxOp* ops;
  int per_pos;
  const uint8_t* block_of;
  const uint16_t* rules;
};

Tables tables(int scale) {
  switch (scale) {
    case 2: return {&kHq2xOps[0][0], kHq2xOpsPerPos, kHq2xBlockOf, &kHq2xRules[0][0]};
    case 3: return {&kHq3xOps[0][0], kHq3xOpsPerPos, kHq3xBlockOf, &kHq3xRules[0][0]};
    default: return {&kHq4xOps[0][0], kHq4xOpsPerPos, kHq4xBlockOf, &kHq4xRules[0][0]};
  }
}

// ── the reference's RGBtoYUV (init.c) ──
// y = (uint32_t)(0.299*r + 0.587*g + 0.114*b); u = (uint32_t)(-0.169*r - 0.331*g + 0.5*b) + 128;
// v = (uint32_t)(0.5*r - 0.419*g - 0.081*b) + 128 -- evaluated here exactly as written, one rounding per operation
// (volatile: no fused multiply-add on any compiler, as an x86-64 build of the reference has none).
double ref_y(int r, int g, int b) {
  volatile double p0 = 0.299 * double(r);
  volatile double p1 = 0.587 * double(g);
  volatile double s = p0 + p1;
  volatile double p2 = 0.114 * double(b);
  volatile double t = s + p2;
  return t;
}
double ref_u(int r, int g, int b) {
  volatile double p0 = -0.169 * double(r);
  volatile double p1 = 0.331 * double(g);
  volatile double s = p0 - p1;
  volatile double p2 = 0.5 * double(b);
  volatile double t = s + p2;
  return t;
}
double ref_v(int r, int g, int b) {
  volatile double p0 = 0.5 * double(r);
  volatile double p1 = 0.419 * double(g);
  volatile double s = p0 - p1;
  volatile double p2 = 0.081 * double(b);
  volatile double t = s - p2;
  return t;
}

// the reference's conversion with its x86-64 meaning: truncation toward zero (C's (uint32_t) of a negative double is
// undefined; x86-64 builds convert through a 64-bit signed integer)
int trunc0(double d) { return int(static_cast<long long>(d)); }
int quot0(int n) { return n >= 0 ? n / 1000 : -((-n) / 1000); }   // the exact quotient n / 1000, toward zero
int sgn(int n) { return (n > 0) - (n < 0); }

struct Fix {
  std::vector<uint8_t> tex = std::vector<uint8_t>(size_t(256) * 256 * 4, 0);
  HqxYuvFixStats stats;
};

// One whole-valued component: 0 = the double gives the exact value, 1 = one step nearer zero (the fix), 2 = anything
// else (never on IEEE-754 doubles: the error of three roundings is ~1e-13, the next quotient is 1 away)
int classify(int exact, double d) {
  const int t = trunc0(d);
  if (t == exact) return 0;
  if (exact != 0 && t == exact - sgn(exact)) return 1;
  return 2;
}

Fix build_fix() {
  Fix f;
  for (int r = 0; r < 256; ++r) {
    for (int g = 0; g < 256; ++g) {
      // Y: 114 b = -(299 r + 587 g) (mod 1000) has at most one b in 0..255 (b = (rhs / 2) * 57^-1 mod 500; 57^-1 = 193)
      const int rhs = (1000 - (299 * r + 587 * g) % 1000) % 1000;
      if (rhs % 2 == 0) {
        const int b = (rhs / 2) * 193 % 500;
        const int S = 299 * r + 587 * g + 114 * b;
        if (b <= 255 && S != 0 && S % 1000 == 0) {
          const int k = classify(S / 1000, ref_y(r, g, b));
          if (k == 1) {
            f.tex[(size_t(g) * 256 + size_t(r)) * 4 + 0] = 255;
            ++f.stats.y;
          } else if (k == 2) {
            ++f.stats.unexpected;
          }
        }
      }
      // V: 81 b = 500 r - 419 g (mod 1000): b = rhs * 81^-1 mod 1000 (81^-1 = 321)
      const int rv = ((500 * r - 419 * g) % 1000 + 1000) % 1000;
      const int bv = rv * 321 % 1000;
      const int V = 500 * r - 419 * g - 81 * bv;
      if (bv <= 255 && V != 0 && V % 1000 == 0) {
        const int k = classify(V / 1000, ref_v(r, g, bv));
        if (k == 1) {
          f.tex[(size_t(g) * 256 + size_t(r)) * 4 + 1] = 255;
          ++f.stats.v;
        } else if (k == 2) {
          ++f.stats.unexpected;
        }
      }
    }
  }
  for (int g = 0; g < 256; ++g) {
    for (int b = 0; b < 256; ++b) {
      // U: 169 r = 500 b - 331 g (mod 1000): r = rhs * 169^-1 mod 1000 (169^-1 = 929)
      const int ru = ((500 * b - 331 * g) % 1000 + 1000) % 1000;
      const int r = ru * 929 % 1000;
      const int T = 500 * b - 169 * r - 331 * g;
      if (r <= 255 && T != 0 && T % 1000 == 0) {
        const int k = classify(T / 1000, ref_u(r, g, b));
        if (k == 1) {
          f.tex[(size_t(b) * 256 + size_t(g)) * 4 + 2] = 255;
          ++f.stats.u;
        } else if (k == 2) {
          ++f.stats.unexpected;
        }
      }
    }
  }
  return f;
}

const Fix& fix() {
  static const Fix f = build_fix();
  return f;
}

uint32_t yuv_of(uint32_t rgb, bool use_fix) {
  const int r = int((rgb >> 16) & 255), g = int((rgb >> 8) & 255), b = int(rgb & 255);
  const int S = 299 * r + 587 * g + 114 * b, T = 500 * b - 169 * r - 331 * g, V = 500 * r - 419 * g - 81 * b;
  int y = S / 1000, u = quot0(T), v = quot0(V);
  if (use_fix) {
    const std::vector<uint8_t>& t = fix().tex;
    if (S != 0 && S % 1000 == 0 && t[(size_t(g) * 256 + size_t(r)) * 4 + 0] != 0) y -= 1;
    if (V != 0 && V % 1000 == 0 && t[(size_t(g) * 256 + size_t(r)) * 4 + 1] != 0) v -= sgn(V);
    if (T != 0 && T % 1000 == 0 && t[(size_t(b) * 256 + size_t(g)) * 4 + 2] != 0) u -= sgn(T);
  }
  return (uint32_t(y) << 16) | (uint32_t(u + 128) << 8) | uint32_t(v + 128);
}

// the HQx GLSL (port of common.h, init.c and the pattern/switch logic of hq{2,3,4}x.c; see hqx.h)
const char* const kGlslCommon = R"(uniform sampler2DArray uSrc;
uniform int uLayer;
ivec3 px(ivec2 p) {
  p = clamp(p, ivec2(0, 0), ivec2(255, 191));   // the reference's edge rule: a missing neighbour is the nearest pixel
  return ivec3(texelFetch(uSrc, ivec3(p, uLayer), 0).rgb * 255.0 + 0.5);
}
)";

// pass 1 per source pixel: the 3x3 neighbourhood in the reference's YUV, the pattern (bit per neighbour w1..w9 without
// w5 that differs from w5) and the edge tests Diff(w2,w6), Diff(w6,w8), Diff(w8,w4), Diff(w4,w2)
const char* const kGlslPre = R"(uniform sampler2DArray uFix;   // hqx_yuv_fix(): .r Y and .g V at (r, g), .b U at (g, b)
out vec4 oCode;
ivec3 yuv(ivec3 c) {
  int S = 299 * c.r + 587 * c.g + 114 * c.b;
  int T = 500 * c.b - 169 * c.r - 331 * c.g;
  int V = 500 * c.r - 419 * c.g - 81 * c.b;
  int aT = abs(T);
  int aV = abs(V);
  int y = S / 1000;
  int u = sign(T) * (aT / 1000);
  int v = sign(V) * (aV / 1000);
  bool wy = S != 0 && S % 1000 == 0;
  bool wv = aV != 0 && aV % 1000 == 0;
  if (wy || wv) {
    vec4 f = texelFetch(uFix, ivec3(c.r, c.g, 0), 0);
    if (wy && f.r > 0.5) y -= 1;
    if (wv && f.g > 0.5) v -= sign(V);
  }
  if (aT != 0 && aT % 1000 == 0 && texelFetch(uFix, ivec3(c.g, c.b, 0), 0).b > 0.5) u -= sign(T);
  return ivec3(y, u + 128, v + 128);
}
bool differ(ivec3 a, ivec3 b) {
  ivec3 d = abs(a - b);
  return d.x > 48 || d.y > 7 || d.z > 6;
}
void main() {
  ivec2 s = ivec2(gl_FragCoord.xy);
  ivec3 q[9];
  for (int i = 0; i < 9; ++i) q[i] = yuv(px(s + ivec2(i % 3 - 1, i / 3 - 1)));
  int pattern = 0;
  int flag = 1;
  for (int i = 0; i < 9; ++i) {
    if (i == 4) continue;
    if (differ(q[4], q[i])) pattern |= flag;
    flag <<= 1;
  }
  int edges = (differ(q[1], q[5]) ? 1 : 0) | (differ(q[5], q[7]) ? 2 : 0) | (differ(q[7], q[3]) ? 4 : 0) |
              (differ(q[3], q[1]) ? 8 : 0);
  oCode = vec4(float(pattern), float(edges), 0.0, 0.0) / 255.0;
}
)";

// pass 2 per output pixel: the rule of (pattern, edges, position) from the table, then the interpolation in integers
const char* const kGlslScale = R"(uniform sampler2DArray uCode;
uniform sampler2DArray uRules;
out vec4 oColor;
ivec2 nb(int i) { return ivec2(i % 3 - 1, i / 3 - 1); }
void main() {
  const int N = HQX_SCALE;
  ivec2 o = ivec2(gl_FragCoord.xy);
  ivec2 s = o / N;
  int pos = (o.y - s.y * N) * N + (o.x - s.x * N);
  ivec2 code = ivec2(texelFetch(uCode, ivec3(s, uLayer), 0).rg * 255.0 + 0.5);
  int idx = (code.x * 16 + code.y) * (N * N) + pos;
  ivec4 r = ivec4(texelFetch(uRules, ivec3(idx & 255, idx >> 8, 0), 0) * 255.0 + 0.5);
  ivec3 c = (r.z & 15) * px(s + nb(r.x & 15)) + (r.z >> 4) * px(s + nb(r.x >> 4)) + r.w * px(s + nb(r.y & 15));
  c = c >> (r.y >> 4);
  oColor = vec4(vec3(c) / 255.0, 1.0);
}
)";

}  // namespace

HqxWeights hqx_weights(const HqxOp& op) {
  // common.h: Interp1..Interp10 = Interpolate_2/_3 with these weights and shifts; 0 = the copy
  static const int kW[11][4] = {{1, 0, 0, 0}, {3, 1, 0, 2}, {2, 1, 1, 2}, {7, 1, 0, 3}, {2, 7, 7, 4}, {1, 1, 0, 1},
                                {5, 2, 1, 3}, {6, 1, 1, 3}, {5, 3, 0, 3}, {2, 3, 3, 3}, {14, 1, 1, 4}};
  const int n = op.interp <= 10 ? op.interp : 0;
  HqxWeights w{};
  w.idx[0] = op.a;
  w.idx[1] = kW[n][1] != 0 ? op.b : 5;
  w.idx[2] = kW[n][2] != 0 ? op.c : 5;
  for (int i = 0; i < 3; ++i) w.w[i] = kW[n][i];
  w.shift = kW[n][3];
  return w;
}

HqxOp hqx_op(int scale, int pattern, int edges, int pos) {
  if (scale < kHqxMinScale || scale > kHqxMaxScale || pos < 0 || pos >= scale * scale) return HqxOp{0, 5, 0, 0};
  const Tables t = tables(scale);
  const uint16_t rule = t.rules[size_t(t.block_of[pattern & 255]) * size_t(scale * scale) + size_t(pos)];
  const int edge = rule & 7, ti = (rule >> 3) & 31, fi = (rule >> 8) & 31;
  const int m = (edge == 0 || ((edges >> (edge - 1)) & 1) != 0) ? ti : fi;
  return t.ops[size_t(pos) * size_t(t.per_pos) + size_t(m)];
}

uint32_t hqx_yuv(uint32_t rgb) { return yuv_of(rgb, true); }

bool hqx_yuv_differ(uint32_t a, uint32_t b) {
  return std::abs(int((a >> 16) & 255) - int((b >> 16) & 255)) > 48 || std::abs(int((a >> 8) & 255) - int((b >> 8) & 255)) > 7 ||
         std::abs(int(a & 255) - int(b & 255)) > 6;
}

const std::vector<uint8_t>& hqx_yuv_fix() { return fix().tex; }
HqxYuvFixStats hqx_yuv_fix_stats() { return fix().stats; }

std::vector<uint8_t> hqx_rule_lut(int scale) {
  if (scale < kHqxMinScale || scale > kHqxMaxScale) return {};
  const int kk = scale * scale;
  std::vector<uint8_t> lut(size_t(256) * 16 * size_t(kk) * 4, 0);
  for (int pattern = 0; pattern < 256; ++pattern) {
    for (int edges = 0; edges < 16; ++edges) {
      for (int pos = 0; pos < kk; ++pos) {
        const HqxWeights w = hqx_weights(hqx_op(scale, pattern, edges, pos));
        uint8_t* t = &lut[(size_t(pattern * 16 + edges) * size_t(kk) + size_t(pos)) * 4];
        t[0] = uint8_t((w.idx[0] - 1) | ((w.idx[1] - 1) << 4));
        t[1] = uint8_t((w.idx[2] - 1) | (w.shift << 4));
        t[2] = uint8_t(w.w[0] | (w.w[1] << 4));
        t[3] = uint8_t(w.w[2]);
      }
    }
  }
  return lut;
}

const char* hqx_glsl_common() { return kGlslCommon; }
const char* hqx_glsl_pre() { return kGlslPre; }
const char* hqx_glsl_scale() { return kGlslScale; }

void hqx_cpu(const uint32_t* src, int w, int h, int scale, uint32_t* dst, bool yuv_fix) {
  if (scale < kHqxMinScale || scale > kHqxMaxScale || w <= 0 || h <= 0) return;
  std::vector<uint32_t> yuv(size_t(w) * size_t(h));
  for (size_t i = 0; i < yuv.size(); ++i) yuv[i] = yuv_of(src[i], yuv_fix);
  const size_t ow = size_t(w) * size_t(scale);
  for (int y = 0; y < h; ++y) {
    const int ys[3] = {y > 0 ? y - 1 : 0, y, y < h - 1 ? y + 1 : h - 1};
    for (int x = 0; x < w; ++x) {
      const int xs[3] = {x > 0 ? x - 1 : 0, x, x < w - 1 ? x + 1 : w - 1};
      uint32_t c[10], q[10];
      for (int i = 1; i <= 9; ++i) {
        const size_t at = size_t(ys[(i - 1) / 3]) * size_t(w) + size_t(xs[(i - 1) % 3]);
        c[i] = src[at];
        q[i] = yuv[at];
      }
      int pattern = 0, flag = 1;
      for (int i = 1; i <= 9; ++i) {
        if (i == 5) continue;
        if (c[i] != c[5] && hqx_yuv_differ(q[5], q[i])) pattern |= flag;
        flag <<= 1;
      }
      const int edges = (hqx_yuv_differ(q[2], q[6]) ? 1 : 0) | (hqx_yuv_differ(q[6], q[8]) ? 2 : 0) |
                        (hqx_yuv_differ(q[8], q[4]) ? 4 : 0) | (hqx_yuv_differ(q[4], q[2]) ? 8 : 0);
      for (int pos = 0; pos < scale * scale; ++pos) {
        const HqxWeights wt = hqx_weights(hqx_op(scale, pattern, edges, pos));
        uint32_t out = 0xFF000000u;
        for (int sh = 0; sh <= 16; sh += 8) {
          int sum = 0;
          for (int i = 0; i < 3; ++i) sum += wt.w[i] * int((c[wt.idx[i]] >> sh) & 255);
          out |= uint32_t(sum >> wt.shift) << sh;
        }
        dst[size_t(y * scale + pos / scale) * ow + size_t(x * scale + pos % scale)] = out;
      }
    }
  }
}

}  // namespace blt2::present
