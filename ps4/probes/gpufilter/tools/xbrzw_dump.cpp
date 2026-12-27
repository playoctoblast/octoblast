// ps4/probes/gpufilter/tools/xbrzw_dump.cpp -- 3.7 Y-PS4GPU (docs/v37/Y-PS4GPU.md): prints the app's own xbrz_glsl_weights(k)
// (app20/present/xbrz.cpp, unchanged) for k = 2..6, one block per factor between "@@ k" lines, so tools/gen_shaders.py builds
// the PS4 xBRZ scalers from the same generated GLSL as FilterChain::program does (one source of truth, no copy).
// Built and run on the host by gen_shaders.py only (c++ -std=c++20 -I app20 this file app20/present/xbrz.cpp).
#include <cstdio>

#include "present/xbrz.h"

int main() {
  for (int k = blt2::present::kXbrzMinScale; k <= blt2::present::kXbrzMaxScale; ++k) {
    std::printf("@@ %d\n%s", k, blt2::present::xbrz_glsl_weights(k).c_str());
  }
  return 0;
}
