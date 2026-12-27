// app20/present/xbrz.cpp -- see xbrz.h (xBRZ by Zenju, GPL-3.0; this port GPL-3.0).
#include "present/xbrz.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace blt2::present {

namespace {

using Taps = std::vector<XbrzTap>;

// The blend tables of the xBRZ scalers (Scaler2x..Scaler6x): blendLineShallow, blendLineSteepAndShallow,
// blendLineDiagonal and blendCorner, as (row, column, m, d) in the rotated block; blendLineSteep is blendLineShallow
// with row and column swapped.
struct Scale {
  Taps shallow, steep_shallow, diagonal, corner;
};

Scale table(int n) {
  switch (n) {
    case 2:
      return {{{1, 0, 1, 4}, {1, 1, 3, 4}},
              {{1, 0, 1, 4}, {0, 1, 1, 4}, {1, 1, 5, 6}},
              {{1, 1, 1, 2}},
              {{1, 1, 21, 100}}};
    case 3:
      return {{{2, 0, 1, 4}, {1, 2, 1, 4}, {2, 1, 3, 4}, {2, 2, 1, 1}},
              {{2, 0, 1, 4}, {0, 2, 1, 4}, {2, 1, 3, 4}, {1, 2, 3, 4}, {2, 2, 1, 1}},
              {{1, 2, 1, 8}, {2, 1, 1, 8}, {2, 2, 7, 8}},
              {{2, 2, 45, 100}}};
    case 4:
      return {{{3, 0, 1, 4}, {2, 2, 1, 4}, {3, 1, 3, 4}, {2, 3, 3, 4}, {3, 2, 1, 1}, {3, 3, 1, 1}},
              {{3, 1, 3, 4}, {1, 3, 3, 4}, {3, 0, 1, 4}, {0, 3, 1, 4}, {2, 2, 1, 3}, {3, 3, 1, 1}, {3, 2, 1, 1}, {2, 3, 1, 1}},
              {{3, 2, 1, 2}, {2, 3, 1, 2}, {3, 3, 1, 1}},
              {{3, 3, 68, 100}, {3, 2, 9, 100}, {2, 3, 9, 100}}};
    case 5:
      return {{{4, 0, 1, 4}, {3, 2, 1, 4}, {2, 4, 1, 4}, {4, 1, 3, 4}, {3, 3, 3, 4},
               {4, 2, 1, 1}, {4, 3, 1, 1}, {4, 4, 1, 1}, {3, 4, 1, 1}},
              {{0, 4, 1, 4}, {2, 3, 1, 4}, {1, 4, 3, 4}, {4, 0, 1, 4}, {3, 2, 1, 4}, {4, 1, 3, 4}, {3, 3, 2, 3},
               {2, 4, 1, 1}, {3, 4, 1, 1}, {4, 4, 1, 1}, {4, 2, 1, 1}, {4, 3, 1, 1}},
              {{4, 2, 1, 8}, {3, 3, 1, 8}, {2, 4, 1, 8}, {4, 3, 7, 8}, {3, 4, 7, 8}, {4, 4, 1, 1}},
              {{4, 4, 86, 100}, {4, 3, 23, 100}, {3, 4, 23, 100}}};
    case 6:
      return {{{5, 0, 1, 4}, {4, 2, 1, 4}, {3, 4, 1, 4}, {5, 1, 3, 4}, {4, 3, 3, 4}, {3, 5, 3, 4},
               {5, 2, 1, 1}, {5, 3, 1, 1}, {5, 4, 1, 1}, {5, 5, 1, 1}, {4, 4, 1, 1}, {4, 5, 1, 1}},
              {{0, 5, 1, 4}, {2, 4, 1, 4}, {1, 5, 3, 4}, {3, 4, 3, 4}, {5, 0, 1, 4}, {4, 2, 1, 4}, {5, 1, 3, 4}, {4, 3, 3, 4},
               {2, 5, 1, 1}, {3, 5, 1, 1}, {4, 5, 1, 1}, {5, 5, 1, 1}, {4, 4, 1, 1}, {5, 4, 1, 1}, {5, 2, 1, 1}, {5, 3, 1, 1}},
              {{5, 3, 1, 2}, {4, 4, 1, 2}, {3, 5, 1, 2}, {4, 5, 1, 1}, {5, 5, 1, 1}, {5, 4, 1, 1}},
              {{5, 5, 97, 100}, {4, 5, 42, 100}, {5, 4, 42, 100}, {5, 3, 6, 100}, {3, 5, 6, 100}}};
    default:
      return {};
  }
}

struct AllTables {
  std::array<std::array<Taps, kXbrzPatterns>, kXbrzMaxScale + 1> t{};
  AllTables() {
    for (int n = kXbrzMinScale; n <= kXbrzMaxScale; ++n) {
      const Scale s = table(n);
      Taps steep;
      for (const XbrzTap& x : s.shallow) steep.push_back({x.j, x.i, x.m, x.d});
      t[size_t(n)][size_t(XbrzPattern::Shallow)] = s.shallow;
      t[size_t(n)][size_t(XbrzPattern::Steep)] = steep;
      t[size_t(n)][size_t(XbrzPattern::SteepShallow)] = s.steep_shallow;
      t[size_t(n)][size_t(XbrzPattern::Diagonal)] = s.diagonal;
      t[size_t(n)][size_t(XbrzPattern::Corner)] = s.corner;
    }
  }
};

const AllTables& tables() {
  static const AllTables t;
  return t;
}

// ── the CPU form of the shader (float arithmetic in the same order as the GLSL) ──
struct C {
  int r, g, b;
};
C col(uint32_t p) { return {int((p >> 16) & 255u), int((p >> 8) & 255u), int(p & 255u)}; }
bool same(C a, C b) { return a.r == b.r && a.g == b.g && a.b == b.b; }
float dist(C a, C b) {   // distYCbCr, luminance weight 1, BT.2020
  const float dr = float(a.r - b.r), dg = float(a.g - b.g), db = float(a.b - b.b);
  const float kb = 0.0593f, kr = 0.2627f, kg = 1.0f - kb - kr;
  const float y = kr * dr + kg * dg + kb * db;
  const float cb = (0.5f / (1.0f - kb)) * (db - y);
  const float cr = (0.5f / (1.0f - kr)) * (dr - y);
  return std::sqrt(y * y + cb * cb + cr * cr);
}
bool eq(C a, C b) { return dist(a, b) < 30.0f; }

struct Pre {
  int f = 0, g = 0, j = 0, k = 0;
};

// preProcessCorners on the 4x4 kernel around F (a, d, m, p are not used)
Pre preprocess(C b, C c, C e, C f, C g, C h, C i, C j, C k, C l, C n, C o) {
  Pre r;
  if ((same(f, g) && same(j, k)) || (same(f, j) && same(g, k))) return r;
  const float jg = dist(i, f) + dist(f, c) + dist(n, k) + dist(k, h) + 4.0f * dist(j, g);
  const float fk = dist(e, j) + dist(j, o) + dist(b, g) + dist(g, l) + 4.0f * dist(f, k);
  if (jg < fk) {
    const int t = 3.6f * jg < fk ? 2 : 1;
    if (!same(f, g) && !same(f, j)) r.f = t;
    if (!same(k, j) && !same(k, g)) r.k = t;
  } else if (fk < jg) {
    const int t = 3.6f * fk < jg ? 2 : 1;
    if (!same(j, f) && !same(j, k)) r.j = t;
    if (!same(g, f) && !same(g, k)) r.g = t;
  }
  return r;
}

constexpr int kRot[4][9] = {{0, 1, 2, 3, 4, 5, 6, 7, 8},
                            {6, 3, 0, 7, 4, 1, 8, 5, 2},
                            {8, 7, 6, 5, 4, 3, 2, 1, 0},
                            {2, 5, 8, 1, 4, 7, 0, 3, 6}};

}  // namespace

const std::vector<XbrzTap>& xbrz_taps(int scale, XbrzPattern p) {
  static const std::vector<XbrzTap> none;
  if (scale < kXbrzMinScale || scale > kXbrzMaxScale) return none;
  return tables().t[size_t(scale)][size_t(p)];
}

std::string xbrz_glsl_weights(int scale) {
  std::string s = "ivec2 xbrz_w(int pat, int i, int j) {\n";
  for (int p = 0; p < kXbrzPatterns; ++p) {
    const auto& taps = xbrz_taps(scale, XbrzPattern(p));
    if (taps.empty()) continue;
    s += "  if (pat == " + std::to_string(p) + ") {\n";
    for (const XbrzTap& t : taps) {
      char b[96];
      std::snprintf(b, sizeof b, "    if (i == %d && j == %d) return ivec2(%d, %d);\n", t.i, t.j, t.m, t.d);
      s += b;
    }
    s += "    return ivec2(0, 1);\n  }\n";
  }
  s += "  return ivec2(0, 1);\n}\n";
  return s;
}

std::vector<float> xbrz_weight_table(int scale) {
  if (scale < kXbrzMinScale || scale > kXbrzMaxScale) return {};
  std::vector<float> t(size_t(kXbrzPatterns) * size_t(scale) * size_t(scale) * 4u, 0.0f);
  for (int p = 0; p < kXbrzPatterns; ++p) {
    for (int i = 0; i < scale; ++i) {
      for (int j = 0; j < scale; ++j) {
        float* e = &t[((size_t(p) * size_t(scale) + size_t(i)) * size_t(scale) + size_t(j)) * 4u];
        e[0] = 0.0f, e[1] = 1.0f, e[2] = 1.0f, e[3] = 0.0f;
        for (const XbrzTap& x : xbrz_taps(scale, XbrzPattern(p))) {
          if (x.i != i || x.j != j) continue;   // xbrz_glsl_weights returns the first matching tap: the same here
          e[0] = float(x.m), e[1] = float(x.d - x.m), e[2] = 1.0f / float(x.d);
          break;
        }
      }
    }
  }
  return t;
}

void xbrz_cpu(const uint32_t* src, int w, int h, int scale, uint32_t* dst) {
  if (scale < kXbrzMinScale || scale > kXbrzMaxScale || w <= 0 || h <= 0) return;
  auto px = [&](int x, int y) {
    x = x < 0 ? 0 : (x >= w ? w - 1 : x);
    y = y < 0 ? 0 : (y >= h ? h - 1 : y);
    return col(src[size_t(y) * size_t(w) + size_t(x)]);
  };
  // the kernel results for F = (x, y), x in -1..w-1, y in -1..h-1 (stored at x + 1, y + 1). Row y = -1 is never
  // evaluated: xBRZ starts its pre-processing at the first row, so the top corners of row 0 never blend.
  const int iw = w + 1, ih = h + 1;
  std::vector<Pre> info(size_t(iw) * size_t(ih));
  for (int y = 0; y < h; ++y) {
    for (int x = -1; x < w; ++x) {
      info[size_t(y + 1) * size_t(iw) + size_t(x + 1)] =
          preprocess(px(x, y - 1), px(x + 1, y - 1), px(x - 1, y), px(x, y), px(x + 1, y), px(x + 2, y), px(x - 1, y + 1),
                     px(x, y + 1), px(x + 1, y + 1), px(x + 2, y + 1), px(x, y + 2), px(x + 1, y + 2));
    }
  }
  auto at = [&](int x, int y) -> const Pre& { return info[size_t(y + 1) * size_t(iw) + size_t(x + 1)]; };
  const int ow = w * scale;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const C e = px(x, y);
      int out[64][3];
      for (int q = 0; q < scale * scale; ++q) out[q][0] = e.r, out[q][1] = e.g, out[q][2] = e.b;
      // corners of pixel (x, y): TL, TR, BR, BL
      const int corner[4] = {at(x - 1, y - 1).k, at(x, y - 1).j, at(x, y).f, at(x - 1, y).g};
      if (corner[0] + corner[1] + corner[2] + corner[3] != 0) {
        const C k9[9] = {px(x - 1, y - 1), px(x, y - 1), px(x + 1, y - 1), px(x - 1, y), e,
                         px(x + 1, y),     px(x - 1, y + 1), px(x, y + 1), px(x + 1, y + 1)};
        for (int rot = 0; rot < 4; ++rot) {
          const int tl = corner[(0 + 4 - rot) % 4], tr = corner[(1 + 4 - rot) % 4], br = corner[(2 + 4 - rot) % 4],
                    bl = corner[(3 + 4 - rot) % 4];
          if (br == 0) continue;
          (void)tl;
          const C a = k9[kRot[rot][0]], b = k9[kRot[rot][1]], c = k9[kRot[rot][2]], d = k9[kRot[rot][3]],
                  f = k9[kRot[rot][5]], g = k9[kRot[rot][6]], hh = k9[kRot[rot][7]], ii = k9[kRot[rot][8]];
          (void)a;
          bool line = true;
          if (br < 2) {
            if (tr != 0 && !eq(e, g)) line = false;
            else if (bl != 0 && !eq(e, c)) line = false;
            else if (!eq(e, ii) && eq(g, hh) && eq(hh, f) && eq(f, c)) line = false;
          }
          const C blend = dist(e, f) <= dist(e, hh) ? f : hh;
          XbrzPattern pat = XbrzPattern::Corner;
          if (line) {
            const float fg = dist(f, g), hc = dist(hh, c);
            const bool shallow = 2.2f * fg <= hc && !same(e, g) && !same(d, g);
            const bool steep = 2.2f * hc <= fg && !same(e, c) && !same(b, c);
            pat = shallow ? (steep ? XbrzPattern::SteepShallow : XbrzPattern::Shallow)
                          : (steep ? XbrzPattern::Steep : XbrzPattern::Diagonal);
          }
          for (const XbrzTap& t : xbrz_taps(scale, pat)) {
            // rotated (i, j) -> the block's own (row, column)
            int r = t.i, cc = t.j;
            const int n1 = scale - 1;
            if (rot == 1) r = n1 - t.j, cc = t.i;
            if (rot == 2) r = n1 - t.i, cc = n1 - t.j;
            if (rot == 3) r = t.j, cc = n1 - t.i;
            int* o = out[r * scale + cc];
            o[0] = (blend.r * t.m + o[0] * (t.d - t.m)) / t.d;
            o[1] = (blend.g * t.m + o[1] * (t.d - t.m)) / t.d;
            o[2] = (blend.b * t.m + o[2] * (t.d - t.m)) / t.d;
          }
        }
      }
      for (int r = 0; r < scale; ++r) {
        for (int cc = 0; cc < scale; ++cc) {
          const int* o = out[r * scale + cc];
          dst[size_t(y * scale + r) * size_t(ow) + size_t(x * scale + cc)] =
              0xFF000000u | (uint32_t(o[0]) << 16) | (uint32_t(o[1]) << 8) | uint32_t(o[2]);
        }
      }
    }
  }
}

}  // namespace blt2::present
