// app20/host/switch/tests/test_gl_standard.cpp -- [v3.1 PRES34] the pure parts of Standart-in-GL ("glstd", gl_standard.h):
// the knob (build default + NRO tokens, "noglstd" wins), the present-path words of the log, and the perf log's A/B lines
// (sw2d_perf.h FrameLog::hitches / histogram) over frame series shaped like the console's (docs/V31_SW1200.md SW-PRES34:
// on the SDL_Renderer path a swap blocks 8-21 ms about every 34 frames; in the GL present mode the swap stays under 3.6 ms).
// Synthetic numbers only.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "gl_standard.h"
#include "sw2d_perf.h"

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace {

using blt2::DisplayFilter;
namespace glstd = blt2::switch_host::glstd;
namespace perf = blt2::switch_host::perf;

bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

void knob_tokens() {
  CHECK(!glstd::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_perf.nro"), "default off, no token: off");
  CHECK(glstd::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_glstd_perf.nro"), "\"glstd\" turns it on");
  CHECK(glstd::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_glstd_clk1224_perf.nro"), "next to other tokens");
  CHECK(!glstd::knob(false, "sdmc:/switch/octoblast_test/octoblast_test_glstdx_perf.nro"), "a whole word only");
  CHECK(!glstd::knob(false, "sdmc:/switch/glstd/octoblast_test_perf.nro"), "the folder does not count");
  CHECK(glstd::knob(true, "sdmc:/switch/octoblast/octoblast.nro"), "build default on (since ruling 147): on");
  CHECK(!glstd::knob(true, "sdmc:/switch/octoblast/octoblast_noglstd.nro"), "\"noglstd\" is the way back");
  CHECK(!glstd::knob(false, "sdmc:/switch/x/a_glstd_noglstd.nro"), "\"noglstd\" wins over \"glstd\"");
  CHECK(!glstd::knob(false, nullptr), "no path: the default");
  std::printf("PASS knob_tokens\n");
}

// [v3.1 CILA3] ruling 147: the default the Switch build file really sets (tests/CMakeLists.txt reads its option line)
void build_default_is_on() {
  CHECK(BLT2_GLSTD_BUILD_DEFAULT == 1, "ruling 147: BLT2_SWITCH_GL_STANDARD defaults to ON");
  const bool dflt = BLT2_GLSTD_BUILD_DEFAULT != 0;
  CHECK(glstd::knob(dflt, "sdmc:/switch/octoblast/octoblast.nro"), "a release NRO, no token: Standart through GL");
  CHECK(glstd::knob(dflt, "sdmc:/switch/octoblast_test/octoblast_test_perf.nro"), "a TEST NRO, no glstd token: GL too");
  CHECK(!glstd::knob(dflt, "sdmc:/switch/octoblast/octoblast_noglstd.nro"), "noglstd: back to the SDL_Renderer window");
  CHECK(!glstd::knob(dflt, "sdmc:/switch/octoblast_test/octoblast_test_glstd_noglstd_perf.nro"), "noglstd wins over glstd");
  std::printf("PASS build_default_is_on\n");
}

// [v3.1 STDSYNCDEF] Standart sync (ruling 152): on by default, only on the glstd path, a whole word, "nostdsync" wins and is the
// way back, "stdsync" is still accepted (a no-op)
void stdsync_tokens() {
  CHECK(glstd::kDefaultSync, "on since the console A/B of 10 Nov (ruling 152)");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/octoblast/octoblast.nro"), "no token: on");
  CHECK(glstd::sync_knob(true, nullptr), "no path: on (the build default)");
  CHECK(!glstd::sync_knob(false, "sdmc:/switch/octoblast/octoblast.nro"), "noglstd path, no sync token: no sync");
  CHECK(!glstd::sync_knob(false, nullptr), "noglstd path, no path: no sync");
  CHECK(!glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_nostdsync_perf.nro"), "nostdsync turns it off");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_stdsync_perf.nro"), "stdsync is still accepted (on)");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_clk1224_stdsync.nro"), "next to other tokens");
  CHECK(!glstd::sync_knob(false, "sdmc:/switch/octoblast_test/octoblast_test_noglstd_stdsync.nro"), "noglstd: no glstd path, no sync (even with the token)");
  CHECK(!glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_stdsync_nostdsync.nro"), "nostdsync wins");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_nostdsyncx.nro"), "a whole word only: nostdsyncx is no way back");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/nostdsync/octoblast_test.nro"), "the folder does not count");
  CHECK(glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_hqxsync_xbrzsync.nro"), "the filters' sync tokens do not matter");
  CHECK(!glstd::sync_knob(true, "sdmc:/switch/octoblast_test/octoblast_test_nohqxsync_nostdsync.nro"), "nostdsync next to others");
  std::printf("PASS stdsync_tokens\n");
}

void present_path_words() {
  CHECK(std::string(glstd::present_path(false, DisplayFilter::Standard, false, true)) == "renderer", "SDL_Renderer window");
  CHECK(std::string(glstd::present_path(false, DisplayFilter::Standard, true, true)) == "renderer", "smooth too");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, false, true)) == "gl-standard-nearest", "glstd sharp");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, true, true)) == "gl-standard-linear", "glstd smooth");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, true, false)) == "gl-presenter-nearest",
        "without StandardDraw: the presenter's nearest");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, false, false)) == "gl-presenter-nearest", "sharp too");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Crt, true, true)) == "gl-filter", "a filter");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Hqx, false, false)) == "gl-filter", "another one");
  // [v3.1 CILA3] stdsync: the log names it on the GL Standart path, and only there
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, false, true, true)) == "gl-standard-nearest-sync", "stdsync sharp");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, true, true, true)) == "gl-standard-linear-sync", "stdsync smooth");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Standard, false, false, true)) == "gl-presenter-nearest", "no StandardDraw: no sync");
  CHECK(std::string(glstd::present_path(false, DisplayFilter::Standard, false, true, true)) == "renderer", "the SDL_Renderer window");
  CHECK(std::string(glstd::present_path(true, DisplayFilter::Hqx, false, true, true)) == "gl-filter", "a filter: its own sync");
  std::printf("PASS present_path_words\n");
}

// one 1224 MHz room match: emu ~12 ms, present ~3 ms; `pres34` adds the SDL_Renderer path's blocked swap every 34 frames
std::vector<perf::FrameRec> room_series(int frames, bool pres34) {
  std::vector<perf::FrameRec> v;
  for (int i = 0; i < frames; ++i) {
    perf::FrameRec r;
    r.match = i >= 100 ? 1 : 0;   // the first 100 frames: booting
    r.emu_us = 12000 + (i % 7) * 100;
    r.swap_us = 900 + (i % 5) * 300;   // 0.9-2.1 ms
    if (pres34 && i % 34 == 17) r.swap_us = 13000 + (i % 3) * 2000;   // 13-17 ms
    r.present_us = 1500 + r.swap_us;
    r.loop_us = r.emu_us + r.present_us;
    r.clk_mhz = 1224;
    v.push_back(r);
  }
  return v;
}

void ab_lines() {
  const std::vector<perf::FrameRec> sdl = room_series(3500, true), gl = room_series(3500, false);
  const std::string hs = perf::FrameLog::hitches(sdl), hg = perf::FrameLog::hitches(gl);
  std::printf("  SDL_Renderer-like: %s\n  glstd-like:        %s\n", hs.c_str(), hg.c_str());
  CHECK(has(hs, "swap hitches >= 8 ms: 100 of 3400 (2.94 %), median spacing 34 frames, max 17.0 ms"),
        "the SDL_Renderer series: one hitch per 34 match frames, spaced 34");
  CHECK(has(hg, "swap hitches >= 8 ms: 0 of 3400 (0.00 %), median spacing - frames, max 2.1 ms"), "the GL series: none");
  const std::string ls = perf::FrameLog::histogram(sdl, &perf::FrameRec::loop_us);
  const std::string lg = perf::FrameLog::histogram(gl, &perf::FrameRec::loop_us);
  std::printf("  loop SDL_Renderer-like: %s\n  loop glstd-like:        %s\n", ls.c_str(), lg.c_str());
  CHECK(has(ls, "<4 0 | 4-8 0 | 8-12 0 | 12-16.7 3300 | 16.7-20 0 | 20-25 0 | 25-33 100 | >=33 0; over 16.7 ms 2.94 %"),
        "SDL: the hitch frames are the 25-33 ms bucket");
  CHECK(has(lg, "12-16.7 3400 | 16.7-20 0 | 20-25 0 | 25-33 0 | >=33 0; over 16.7 ms 0.00 %"), "GL: all under budget");
  const std::string ps = perf::FrameLog::histogram(sdl, &perf::FrameRec::present_us);
  CHECK(has(ps, "<4 3300 | 4-8 0 | 8-12 0 | 12-16.7 66 | 16.7-20 34 |"), "present: the 100 blocked frames, 14.5-18.5 ms");
  CHECK(perf::FrameLog::hitches({}) == "swap hitches: n=0", "no frames");
  CHECK(perf::FrameLog::histogram({}, &perf::FrameRec::loop_us) == "n=0", "no frames");
  // the edges: a value on an edge goes to the bucket above it
  std::vector<perf::FrameRec> e(3);
  for (auto& r : e) r.match = 1;
  e[0].loop_us = 3999;
  e[1].loop_us = 4000;
  e[2].loop_us = 16700;
  CHECK(has(perf::FrameLog::histogram(e, &perf::FrameRec::loop_us),
            "<4 1 | 4-8 1 | 8-12 0 | 12-16.7 0 | 16.7-20 1 | 20-25 0 | 25-33 0 | >=33 0; over 16.7 ms 33.33 %"),
        "edges");
  std::printf("PASS ab_lines\n");
}

}  // namespace

int main() {
  knob_tokens();
  build_default_is_on();
  stdsync_tokens();
  present_path_words();
  ab_lines();
  std::printf("test_gl_standard: all checks passed.\n");
  return 0;
}
