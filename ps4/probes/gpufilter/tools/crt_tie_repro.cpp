// ps4/probes/gpufilter/tools/crt_tie_repro.cpp -- 3.7 Y-PS4GPU2 (docs/v37/Y-PS4GPU2.md §2): the desk reproduction of the console
// run T-59's CRT failure (768x576 only: 28478 pixels off, max channel delta 78, first at (30,544) gpu 5d5698 ref 343087 and
// (471,574) gpu 6191ff ref 5d90ff). kFsCrt is evaluated on the CPU the way a GCN shader computes it: a / b = a * rcp(b), the
// constant divisor vec2(256, 192) folded to a correctly rounded reciprocal, and the hardware rcp in four modes (0 exact
// division, 1 rcp correctly rounded, 2 rcp one ulp toward zero, 3 one ulp away). Mode 2 reproduces both console pixels and
// their values exactly (with the CRT maths of that run, tree 0c44950f; since 3.7 Y-CRT the same pixels differ, by up to 43,
// with the level-balanced values); with rule R8 (gen_shaders.py: the beam row from integers) every mode stays within 2 of crt_ref.
//   c++ -std=c++17 -O1 -ffp-contract=off -I ps4/probes/gpufilter ps4/probes/gpufilter/tools/crt_tie_repro.cpp -o crt_tie_repro
//   ./crt_tie_repro      (prints per mode and rect: mismatches over 3 / max delta, first mismatch per screen in the probe's
//                         scan order: GL row 0 = the rect's bottom; exit 1 if the fixed form fails anywhere)
#include "refs.h"   // the probe's picture and CPU reference
#include <cstdio>
#include <cstring>
#include <cmath>
using namespace gpuf;
static float nudge(float v, int ulps) { uint32_t u; std::memcpy(&u, &v, 4); u += ulps; std::memcpy(&v, &u, 4); return v; }
int g_rcp_mode = 0;  // 0 exact division, 1 rcp correctly rounded*mul, 2 rcp rounded toward 0, 3 rcp rounded away
static float rcp_hw(float b) {
  float r = 1.0f / b;  // correctly rounded
  if (g_rcp_mode == 2) { double e = 1.0 / double(b); if (double(r) > e) r = nudge(r, -1); }
  if (g_rcp_mode == 3) { double e = 1.0 / double(b); if (double(r) < e) r = nudge(r, 1); }
  return r;
}
static float divv(float a, float b) { return g_rcp_mode == 0 ? a / b : a * rcp_hw(b); }
int g_fix = 0;  // 1: the exact-integer y0 of the PS4 rule R8
static void crt_gpu(const uint32_t* src, int w, int h, std::vector<uint32_t>& out) {
  out.assign(size_t(w) * h, 0);
  auto srcc = [&](int x, int y, float* c) {
    const uint32_t p = src[size_t(std::clamp(y, 0, 191)) * kW + size_t(std::clamp(x, 0, 255))];
    const float r = float((p >> 16) & 255u) / 255.0f, g = float((p >> 8) & 255u) / 255.0f, b = float(p & 255u) / 255.0f;
    c[0] = r * r, c[1] = g * g, c[2] = b * b;
  };
  // vec2(uDst.zw) / vec2(256.0, 192.0): a constant divisor, folded to a multiply by its correctly rounded reciprocal
  const float scx = g_rcp_mode ? float(w) * (1.0f / 256.0f) : float(w) / 256.0f;
  const float scy = g_rcp_mode ? float(h) * (1.0f / 192.0f) : float(h) / 192.0f;
  for (int yy = 0; yy < h; ++yy)
    for (int xx = 0; xx < w; ++xx) {
      const float px = float(xx) + 0.5f, py = float(yy) + 0.5f;
      const float sx = divv(px, scx), sy = divv(py, scy);
      const float x0 = std::floor(sx - 0.5f);
      const float fx = clampf((sx - 0.5f - x0 - 0.5f) * scx + 0.5f, 0.0f, 1.0f);
      float y0 = std::floor(sy - 0.5f);
      if (g_fix) y0 = float(((2 * int(py) + 1) * 192 - h + 2 * h) / (2 * h) - 1);
      const float dy = sy - (y0 + 0.5f);
      const int xi = int(x0), yi = int(y0);
      float a[3], b[3], c0[3], d[3];
      srcc(xi, yi, a), srcc(xi + 1, yi, b), srcc(xi, yi + 1, c0), srcc(xi + 1, yi + 1, d);
      const float strength = clampf((scy - 1.5f) / 1.5f, 0.0f, 1.0f);
      const float m = mixf(1.0f, 0.72f, clampf(scx - 2.5f, 0.0f, 1.0f));
      const int col = xx % 3;
      const float gain = divv(3.0f, 1.0f + 2.0f * m);   // [3.7 Y-CRT]
      uint32_t o = 0xFF000000u;
      for (int ch = 0; ch < 3; ++ch) {
        const float l0 = mixf(a[ch], b[ch], fx), l1 = mixf(c0[ch], d[ch], fx);
        const float w0 = divv(1.0f, std::min(0.24f + 0.18f * std::sqrt(l0), 0.36f)), w1 = divv(1.0f, std::min(0.24f + 0.18f * std::sqrt(l1), 0.36f));
        const float e = 1.0f - dy;
        const float scan = 0.4f * (l0 * std::exp(-0.5f * (dy * dy) * w0 * w0) * w0 + l1 * std::exp(-0.5f * (e * e) * w1 * w1) * w1);
        const float flat = mixf(l0, l1, clampf((dy - 0.5f) * scy + 0.5f, 0.0f, 1.0f));
        float c = mixf(flat, scan, strength);
        const float top = std::min(c, 1.0f);
        c *= mixf(((col == ch) ? 1.0f : m) * gain, 1.0f, 0.7f * top * top);
        o |= uint32_t(std::lround(std::sqrt(clampf(c, 0.0f, 1.0f)) * 255.0f)) << (16 - 8 * ch);
      }
      out[size_t(yy) * w + xx] = o;
    }
}
int main() {
  int bad = 0;
  Pic pic; draw_pic(pic, 0);
  const std::vector<uint32_t>* src[2] = {&pic.top, &pic.bot};
  const int sizes[][2] = {{512, 384}, {768, 576}, {1024, 768}, {720, 540}, {256,192}, {1280,960}, {360,270}, {480,360}, {960,720}, {1440,1080}};
  for (int fix = 0; fix < 2; ++fix)
  for (int mode = 0; mode < 4; ++mode) {
    g_rcp_mode = mode; g_fix = fix;
    long total4 = 0;
    std::printf("fix=%d mode=%d:", fix, mode);
    for (auto& sz : sizes) {
      const int W = sz[0], H = sz[1];
      long mism = 0; int maxd = 0; char first[2][96] = {"", ""};
      for (int s = 0; s < 2; ++s) {
        std::vector<uint32_t> ref, gpu;
        crt_ref(src[s]->data(), W, H, ref);
        crt_gpu(src[s]->data(), W, H, gpu);
        bool f = false;
        for (int gy = 0; gy < H; ++gy) for (int x = 0; x < W; ++x) {   // scan like the probe: GL row 0 = ref bottom
          const int y = H - 1 - gy;
          const uint32_t g = gpu[size_t(y) * W + x], r = ref[size_t(y) * W + x];
          int d = 0; for (int sh = 0; sh < 24; sh += 8) d = std::max(d, std::abs(int((g >> sh) & 255) - int((r >> sh) & 255)));
          maxd = std::max(maxd, d);
          if (d > 3) { if (!f) { std::snprintf(first[s], 96, "(%d,%d) gpu %06x ref %06x", x, y, g & 0xFFFFFF, r & 0xFFFFFF); f = true; } ++mism; }
        }
      }
      if (W == 512 || W == 768 || W == 1024 || W == 720) total4 += mism;
      if (fix && maxd > 3) bad = 1;
      std::printf(" %dx%d:%ld/%d%s%s%s%s", W, H, mism, maxd, first[0][0] ? " s0 " : "", first[0], first[1][0] ? " s1 " : "", first[1]);
    }
    std::printf("  | stage-1 probe's 4 sizes: %ld\n", total4);
  }
  std::printf("R8 form: %s\n", bad ? "FAIL" : "OK (every mode within 3 of crt_ref)");
  return bad;
}
