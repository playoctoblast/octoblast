// ps4/tests/filter_pipe_test.cpp -- [3.7 Y-PS4FILTRE2] the PS4 display-filter pipeline on this Mac (ps4/src/ps4_filter.*):
//   * the offer and the scale rule (Standard / xBRZ / CRT, no HQx yet; 2..3x, 1080p -> 3x);
//   * row bands with their halo give the SAME picture as one call of the reference function over the whole screen (xBRZ and
//     HQx, 2x and 3x, 1..7 bands per screen);
//   * the pipelined order: the image handed back with seq N is the filtered frame N (hash of the reference), it stays intact
//     while the workers filter frame N+1 (double buffer), a change of filter or scale mid-stream, 2 and 4 workers;
//   * the CRT multiply texture (size, opaque, scanline profile, grille from 2.5 TV pixels per DS pixel).
// Built twice by ps4/tools/host_tests.sh: plain and under ThreadSanitizer (the worker hand-over must be race-free).
#include "ps4_filter.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "present/hqx.h"
#include "present/xbrz.h"

using namespace ps4filter;

namespace {
int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

// a busy DS-like picture: tiles, diagonals, outlined discs, dithering; `seed` moves everything (a new frame)
void picture(std::vector<uint32_t>& p, uint32_t seed) {
    p.assign(kScreenPx, 0);
    uint32_t r = 2166136261u ^ seed;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const int tx = (x + int(seed)) / 16, ty = y / 16;
            r = r * 1664525u + 1013904223u;
            uint32_t c = ((tx * 37 + ty * 11 + int(seed)) & 7) * 0x1f2f3fu;
            if (((x + y + int(seed)) & 15) == 0) c = 0x000000u;               // diagonals
            if (((x ^ y) & 1) && ((tx + ty) & 3) == 1) c ^= 0x101010u;      // dither
            const int dx = (x % 32) - 16, dy = (y % 32) - 16, d = dx * dx + dy * dy;
            if (d < 64) c = 0xf8f800u ^ (seed * 0x010203u);
            else if (d < 90) c = 0x080808u;
            if ((r >> 28) == 0) c ^= 0x00ff00u;                               // sparse noise
            p[size_t(y) * kW + size_t(x)] = 0xFF000000u | (c & 0xFFFFFFu);
        }
}

uint64_t reference(Kind k, int s, const std::vector<uint32_t>& src) {
    std::vector<uint32_t> out(kScreenPx * size_t(s) * size_t(s));
    if (k == Kind::Xbrz) blt2::present::xbrz_cpu(src.data(), kW, kH, s, out.data());
    else blt2::present::hqx_cpu(src.data(), kW, kH, s, out.data());
    return hash_pixels(out.data(), out.size());
}
}  // namespace

int main() {
    // the offer and the scale
    CHECK(offered_bits() == 0x07);   // Standard | xBRZ | CRT (HQx after the console's "para" measurement)
    CHECK(choose_scale(720, 540) == 3);
    CHECK(choose_scale(512, 384) == 2);
    CHECK(choose_scale(256, 192) == 2);
    CHECK(choose_scale(1024, 768) == 3);   // 4x is never used on the PS4
    CHECK(choose_scale(600, 450) == 2);    // 2.34 -> 2

    // band split == one call
    std::vector<uint32_t> pic;
    picture(pic, 7);
    int band_cases = 0;
    for (Kind k : {Kind::Xbrz, Kind::Hqx})
        for (int s : {2, 3}) {
            const uint64_t ref = reference(k, s, pic);
            for (int per : {1, 2, 3, 4, 7}) {
                std::vector<Band> bands;
                make_bands(bands, k, s, per);
                CHECK(bands.size() == size_t(2 * per));
                for (Band& b : bands) run_band(k, s, pic.data(), b);
                CHECK(hash_screen(bands, 0, s) == ref);
                CHECK(hash_screen(bands, 1, s) == ref);
                ++band_cases;
            }
        }

    // the pipeline: frame N's image comes back with seq N, unchanged while N+1 is filtered
    int pipe_frames = 0;
    for (int workers : {2, 4}) {
        Pipe p(workers);
        CHECK(p.workers() == workers);
        CHECK(!p.ready().valid);
        const int N = 6;
        std::vector<std::vector<uint32_t>> top(N), bot(N);
        for (int n = 0; n < N; ++n) {
            picture(top[size_t(n)], uint32_t(100 + n));
            picture(bot[size_t(n)], uint32_t(200 + n));
        }
        for (int n = 0; n <= N; ++n) {
            // a filter / scale change at frame 3 (the player turns HQx on): the image of frame 3 is HQx 2x
            const Kind k = n < 3 ? Kind::Xbrz : Kind::Hqx;
            const int s = n < 3 ? 3 : 2;
            p.wait();
            if (n > 0) {
                const Pipe::Out o = p.ready();
                const Kind pk = n - 1 < 3 ? Kind::Xbrz : Kind::Hqx;
                const int ps = n - 1 < 3 ? 3 : 2;
                CHECK(o.valid);
                CHECK(o.seq == uint64_t(n - 1));
                CHECK(o.kind == pk && o.scale == ps);
                const uint64_t rt = reference(pk, ps, top[size_t(n - 1)]), rb = reference(pk, ps, bot[size_t(n - 1)]);
                CHECK(hash_screen(*o.bands, 0, ps) == rt);
                CHECK(hash_screen(*o.bands, 1, ps) == rb);
                if (n < N) {
                    p.submit(k, s, top[size_t(n)].data(), bot[size_t(n)].data(), uint64_t(n));
                    CHECK(p.in_flight());
                    // the caller uploads frame n-1 while the workers filter frame n: the ready image must not move
                    CHECK(p.ready().seq == uint64_t(n - 1));
                    CHECK(hash_screen(*o.bands, 0, ps) == rt);
                    CHECK(hash_screen(*o.bands, 1, ps) == rb);
                }
                ++pipe_frames;
            } else {
                p.submit(k, s, top[0].data(), bot[0].data(), 0);
            }
        }
        p.wait();
        CHECK(!p.in_flight());
    }
    {   // destroying a pipe with a job in flight joins cleanly
        Pipe p(2);
        p.submit(Kind::Xbrz, 2, pic.data(), pic.data(), 1);
    }

    // the CRT multiply texture
    std::vector<uint32_t> ov;
    crt_overlay(720, 540, ov);
    CHECK(ov.size() == size_t(720) * 540);
    bool opaque = true;
    for (uint32_t v : ov) opaque = opaque && (v >> 24) == 0xFFu;
    CHECK(opaque);
    auto green = [&](int x, int y) { return int((ov[size_t(y) * 720 + size_t(x)] >> 8) & 255u); };
    // DS row 10 covers TV rows 28.1 .. 30.9: its centre (row 29) is brighter than its edge (row 28)
    CHECK(green(1, 29) > green(1, 28));
    // the grille (2.81 TV pixels per DS pixel): column 1 is the green one of its triplet, column 0 is not
    CHECK(green(1, 29) > green(0, 29));
    CHECK(ov[size_t(29) * 720 + 0] == ov[size_t(29) * 720 + 3]);
    std::vector<uint32_t> ov2;
    crt_overlay(512, 384, ov2);   // 2.0 TV pixels per DS pixel: scanlines only, no grille
    CHECK(((ov2[size_t(1) * 512 + 0] >> 8) & 255u) == ((ov2[size_t(1) * 512 + 1] >> 8) & 255u));

    if (g_fail) {
        std::fprintf(stderr, "filter_pipe_test: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("filter_pipe_test: OK (offer 0x%02x, %d band cases, %d pipelined frames, CRT overlay)\n", unsigned(offered_bits()),
                band_cases, pipe_frames);
    return 0;
}
