// app20/host/desktop/yuv709.h -- [3.7 P-RENK] the colours of our own H.264 videos (docs/v37/P-RENK.md): BGRA -> YUV 4:2:0, BT.709, limited
// range (16..235 / 16..240), the one table of the writers that convert by themselves: Android (android/src/android_clip_writer.cpp) and
// Windows (host/windows/clip_writer_mf.cpp). The file must NAME this matrix; Apple's writer (host/macos/video_writer_macos.mm) names the
// same one and lets VideoToolbox convert. Both writers used BT.601 and named nothing: players take BT.709 for an unnamed HD picture.
#pragma once

#include <cstddef>
#include <cstdint>

namespace blt2::host {

// BT.709 x 219/255 (Y) and x 224/255 (U, V), in 1/256: the Y row sums to 220 (white = 235), the U and V rows to 0 (grey = 128)
constexpr uint8_t yuv709_y(int r, int g, int b) { return uint8_t(((47 * r + 157 * g + 16 * b + 128) >> 8) + 16); }
constexpr uint8_t yuv709_u(int r, int g, int b) { return uint8_t(((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128); }
constexpr uint8_t yuv709_v(int r, int g, int b) { return uint8_t(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128); }

// `bgra`: w x h tightly packed little-endian ARGB words. `dst`: a luma plane of `slice` rows of `stride` bytes, then the chroma, taken at the
// top-left of every 2x2 block: `semi` = one plane of U,V pairs (NV12), else a U and a V plane with half the stride (I420).
inline void bgra_to_yuv709(const uint8_t* bgra, int w, int h, uint8_t* dst, int stride, int slice, bool semi) {
  const size_t ysz = size_t(stride) * size_t(slice);
  uint8_t* u = dst + ysz;
  uint8_t* v = u + ysz / 4;   // planar only
  for (int j = 0; j < h; ++j) {
    const uint8_t* row = bgra + size_t(j) * size_t(w) * 4;
    uint8_t* y = dst + size_t(j) * size_t(stride);
    for (int i = 0; i < w; ++i) {
      const int b = row[4 * i], g = row[4 * i + 1], r = row[4 * i + 2];
      y[i] = yuv709_y(r, g, b);
      if ((i & 1) != 0 || (j & 1) != 0) continue;
      const size_t k = size_t(j / 2) * size_t(stride / 2) + size_t(i / 2);
      if (semi) {
        u[2 * k] = yuv709_u(r, g, b);
        u[2 * k + 1] = yuv709_v(r, g, b);
      } else {
        u[k] = yuv709_u(r, g, b);
        v[k] = yuv709_v(r, g, b);
      }
    }
  }
}

}  // namespace blt2::host
