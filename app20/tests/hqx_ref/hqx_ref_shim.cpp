// app20/tests/hqx_ref/hqx_ref_shim.cpp -- TEST ONLY, never shipped: a C ABI over the hqx reference (Maxim Stepin's
// algorithm in Cameron Zemek's C version, https://github.com/grom358/hqx, LGPL-2.1-or-later) for
// tests/present_tests, which loads the library at run time (BLT2_HQX_REF_LIB). build_ref.sh compiles the reference's
// own init.c, hq2x.c, hq3x.c and hq4x.c unmodified next to this file (docs/V3_UPSCALE.md "HQx").
//
// One thing is added on top of the reference: init.c converts negative doubles to uint32_t
// (`u = (uint32_t)(-0.169*r - 0.331*g + 0.5*b) + 128`, the same for v). That is undefined in C, and builds differ:
// x86-64 compilers convert through a 64-bit signed integer (wraps: the intended U and V), arm64 compilers saturate to 0
// (every negative U or V becomes 128). hqx_ref_init() gives those table entries the x86-64 meaning, recomputing them
// with init.c's own expressions (compiled with the same flags), and first checks that those expressions reproduce
// every entry init.c computed without undefined behaviour (the returned mismatch count must be 0).
#include <cstdint>

#include "hqx.h"

extern "C" uint32_t RGBtoYUV[16777216];

extern "C" int hqx_ref_init(int* patched, int* changed) {
  hqxInit();
  int mismatch = 0, np = 0, nc = 0;
  for (uint32_t c = 0; c < 16777216u; ++c) {
    const uint32_t r = (c & 0xFF0000) >> 16, g = (c & 0x00FF00) >> 8, b = c & 0x0000FF;
    const double yd = 0.299 * r + 0.587 * g + 0.114 * b;   // init.c, character for character
    const double ud = -0.169 * r - 0.331 * g + 0.5 * b;
    const double vd = 0.5 * r - 0.419 * g - 0.081 * b;
    if (ud > -1.0 && vd > -1.0) {   // every conversion of init.c is defined here: its entry must equal this
      const uint32_t y = (uint32_t)yd, u = (uint32_t)ud + 128, v = (uint32_t)vd + 128;
      if (RGBtoYUV[c] != (y << 16) + (u << 8) + v) ++mismatch;
    } else {   // init.c converted a negative double: the x86-64 meaning
      const uint32_t y = (uint32_t)yd;
      const uint32_t u = (uint32_t)(int64_t)ud + 128, v = (uint32_t)(int64_t)vd + 128;
      const uint32_t e = (y << 16) + (u << 8) + v;
      if (RGBtoYUV[c] != e) ++nc;
      RGBtoYUV[c] = e;
      ++np;
    }
  }
  if (patched != nullptr) *patched = np;
  if (changed != nullptr) *changed = nc;
  return mismatch;
}

extern "C" uint32_t hqx_ref_yuv(uint32_t rgb) { return RGBtoYUV[rgb & 0xFFFFFFu]; }

// the reference scaler: src = w x h 0xAARRGGBB words, dst = (w*k) x (h*k) words
extern "C" void hqx_ref_scale(int k, const uint32_t* src, int w, int h, uint32_t* dst) {
  switch (k) {
    case 2: hq2x_32(src, dst, w, h); break;
    case 3: hq3x_32(src, dst, w, h); break;
    case 4: hq4x_32(src, dst, w, h); break;
    default: break;
  }
}
