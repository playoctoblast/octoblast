// app20/tests/app_tests/test_p_renk.cpp -- [3.7 P-RENK] the colours of the Android and Windows videos (host/desktop/yuv709.h), H-477:
// known colours through the writers' own conversion, against what Apple's converter (VideoToolbox, BT.709 limited range) gives for the
// same pixels on the Mac, in both layouts an Android encoder may want and with padded rows. docs/v37/P-RENK.md.
#include <cstdlib>
#include <vector>

#include "host/desktop/yuv709.h"
#include "test_main.h"

namespace {
struct Colour { int r, g, b, y, u, v; };
// y, u, v: VTPixelTransferSession, 32BGRA -> 420v, all three attachments ITU-R 709 (macOS 26, 23 Dec 2026)
constexpr Colour kMac[] = {
    {0, 0, 0, 16, 128, 128},       {255, 255, 255, 235, 128, 128}, {128, 128, 128, 126, 128, 128}, {255, 0, 0, 63, 102, 241},
    {0, 255, 0, 173, 41, 26},      {0, 0, 255, 32, 241, 118},      {255, 255, 0, 219, 16, 138},    {0, 255, 255, 188, 154, 16},
    {255, 0, 255, 78, 215, 230},   {52, 199, 89, 153, 94, 68},     {255, 59, 48, 102, 103, 215},   {0, 122, 255, 107, 199, 69},
    {255, 204, 0, 188, 33, 159},   {30, 32, 40, 44, 132, 127},     {200, 150, 100, 151, 101, 152},
};
bool near1(int a, int b) { return std::abs(a - b) <= 1; }
}  // namespace

TEST(p_renk_known_colours) {
  constexpr int w = 16, h = 8;
  for (const Colour& c : kMac) {
    std::vector<uint8_t> bgra(w * h * 4);
    for (int i = 0; i < w * h; ++i) {
      bgra[4 * i] = uint8_t(c.b);
      bgra[4 * i + 1] = uint8_t(c.g);
      bgra[4 * i + 2] = uint8_t(c.r);
      bgra[4 * i + 3] = 255;
    }
    for (const bool semi : {true, false}) {
      for (const int pad : {0, 8}) {   // rows longer than the picture and a taller luma plane, as an encoder may ask
        const int stride = w + pad, slice = h + pad;
        std::vector<uint8_t> yuv(size_t(stride * slice * 3 / 2), 0xEE);
        blt2::host::bgra_to_yuv709(bgra.data(), w, h, yuv.data(), stride, slice, semi);
        const uint8_t* uv = yuv.data() + stride * slice;
        bool ok = true;
        for (int y = 0; y < slice; ++y)
          for (int x = 0; x < stride; ++x) {
            const int got = yuv[size_t(y * stride + x)];
            ok = ok && (x < w && y < h ? near1(got, c.y) : got == 0xEE);
          }
        for (int y = 0; y < h / 2; ++y)
          for (int x = 0; x < w / 2; ++x) {
            const int u = semi ? uv[y * stride + 2 * x] : uv[y * (stride / 2) + x];
            const int v = semi ? uv[y * stride + 2 * x + 1] : uv[stride * slice / 4 + y * (stride / 2) + x];
            ok = ok && near1(u, c.u) && near1(v, c.v);
          }
        CHECK(ok);
      }
    }
  }
}

TEST(p_renk_every_grey_stays_grey) {
  bool ok = true;
  for (int v = 0; v < 256; ++v)
    ok = ok && blt2::host::yuv709_u(v, v, v) == 128 && blt2::host::yuv709_v(v, v, v) == 128 && blt2::host::yuv709_y(v, v, v) >= 16 && blt2::host::yuv709_y(v, v, v) <= 235;
  CHECK(ok);
}
