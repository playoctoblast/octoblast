// app20/present/hqx.h -- the HQx pixel-art scalers (hq2x, hq3x, hq4x), ported to the GPU (V3-UPSCALE).
//
// Algorithm: hqx by Maxim Stepin, in the 32-bit C version by Cameron Zemek ("hqx", https://github.com/grom358/hqx,
// commit a1c7d415f4bb7b947c4c2e47faf220b0148f4bac). Per source pixel: the colours of the 3x3 neighbourhood in YUV
// (the reference's RGBtoYUV table), an 8-bit pattern of which neighbours differ from the centre (Y by more than 48,
// U by more than 7 or V by more than 6), four edge tests between the side neighbours, and per output pixel of the
// k x k block one of the reference's interpolations (Interp1..Interp10 of common.h, exact integer arithmetic) chosen
// by the reference's 256-case switch. The switch and the PIXELrc_* macros are carried over as data
// (present/hqx_rules.h, generated from the reference by app20/tools/hqx_rules_gen.py); the colour test, the
// interpolations and the GLSL passes below are a port of the reference's common.h, init.c and hq{2,3,4}x.c.
//
// The YUV table is the reference's own (init.c computes it in double); this port keeps it exactly in integers: the
// double results truncate to the exact quotient (S / 1000, toward zero) except for the colours where the exact value
// is a whole number and the double lands a hair on the zero side; those are listed once in a 256x256 table built at
// first use from the reference's own double expressions (hqx_yuv_fix). The reference converts negative doubles to
// uint32_t there (undefined in C; x86-64 builds wrap, which this port follows: the intended YUV) -- docs/V3_UPSCALE.md.
// tests/present_tests compares this port (CPU form and GLSL) with the reference byte for byte.
//
// Licence notice kept as the LGPL requires:
//   Copyright (C) 2003 Maxim Stepin
//   Copyright (C) 2010 Cameron Zemek
//   Copyright (C) 2011 Francois Gannaz
//   This port (present/hqx.h, hqx.cpp, hqx_rules.h): Copyright (C) 2026 the blt2 project.
//   (The authors' contact addresses are in the reference's source files; this repository keeps no e-mail addresses.)
//
//   This program is free software; you can redistribute it and/or modify it under the terms of the GNU Lesser General
//   Public License as published by the Free Software Foundation; either version 2.1 of the License, or (at your
//   option) any later version.
//
//   This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied
//   warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for
//   more details.
//
//   You should have received a copy of the GNU Lesser General Public License along with this program; if not, write
//   to the Free Software Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA
//   (today: https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html).
#pragma once

#include <cstdint>
#include <vector>

namespace blt2::present {

inline constexpr int kHqxMinScale = 2, kHqxMaxScale = 4;

// One PIXELrc_* macro of the reference: interp 0 = the copy `= w[a]`, 1..10 = InterpN(w[a], w[b], w[c]) of common.h
// (b, c = 0 when unused). a, b, c number the 3x3 neighbourhood as the reference does: 1 2 3 / 4 5 6 / 7 8 9.
struct HqxOp {
  uint8_t interp, a, b, c;
};

// The weights of an interpolation: the result is (w0 * w[i0] + w1 * w[i1] + w2 * w[i2]) >> shift per channel
// (the weights add up to 1 << shift; w2 = 0 for the two-colour ones, the copy is w0 = 1, shift 0).
struct HqxWeights {
  int idx[3];   // 1..9
  int w[3];
  int shift;
};
HqxWeights hqx_weights(const HqxOp& op);

// The macro the reference runs for output position `pos` (row * scale + column) of a pixel with `pattern` (bit 0 =
// w1 differs, bit 1 = w2, bit 2 = w3, bit 3 = w4, bit 4 = w6, bit 5 = w7, bit 6 = w8, bit 7 = w9) and `edges`
// (bit 0 = Diff(w2, w6), bit 1 = Diff(w6, w8), bit 2 = Diff(w8, w4), bit 3 = Diff(w4, w2)). scale 2..4.
HqxOp hqx_op(int scale, int pattern, int edges, int pos);

// RGBtoYUV[rgb & 0xFFFFFF] of the reference: (Y << 16) | (U << 8) | V.
uint32_t hqx_yuv(uint32_t rgb);
// The reference's colour test (yuv_diff): Y differs by more than 48, U by more than 7 or V by more than 6.
bool hqx_yuv_differ(uint32_t yuv_a, uint32_t yuv_b);

// The YUV exceptions as a 256x256 RGBA8 texture (texel x + 256 * y, 4 bytes each): R != 0 at (r, g): Y one lower than
// (299r + 587g + 114b) / 1000 for the one b that makes it whole; G != 0 at (r, g): V one nearer zero; B != 0 at
// (g, b): U one nearer zero. Built on the first call (thread-safe), from the reference's double expressions.
const std::vector<uint8_t>& hqx_yuv_fix();
struct HqxYuvFixStats {
  int y = 0, u = 0, v = 0;   // how many colours each component corrects
  int unexpected = 0;        // double results off by more than one step or on the far side (0 on IEEE-754 doubles)
};
HqxYuvFixStats hqx_yuv_fix_stats();

// The rule table of one scale for the GPU: RGBA8 texels, 256 wide and 16 * scale * scale high; texel
// (pattern * 16 + edges) * scale * scale + pos holds the interpolation (R = i0 - 1 | (i1 - 1) << 4, G = i2 - 1 |
// shift << 4, B = w0 | w1 << 4, A = w2).
std::vector<uint8_t> hqx_rule_lut(int scale);

// The GLSL of the two HQx passes (present/filter_chain.cpp compiles them under its version line): common (uSrc,
// uLayer, px()), the per-source-pixel pass (yuv(), the pattern and the edge tests into an RGBA8 target: r = pattern,
// g = edges) and the per-output-pixel scaler (HQX_SCALE is defined in front of it; uCode = the first pass's output,
// uRules = hqx_rule_lut(HQX_SCALE) as a one-layer array).
const char* hqx_glsl_common();
const char* hqx_glsl_pre();
const char* hqx_glsl_scale();

// This port on the CPU (tests): `src` = w x h 0x??RRGGBB words, `dst` = (w*scale) x (h*scale) words (0xFFRRGGBB).
// `yuv_fix` false leaves the YUV exceptions out (tests: shows which pixels of an image depend on them).
void hqx_cpu(const uint32_t* src, int w, int h, int scale, uint32_t* dst, bool yuv_fix = true);

}  // namespace blt2::present
