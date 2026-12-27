// app20/host/switch/gl_standard.h -- [v3.1 PRES34] Standart through the GL present mode of the soft Switch build (NRO
// token "glstd"; docs/v31/w1_PRES34.md, bomberman-lt2 ACIK_ISLER SW-PRES34).
//
// Why: up to 3.1 only "Standart" draws through SDL's SDL_Renderer (SDL 2.28.5's opengles2 driver on the console's Mesa
// 20.1). There, every 34 drawn DS frames the driver does ~17 M cycles of CPU work inside the present (~13 ms at 1224 MHz:
// such a frame takes 25-29 ms in a room, ~2.5 % of the frames). The GL present mode of the display filters (CRT, HQx,
// xBRZ: switch_gl.*, the shared presenter host/desktop/gl_present.*) never does. With "glstd" Standart is drawn in that
// GL present mode too (display_mode.h FilterState::use_gl_for_standard), with StandardDraw below: the picture of
// SDL_RenderCopy, drawn the way SDL draws it.
//
// SDL 2.28's opengles2 renderer has no copy primitive: SDL_RenderCopy queues the destination rect as geometry, the
// corners TL, TR, BR, BL as the two triangles (TL, TR, BR) and (TL, BR, BL), texture coordinates 0..1 at the corners,
// interpolated by the rasteriser and sampled with the texture's scale mode (GL_NEAREST, or GL_LINEAR for "Doku
// yumuşatma"), GL_CLAMP_TO_EDGE, one texture per DS screen. StandardDraw draws the same two triangles with the same
// corner coordinates into the same rects and samples the presenter's texture array (one layer per screen) through a
// NEAREST or LINEAR / CLAMP_TO_EDGE sampler object, into framebuffer 0 as SDL does, so on one GPU it lands on the same
// texels at the same pixels. tests/test_gl_standard_gl.cpp compares it with SDL_RenderCopy on synthetic frames
// (handheld 1280x720, docked 1920x1080, integer 2x; Apple M1 Pro, 8 Nov 2026): smooth byte-identical to SDL's "opengl"
// and "metal" renderers; sharp byte-identical to "metal" (SDL's geometry renderer there) and, against SDL's legacy
// "opengl" renderer, 34-270 pixels of a frame (<= 0.08 %) on texel-edge tie lines, never elsewhere. A tie line is
// where a pixel centre falls exactly on a texel edge (handheld, a 480x360 screen: 32 of its columns and 24 of its rows):
// there the texel is the GPU's rounding of the interpolated coordinate (on this Mac even the window's framebuffer and
// an FBO round some of them differently). The presenter's own nearest (gl_present.cpp: exact integer texel picking,
// what Standart in the GL mode was up to 3.1) takes the texel to the right / below on every tie: 1.4-5.6 % of the
// pixels of a busy handheld frame differ from SDL's. It stays what Standart in the GL mode draws without "glstd" (in a
// session after a filter, after the watchdog: 3.0's behaviour) and the fallback when StandardDraw cannot be made; the
// filters' source upload is unchanged. gl_present.* is a desktop room-identity input (app20/host/**), so the SDL-like
// draw lives here (host/switch/** is Switch-only: no room identity change).
//
// Everything else of the GL mode is what the filters use since 3.0 (the window and context, imgui_impl_opengl3, the
// clear colour, the DS rect default_ds_rect, the UI on top).
//
// [v3.1 CILA3] PLAN 8.1 ruling 147: this path is the Switch default (CMake BLT2_SWITCH_GL_STANDARD ON; console 31e: frames
// over 20 ms 214 -> 24 in 3 minutes, 0 underruns; "noglstd" is the way back).
//
// [v3.1 CILA3] "stdsync", on by default since ruling 152 (console A/B 10 Nov: frames over the vsync 19.6 % -> 2.4 %, frames over
// 20 ms 22 -> 2, 0 underruns; "nostdsync" is the way back; docs/v31/w1_CILA3.md): what HQx sync is
// (xbrz_tune.h, FilterChain::prepare) as far as it applies to one pass into framebuffer 0. The glstd frame sits on the
// vsync edge like plain HQx: 21 % of frames just over 16.7 ms, and its swap is 697 us (p50, 1224 MHz) like plain HQx's 601 us
// (1428 MHz) against 200 us with HQx sync (console 31e CSVs). Of sync's three parts:
//   the fixed framebuffers  nothing to do: StandardDraw has no off-screen target and changes no attachment, it draws
//                           straight into framebuffer 0
//   the early passes        the same idea: the frame's DS upload (the part of the frame that is not the draw) runs before
//                           the frame's first draw into framebuffer 0 (the clear, where the CPU waits for a back buffer), so
//                           only the draw, the UI and the swap come after that wait. The draw itself cannot move: its
//                           target is the back buffer that the wait hands out
//   the mid-frame flush     the same: early_flush() right after the early upload, so the driver hands the upload over
//                           before the wait instead of at the swap
// The pixels do not change (tests/test_gl_standard_gl.cpp compares both orders byte for byte).
//
// The pure helpers (no GL, no SDL) are host-tested in tests/test_gl_standard.cpp.
#pragma once

#include <cstdint>
#include <string>

#include "hosting_knobs.h"   // hosting_knob: build default + "on" token, the "no" token wins
#include "ui/ui_input.h"     // UiRect, DisplayFilter

namespace blt2::switch_host::glstd {

// "glstd" turns Standart-in-GL on, "noglstd" turns it off and wins (the way back; CMake BLT2_SWITCH_GL_STANDARD, ON since
// ruling 147: a build default, so a build directory configured before it keeps OFF, XR-CACHE)
inline bool knob(bool build_default, const char* nro_path) {
  return hosting_knob(build_default, nro_path, "glstd", "noglstd");
}

// [v3.1 STDSYNCDEF] the sync's build default (ruling 152): a constant, not a CMake option (no XR-CACHE). On since the owner's
// console A/B passed (XBRZDEF section 8 rule: clearly lower, 0 underruns, nothing worse).
inline constexpr bool kDefaultSync = true;
// [v3.1 CILA3] Standart's early upload + flush (see above). "nostdsync" turns it off and wins (the way back); "stdsync" is
// still accepted (a no-op now). It only exists on the glstd path: without gl_std (noglstd) it is off, as the SDL_Renderer
// window has no such frame order.
inline bool sync_knob(bool gl_std, const char* nro_path) {
  return gl_std && hosting_knob(kDefaultSync, nro_path, "stdsync", "nostdsync");
}

// The present path a frame takes, for the log: "renderer" (the SDL_Renderer window), "gl-standard-nearest" /
// "gl-standard-linear" (StandardDraw; [v3.1 CILA3] "-sync" appended with stdsync), "gl-presenter-nearest" (StandardDraw
// could not be made: the presenter's own nearest), "gl-filter" (present/filter_chain).
inline const char* present_path(bool gl_mode, DisplayFilter shown, bool smoothing, bool standard_ready, bool sync = false) {
  if (!gl_mode) return "renderer";
  if (shown != DisplayFilter::Standard) return "gl-filter";
  if (!standard_ready) return "gl-presenter-nearest";
  if (sync) return smoothing ? "gl-standard-linear-sync" : "gl-standard-nearest-sync";
  return smoothing ? "gl-standard-linear" : "gl-standard-nearest";
}

// Standart in the GL present mode, as SDL_RenderCopy draws it (see above). The context must be current for every call.
class StandardDraw {
 public:
  bool init(std::string* error);   // program, vertex array, two sampler objects; false + `error` (nothing left) on failure
  void shutdown();                 // the context must still be current
  bool ready() const { return program_ != 0 && nearest_ != 0 && linear_ != 0; }
  // Layer 0 of `tex_array` (RGBA8 256x192 layers: the presenter's own_texture()) into `a`, layer 1 into `b`
  // (framebuffer pixels, y down) of framebuffer `fbo` (0 = the window's, what the host draws into; the GL test also
  // passes its own), fb_w x fb_h; `linear` = "Doku yumuşatma". Sets the state it needs (as gl_present.cpp's draw) and
  // leaves program, vertex array, sampler and texture unbound.
  void draw(uint32_t tex_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h, bool linear, uint32_t fbo = 0);
  // [v3.1 CILA3] "stdsync": glFlush after the frame's early upload, before the first draw into framebuffer 0 (no state
  // touched; a no-op if the entry point is missing)
  void early_flush() const;

 private:
  void draw_rect(const UiRect& r, int fb_w, int fb_h);   // not "quad": newlib's sys/types.h #defines it
  uint32_t program_ = 0, vao_ = 0, nearest_ = 0, linear_ = 0;
  int u_rect_ = -1, u_tex_ = -1, u_layer_ = -1;
  void (*gen_samplers_)(int, unsigned*) = nullptr;
  void (*del_samplers_)(int, const unsigned*) = nullptr;
  void (*sampler_i_)(unsigned, unsigned, int) = nullptr;
  void (*flush_)() = nullptr;   // [v3.1 CILA3] session/gl_api.* is a room identity input: glFlush comes from SDL, as in FilterChain
};

}  // namespace blt2::switch_host::glstd
