// app20/present/video_frame.cpp -- [3.5 VIDEO-CERCEVE] see video_frame.h.
#include "present/video_frame.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>

#include "present/filter_chain.h"   // auto_xbrz_scale, auto_hqx_scale (the GPU chain's factor rule)
#include "present/hqx.h"
#include "present/xbrz.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/imgui/imstb_truetype.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace blt2::present::video {

namespace {

// ───────────────────────────── filters ─────────────────────────────

struct F3 {
  float r, g, b;
};
inline F3 unpack(uint32_t v) { return F3{float((v >> 16) & 0xFF) / 255.0f, float((v >> 8) & 0xFF) / 255.0f, float(v & 0xFF) / 255.0f}; }
inline uint8_t to8(float v) {
  v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
  return uint8_t(v * 255.0f + 0.5f);
}
inline uint32_t pack(float r, float g, float b) { return 0xFF000000u | (uint32_t(to8(r)) << 16) | (uint32_t(to8(g)) << 8) | uint32_t(to8(b)); }

// "Filtresiz" (the app's Standart): gl_present.cpp's integer nearest, texel = floor((p + 0.5) * 256 / w)
void nearest(const uint32_t* src, int w, int h, uint32_t* dst, size_t stride, int row0, int row1) {
  std::vector<int> tx(static_cast<size_t>(w));
  for (int x = 0; x < w; ++x) tx[size_t(x)] = std::min(kDsW - 1, ((2 * x + 1) * kDsW) / (2 * w));
  for (int y = row0; y < row1; ++y) {
    const int ty = std::min(kDsH - 1, ((2 * y + 1) * kDsH) / (2 * h));
    const uint32_t* s = src + size_t(ty) * kDsW;
    uint32_t* d = dst + size_t(y) * stride;
    for (int x = 0; x < w; ++x) d[x] = s[tx[size_t(x)]] | 0xFF000000u;
  }
}

// filter_chain.cpp's kFsCrt on the CPU, line for line (p = the pixel centre in the rect, gl_FragCoord.x = mask_x0 + x)
void crt(const uint32_t* src, int w, int h, uint32_t* dst, size_t stride, int row0, int row1, int mask_x0) {
  const float sx = float(w) / float(kDsW), sy = float(h) / float(kDsH);
  auto lin = [&](int x, int y) {
    x = std::clamp(x, 0, kDsW - 1);
    y = std::clamp(y, 0, kDsH - 1);
    const F3 c = unpack(src[size_t(y) * kDsW + size_t(x)]);
    return F3{c.r * c.r, c.g * c.g, c.b * c.b};
  };
  auto beam = [](float d, float c) {
    const float iw = 1.0f / std::min(0.24f + 0.18f * std::sqrt(c), 0.36f);
    return std::exp(-0.5f * (d * d) * iw * iw) * iw;   // [3.7 Y-CRT] area 2.5
  };
  const float strength = std::clamp((sy - 1.5f) / 1.5f, 0.0f, 1.0f);
  const float m = 1.0f + (0.72f - 1.0f) * std::clamp(sx - 2.5f, 0.0f, 1.0f);
  const float gain = 3.0f / (1.0f + 2.0f * m);   // [3.7 Y-CRT] the grille's mean light is 1
  for (int y = row0; y < row1; ++y) {
    const float s_y = (float(y) + 0.5f) / sy;
    const float y0 = std::floor(s_y - 0.5f);
    const float dy = s_y - (y0 + 0.5f);
    const int yi = int(y0);
    const float fy = std::clamp((dy - 0.5f) * sy + 0.5f, 0.0f, 1.0f);
    uint32_t* d = dst + size_t(y) * stride;
    for (int x = 0; x < w; ++x) {
      const float s_x = (float(x) + 0.5f) / sx;
      const float x0 = std::floor(s_x - 0.5f);
      const float fx = std::clamp((s_x - 0.5f - x0 - 0.5f) * sx + 0.5f, 0.0f, 1.0f);
      const int xi = int(x0);
      const F3 a = lin(xi, yi), b = lin(xi + 1, yi), c = lin(xi, yi + 1), e = lin(xi + 1, yi + 1);
      const F3 l0{a.r + (b.r - a.r) * fx, a.g + (b.g - a.g) * fx, a.b + (b.b - a.b) * fx};
      const F3 l1{c.r + (e.r - c.r) * fx, c.g + (e.g - c.g) * fx, c.b + (e.b - c.b) * fx};
      float out[3];
      const float l0v[3] = {l0.r, l0.g, l0.b}, l1v[3] = {l1.r, l1.g, l1.b};
      const int col = (mask_x0 + x) % 3;
      for (int k = 0; k < 3; ++k) {
        const float scan = 0.4f * (l0v[k] * beam(dy, l0v[k]) + l1v[k] * beam(1.0f - dy, l1v[k]));
        const float flat = l0v[k] + (l1v[k] - l0v[k]) * fy;
        float v = flat + (scan - flat) * strength;
        const float top = std::min(v, 1.0f), grille = (k == col ? 1.0f : m) * gain;
        v *= grille + (1.0f - grille) * (0.7f * top * top);   // [3.7 Y-CRT] it pales towards white
        out[k] = std::sqrt(std::clamp(v, 0.0f, 1.0f));
      }
      d[x] = pack(out[0], out[1], out[2]);
    }
  }
}

// xBRZ / HQx: the k-times picture of the source rows [a, b) (the CPU forms the GPU passes are checked against), then
// filter_chain.cpp's kFsPresent: bilinear (GL_LINEAR, clamp to edge) of the k-times array into the rect
void scaled(DisplayFilter f, const uint32_t* src, int w, int h, uint32_t* dst, size_t stride, int row0, int row1) {
  const int k = filter_factor(f, w, h);
  const int kw = kDsW * k, kh = kDsH * k;
  const bool exact = (w == kw && h == kh);
  // the k-times rows this band reads, and the source rows behind them with a margin (both filters look at most 2 rows away;
  // the banded result equals the whole-screen one: video_frame_tests)
  int r_lo, r_hi;
  if (exact) {
    r_lo = row0, r_hi = row1 - 1;
  } else {
    r_lo = int(std::floor((float(row0) + 0.5f) * float(kh) / float(h) - 0.5f));
    r_hi = int(std::floor((float(row1 - 1) + 0.5f) * float(kh) / float(h) - 0.5f)) + 1;
  }
  r_lo = std::clamp(r_lo, 0, kh - 1);
  r_hi = std::clamp(r_hi, 0, kh - 1);
  constexpr int kMargin = 4;
  const int a = std::max(0, r_lo / k - kMargin), b = std::min(kDsH, r_hi / k + 1 + kMargin);
  const int sub_h = b - a;
  std::vector<uint32_t> big;   // per band (no thread_local: present/ is also compiled by the console hosts)
  big.resize(size_t(kw) * size_t(sub_h) * size_t(k));
  if (f == DisplayFilter::Xbrz) xbrz_cpu(src + size_t(a) * kDsW, kDsW, sub_h, k, big.data());
  else hqx_cpu(src + size_t(a) * kDsW, kDsW, sub_h, k, big.data());
  const int base = a * k;   // k-times row of big's row 0
  auto row_of = [&](int r) { return big.data() + size_t(std::clamp(r, 0, kh - 1) - base) * size_t(kw); };
  if (exact) {
    for (int y = row0; y < row1; ++y) std::memcpy(dst + size_t(y) * stride, row_of(y), size_t(w) * 4);
    return;
  }
  // per column: the two texels and the weight (the same for every row)
  std::vector<int> cx0, cx1;
  std::vector<float> cfx;
  cx0.resize(size_t(w)), cx1.resize(size_t(w)), cfx.resize(size_t(w));
  for (int x = 0; x < w; ++x) {
    const float t = (float(x) + 0.5f) / float(w) * float(kw) - 0.5f;
    const float i0 = std::floor(t);
    cfx[size_t(x)] = t - i0;
    cx0[size_t(x)] = std::clamp(int(i0), 0, kw - 1);
    cx1[size_t(x)] = std::clamp(int(i0) + 1, 0, kw - 1);
  }
  for (int y = row0; y < row1; ++y) {
    const float t = (float(y) + 0.5f) / float(h) * float(kh) - 0.5f;
    const float i0 = std::floor(t);
    const float fy = t - i0;
    const uint32_t* r0 = row_of(int(i0));
    const uint32_t* r1 = row_of(int(i0) + 1);
    uint32_t* d = dst + size_t(y) * stride;
    for (int x = 0; x < w; ++x) {
      const float fx = cfx[size_t(x)];
      const uint32_t p00 = r0[cx0[size_t(x)]], p01 = r0[cx1[size_t(x)]], p10 = r1[cx0[size_t(x)]], p11 = r1[cx1[size_t(x)]];
      uint32_t out = 0xFF000000u;
      for (int sh = 0; sh <= 16; sh += 8) {
        const float v00 = float((p00 >> sh) & 0xFF), v01 = float((p01 >> sh) & 0xFF), v10 = float((p10 >> sh) & 0xFF),
                    v11 = float((p11 >> sh) & 0xFF);
        const float top = v00 + (v01 - v00) * fx, bot = v10 + (v11 - v10) * fx;
        const float v = top + (bot - top) * fy;
        out |= uint32_t(std::clamp(int(v + 0.5f), 0, 255)) << sh;
      }
      d[x] = out;
    }
  }
}

// ───────────────────────────── colours (ui/theme.h; video_frame_tests checks them against it) ─────────────────────────────

struct Rgba {
  uint8_t r, g, b, a;
};
constexpr Rgba rgb(uint8_t r, uint8_t g, uint8_t b) { return Rgba{r, g, b, 255}; }
constexpr Rgba rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return Rgba{r, g, b, a}; }
namespace col {
constexpr Rgba kBg = rgb(11, 16, 48);
constexpr Rgba kPanel = rgba(17, 26, 62, 214);
constexpr Rgba kPanelBorder = rgb(46, 60, 126);
constexpr Rgba kRow = rgb(26, 36, 82);
constexpr Rgba kText = rgb(255, 255, 255);
constexpr Rgba kSoft = rgb(201, 211, 245);
constexpr Rgba kFaint = rgb(141, 154, 199);
constexpr Rgba kAccent = rgb(255, 199, 44);
constexpr Rgba kAccentTop = rgb(255, 213, 79);
constexpr Rgba kInk = rgb(22, 15, 61);
constexpr Rgba kLogoBlue = rgb(30, 64, 175);
constexpr Rgba kRing2 = rgb(135, 144, 181);   // player_border(1): P2's black dot gets a light ring
constexpr Rgba kPlayer[8] = {rgb(244, 246, 251), rgb(43, 47, 58),  rgb(229, 72, 77),  rgb(59, 130, 246),
                             rgb(52, 199, 89),   rgb(255, 199, 44), rgb(244, 114, 182), rgb(34, 211, 238)};
constexpr Rgba kGoldRow = rgba(255, 199, 44, 51);   // ANAHTAR-HUD B3: accent at 20 %
}  // namespace col
inline Rgba with_alpha(Rgba c, float a) { return Rgba{c.r, c.g, c.b, uint8_t(std::clamp(float(c.a) * a, 0.0f, 255.0f))}; }

// ───────────────────────────── canvas ─────────────────────────────

struct Canvas {
  uint32_t* px = nullptr;
  int w = 0, h = 0;
  size_t stride = 0;   // words
  // [3.7 P-VIDEO2] pixels per layout unit: the shapes and texts below take the Normal picture's coordinates and are drawn at the picture's
  // own size (1 = as before, the very same pixels). blend() and fill() are in pixels
  float u = 1.0f;

  void blend(int x, int y, Rgba c, float cov) {
    if (x < 0 || y < 0 || x >= w || y >= h || cov <= 0.0f) return;
    const float a = std::min(1.0f, cov) * float(c.a) / 255.0f;
    if (a <= 0.0f) return;
    uint32_t& d = px[size_t(y) * stride + size_t(x)];
    const float dr = float((d >> 16) & 0xFF), dg = float((d >> 8) & 0xFF), db = float(d & 0xFF);
    const uint32_t r = uint32_t(dr + (float(c.r) - dr) * a + 0.5f), g = uint32_t(dg + (float(c.g) - dg) * a + 0.5f),
                   b = uint32_t(db + (float(c.b) - db) * a + 0.5f);
    d = 0xFF000000u | (std::min(r, 255u) << 16) | (std::min(g, 255u) << 8) | std::min(b, 255u);
  }
  void fill(Rgba c) {
    const uint32_t v = 0xFF000000u | (uint32_t(c.r) << 16) | (uint32_t(c.g) << 8) | uint32_t(c.b);
    for (int y = 0; y < h; ++y) std::fill(px + size_t(y) * stride, px + size_t(y) * stride + size_t(w), v);
  }
  // signed distance of the rounded rect (x0, y0, x1, y1, radius r) at (px, py): < 0 inside
  static float rr_dist(float x0, float y0, float x1, float y1, float r, float x, float y) {
    const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    const float hx = (x1 - x0) * 0.5f - r, hy = (y1 - y0) * 0.5f - r;
    const float qx = std::fabs(x - cx) - hx, qy = std::fabs(y - cy) - hy;
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
  }
  void rrect(float x0, float y0, float x1, float y1, float r, Rgba c) {
    x0 *= u, y0 *= u, x1 *= u, y1 *= u, r *= u;
    r = std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f);
    for (int y = int(std::floor(y0)); y < int(std::ceil(y1)); ++y)
      for (int x = int(std::floor(x0)); x < int(std::ceil(x1)); ++x)
        blend(x, y, c, std::clamp(0.5f - rr_dist(x0, y0, x1, y1, r, float(x) + 0.5f, float(y) + 0.5f), 0.0f, 1.0f));
  }
  // a stroke of width sw centred on the rounded rect's edge (SVG / ImGui)
  void rrect_stroke(float x0, float y0, float x1, float y1, float r, float sw, Rgba c) {
    x0 *= u, y0 *= u, x1 *= u, y1 *= u, r *= u, sw *= u;
    r = std::min(r, std::min(x1 - x0, y1 - y0) * 0.5f);
    const float e = sw * 0.5f + 1.0f;
    for (int y = int(std::floor(y0 - e)); y < int(std::ceil(y1 + e)); ++y)
      for (int x = int(std::floor(x0 - e)); x < int(std::ceil(x1 + e)); ++x) {
        const float d = rr_dist(x0, y0, x1, y1, r, float(x) + 0.5f, float(y) + 0.5f);
        blend(x, y, c, std::clamp(0.5f - (std::fabs(d) - sw * 0.5f), 0.0f, 1.0f));
      }
  }
  void circle(float cx, float cy, float r, Rgba c) {
    cx *= u, cy *= u, r *= u;
    for (int y = int(std::floor(cy - r - 1)); y <= int(std::ceil(cy + r + 1)); ++y)
      for (int x = int(std::floor(cx - r - 1)); x <= int(std::ceil(cx + r + 1)); ++x) {
        const float d = std::hypot(float(x) + 0.5f - cx, float(y) + 0.5f - cy) - r;
        blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
      }
  }
  void ring(float cx, float cy, float r, float sw, Rgba c) {
    cx *= u, cy *= u, r *= u, sw *= u;
    const float e = r + sw * 0.5f + 1;
    for (int y = int(std::floor(cy - e)); y <= int(std::ceil(cy + e)); ++y)
      for (int x = int(std::floor(cx - e)); x <= int(std::ceil(cx + e)); ++x) {
        const float d = std::fabs(std::hypot(float(x) + 0.5f - cx, float(y) + 0.5f - cy) - r) - sw * 0.5f;
        blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
      }
  }
  // a line of width sw with round ends
  void capsule(float ax, float ay, float bx, float by, float sw, Rgba c) {
    ax *= u, ay *= u, bx *= u, by *= u, sw *= u;
    const float e = sw * 0.5f + 1;
    const float vx = bx - ax, vy = by - ay, ll = std::max(1e-6f, vx * vx + vy * vy);
    for (int y = int(std::floor(std::min(ay, by) - e)); y <= int(std::ceil(std::max(ay, by) + e)); ++y)
      for (int x = int(std::floor(std::min(ax, bx) - e)); x <= int(std::ceil(std::max(ax, bx) + e)); ++x) {
        const float px_ = float(x) + 0.5f - ax, py_ = float(y) + 0.5f - ay;
        const float t = std::clamp((px_ * vx + py_ * vy) / ll, 0.0f, 1.0f);
        const float d = std::hypot(px_ - vx * t, py_ - vy * t) - sw * 0.5f;
        blend(x, y, c, std::clamp(0.5f - d, 0.0f, 1.0f));
      }
  }
  // a filled polygon (even-odd), 4x4 samples per pixel
  void polygon(std::vector<std::pair<float, float>> pts, Rgba c) {
    if (pts.size() < 3) return;
    for (auto& p : pts) p.first *= u, p.second *= u;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const auto& p : pts) x0 = std::min(x0, p.first), y0 = std::min(y0, p.second), x1 = std::max(x1, p.first), y1 = std::max(y1, p.second);
    auto inside = [&](float x, float y) {
      bool in = false;
      for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
        const float xi = pts[i].first, yi = pts[i].second, xj = pts[j].first, yj = pts[j].second;
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) in = !in;
      }
      return in;
    };
    for (int y = int(std::floor(y0)); y <= int(std::ceil(y1)); ++y)
      for (int x = int(std::floor(x0)); x <= int(std::ceil(x1)); ++x) {
        int n = 0;
        for (int sy = 0; sy < 4; ++sy)
          for (int sx = 0; sx < 4; ++sx) n += inside(float(x) + (float(sx) + 0.5f) / 4.0f, float(y) + (float(sy) + 0.5f) / 4.0f) ? 1 : 0;
        blend(x, y, c, float(n) / 16.0f);
      }
  }
};

// ───────────────────────────── fonts (the app's faces: ui/fonts.cpp) ─────────────────────────────

enum class Face : int { Display, Black, Bold, Logo, Count };
const char* const kFaceFile[int(Face::Count)] = {"Baloo2-ExtraBold.ttf", "Nunito-Black.ttf", "Nunito-Bold.ttf", "LuckiestGuy-Regular.ttf"};

struct Glyph {
  int w = 0, h = 0, xoff = 0, yoff = 0;
  float advance = 0;
  std::vector<uint8_t> a;
};

struct Fonts {
  struct One {
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
    bool ok = false;
    float asc = 0, desc = 0;   // font units
  };
  std::array<One, int(Face::Count)> f;
  std::map<uint64_t, Glyph> cache;
  std::string error;

  void load(const std::string& dir) {
    for (int i = 0; i < int(Face::Count); ++i) {
      One& o = f[size_t(i)];
      std::ifstream in(dir + "/" + kFaceFile[i], std::ios::binary);
      if (in) o.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
      const int off = o.data.empty() ? -1 : stbtt_GetFontOffsetForIndex(o.data.data(), 0);
      o.ok = off >= 0 && stbtt_InitFont(&o.info, o.data.data(), off) != 0;
      if (o.ok) {
        int a = 0, d = 0, g = 0;
        stbtt_GetFontVMetrics(&o.info, &a, &d, &g);
        o.asc = float(a), o.desc = float(d);
      } else {
        error += std::string(error.empty() ? "" : ", ") + kFaceFile[i];
      }
    }
  }
  bool ok() const {
    for (const One& o : f)
      if (!o.ok) return false;
    return true;
  }
  float scale(Face fc, float em) const { return stbtt_ScaleForMappingEmToPixels(&f[size_t(fc)].info, em); }
  const Glyph& glyph(Face fc, float em, int cp) {
    const uint64_t key = (uint64_t(int(fc)) << 56) | (uint64_t(uint32_t(em * 8.0f)) << 32) | uint64_t(uint32_t(cp));
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Glyph g;
    const One& o = f[size_t(fc)];
    const float s = scale(fc, em);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&o.info, cp, &adv, &lsb);
    g.advance = float(adv) * s;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointBitmapBox(&o.info, cp, s, s, &x0, &y0, &x1, &y1);
    g.w = x1 - x0, g.h = y1 - y0, g.xoff = x0, g.yoff = y0;
    if (g.w > 0 && g.h > 0) {
      g.a.resize(size_t(g.w) * size_t(g.h));
      stbtt_MakeCodepointBitmap(&o.info, g.a.data(), g.w, g.h, g.w, s, s, cp);
    }
    return cache.emplace(key, std::move(g)).first->second;
  }
};

std::vector<int> utf8_cps(const std::string& s) {
  std::vector<int> out;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    int cp = c, n = 0;
    if (c >= 0xF0) cp = c & 0x07, n = 3;
    else if (c >= 0xE0) cp = c & 0x0F, n = 2;
    else if (c >= 0xC0) cp = c & 0x1F, n = 1;
    ++i;
    for (int k = 0; k < n && i < s.size(); ++k, ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
    out.push_back(cp);
  }
  return out;
}
std::string utf8_of(const std::vector<int>& cps) {
  std::string s;
  for (int cp : cps) {
    if (cp < 0x80) s += char(cp);
    else if (cp < 0x800) s += char(0xC0 | (cp >> 6)), s += char(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) s += char(0xE0 | (cp >> 12)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
    else s += char(0xF0 | (cp >> 18)), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
  }
  return s;
}

enum class HAlign { Left, Center, Right };

struct Painter {
  Canvas& cv;
  Fonts& fonts;

  float measure(Face fc, float em, const std::string& s) {
    if (!fonts.f[size_t(fc)].ok) return 0;
    const std::vector<int> cps = utf8_cps(s);
    const float sc = fonts.scale(fc, em);
    float x = 0;
    for (size_t i = 0; i < cps.size(); ++i) {
      x += fonts.glyph(fc, em, cps[i]).advance;
      if (i + 1 < cps.size()) x += float(stbtt_GetCodepointKernAdvance(&fonts.f[size_t(fc)].info, cps[i], cps[i + 1])) * sc;
    }
    return x;
  }
  // the text cut to max_w with "…" (as ui/paint.cpp fit)
  std::string fit(Face fc, float em, const std::string& s, float max_w) {
    if (measure(fc, em, s) <= max_w) return s;
    std::vector<int> cps = utf8_cps(s);
    while (!cps.empty()) {
      cps.pop_back();
      const std::string t = utf8_of(cps) + "\xE2\x80\xA6";
      if (measure(fc, em, t) <= max_w) return t;
    }
    return "";
  }
  float ascent(Face fc, float em) const { return fonts.f[size_t(fc)].ok ? fonts.f[size_t(fc)].asc * fonts.scale(fc, em) : 0.0f; }
  float descent(Face fc, float em) const { return fonts.f[size_t(fc)].ok ? fonts.f[size_t(fc)].desc * fonts.scale(fc, em) : 0.0f; }
  // the SVG mockup's text: x by `ha`, y = the em box's middle (dominant-baseline central); returns the width
  float text(float x, float y, HAlign ha, Face fc, float em, Rgba c, const std::string& s) {
    const float baseline = y + (ascent(fc, em) + descent(fc, em)) * 0.5f;
    return text_at_baseline(x, baseline, ha, fc, em, c, s);
  }
  // top = the line's top (ImGui's LeftTop: the ascent above the baseline)
  float text_top(float x, float top, Face fc, float em, Rgba c, const std::string& s) {
    return text_at_baseline(x, top + ascent(fc, em), HAlign::Left, fc, em, c, s);
  }
  float text_at_baseline(float x, float baseline, HAlign ha, Face fc, float em, Rgba c, const std::string& s) {
    if (!fonts.f[size_t(fc)].ok || s.empty()) return 0;
    const float w = measure(fc, em, s);
    float pen = ha == HAlign::Left ? x : (ha == HAlign::Center ? x - w * 0.5f : x - w);
    const std::vector<int> cps = utf8_cps(s);
    const float sc = fonts.scale(fc, em);
    const int by = int(std::lround(baseline * cv.u));
    for (size_t i = 0; i < cps.size(); ++i) {
      const Glyph& g = fonts.glyph(fc, em * cv.u, cps[i]);   // [3.7 P-VIDEO2] the letters at the picture's size, the advance in layout units
      const int gx = int(std::lround(pen * cv.u)) + g.xoff, gy = by + g.yoff;
      for (int yy = 0; yy < g.h; ++yy)
        for (int xx = 0; xx < g.w; ++xx) {
          const uint8_t a = g.a[size_t(yy) * size_t(g.w) + size_t(xx)];
          if (a) cv.blend(gx + xx, gy + yy, c, float(a) / 255.0f);
        }
      pen += fonts.glyph(fc, em, cps[i]).advance;
      if (i + 1 < cps.size()) pen += float(stbtt_GetCodepointKernAdvance(&fonts.f[size_t(fc)].info, cps[i], cps[i + 1])) * sc;
    }
    return w;
  }
  // ui/paint.cpp outlined_text: an ink drop 2w down, the outline in 8 directions, then the fill; returns the right edge
  float outlined(float x, float top, Face fc, float em, const std::string& s, Rgba fill, Rgba outline, float w) {
    text_top(x, top + w * 2.0f, fc, em, col::kInk, s);
    const float d[8][2] = {{w, 0}, {-w, 0}, {0, w}, {0, -w}, {w, w}, {-w, w}, {w, -w}, {-w, -w}};
    for (const auto& v : d) text_top(x + v[0], top + v[1], fc, em, outline, s);
    return x + text_top(x, top, fc, em, fill, s);
  }
};

constexpr float kPi = 3.14159265f;

// ui/art.cpp star(): eight points, inner radius 0.42 r
void star8(Canvas& cv, float cx, float cy, float r, Rgba c) {
  std::vector<std::pair<float, float>> pts;
  for (int i = 0; i < 16; ++i) {
    const float a = (float(i) * 22.5f - 22.5f) * kPi / 180.0f;
    const float rr = (i % 2 == 1) ? r : r * 0.42f;
    pts.emplace_back(cx + rr * std::cos(a), cy + rr * std::sin(a));
  }
  cv.polygon(pts, c);
}
// the mockup's five-point star (the round wins)
void star5(Canvas& cv, float cx, float cy, float r, Rgba c) {
  std::vector<std::pair<float, float>> pts;
  for (int k = 0; k < 10; ++k) {
    const float a = -kPi / 2 + float(k) * kPi / 5, rr = (k % 2) ? r * 0.45f : r;
    pts.emplace_back(cx + rr * std::cos(a), cy + rr * std::sin(a));
  }
  cv.polygon(pts, c);
}
// ui/overlay/overlay.cpp paint_key (the mockup's key in a 24-unit box): ring + shaft + two teeth, an ink edge under the fill
void key_icon(Canvas& cv, float cx, float cy, float size) {
  const float k = size / 24.0f, ox = cx - size * 0.5f, oy = cy - size * 0.5f;
  auto shapes = [&](float g, Rgba c) {
    auto R = [&](float x0, float y0, float x1, float y1) { cv.rrect(ox + (x0 - g) * k, oy + (y0 - g) * k, ox + (x1 + g) * k, oy + (y1 + g) * k, 0.6f * k, c); };
    cv.ring(ox + 7.2f * k, oy + 12.0f * k, 4.35f * k, (4.1f + 2 * g) * k, c);
    R(13.0f, 9.6f, 23.4f, 14.2f);
    R(18.8f, 14.2f, 22.0f, 18.6f);
    R(14.4f, 14.2f, 17.6f, 17.6f);
  };
  shapes(0.8f, col::kInk);
  shapes(0.0f, col::kAccent);
}

// ui/art.cpp paint_logo(public_brand): the orange bomb and OCTO BLAST in Luckiest Guy; returns the right edge
float logo(Canvas& cv, Painter& p, float tlx, float tly, float k) {
  const float bx = tlx + 48 * k, by = tly + 92 * k, br = 40 * k;
  cv.capsule(bx + 18 * k, by - 32 * k, bx + 34 * k, by - 50 * k, 6 * k, rgb(91, 70, 40));
  star8(cv, bx + 38 * k, by - 56 * k, 12 * k, rgb(255, 160, 64));
  star8(cv, bx + 38 * k, by - 56 * k, 6 * k, rgb(255, 243, 176));
  cv.rrect(bx + 14 * k - 9 * k, by - 32 * k - 6 * k, bx + 14 * k + 9 * k, by - 32 * k + 6 * k, 3 * k, rgb(43, 47, 58));
  cv.circle(bx, by, br, rgb(186, 44, 22));
  cv.circle(bx - 4 * k, by - 5 * k, br * 0.88f, rgb(255, 90, 54));
  cv.circle(bx - 8 * k, by - 9 * k, br * 0.62f, rgb(255, 122, 78));
  cv.ring(bx, by, br + 1 * k, 4 * k, rgb(70, 14, 6));
  cv.ring(bx, by, br, 4 * k, col::kInk);
  cv.circle(bx - 14 * k, by - 14 * k, 9 * k, rgba(255, 255, 255, 200));
  const float x = tlx + 92 * k;
  const float o = p.outlined(x, tly + 26 * k, Face::Logo, 70 * k, "OCTO", col::kAccentTop, col::kInk, 4 * k);
  return p.outlined(o + 4 * k, tly + 26 * k, Face::Logo, 70 * k, "BLAST", rgb(255, 90, 54), col::kLogoBlue, 4 * k);
}
float logo_width(Painter& p, float k) {
  return 92 * k + p.measure(Face::Logo, 70 * k, "OCTO") + 4 * k + p.measure(Face::Logo, 70 * k, "BLAST") + 4 * k;
}

std::string replace_n(std::string s, int n) {
  const size_t at = s.find("{n}");
  if (at != std::string::npos) s.replace(at, 3, std::to_string(n));
  return s;
}

std::string clock_text(uint32_t s) {
  char b[32];
  if (s >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
  else std::snprintf(b, sizeof b, "%u:%02u", s / 60, s % 60);
  return b;
}

}  // namespace

int filter_factor(DisplayFilter f, int w, int h) {
  if (f == DisplayFilter::Xbrz) return auto_xbrz_scale(w, h);
  if (f == DisplayFilter::Hqx) return auto_hqx_scale(w, h);
  return 0;
}

void filter_screen(DisplayFilter f, const uint32_t* src, int w, int h, uint32_t* dst, size_t stride, int row0, int row1,
                   int mask_x0) {
  row0 = std::max(0, row0), row1 = std::min(h, row1);
  if (w <= 0 || h <= 0 || row0 >= row1) return;
  switch (f) {
    case DisplayFilter::Xbrz:
    case DisplayFilter::Hqx: scaled(f, src, w, h, dst, stride, row0, row1); break;
    case DisplayFilter::Crt: crt(src, w, h, dst, stride, row0, row1, mask_x0); break;
    default: nearest(src, w, h, dst, stride, row0, row1); break;
  }
}

// ───────────────────────────── PanelTracker ─────────────────────────────

PanelTracker::PanelTracker(const FrameText& t) : t_(t) {
  auto s = std::make_shared<PanelState>();
  for (int i = 0; i < kMaxPlayers; ++i) {
    s->seat[size_t(i)].present = !t_.names[size_t(i)].empty();
    s->seat[size_t(i)].name = t_.names[size_t(i)];
  }
  cur_ = s;
}

void PanelTracker::update(const UiRamSnapshot& ram, const UiKarne& karne, int round, uint32_t t_ms) {
  if (ram.valid && ram.n_players >= 2 && ram.n_players <= kMaxPlayers) players_ = ram.n_players;
  else if (players_ == 0 && karne.n_players >= 2 && karne.n_players <= kMaxPlayers) players_ = karne.n_players;
  // the round wins of the current game: each closed round's winners mask (the game's own, read by the karne tracker), counted
  // once; a new game (karne.game) starts from zero, as the game's own score does
  if (karne.game != game_) {
    game_ = karne.game;
    wins_ = {};
  }
  if (!results_init_ || karne.results_total < results_seen_) {
    results_seen_ = karne.results_total > uint32_t(kBahisResultRing) ? karne.results_total - uint32_t(kBahisResultRing) : 0;
    results_init_ = true;
  }
  for (uint32_t i = std::max(results_seen_, karne.results_total > uint32_t(kBahisResultRing) ? karne.results_total - uint32_t(kBahisResultRing) : 0u);
       i < karne.results_total; ++i) {
    const UiBahisResult& r = karne.results[i % uint32_t(kBahisResultRing)];
    if (!r.valid || game_ == 0 || (r.key >> 8) != (game_ & 0xFFu)) continue;
    for (int s = 0; s < kMaxPlayers; ++s)
      if ((r.winner_mask >> s) & 1u) ++wins_[size_t(s)];
  }
  results_seen_ = karne.results_total;
  PanelState n;
  n.players = players_;
  n.round = round;
  n.clock_s = t_ms / 1000u;
  n.mode = ram.teams.on ? 1 : (karne.key_mode ? 2 : 0);
  const bool battle = ram.valid;
  for (int s = 0; s < kMaxPlayers; ++s) {
    SeatView& v = n.seat[size_t(s)];
    const std::string& named = t_.names[size_t(s)];
    v.present = players_ > 0 ? s < players_ : !named.empty();
    if (!v.present) continue;
    const UiRamSlot& rs = ram.slot[size_t(s)];
    // KARNE-CPU (overlay.cpp seat_is_cpu): a named seat of a recording with the room's seat map is that player's; otherwise
    // the RAM kind byte "computer" (seen once in a battle) names the seat "CPU"
    // [3.7 Z-FILM] (H-498) but a person can take a computer's seat in the middle of the match: until then it was "CPU". One read is not believed (the kind
    // byte can say "computer" for a moment), ten in a row are
    if (battle && rs.valid && s < ram.n_players && t_.seat_map && !named.empty()) {
      if ((rs.kind == RamKind::Cpu) == cpu_[size_t(s)] || rs.kind == RamKind::Unknown) reads_[size_t(s)] = 0;
      else if (++reads_[size_t(s)] >= 10) cpu_[size_t(s)] = !cpu_[size_t(s)], reads_[size_t(s)] = 0;
    } else if (battle && rs.valid && rs.kind == RamKind::Cpu && s < ram.n_players) {
      cpu_[size_t(s)] = true;
    }
    v.cpu = cpu_[size_t(s)];
    if (v.cpu) v.name = t_.cpu;
    else if (!named.empty()) v.name = named;
    else v.name = "P" + std::to_string(s + 1);
    v.dead = battle && rs.valid && (!rs.alive || rs.dying);
    v.key = karne.key_mode && karne.round_open && ((karne.key_holders >> s) & 1u) != 0;
    v.wins = wins_[size_t(s)];
  }
  if (!(n == *cur_)) cur_ = std::make_shared<const PanelState>(std::move(n));
}

// ───────────────────────────── Workers ─────────────────────────────

Workers::Workers(int threads) {
  for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { loop(); });
}
Workers::~Workers() {
  {
    std::lock_guard<std::mutex> l(mu_);
    quit_ = true;
  }
  cv_.notify_all();
  for (std::thread& t : threads_) t.join();
}
void Workers::loop() {
  uint64_t seen = 0;
  for (;;) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait(l, [&] { return quit_ || gen_ != seen; });
    if (quit_) return;
    seen = gen_;
    while (next_ < n_) {
      const int i = next_++;
      ++busy_;
      const std::function<void(int)>* fn = fn_;
      l.unlock();
      (*fn)(i);
      l.lock();
      if (--busy_ == 0 && next_ >= n_) done_cv_.notify_all();
    }
  }
}
void Workers::run(int n, const std::function<void(int)>& fn) {
  if (threads_.empty() || n <= 1) {
    for (int i = 0; i < n; ++i) fn(i);
    return;
  }
  std::unique_lock<std::mutex> l(mu_);
  fn_ = &fn;
  n_ = n;
  next_ = 0;
  ++gen_;
  cv_.notify_all();
  while (next_ < n_) {
    const int i = next_++;
    ++busy_;
    l.unlock();
    fn(i);
    l.lock();
    --busy_;
  }
  done_cv_.wait(l, [&] { return busy_ == 0; });
  fn_ = nullptr;
  n_ = 0;
}

// ───────────────────────────── Renderer ─────────────────────────────

struct Renderer::Impl {
  bool framed = false;
  DisplayFilter filter = DisplayFilter::Standard;
  FrameText text;
  Fonts fonts;
  Workers workers;
  int w = 0, h = 0;
  int k = 1;                     // [3.7 P-VIDEO2] framed: pixels per layout unit; bare: the integer scale of the screens
  std::vector<uint32_t> base;    // framed: background, panels, the fixed texts
  std::vector<uint32_t> layer;   // base + the values of `shown`
  PanelState shown;
  bool have_shown = false;
  bool layer_ok = false;

  Impl(bool fr, DisplayFilter f, FrameText t, const std::string& fonts_dir, int threads, bool high)
      : framed(fr), filter(f), text(std::move(t)), workers(threads) {
    k = framed ? (high ? kFramedHigh : 1) : (high ? kBareScaleHigh : kBareScale);
    w = (framed ? kFramedW : kDsW) * k;
    h = (framed ? kFramedH : kDsH * 2) * k;
    if (framed) {
      fonts.load(fonts_dir);
      base.assign(size_t(w) * size_t(h), 0xFF000000u);
      draw_base();
    }
  }

  Canvas canvas(std::vector<uint32_t>& v) {
    Canvas c;
    c.px = v.data(), c.w = w, c.h = h, c.stride = size_t(w), c.u = float(k);
    return c;
  }

  // A1, the parts that never change in a video
  void draw_base() {
    Canvas cv = canvas(base);
    Painter p{cv, fonts};
    cv.fill(col::kBg);
    // the two screens' frames (the mockup: a 3 px line just outside each screen)
    for (int s = 0; s < 2; ++s) {
      const float x = float(kFramedDsX), y = float(kFramedDsY + s * kFramedDsH);
      cv.rrect_stroke(x - 3, y - 3, x + float(kFramedDsW) + 3, y + float(kFramedDsH) + 3, 0.0f, 3.0f, col::kPanelBorder);
    }
    // left: Oyuncular
    cv.rrect(40, 40, 568, 1040, 28, col::kPanel);
    cv.rrect_stroke(40, 40, 568, 1040, 28, 2, col::kPanelBorder);
    // right: the mark, the room, the round, the clock, the mode, the replay's date
    cv.rrect(1352, 40, 1880, 1040, 28, col::kPanel);
    cv.rrect_stroke(1352, 40, 1880, 1040, 28, 2, col::kPanelBorder);
    {
      const float avail = 1880 - 36 - 1388;
      const float k = std::min(0.9f, avail / std::max(1.0f, logo_width(p, 1.0f)));
      logo(cv, p, 1388, 160 - 92 * k, k);
    }
    const float vx = 1388, vw = 1880 - 36 - vx;
    p.text(vx, 290, HAlign::Left, Face::Bold, 28, col::kFaint, text.room_label);
    p.text(vx, 340, HAlign::Left, Face::Display, 46, col::kText, p.fit(Face::Display, 46, text.room, vw));
    p.text(vx, 450, HAlign::Left, Face::Bold, 28, col::kFaint, text.round_label);
    p.text(vx, 630, HAlign::Left, Face::Bold, 28, col::kFaint, text.clock_label);
    p.text(vx, 990, HAlign::Left, Face::Bold, 26, col::kFaint, p.fit(Face::Bold, 26, text.replay_line, vw));
  }

  void draw_values(const PanelState& st) {
    layer = base;
    Canvas cv = canvas(layer);
    Painter p{cv, fonts};
    // Oyuncular + the count, as the in-match list ("n/8")
    int n = 0;
    for (const SeatView& v : st.seat) n += v.present ? 1 : 0;
    const float hw = p.text(76, 96, HAlign::Left, Face::Display, 40, col::kText, text.players);
    p.text(76 + hw + 16, 98, HAlign::Left, Face::Black, 32, col::kSoft, std::to_string(n) + "/8");
    int row = 0;
    for (int s = 0; s < kMaxPlayers; ++s) {
      const SeatView& v = st.seat[size_t(s)];
      if (!v.present) continue;
      const float x = 64, y = 150 + float(row++) * 108, rw = 480, rh = 92, cy = y + rh / 2;
      cv.rrect(x, y, x + rw, y + rh, rh * 0.3f, col::kRow);
      if (v.key) {   // ANAHTAR-HUD B3: the carrier's row in gold
        cv.rrect(x, y, x + rw, y + rh, rh * 0.3f, col::kGoldRow);
        cv.rrect_stroke(x, y, x + rw, y + rh, rh * 0.3f, 2, col::kAccent);
      }
      const float dr = rh * 0.24f, dcx = x + rh * 0.5f;
      const float dim = v.dead ? 0.35f : 1.0f;
      cv.circle(dcx, cy, dr, with_alpha(col::kPlayer[s], dim));
      cv.ring(dcx, cy, dr, std::max(2.0f, dr * 0.2f), with_alpha(s == 1 ? col::kRing2 : col::kInk, dim));
      if (v.dead) {
        const float d = dr * 0.55f;
        cv.capsule(dcx - d, cy - d, dcx + d, cy + d, dr * 0.22f, col::kText);
        cv.capsule(dcx + d, cy - d, dcx - d, cy + d, dr * 0.22f, col::kText);
      }
      // the right end, from the right: the wins (star + number), the key, "elendi"
      float right = x + rw - rh * 0.25f;
      if (v.wins > 0) {
        p.text(x + rw - rh * 0.35f, cy, HAlign::Center, Face::Black, rh * 0.36f, col::kSoft, std::to_string(v.wins));
        star5(cv, x + rw - rh * 0.9f, cy, rh * 0.2f, col::kAccent);
        right = x + rw - rh * 0.9f - rh * 0.2f - 10;
      }
      if (v.key) {
        key_icon(cv, right - 20, cy, 36);
        right -= 46;
      }
      if (v.dead) right -= p.text(right - 6, cy, HAlign::Right, Face::Bold, rh * 0.28f, col::kFaint, text.eliminated) + 12;
      const float nx = x + rh * 0.95f;
      p.text(nx, cy, HAlign::Left, Face::Black, rh * 0.4f, v.dead ? col::kSoft : col::kText, p.fit(Face::Black, rh * 0.4f, v.name, right - nx - 8));
    }
    // Tur n / N, the clock, the mode line
    const float vx = 1388, vw = 1880 - 36 - vx;
    std::string tur = st.round > 0 ? std::to_string(st.round) : std::string("\xE2\x80\x94");
    if (text.rounds > 0) tur += " / " + std::to_string(std::max(text.rounds, st.round));
    p.text(vx, 510, HAlign::Left, Face::Display, 72, col::kAccent, tur);
    p.text(vx, 690, HAlign::Left, Face::Display, 72, col::kText, clock_text(st.clock_s));
    const std::string& mode = st.mode == 1 ? text.mode_teams : st.mode == 2 ? text.mode_key : text.mode_battle;
    const std::string line = n > 0 ? mode + " \xC2\xB7 " + replace_n(text.players_fmt, n) : mode;
    p.text(vx, 810, HAlign::Left, Face::Black, 34, col::kSoft, p.fit(Face::Black, 34, line, vw));
    shown = st;
    have_shown = true;
    layer_ok = true;
  }

  void panels(const PanelState* st) {
    if (st != nullptr && (!have_shown || !(shown == *st))) draw_values(*st);
    if (!layer_ok) {
      PanelState empty;
      draw_values(empty);
    }
  }

  void screens_into(const uint32_t* stacked, uint8_t* dst, size_t stride_bytes) {
    const int sw = (framed ? kFramedDsW : kDsW) * k, sh = (framed ? kFramedDsH : kDsH) * k;
    const int ox = framed ? kFramedDsX * k : 0, oy = framed ? kFramedDsY * k : 0;
    const size_t stride = stride_bytes / 4;
    uint32_t* d0 = reinterpret_cast<uint32_t*>(dst);
    const int bands = std::max(1, std::min(8, workers.size()));
    const int per = (sh + bands - 1) / bands;
    workers.run(2 * bands, [&](int i) {
      const int s = i / bands, b = i % bands;
      uint32_t* rect = d0 + size_t(oy + s * sh) * stride + size_t(ox);
      filter_screen(filter, stacked + size_t(s) * kDsW * kDsH, sw, sh, rect, stride, b * per, std::min(sh, (b + 1) * per), ox);
    });
  }
};

Renderer::Renderer(bool framed, DisplayFilter filter, FrameText text, const std::string& fonts_dir, int threads, bool high)
    : d_(std::make_unique<Impl>(framed, filter, std::move(text), fonts_dir, threads, high)) {}
Renderer::~Renderer() = default;
int Renderer::width() const { return d_->w; }
int Renderer::height() const { return d_->h; }
bool Renderer::fonts_ok() const { return !d_->framed || d_->fonts.ok(); }
std::string Renderer::fonts_error() const { return d_->fonts.error; }

void Renderer::render_panels(const PanelState* st, uint8_t* dst, size_t stride) {
  if (!d_->framed) return;
  d_->panels(st);
  const uint32_t* src = d_->layer.data();
  const int k = d_->k;
  for (int y = 0; y < d_->h; ++y) {
    if (y >= kFramedDsY * k && y < (kFramedDsY + 2 * kFramedDsH) * k) {   // around the DS rect only
      std::memcpy(dst + size_t(y) * stride, src + size_t(y) * size_t(d_->w), size_t(kFramedDsX * k) * 4);
      const int xr = (kFramedDsX + kFramedDsW) * k;
      std::memcpy(dst + size_t(y) * stride + size_t(xr) * 4, src + size_t(y) * size_t(d_->w) + size_t(xr), size_t(d_->w - xr) * 4);
    } else {
      std::memcpy(dst + size_t(y) * stride, src + size_t(y) * size_t(d_->w), size_t(d_->w) * 4);
    }
  }
}

void Renderer::render(const uint32_t* stacked, const PanelState* st, uint8_t* dst, size_t stride) {
  if (d_->framed) render_panels(st, dst, stride);
  d_->screens_into(stacked, dst, stride);
}

// ───────────────────────────── the caption ─────────────────────────────

struct CaptionPainter::Impl {
  struct Line {
    std::string s;
    float y = 0;   // the em box's middle
  };
  struct Layout {
    CaptionText text;
    CaptionBox box;
    float em = 0, em2 = 0;
    bool whole = true;
    std::vector<Line> title, names;
  };
  bool framed = false;
  float u = 1.0f;   // [3.7 P-VIDEO2] pixels per layout unit (the layout is the Normal picture's)
  Fonts fonts;
  Layout last;
  bool have = false;
  std::vector<uint32_t> under;   // the picture under the card while it fades

  // words onto lines of at most `w`; a word longer than a line is cut with "…" (*whole = false)
  static std::vector<std::string> wrap(Painter& p, float em, const std::string& s, float w, bool* whole) {
    std::vector<std::string> out;
    std::string line;
    for (size_t i = 0; i < s.size();) {
      size_t e = s.find(' ', i);
      if (e == std::string::npos) e = s.size();
      const std::string word = s.substr(i, e - i);
      i = e + 1;
      if (word.empty()) continue;
      const std::string longer = line.empty() ? word : line + " " + word;
      if (p.measure(Face::Display, em, longer) <= w) {
        line = longer;
        continue;
      }
      if (!line.empty()) out.push_back(line);
      line = p.fit(Face::Display, em, word, w);
      if (line != word) *whole = false;
    }
    if (!line.empty()) out.push_back(line);
    return out;
  }

  const Layout& layout(const CaptionText& t) {
    if (have && last.text == t) return last;
    Canvas none;
    Painter p{none, fonts};
    // the room there is: the right panel from under the clock to its lower edge, or a band of the bare picture
    const float x = framed ? 1368 : 32, w = framed ? 496 : 960, room = framed ? 280 : 300, padx = framed ? 22 : 28, pady = framed ? 16 : 14;
    const float most = framed ? 50 : 60, least = framed ? 26 : 34, lh = 1.12f, k2 = 0.88f;
    Layout l;
    l.text = t;
    float gap = 0, h = 0;
    for (float em = most;; em -= 2) {
      l.em = em, l.em2 = em * k2;
      l.whole = true;
      std::vector<std::string> a = wrap(p, l.em, t.title, w - 2 * padx, &l.whole), b = wrap(p, l.em2, t.names, w - 2 * padx, &l.whole);
      gap = a.empty() || b.empty() ? 0.0f : em * 0.22f;
      const auto height = [&] { return 2 * pady + float(a.size()) * l.em * lh + gap + float(b.size()) * l.em2 * lh; };
      h = height();
      const bool fits = h <= room && l.whole;
      if (!fits && em > least) continue;
      while (h > room && a.size() + b.size() > 2) {   // still too long at the smallest letters: the last line says so
        std::vector<std::string>& v = b.size() > 1 ? b : a;
        v.pop_back();
        v.back() = p.fit(Face::Display, &v == &b ? l.em2 : l.em, v.back() + " \xE2\x80\xA6", w - 2 * padx);
        l.whole = false;
        h = height();
      }
      for (std::string& s : a) l.title.push_back(Line{std::move(s), 0});
      for (std::string& s : b) l.names.push_back(Line{std::move(s), 0});
      break;
    }
    // framed: at least from over the mode line (y 810) down, so no line of the panel looks out half covered
    const float box_h = framed ? std::max(h, 248.0f) : h;
    const float y = framed ? 1024 - box_h : t.edge < 0 ? 16 : t.edge > 0 ? 1520 - box_h : float(kDsH * kBareScale) - box_h / 2;   // bare: on the wall between the two halves of the arena
    l.box = CaptionBox{int(x), int(y), int(w), int(std::ceil(box_h))};
    float yy = float(l.box.y) + (box_h - h) / 2 + pady;
    for (Line& s : l.title) s.y = yy + l.em * lh * 0.5f, yy += l.em * lh;
    yy += gap;
    for (Line& s : l.names) s.y = yy + l.em2 * lh * 0.5f, yy += l.em2 * lh;
    last = std::move(l);
    have = true;
    return last;
  }
};

CaptionPainter::CaptionPainter(bool framed, const std::string& fonts_dir, bool high) : d_(std::make_unique<Impl>()) {
  d_->framed = framed;
  if (high) d_->u = framed ? float(kFramedHigh) : float(kBareScaleHigh) / float(kBareScale);
  d_->fonts.load(fonts_dir);
}
CaptionPainter::~CaptionPainter() = default;
bool CaptionPainter::fonts_ok() const { return d_->fonts.f[size_t(Face::Display)].ok; }
CaptionBox CaptionPainter::box(const CaptionText& t) { return d_->layout(t).box; }
float CaptionPainter::title_em(const CaptionText& t) { return d_->layout(t).em; }
bool CaptionPainter::whole(const CaptionText& t) { return d_->layout(t).whole; }

void CaptionPainter::draw(const CaptionText& t, float alpha, uint8_t* dst, size_t stride) {
  if (!fonts_ok() || alpha <= 0.0f || (t.title.empty() && t.names.empty())) return;
  const Impl::Layout& l = d_->layout(t);
  const float u = d_->u;
  Canvas cv;
  cv.px = reinterpret_cast<uint32_t*>(dst);
  cv.w = int(float(d_->framed ? kFramedW : kDsW * kBareScale) * u);
  cv.h = int(float(d_->framed ? kFramedH : kDsH * 2 * kBareScale) * u);
  cv.stride = stride / 4;
  cv.u = u;
  CaptionBox b;   // the card in pixels
  b.x = int(std::floor(float(l.box.x) * u)), b.y = int(std::floor(float(l.box.y) * u));
  b.w = int(std::ceil(float(l.box.x + l.box.w) * u)) - b.x, b.h = int(std::ceil(float(l.box.y + l.box.h) * u)) - b.y;
  const bool fading = alpha < 1.0f;
  if (fading) {
    d_->under.resize(size_t(b.w) * size_t(b.h));
    for (int y = 0; y < b.h; ++y) std::memcpy(&d_->under[size_t(y) * size_t(b.w)], cv.px + size_t(b.y + y) * cv.stride + size_t(b.x), size_t(b.w) * 4);
  }
  Painter p{cv, d_->fonts};
  const float x0 = float(l.box.x), y0 = float(l.box.y), x1 = float(l.box.x + l.box.w), y1 = float(l.box.y + l.box.h);
  // framed: solid, over the panel's lower lines; bare: the game shows through a little
  cv.rrect(x0, y0, x1, y1, 22, with_alpha(d_->framed ? col::kRow : col::kBg, d_->framed ? 1.0f : 0.82f));
  cv.rrect_stroke(x0 + 2, y0 + 2, x1 - 2, y1 - 2, 20, 3, col::kAccent);
  const float cx = (x0 + x1) * 0.5f;
  for (const Impl::Line& s : l.title) p.text(cx, s.y, HAlign::Center, Face::Display, l.em, col::kAccent, s.s);
  for (const Impl::Line& s : l.names) p.text(cx, s.y, HAlign::Center, Face::Display, l.em2, col::kText, s.s);
  if (fading) {
    // [3.7 Q-CILA2 YAZI-USTUSTE] framed, two steps: the panel's own lines under the card go first, then the card comes over the empty panel.
    // In one step the caption's letters and the lines under them were both half there, one over the other
    const float card = d_->framed ? std::max(0.0f, 2.0f * alpha - 1.0f) : alpha;
    if (d_->framed) {
      const float lines = std::max(0.0f, 1.0f - 2.0f * alpha), k = float(col::kPanel.a) / 255.0f;
      const auto part = [&](uint8_t bg, uint8_t panel) { return float(bg) + (float(panel) - float(bg)) * k; };
      const float panel[3] = {part(col::kBg.b, col::kPanel.b), part(col::kBg.g, col::kPanel.g), part(col::kBg.r, col::kPanel.r)};
      for (uint32_t& v : d_->under) {
        uint32_t o = 0xFF000000u;
        for (int i = 0; i < 3; ++i) o |= uint32_t(panel[i] + (float((v >> (8 * i)) & 0xFF) - panel[i]) * lines + 0.5f) << (8 * i);
        v = o;
      }
    }
    Rgba c{0, 0, 0, 255};
    for (int y = 0; y < b.h; ++y)
      for (int x = 0; x < b.w; ++x) {
        const uint32_t was = d_->under[size_t(y) * size_t(b.w) + size_t(x)];
        c.r = uint8_t(was >> 16), c.g = uint8_t(was >> 8), c.b = uint8_t(was);
        cv.blend(b.x + x, b.y + y, c, 1.0f - card);
      }
  }
}

// ───────────────────────────── [3.7 Z-FILM] the commentator ─────────────────────────────

struct BubblePainter::Impl {
  struct Layout {
    BubbleText text;
    std::vector<std::string> lines;
    float em = 0;
    bool whole = true;
    float bx = 0, by = 0, r = 0;                   // the bomb
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;          // the bubble
    std::string who;                               // [3.7 Z-ANAHTAR] the speaker's tag, as it fits
    float tx1 = 0;                                 // its right end (it begins at the bubble's left one)
    CaptionBox box;
  };
  bool framed = false;
  float u = 1.0f;
  Fonts fonts;
  Layout last;
  bool have = false;
  BubbleText shown;                   // what `black` and `white` hold
  bool drawn = false;
  CaptionBox at;
  std::vector<uint32_t> black, white;
  void sprite(const Layout& l, int cw, int ch);

  // at most `most` lines of `w`: as even as they get, a break after a sentence first; a word longer than a line is broken (*cut)
  static std::vector<std::string> split(Painter& p, float em, const std::string& s, float w, int most, bool* cut) {
    *cut = false;
    if (p.measure(Face::Black, em, s) <= w) return {s};
    std::vector<std::string> words;
    for (size_t i = 0; i < s.size();) {
      size_t e = s.find(' ', i);
      if (e == std::string::npos) e = s.size();
      if (e > i) words.push_back(s.substr(i, e - i));
      i = e + 1;
    }
    const size_t n = words.size();
    std::vector<std::string> best;
    float cost = 1e9f;
    const auto join = [&](size_t a, size_t b) {
      std::string t;
      for (size_t i = a; i < b; ++i) t += (i > a ? " " : "") + words[i];
      return t;
    };
    const auto sentence = [](const std::string& t) { return !t.empty() && std::strchr(".!?:", t.back()) != nullptr; };
    const auto rate = [&](std::vector<std::string> v) {
      float m = 0;
      for (const std::string& t : v) m = std::max(m, p.measure(Face::Black, em, t));
      if (m > w) return;
      const float c = m * (sentence(v.front()) ? 0.8f : 1.0f) + float(v.size()) * 1000.0f;
      if (c < cost) cost = c, best = std::move(v);
    };
    for (size_t a = 1; a < n && most >= 2; ++a) rate({join(0, a), join(a, n)});
    if (best.empty() && most >= 3)
      for (size_t a = 1; a + 1 < n; ++a)
        for (size_t b = a + 1; b < n; ++b) rate({join(0, a), join(a, b), join(b, n)});
    return best;
  }

  // [3.7 Z-ANAHTAR] the speaker's tag, the look the owner approved (rulings 464-466): letters, height, how much of it stands over the bubble's edge
  float tag_em() const { return framed ? 28.0f : 40.0f; }
  float tag_h() const { return framed ? 37.0f : 52.0f; }
  float tag_up() const { return framed ? 24.0f : 34.0f; }

  const Layout& layout(const BubbleText& t) {
    if (have && last.text == t) return last;
    Canvas none;
    Painter p{none, fonts};
    Layout l;
    l.text = t;
    const float gx = framed ? float(kFramedDsX) : 0.0f, gy = framed ? float(kFramedDsY) : 0.0f, gw = framed ? float(kFramedDsW) : float(kDsW * kBareScale),
                gh = framed ? float(2 * kFramedDsH) : float(2 * kDsH * kBareScale);
    l.r = framed ? 50.0f : 72.0f;
    l.bx = gx + (framed ? 26.0f : 34.0f) + l.r;
    l.by = t.upper ? gy + (framed ? 44.0f : 64.0f) + l.r : gy + gh - (framed ? 28.0f : 40.0f) - l.r;
    l.x0 = l.bx + l.r * 1.55f;
    l.x1 = gx + gw - (framed ? 18.0f : 26.0f);
    const float pad = framed ? 20.0f : 28.0f, w = l.x1 - l.x0 - 2 * pad, most = framed ? 40.0f : 56.0f, small = framed ? 30.0f : 42.0f, least = framed ? 22.0f : 30.0f;
    bool cut = false;
    for (l.em = most; l.em >= least && l.lines.empty(); l.em -= 2) l.lines = split(p, l.em, t.text, w, l.em > small ? 2 : 3, &cut);
    l.em += 2;
    if (l.lines.empty()) {   // one endless word: it is broken where the line ends
      l.whole = false;
      l.em = least;
      std::vector<int> cps = utf8_cps(t.text), now;
      for (int cp : cps) {
        now.push_back(cp);
        if (p.measure(Face::Black, l.em, utf8_of(now)) <= w || now.size() < 2) continue;
        now.pop_back();
        l.lines.push_back(utf8_of(now));
        now.assign(1, cp);
      }
      l.lines.push_back(utf8_of(now));
      if (l.lines.size() > 3) l.lines.resize(3);
    }
    const float h = float(l.lines.size()) * l.em * 1.15f + 2 * pad * 0.8f;
    if (t.upper) {   // beside the bomb, never over the picture's edge
      l.y0 = std::max(gy + (t.who.empty() ? 20.0f : tag_up() + (framed ? 8.0f : 10.0f)), l.by + l.r * 1.02f - h);
      l.y1 = l.y0 + h;
    } else {
      l.y1 = std::min(l.by + l.r * 1.02f, gy + gh - 20.0f);
      l.y0 = l.y1 - h;
    }
    // the fuse stands 1.52 r over the bomb's middle and 1.22 r to its right, the headphones 1.22 r to its left
    if (!t.who.empty()) {
      const float side = framed ? 13.0f : 18.0f, room = l.x1 - l.x0 - 2 * side - (framed ? 24.0f : 34.0f);
      l.who = p.fit(Face::Display, tag_em(), t.who, room);
      l.tx1 = l.x0 - 6 + p.measure(Face::Display, tag_em(), l.who) + 2 * side;
    }
    const float x = l.bx - l.r * 1.24f, y = std::min(l.y0 - (l.who.empty() ? 6 : tag_up() + 5), l.by - l.r * 1.56f), x1 = l.x1 + 6, y1 = std::max(l.y1 + 6, l.by + l.r * 1.1f);
    l.box = CaptionBox{int(std::floor(x)), int(std::floor(y)), int(std::ceil(x1)) - int(std::floor(x)), int(std::ceil(y1)) - int(std::floor(y))};
    last = std::move(l);
    have = true;
    return last;
  }

  static void arc(Canvas& cv, float cx, float cy, float rx, float ry, float from, float to, float sw, Rgba c) {   // degrees, clockwise from the right
    std::vector<std::pair<float, float>> pts;
    constexpr int kSteps = 40;
    for (int i = 0; i <= kSteps; ++i) {
      const float a = (from + (to - from) * float(i) / kSteps) * kPi / 180.0f;
      pts.emplace_back(cx + (rx + sw / 2) * std::cos(a), cy + (ry + sw / 2) * std::sin(a));
    }
    for (int i = kSteps; i >= 0; --i) {
      const float a = (from + (to - from) * float(i) / kSteps) * kPi / 180.0f;
      pts.emplace_back(cx + (rx - sw / 2) * std::cos(a), cy + (ry - sw / 2) * std::sin(a));
    }
    cv.polygon(std::move(pts), c);
  }
  static void bomb(Canvas& cv, float x, float y, float r) {   // the logo's bomb with headphones and a microphone
    constexpr Rgba kSet = rgb(30, 36, 80), kFace = rgb(25, 12, 12);
    cv.capsule(x + r * 0.55f, y - r * 0.75f, x + r * 0.95f, y - r * 1.25f, r * 0.16f, rgb(120, 80, 30));
    cv.circle(x + r, y - r * 1.32f, r * 0.2f, col::kAccent);
    cv.circle(x + r, y - r * 1.32f, r * 0.1f, rgb(255, 255, 255));
    cv.circle(x, y, r * 1.06f, rgb(90, 10, 10));
    cv.circle(x, y, r, rgb(232, 62, 42));
    cv.circle(x - r * 0.32f, y - r * 0.4f, r * 0.24f, rgb(255, 170, 150));
    arc(cv, x, y - r * 0.04f, r * 1.0f, r * 1.0f, 190, 350, r * 0.17f, kSet);
    for (float s : {-1.0f, 1.0f}) {
      cv.rrect(x + s * r * 1.02f - r * 0.2f, y - r * 0.32f, x + s * r * 1.02f + r * 0.2f, y + r * 0.34f, r * 0.16f, kSet);
      std::vector<std::pair<float, float>> eye;
      for (int i = 0; i < 24; ++i) eye.emplace_back(x + s * r * 0.32f + r * 0.13f * std::cos(float(i) * kPi / 12), y + r * 0.04f + r * 0.2f * std::sin(float(i) * kPi / 12));
      cv.polygon(std::move(eye), kFace);
    }
    std::vector<std::pair<float, float>> mouth;
    for (int i = 0; i <= 24; ++i) mouth.emplace_back(x + r * 0.3f * std::cos(float(i) * kPi / 24), y + r * 0.4f + r * 0.26f * std::sin(float(i) * kPi / 24));
    cv.polygon(std::move(mouth), rgb(60, 8, 8));
    cv.capsule(x - r, y + r * 0.3f, x - r * 0.62f, y + r * 0.78f, r * 0.1f, kSet);
    cv.circle(x - r * 0.56f, y + r * 0.76f, r * 0.15f, kSet);
  }
};

BubblePainter::BubblePainter(bool framed, const std::string& fonts_dir, bool high) : d_(std::make_unique<Impl>()) {
  d_->framed = framed;
  if (high) d_->u = framed ? float(kFramedHigh) : float(kBareScaleHigh) / float(kBareScale);
  d_->fonts.load(fonts_dir);
}
BubblePainter::~BubblePainter() = default;
bool BubblePainter::fonts_ok() const { return d_->fonts.f[size_t(Face::Black)].ok; }
bool BubblePainter::can(const std::string& text) const {
  if (!fonts_ok() || text.empty()) return false;
  for (int cp : utf8_cps(text))
    if (cp != ' ' && stbtt_FindGlyphIndex(&d_->fonts.f[size_t(Face::Black)].info, cp) == 0) return false;
  return true;
}
bool BubblePainter::can_name(const std::string& who) const {
  if (!d_->fonts.f[size_t(Face::Display)].ok || who.empty()) return false;
  for (int cp : utf8_cps(who))
    if (cp != ' ' && stbtt_FindGlyphIndex(&d_->fonts.f[size_t(Face::Display)].info, cp) == 0) return false;
  return true;
}
CaptionBox BubblePainter::box(const BubbleText& t) { return d_->layout(t).box; }
int BubblePainter::lines(const BubbleText& t) { return int(d_->layout(t).lines.size()); }
float BubblePainter::em(const BubbleText& t) { return d_->layout(t).em; }
bool BubblePainter::whole(const BubbleText& t) { return d_->layout(t).whole; }

// The bubble is the same picture for seconds: it is drawn once, over black and over white, and the two say how much of the game shows through
void BubblePainter::Impl::sprite(const Layout& l, int cw, int ch) {
  CaptionBox b;   // in pixels, inside the picture
  b.x = std::max(0, int(std::floor(float(l.box.x) * u))), b.y = std::max(0, int(std::floor(float(l.box.y) * u)));
  b.w = std::min(cw, int(std::ceil(float(l.box.x + l.box.w) * u))) - b.x, b.h = std::min(ch, int(std::ceil(float(l.box.y + l.box.h) * u))) - b.y;
  at = b;
  const float dx = -float(b.x) / u, dy = -float(b.y) / u;   // whole pixels
  for (int pass = 0; pass < 2; ++pass) {
    std::vector<uint32_t>& px = pass == 0 ? black : white;
    px.assign(size_t(b.w) * size_t(b.h), pass == 0 ? 0xFF000000u : 0xFFFFFFFFu);
    Canvas cv;
    cv.px = px.data();
    cv.w = b.w, cv.h = b.h;
    cv.stride = size_t(b.w);
    cv.u = u;
    Painter p{cv, fonts};
    constexpr Rgba kLine = rgb(17, 22, 58);
    const float x0 = l.x0 + dx, x1 = l.x1 + dx, y0 = l.y0 + dy, y1 = l.y1 + dy, ty = y1 - (y1 - y0) * 0.42f;
    for (int layer = 0; layer < 2; ++layer) {   // the outline, then the bubble; its tail points at the bomb
      const float o = layer == 0 ? 5.0f : 0.0f;
      const Rgba c = layer == 0 ? kLine : rgb(255, 255, 255);
      cv.rrect(x0 - o, y0 - o, x1 + o, y1 + o, 24 + o, c);
      cv.polygon({{x0 + 8, ty - 14 - o * 1.4f}, {x0 - 24 - o * 1.9f, ty + 4}, {x0 + 8, ty + 18 + o * 1.4f}}, c);
    }
    const float lh = l.em * 1.15f, top = (y0 + y1) / 2 - lh * float(l.lines.size()) / 2;
    for (size_t i = 0; i < l.lines.size(); ++i) p.text((x0 + x1) / 2, top + lh * (float(i) + 0.5f), HAlign::Center, Face::Black, l.em, kLine, l.lines[i]);
    if (!l.who.empty()) {   // [3.7 Z-ANAHTAR]
      const float tx = x0 - 6, tr = l.tx1 + dx, top_y = y0 - tag_up(), bottom = top_y + tag_h(), line = framed ? 3.0f : 4.0f, round = framed ? 11.0f : 15.0f;
      cv.rrect(tx, top_y, tr, bottom, round, kLine);
      cv.rrect(tx + line, top_y + line, tr - line, bottom - line, round - line, col::kAccent);
      p.text((tx + tr) / 2, (top_y + bottom) / 2, HAlign::Center, Face::Display, tag_em(), kLine, l.who);
    }
    bomb(cv, l.bx + dx, l.by + dy, l.r);
  }
}

void BubblePainter::draw(const BubbleText& t, float alpha, uint8_t* dst, size_t stride) {
  if (!fonts_ok() || alpha <= 0.0f || t.text.empty()) return;
  Impl& d = *d_;
  if (!d.drawn || !(d.shown == t)) {
    d.sprite(d.layout(t), int(float(d.framed ? kFramedW : kDsW * kBareScale) * d.u), int(float(d.framed ? kFramedH : kDsH * 2 * kBareScale) * d.u));
    d.shown = t, d.drawn = true;
  }
  const uint32_t a = uint32_t(std::lround(std::min(1.0f, alpha) * 256));
  for (int y = 0; y < d.at.h; ++y) {
    uint32_t* out = reinterpret_cast<uint32_t*>(dst + size_t(d.at.y + y) * stride) + d.at.x;
    const uint32_t *k = &d.black[size_t(y) * size_t(d.at.w)], *w = &d.white[size_t(y) * size_t(d.at.w)];
    for (int x = 0; x < d.at.w; ++x) {
      if (k[x] == 0xFF000000u && w[x] == 0xFFFFFFFFu) continue;
      uint32_t o = 0xFF000000u;
      for (int sh = 0; sh <= 16; sh += 8) {
        const uint32_t c = (k[x] >> sh) & 0xFF, was = (out[x] >> sh) & 0xFF, through = std::min(255u, ((w[x] >> sh) & 0xFF) - std::min(c, (w[x] >> sh) & 0xFF));
        const uint32_t full = std::min(255u, c + (was * through + 127) / 255);
        o |= ((was * (256 - a) + full * a + 128) >> 8) << sh;
      }
      out[x] = o;
    }
  }
}

// ───────────────────────────── [3.7 P-OZET] the zoom and the end card ─────────────────────────────

CaptionBox screens_box(bool framed, bool high) {
  if (framed) {
    const int k = high ? kFramedHigh : 1;
    return CaptionBox{kFramedDsX * k, kFramedDsY * k, kFramedDsW * k, 2 * kFramedDsH * k};
  }
  const int k = high ? kBareScaleHigh : kBareScale;
  return CaptionBox{0, 0, kDsW * k, 2 * kDsH * k};
}

void zoom_screens(bool framed, bool high, const ZoomRect& v, uint8_t* dst, size_t stride, std::vector<uint32_t>& scratch) {
  if (v.whole() || v.w <= 0 || v.h <= 0) return;
  const CaptionBox b = screens_box(framed, high);
  const size_t sw = stride / 4;
  uint32_t* px = reinterpret_cast<uint32_t*>(dst);
  scratch.resize(size_t(b.w) * size_t(b.h));
  for (int y = 0; y < b.h; ++y) std::memcpy(&scratch[size_t(y) * size_t(b.w)], px + size_t(b.y + y) * sw + size_t(b.x), size_t(b.w) * 4);
  const float kx = float(b.w) / float(kDsW), ky = float(b.h) / float(kDsH * 2);   // area pixels per DS pixel
  const float fx = v.w / float(kDsW), fy = v.h / float(kDsH * 2);                 // source pixels per output pixel
  const float ox = v.x * kx, oy = v.y * ky;
  for (int y = 0; y < b.h; ++y) {
    const float sy = std::clamp(oy + (float(y) + 0.5f) * fy - 0.5f, 0.0f, float(b.h - 1));
    const int y0 = int(sy), y1 = std::min(b.h - 1, y0 + 1);
    const float ty = sy - float(y0);
    const uint32_t* r0 = &scratch[size_t(y0) * size_t(b.w)];
    const uint32_t* r1 = &scratch[size_t(y1) * size_t(b.w)];
    uint32_t* out = px + size_t(b.y + y) * sw + size_t(b.x);
    for (int x = 0; x < b.w; ++x) {
      const float sx = std::clamp(ox + (float(x) + 0.5f) * fx - 0.5f, 0.0f, float(b.w - 1));
      const int x0 = int(sx), x1 = std::min(b.w - 1, x0 + 1);
      const float tx = sx - float(x0);
      const uint32_t a = r0[x0], bb = r0[x1], c = r1[x0], d = r1[x1];
      uint32_t o = 0xFF000000u;
      for (int sh = 0; sh <= 16; sh += 8) {
        const float top = float((a >> sh) & 0xFF) + (float((bb >> sh) & 0xFF) - float((a >> sh) & 0xFF)) * tx;
        const float bot = float((c >> sh) & 0xFF) + (float((d >> sh) & 0xFF) - float((c >> sh) & 0xFF)) * tx;
        o |= uint32_t(std::clamp(top + (bot - top) * ty + 0.5f, 0.0f, 255.0f)) << sh;
      }
      out[x] = o;
    }
  }
}

struct CardPainter::Impl {
  bool framed = false;
  float u = 1.0f;   // pixels per layout unit
  Fonts fonts;
  std::vector<uint32_t> under;
};

CardPainter::CardPainter(bool framed, const std::string& fonts_dir, bool high) : d_(std::make_unique<Impl>()) {
  d_->framed = framed;
  if (high) d_->u = framed ? float(kFramedHigh) : float(kBareScaleHigh) / float(kBareScale);
  d_->fonts.load(fonts_dir);
}
CardPainter::~CardPainter() = default;
bool CardPainter::fonts_ok() const { return d_->fonts.f[size_t(Face::Display)].ok && d_->fonts.f[size_t(Face::Bold)].ok; }

void CardPainter::draw(const CardText& t, float alpha, uint8_t* dst, size_t stride) {
  if (alpha <= 0.0f) return;
  alpha = std::min(1.0f, alpha);
  const float u = d_->u;
  Canvas cv;
  cv.px = reinterpret_cast<uint32_t*>(dst);
  const float lw = float(d_->framed ? kFramedW : kDsW * kBareScale), lh = float(d_->framed ? kFramedH : kDsH * 2 * kBareScale);   // layout units
  cv.w = int(lw * u);
  cv.h = int(lh * u);
  cv.stride = stride / 4;
  cv.u = u;
  // the picture under the card darkens as it comes
  for (int y = 0; y < cv.h; ++y)
    for (int x = 0; x < cv.w; ++x) cv.blend(x, y, col::kBg, 0.82f * alpha);
  if (!fonts_ok()) return;
  Painter p{cv, d_->fonts};
  // the card: centred, as wide as the texts want within the picture
  const float title_em = d_->framed ? 54 : 64, name_em = d_->framed ? 72 : 80, line_em = d_->framed ? 34 : 40, foot_em = d_->framed ? 24 : 30;
  const float max_w = (d_->framed ? 1200.0f : lw - 96);
  float want = p.measure(Face::Display, title_em, t.title);
  float name_size = name_em;
  std::string names_line;
  for (const CardName& n : t.names) names_line += (names_line.empty() ? "" : "   ") + n.name;
  const float dots = float(t.names.size()) * (name_size * 0.5f + 14);
  while (name_size > 30 && p.measure(Face::Display, name_size, names_line) + dots > max_w - 80) name_size -= 4;
  want = std::max(want, p.measure(Face::Display, name_size, names_line) + float(t.names.size()) * (name_size * 0.5f + 14));
  std::vector<std::string> lines;
  for (const std::string& l : t.lines) lines.push_back(p.fit(Face::Bold, line_em, l, max_w - 80));
  for (const std::string& l : lines) want = std::max(want, p.measure(Face::Bold, line_em, l));
  const std::string foot = p.fit(Face::Bold, foot_em, t.footer, max_w - 80);
  want = std::max(want, p.measure(Face::Bold, foot_em, foot));
  const float w = std::min(max_w, std::max(want + 80, d_->framed ? 760.0f : 760.0f));
  const float gap_l = line_em * 1.45f;
  const float h = 48 + title_em * 1.1f + 18 + name_size * 1.15f + 34 + float(lines.size()) * gap_l + (lines.empty() ? 0.0f : 18.0f) + foot_em * 1.3f + 40;
  const float x0 = (lw - w) / 2, y0 = (lh - h) / 2, x1 = x0 + w, y1 = y0 + h;
  const float a = alpha;
  cv.rrect(x0, y0 + 10, x1, y1 + 10, 34, with_alpha(col::kBg, a));
  cv.rrect(x0, y0, x1, y1, 34, with_alpha(col::kRow, a));
  cv.rrect_stroke(x0 + 3, y0 + 3, x1 - 3, y1 - 3, 31, 5, with_alpha(col::kAccent, a));
  const float cx = lw / 2;
  float y = y0 + 48 + title_em * 0.55f;
  p.text(cx, y, HAlign::Center, Face::Display, title_em, with_alpha(col::kAccent, a), t.title);
  y += title_em * 0.55f + 18 + name_size * 0.575f;
  {   // the names, each after its colour dot
    float total = 0;
    for (size_t i = 0; i < t.names.size(); ++i) total += name_size * 0.5f + 14 + p.measure(Face::Display, name_size, t.names[i].name) + (i + 1 < t.names.size() ? name_size * 0.6f : 0.0f);
    float x = cx - total / 2;
    for (size_t i = 0; i < t.names.size(); ++i) {
      const CardName& n = t.names[i];
      const float r = name_size * 0.25f;
      const Rgba dot = col::kPlayer[size_t(std::clamp(n.colour, 0, 7))];
      cv.circle(x + r, y, r, with_alpha(dot, a));
      if (std::clamp(n.colour, 0, 7) == 1) cv.ring(x + r, y, r, 3, with_alpha(col::kRing2, a));
      x += 2 * r + 14;
      x += p.text(x, y, HAlign::Left, Face::Display, name_size, with_alpha(col::kText, a), n.name);
      x += name_size * 0.6f;
    }
  }
  y += name_size * 0.575f + 34;
  for (const std::string& l : lines) {
    p.text(cx, y + line_em * 0.5f, HAlign::Center, Face::Bold, line_em, with_alpha(col::kSoft, a), l);
    y += gap_l;
  }
  if (!lines.empty()) y += 18;
  p.text(cx, y + foot_em * 0.5f, HAlign::Center, Face::Bold, foot_em, with_alpha(col::kFaint, a), foot);
}

}  // namespace blt2::present::video
