// ps4/probes/gpufilter/refs.h -- 3.7 Y-PS4GPU (docs/v37/Y-PS4GPU.md): the probe's CPU side: the synthetic DS-like picture
// and the CPU reference of the CRT pass. xBRZ and HQx are checked against the app's own CPU references (xbrz_cpu, hqx_cpu in
// app20/present, linked unchanged); CRT has none in the app, so crt_ref() below is the GLSL of app20/present/filter_chain.cpp
// kFsCrt written out in C++ float arithmetic, line by line (same order of operations). A GPU's exp/sqrt and its FP16 colour
// export are not bit-exact against the CPU, so CRT is compared with a tolerance (main.cpp kCrtTol; the desk run on the Mac's
// GL measures the real spread and the report states it).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace gpuf {

constexpr int kW = 256, kH = 192;

// ── the synthetic picture: the Y-PS4FILTRE probe's DS-like frame (ps4/probes/filter/main.cpp draw_pic: tiles, blasts,
// bombs, eight characters; bottom screen: gradient, panels, icons, glyph rows, cursor), plus a few diagonal lines and a
// colour ramp so xBRZ's line/corner decisions and HQx's YUV tests see shallow, steep and near-equal colours ──────────────
inline uint32_t rgb5(int r, int g, int b) {
    auto e = [](int v) { return uint32_t((v << 3) | (v >> 2)); };
    return 0xFF000000u | (e(r) << 16) | (e(g) << 8) | e(b);
}
struct Pic {
    std::vector<uint32_t> top = std::vector<uint32_t>(size_t(kW) * kH), bot = std::vector<uint32_t>(size_t(kW) * kH);
};
inline void fill(std::vector<uint32_t>& p, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = std::max(0, y0); y < std::min(kH, y0 + h); ++y)
        for (int x = std::max(0, x0); x < std::min(kW, x0 + w); ++x) p[size_t(y) * kW + size_t(x)] = c;
}
inline void disc(std::vector<uint32_t>& p, int cx, int cy, int r, uint32_t c, uint32_t outline) {
    for (int y = cy - r - 1; y <= cy + r + 1; ++y)
        for (int x = cx - r - 1; x <= cx + r + 1; ++x) {
            if (x < 0 || y < 0 || x >= kW || y >= kH) continue;
            const int d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            if (d <= r * r) p[size_t(y) * kW + size_t(x)] = c;
            else if (d <= (r + 1) * (r + 1)) p[size_t(y) * kW + size_t(x)] = outline;
        }
}
inline int tile_kind(int tx, int ty) {
    if (tx == 0 || ty == 0 || tx == 15 || ty == 11) return 3;
    if ((tx % 2 == 0) && (ty % 2 == 0)) return 1;
    const uint32_t h = uint32_t(tx * 73856093) ^ uint32_t(ty * 19349663);
    return (h % 5u) < 2u ? 2 : 0;
}
inline void line(std::vector<uint32_t>& p, int x0, int y0, int x1, int y1, uint32_t c) {
    const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (x0 >= 0 && y0 >= 0 && x0 < kW && y0 < kH) p[size_t(y0) * kW + size_t(x0)] = c;
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) err += dy, x0 += sx;
        if (e2 <= dx) err += dx, y0 += sy;
    }
}
inline void draw_pic(Pic& P, uint32_t n) {
    auto& t = P.top;
    for (int ty = 0; ty < 12; ++ty)
        for (int tx = 0; tx < 16; ++tx) {
            const int k = tile_kind(tx, ty), x0 = tx * 16, y0 = ty * 16;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x) {
                    uint32_t c;
                    if (k == 0) c = ((x / 4 + y / 4) & 1) ? rgb5(6, 18, 6) : rgb5(7, 20, 7);
                    else if (k == 1) c = (x < 2 || y < 2) ? rgb5(26, 26, 28) : (x > 13 || y > 13) ? rgb5(8, 8, 10) : rgb5(17, 17, 19);
                    else if (k == 2) {
                        const bool mortar = (y % 4 == 3) || (((y / 4) & 1) ? (x % 8 == 3) : (x % 8 == 7));
                        c = mortar ? rgb5(20, 18, 14) : rgb5(22, 10, 4);
                    } else c = ((x + y) % 6 < 3) ? rgb5(4, 4, 12) : rgb5(5, 5, 14);
                    t[size_t(y0 + y) * kW + size_t(x0 + x)] = c;
                }
        }
    for (int b = 0; b < 3; ++b) {   // blasts: plus shapes with a ramp, 3 at a time, each living 40 frames
        const uint32_t life = (n + uint32_t(b) * 17u) % 60u;
        if (life >= 40) continue;
        const int cx = 40 + ((b * 67 + int(n / 60) * 31) % 176), cy = 40 + ((b * 41 + int(n / 60) * 23) % 112);
        const int len = 8 + int(life);
        for (int d = -len; d <= len; ++d) {
            const int a = std::abs(d);
            const uint32_t c = a < 6 ? rgb5(31, 31, 24) : a < 18 ? rgb5(31, 24, 6) : rgb5(30, 12, 2);
            fill(t, cx + d, cy - 5, 1, 11, c);
            fill(t, cx - 5, cy + d, 11, 1, c);
        }
    }
    for (int b = 0; b < 6; ++b) {   // bombs
        const int cx = 24 + b * 40, cy = 56 + (b % 3) * 40, r = 5 + int((n / 8 + uint32_t(b)) % 2);
        disc(t, cx, cy, r, rgb5(3, 3, 5), rgb5(0, 0, 0));
        fill(t, cx - 2, cy - 3, 2, 2, rgb5(28, 28, 31));
    }
    static const int col[8][3] = {{31, 31, 31}, {4, 4, 6}, {31, 6, 6}, {6, 10, 31}, {31, 28, 4}, {6, 28, 8}, {31, 12, 26}, {6, 28, 28}};
    for (int i = 0; i < 8; ++i) {   // 8 characters bouncing in the arena
        const int span_x = 256 - 48, span_y = 192 - 56;
        int px = int((n * uint32_t(1 + i % 3) + uint32_t(i) * 37u) % uint32_t(2 * span_x));
        int py = int((n * uint32_t(1 + (i + 1) % 2) + uint32_t(i) * 53u) % uint32_t(2 * span_y));
        if (px >= span_x) px = 2 * span_x - px;
        if (py >= span_y) py = 2 * span_y - py;
        const int x = 24 + px, y = 20 + py;
        fill(t, x - 6, y + 6, 13, 12, rgb5(0, 0, 0));
        fill(t, x - 5, y + 7, 11, 10, rgb5(col[i][0], col[i][1], col[i][2]));
        disc(t, x, y, 7, rgb5(30, 30, 30), rgb5(0, 0, 0));
        fill(t, x - 3, y - 1, 2, 3, rgb5(0, 0, 0));
        fill(t, x + 2, y - 1, 2, 3, rgb5(0, 0, 0));
        fill(t, x - 7, y - 6, 15, 3, rgb5(col[i][0] / 2 + 8, col[i][1] / 2 + 8, col[i][2] / 2 + 8));
    }
    // [Y-PS4GPU] shallow / steep / 45-degree lines in two near colours (xBRZ line and corner patterns, HQx edges)
    for (int i = 0; i < 4; ++i) {
        line(t, 10 + i * 60, 180, 60 + i * 60, 160 - i * 9, rgb5(31, 31 - i * 2, 31));
        line(t, 12 + i * 60, 100, 20 + i * 60, 60 - i * 7, rgb5(30 - i, 2, 2));
    }
    auto& u = P.bot;   // bottom: gradient, panels, icons, glyph rows, cursor
    for (int y = 0; y < kH; ++y) {
        const uint32_t c = rgb5(2 + y / 24, 4 + y / 16, 12 + y / 12);
        for (int x = 0; x < kW; ++x) u[size_t(y) * kW + size_t(x)] = c;
    }
    for (int pnl = 0; pnl < 3; ++pnl) {
        const int x0 = 8 + pnl * 82, y0 = 8, w = 76, h = 84;
        fill(u, x0, y0, w, h, rgb5(31, 31, 31));
        fill(u, x0 + 1, y0 + 1, w - 2, h - 2, rgb5(3, 5, 10));
    }
    for (int i = 0; i < 8; ++i) {
        disc(u, 20 + i * 30, 118, 10, rgb5(col[i][0], col[i][1], col[i][2]), rgb5(0, 0, 0));
        fill(u, 16 + i * 30, 114, 3, 3, rgb5(0, 0, 0));
        fill(u, 22 + i * 30, 114, 3, 3, rgb5(0, 0, 0));
    }
    const uint32_t seed = n / 30u;
    for (int row = 0; row < 4; ++row)
        for (int g = 0; g < 38; ++g) {
            uint32_t h = (seed * 2654435761u) ^ uint32_t(row * 977 + g * 131);
            h ^= h >> 13;
            h *= 0x5bd1e995u;
            for (int gy = 0; gy < 7; ++gy)
                for (int gx = 0; gx < 5; ++gx) {
                    if (!((h >> ((gy * 5 + gx) % 31)) & 1u)) continue;
                    const int x = 6 + g * 6 + gx, y = 140 + row * 12 + gy;
                    if (x + 1 < kW && y + 1 < kH) u[size_t(y + 1) * kW + size_t(x + 1)] = rgb5(0, 0, 0);
                    if (x < kW && y < kH) u[size_t(y) * kW + size_t(x)] = rgb5(31, 31, 31);
                }
        }
    const int cx = 20 + int(n % 200), cy = 30 + int((n / 2) % 50);
    for (int k = 0; k < 10; ++k) fill(u, cx + k, cy + k, 1, 10 - k, rgb5(31, 31, 0));
    for (int x = 0; x < kW; ++x) {   // [Y-PS4GPU] two smooth ramps in the last rows (HQx YUV thresholds; smooth, not noise: the app's desk test
        // requires exactness on gradients, not on full-colour noise, where a float tie may flip a threshold)
        u[size_t(kH - 3) * kW + size_t(x)] = 0xFF000000u | uint32_t(x) << 16 | uint32_t(255 - x) << 8 | uint32_t(x / 2);
        u[size_t(kH - 2) * kW + size_t(x)] = 0xFF000000u | uint32_t(x) << 16 | uint32_t(x) << 8 | uint32_t(x);
    }
}

// ── CRT on the CPU: kFsCrt of app20/present/filter_chain.cpp, for a rect of `w` x `h` pixels at framebuffer column `fb_x` 
// out: w x h 0xFFRRGGBB words, row 0 = the top of the rect (the GLSL's p.y = 0.5). fb_x only sets the aperture grille's phase
// (the shader's int(gl_FragCoord.x) % 3 counts framebuffer columns, not rect columns). [Y-PS4GPU2] Exact division, as the
// CPU does: the PS4 program's rule R8 (tools/gen_shaders.py) makes the GPU's beam row agree at the 3x ties.
inline float mixf(float a, float b, float t) { return a * (1.0f - t) + b * t; }
inline float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
inline void crt_ref(const uint32_t* src, int w, int h, std::vector<uint32_t>& out, int fb_x = 0) {
    out.assign(size_t(w) * size_t(h), 0);
    auto srcc = [&](int x, int y, float* c) {
        const uint32_t p = src[size_t(std::clamp(y, 0, 191)) * kW + size_t(std::clamp(x, 0, 255))];
        const float r = float((p >> 16) & 255u) / 255.0f, g = float((p >> 8) & 255u) / 255.0f, b = float(p & 255u) / 255.0f;
        c[0] = r * r, c[1] = g * g, c[2] = b * b;
    };
    const float scx = float(w) / 256.0f, scy = float(h) / 192.0f;
    for (int yy = 0; yy < h; ++yy)
        for (int xx = 0; xx < w; ++xx) {
            const float px = float(xx) + 0.5f, py = float(yy) + 0.5f;
            const float sx = px / scx, sy = py / scy;
            const float x0 = std::floor(sx - 0.5f);
            const float fx = clampf((sx - 0.5f - x0 - 0.5f) * scx + 0.5f, 0.0f, 1.0f);
            const float y0 = std::floor(sy - 0.5f);
            const float dy = sy - (y0 + 0.5f);
            const int xi = int(x0), yi = int(y0);
            float a[3], b[3], c0[3], d[3], l0[3], l1[3];
            srcc(xi, yi, a), srcc(xi + 1, yi, b), srcc(xi, yi + 1, c0), srcc(xi + 1, yi + 1, d);
            const float strength = clampf((scy - 1.5f) / 1.5f, 0.0f, 1.0f);
            const float m = mixf(1.0f, 0.72f, clampf(scx - 2.5f, 0.0f, 1.0f));
            const int col = (fb_x + xx) % 3;
            const float gain = 3.0f / (1.0f + 2.0f * m);   // [3.7 Y-CRT] the grille's mean light is 1
            uint32_t o = 0xFF000000u;
            for (int ch = 0; ch < 3; ++ch) {
                l0[ch] = mixf(a[ch], b[ch], fx);
                l1[ch] = mixf(c0[ch], d[ch], fx);
                const float w0 = 1.0f / std::min(0.24f + 0.18f * std::sqrt(l0[ch]), 0.36f);   // [3.7 Y-CRT] 1 / width, capped
                const float w1 = 1.0f / std::min(0.24f + 0.18f * std::sqrt(l1[ch]), 0.36f);
                const float e = 1.0f - dy;
                const float beam0 = std::exp(-0.5f * (dy * dy) * w0 * w0) * w0, beam1 = std::exp(-0.5f * (e * e) * w1 * w1) * w1;
                const float scan = 0.4f * (l0[ch] * beam0 + l1[ch] * beam1);
                const float flat = mixf(l0[ch], l1[ch], clampf((dy - 0.5f) * scy + 0.5f, 0.0f, 1.0f));
                float c = mixf(flat, scan, strength);
                const float mask = (col == ch) ? 1.0f : m;
                const float top = std::min(c, 1.0f);
                c *= mixf(mask * gain, 1.0f, 0.7f * top * top);   // [3.7 Y-CRT] the grille pales towards white
                const float v = std::sqrt(clampf(c, 0.0f, 1.0f));
                o |= uint32_t(std::lround(v * 255.0f)) << (16 - 8 * ch);
            }
            out[size_t(yy) * size_t(w) + size_t(xx)] = o;
        }
}

}  // namespace gpuf
