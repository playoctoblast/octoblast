// app20/present/xbrz.h -- the xBRZ pixel-art scaler, ported to the GPU (V3-UPSCALE).
//
// Algorithm: xBRZ by Zenju (https://sourceforge.net/projects/xbrz/), licensed under the GNU General Public License v3
// (GPL-3.0). This is a port of its published algorithm into app20 (also GPL-3.0) -- the corner pre-processing on a 4x4
// kernel (YCbCr colour distance, BT.2020 weights, dominant-direction threshold 3.6), the per-corner line/corner blend
// decision on the 3x3 kernel (equal-colour tolerance 30, steep-direction threshold 2.2) and the fixed-point blend tables
// of the 2x..6x scalers, applied for the four rotations in order. It was written from the algorithm, not copied from
// the reference source, and has not been compared byte for byte with the reference CPU scaler (docs/V3_UPSCALE.md);
// xbrz_cpu() below is THIS port on the CPU, and tests/present_tests checks the GLSL against it.
//
// Licence notice kept as the GPL requires: xBRZ (C) Zenju, GPL-3.0; this port (C) the blt2 project, GPL-3.0.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace blt2::present {

inline constexpr int kXbrzMinScale = 2, kXbrzMaxScale = 6;

// One output pixel of a blend pattern, in the block of the ROTATED frame (row i, column j; the corner being blended is
// the bottom-right one): the pixel becomes m/d of the blend colour over its current colour (m == d: replaced).
struct XbrzTap {
  int i, j, m, d;
};
enum class XbrzPattern : uint8_t { Shallow, Steep, SteepShallow, Diagonal, Corner };
inline constexpr int kXbrzPatterns = 5;

// The taps of `p` for `scale` (2..6); an empty list for other scales.
const std::vector<XbrzTap>& xbrz_taps(int scale, XbrzPattern p);

// The GLSL function `ivec2 xbrz_w(int pat, int i, int j)` for one scale: (m, d) of the tap, (0, 1) when the pixel is
// not in the pattern. Generated from xbrz_taps, so the shader and xbrz_cpu share one table.
std::string xbrz_glsl_weights(int scale);

// [v3.1 XBRZPERF] the same taps as a table for a uniform array (FilterTune::lut): kXbrzPatterns * scale * scale vec4s,
// entry (pattern * scale + i) * scale + j = (m, d - m, 1/d, 0) of the tap, (0, 1, 1, 0) when the pixel is not in the
// pattern. Empty for other scales.
std::vector<float> xbrz_weight_table(int scale);

// This port on the CPU (tests): `src` = w x h 0x??RRGGBB words, `dst` = (w*scale) x (h*scale) words (0xFFRRGGBB).
void xbrz_cpu(const uint32_t* src, int w, int h, int scale, uint32_t* dst);

}  // namespace blt2::present
