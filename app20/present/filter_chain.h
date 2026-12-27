// app20/present/filter_chain.h -- the GPU passes of the display filters (V3-UPSCALE; docs/V3_UPSCALE.md).
//
// Input: the two finished DS screens as a GL_TEXTURE_2D_ARRAY (RGBA8 256x192, layer 0 = top, layer 1 = bottom, row 0 =
// DS line 0): the soft core's CPU pixels uploaded by the host's GlDsPresenter (host/desktop/gl_present.*), or the GL
// renderer's output in BLT2_RENDERER=gl builds. Output: both screens drawn into the host's DS rects of framebuffer 0.
// Nothing here reads or writes emulated state: the frame is finished (and hashed, recorded, sent) before it gets here.
//
//   xBRZ  four passes: (1) the corner pre-processing per source pixel into a 257x193 info array, (2) the blend
//         decisions of the four rotations per source pixel (256x192), (3) the k-times scaler that applies the blend
//         tables (k = 2..6, one program per k, compiled on first use) into a (256k)x(192k) array, (4) a bilinear draw
//         of that array into the DS rect (k is chosen so the array is about the rect's size: auto_xbrz_scale).
//         present/xbrz.h has the algorithm and its licence (xBRZ by Zenju, GPL-3.0).
//   HQx   three passes: (1) per source pixel the 3x3 neighbourhood in the reference's YUV, the 8-bit pattern and the
//         four edge tests (256x192), (2) the k-times scaler (k = 2..4, one program and one rule table per k, made on
//         first use): the reference's interpolation for (pattern, edges, output position) from the table, in
//         integers, into a (256k)x(192k) array, (3) the same bilinear draw as xBRZ (auto_hqx_scale). present/hqx.h has
//         the algorithm and its licence (hqx by Maxim Stepin, LGPL-2.1-or-later).
//   CRT   one pass at the output resolution, written for app20: an antialiased nearest along the line, two Gaussian
//         scanline beams per pixel that widen with brightness, and an RGB aperture grille from 3x up.
//   Standard is not drawn here: it is the presenter's own nearest draw (byte-identical to the host's other path).
//
// Desktop GL 3.3 core and OpenGL ES 3.0 (the Switch): the same shader bodies under a version line chosen at run time
// (as gl_present.cpp). Every draw sets the state it needs and leaves program, vertex array, textures and framebuffer 0
// as gl_present.cpp does. The context must be current; one FilterChain per context (rebuilt with it).
//
// [v3.1 XBRZPERF] (docs/v31/w1_XBRZPERF.md, PLAN 8.1 ruling 127): FilterTune holds three console A/B candidates for
// xBRZ's cost on the Switch, all off by default (off = the passes above, the same GL calls as 3.1). None changes a pixel:
// present_tests --gl checks each, and every combination, against xbrz_cpu and against the default passes. A PassProfiler
// (present/pass_prof.h) set with set_profiler() gets one mark after each pass.
// [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md; the 9 Nov console run, ACIK_ISLER KONSOL-XBRZ): the Switch host sets lut + sync
// for xBRZ by default (host/switch/xbrz_tune.h); FilterTune's own defaults stay off, so the desktop (host/desktop, a room
// identity input, never calls set_tune) keeps the 3.1 passes. sync is split per filter: `sync` is xBRZ's, `hqx_sync` HQx's.
#pragma once

#include <cstdint>
#include <string>

#include "ui/ui_input.h"   // DisplayFilter, UiRect

namespace blt2::present {

class PassProfiler;

// [v3.1 XBRZPERF] the candidates (NRO tokens xbrzlut, xbrzfuse, xbrzsync; xbrzall = the three). Off = 3.1.
// [v3.1 XBRZDEF] the Switch's default is lut + sync (host/switch/xbrz_tune.h; token xbrz31 = the 3.1 passes); hqx_sync is
// HQx's own switch: [v3.1 CILA2-SW] ruling 146 made it the Switch default too (token hqx31 = the 3.1 HQx passes, the way
// back). The desktop stays off (it never calls set_tune).
struct FilterTune {
  // (a) xBRZ's k-times scaler without the generated branchy xbrz_w(): the blend weights from a uniform table (5 patterns
  //     x k x k: m, d - m, 1/d), the four neighbours fetched up front (one round of independent texel fetches instead of
  //     up to four dependent ones), the blend's integer division as an exact float one (floor((N + 0.5) / d))
  bool lut = false;
  // (b) xBRZ in 3 passes: the corner pre-processing computed inside the blend-decision pass (the four 4x4 kernels around
  //     the pixel, each with pass 1's own fetches and body), so no 257x193 info array, no pass, no target switch; the four
  //     rotations written out (no loop, no dynamic array index, no %). 4x pass 1's arithmetic: a trade the console decides
  bool fuse = false;
  // (c) the passes' synchronisation: one framebuffer object per target layer, attached once (no attachment change, so no
  //     framebuffer re-validation, per draw), and prepare(): the host runs the off-screen passes before the frame's first
  //     draw into framebuffer 0 and flushes them, so the GPU can run them while the CPU waits for the display buffer and
  //     builds the UI. The 3.1 code has no explicit per-pass flush or sync and already uses one FBO with attachment swaps;
  //     these are the remaining FBO / ordering hypotheses. [v3.1 XBRZDEF] `sync` is xBRZ's (fixed framebuffers in its
  //     passes; the host calls prepare() for xBRZ), `hqx_sync` the same for HQx (XBRZPERF's xbrzsync set both).
  bool sync = false;
  bool hqx_sync = false;
};
std::string describe(const FilterTune& t);   // "lut fuse sync hqxsync" / "3.1" (the log and the profiler label)

// The filters this build offers (bit 1 << DisplayFilter): Standard, xBRZ, CRT and HQx.
uint8_t offered_filters();

// The xBRZ factor for one screen's rect: the integer scale nearest to the rect's (rounded), clamped to 2..6.
int auto_xbrz_scale(int rect_w, int rect_h);
// The HQx factor: the same rule, clamped to 2..4.
int auto_hqx_scale(int rect_w, int rect_h);

class FilterChain {
 public:
  bool init(std::string* error);   // the context must be current; compiles the pre-processing, present and CRT programs
  void shutdown();                 // the context must still be current
  bool ready() const { return vao_ != 0; }
  bool es() const { return es_; }

  // Both screens of `src_array` with `f` (Xbrz, Hqx or Crt; anything else draws nothing and returns false) into `a`
  // (top) and `b` (bottom), framebuffer pixels with y down, of framebuffer 0 (fb_w x fb_h). `xbrz_scale` = the factor
  // of xBRZ or HQx (clamped to the filter's range), 0 = auto.
  bool draw(DisplayFilter f, uint32_t src_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h, int xbrz_scale = 0);
  int last_scale() const { return last_scale_; }   // the xBRZ / HQx factor of the last draw (0 for CRT)
  const std::string& last_error() const { return error_; }
  // [CILA-MAC HQX-3] the last draw() / prepare() returned false because the filter's programs did not build (a shader that
  // does not compile or link on this device; last_error() says which): the screen shows the plain picture. Cleared by the
  // next draw() that builds. Other false returns (no source texture yet, a size of 0) leave it alone.
  bool build_failed() const { return build_failed_; }
  unsigned scaled_texture() const { return scaled_tex_; }   // the last k-times output of xBRZ / HQx (tests read it back)

  // GPU time of draw() with timer queries (desktop GL 3.3: GL_TIME_ELAPSED; not on ES). Never waits: a draw's time
  // arrives a few frames later through take_gpu_ns().
  bool timer_available() const { return timer_ok_; }
  bool take_gpu_ns(int64_t* ns);

  // [V3U-2] test knob (the watchdog gate's artificial GPU load): every draw() runs its passes `n` more times inside the
  // same timer query; each repetition writes the same pixels, so the picture does not change. 0 = off (the default).
  void set_test_repeat(int n) { test_repeat_ = n < 0 ? 0 : (n > 64 ? 64 : n); }

  // [v3.1 XBRZPERF] the candidates (programs compiled on first use; a candidate program that does not compile falls back
  // to the 3.1 pass and says so in last_error()). Takes effect at the next draw().
  void set_tune(const FilterTune& t) { tune_ = t; prepared_ = Prepared(); }
  const FilterTune& tune() const { return tune_; }
  // [v3.1 XBRZPERF] a mark after each pass (nullptr = none, the default). While set, draw() runs no timer query of its own.
  void set_profiler(PassProfiler* p) { prof_ = p; }
  // [v3.1 XBRZPERF] (c) the off-screen passes of xBRZ or HQx for `src_array` now (the k of rect `a`, as draw()), then
  // glFlush; framebuffer 0 bound, no program, vertex array or texture left bound. The next draw() of the same filter,
  // source and k only presents. False (nothing done) for CRT / Standart or on an error. Any tune.
  bool prepare(DisplayFilter f, uint32_t src_array, const UiRect& a, int xbrz_scale = 0);
  // [3.7 Y-OYUNFILTRE] ruling 379: a filter may be chosen in the middle of a match, so nothing may be built then on a thread the emulation waits
  // for. Builds every program, table and texture of `filters` (bits 1 << DisplayFilter) for the rects and draws each once (a driver compiles the
  // rest at the first draw), then waits for the GPU. With `all_scales` the programs of every other k too (a resize or docking in the match).
  // The caller runs it before a match and clears the frame afterwards. Returns the bits that did not build (0 = all ready). A second call with
  // everything built costs one draw per filter.
  uint8_t warm(uint8_t filters, uint32_t src_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h, int xbrz_scale = 0, bool all_scales = true);
  // [v3.1 XBRZPERF] what the last draw() really ran (a candidate that did not build runs as 3.1): tests and the log
  struct Ran {
    bool lut = false, fused = false, fixed = false, prepared = false;
  };
  const Ran& last_ran() const { return last_ran_; }

 private:
  unsigned program(const char* fs_body, const char* name, std::string* error);
  bool ensure_scale(int k);
  bool ensure_scaled_tex(int k);
  bool ensure_hqx(int k);
  void present_scaled(const UiRect* rects, int fb_w, int fb_h);
  void quad_ndc(int u_rect);
  void quad_rect(int u_rect, int u_dst, int u_fbh, const UiRect& r, int fb_w, int fb_h);
  // [v3.1 XBRZPERF] the passes as draw() runs them (3.1: the same GL calls), so prepare() can run them early
  int choose_k(DisplayFilter f, const UiRect& a, int xbrz_scale) const;
  bool ensure(DisplayFilter f, int k);
  void begin_state();
  void xbrz_passes(int k, uint32_t src_array);
  void hqx_passes(int k, uint32_t src_array);
  void target(unsigned tex, int which, int layer);   // which: 0 info, 1 code, 2 scaled
  bool use_fixed(DisplayFilter f) const;   // (c) the fixed framebuffers are in use for f's passes
  bool ensure_fixed_fbos();
  bool ensure_lut(int k);
  bool ensure_fused();

  bool es_ = false;
  bool build_failed_ = false;
  unsigned vao_ = 0, fbo_ = 0, info_tex_ = 0, code_tex_ = 0, scaled_tex_ = 0;
  int scaled_k_ = 0;
  unsigned pre_ = 0, decide_ = 0, present_ = 0, crt_ = 0;
  unsigned scale_[8] = {};   // per k
  unsigned hqx_pre_ = 0, hqx_fix_tex_ = 0;
  unsigned hqx_scale_[5] = {}, hqx_lut_[5] = {};   // per k (2..4)
  int last_scale_ = 0;
  int test_repeat_ = 0;
  std::string error_;

  // [v3.1 XBRZPERF]
  FilterTune tune_;
  PassProfiler* prof_ = nullptr;
  Ran last_ran_;
  struct Prepared {
    bool valid = false;
    DisplayFilter f = DisplayFilter::Standard;
    uint32_t src = 0;
    int k = 0;
  } prepared_;
  unsigned fused_ = 0;                 // (b) the fused decision program (0 = not compiled, ~0u = failed)
  unsigned scale_lut_[8] = {};         // (a) per k (~0u = failed)
  unsigned fixed_fbo_[6] = {};         // (c) info L0/L1, code L0/L1, scaled L0/L1
  int fixed_scaled_k_ = 0;             // (c) the k the scaled layers were attached at
  bool fixed_failed_ = false;
  bool fixed_now_ = false;             // [v3.1 XBRZDEF] the passes being recorded use the fixed framebuffers (target())
  void (*uniform4fv_)(int, int, const float*) = nullptr;
  void (*flush_)() = nullptr;

  // timer queries (desktop GL only)
  bool timer_ok_ = false;
  static constexpr int kQ = 6;
  unsigned q_[kQ] = {};
  int q_head_ = 0, q_count_ = 0;
  void (*gen_q_)(int, unsigned*) = nullptr;
  void (*del_q_)(int, const unsigned*) = nullptr;
  void (*begin_q_)(unsigned, unsigned) = nullptr;
  void (*end_q_)(unsigned) = nullptr;
  void (*get_qiv_)(unsigned, unsigned, int*) = nullptr;
  void (*get_qui64v_)(unsigned, unsigned, uint64_t*) = nullptr;
  // [AND-15] OpenGL ES (Android): GL_EXT_disjoint_timer_query; availability through the core glGetQueryObjectuiv, and a
  // result is dropped when the driver reports a disjoint period (GL_GPU_DISJOINT_EXT)
  bool es_timer_ = false;
  void (*get_quiv_)(unsigned, unsigned, unsigned*) = nullptr;
};

}  // namespace blt2::present
