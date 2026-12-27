// ps4/src/ps4_gpu_filter.h -- [3.7 Y-PS4GPU2] the display filters on the PS4's GPU (Açık İşler PS4-FILTRE; owner rulings 364, 367,
// 368, 369, 371, 372; docs/v37/Y-PS4GPU2.md). The PS4 present path only: no other platform compiles this file.
//
// The programs are the app's own filter passes (app20/present/filter_chain.cpp, hqx.cpp), turned into PS4 GPU binaries offline by
// ps4/probes/gpufilter/tools/gen_shaders.py (glslc -> the open-source opengnm-psbc -> psbc_wrap.py; never a Sony tool, module or
// leaked copy: ruling 368) and checked in as ps4/probes/gpufilter/gen/gpuf_*.h. The console run T-59 of the probe
// ps4/probes/gpufilter (owner's PS4 Pro, 16 Dec 2026) loaded every one of them through the system GLES driver (Piglet), and
// xBRZ 2x/3x/4x and HQx 2x/3x/4x drew the app's CPU references bit for bit at the cost of the unfiltered draw (frame p95 within
// 0.03 ms of the baseline). CRT carries rule R8 (the 3x-tie fix of the same run).
//
//   xBRZ  pre (257x193 info) -> decide (256x192 codes) -> scale k (2..4) -> a bilinear draw of the k-times image into the DS rect
//   HQx   pre (256x192 codes, the YUV-fix table) -> scale k (2..4, the rule table) -> the same bilinear draw
//   CRT   one pass straight into the DS rect (the desktop's beam, bloom and grille: the real CRT, not the multiply overlay)
// k = the integer nearest to the rect's scale, clamped to 2..4 (the desktop's auto_xbrz_scale / auto_hqx_scale; 1080p: 3).
//
// Everything runs on the loop thread inside SDL's GLES2 renderer context, between SDL_RenderFlush (the caller's) and the next
// SDL draw. SDL's renderer caches GL state (framebuffer, viewport, program, bound textures, blend, scissor, the texture-coordinate
// array), so draw() saves exactly that state with glGet before its passes and puts it back after them, and leaves no GL error
// behind (the TEST channel's SDL_PS4_GL_CHECK would report it at the next flush). Every quad it draws comes from a vertex buffer
// written once (no per-frame vertex upload: the PS4-CIZIM lesson). The current frame is filtered and drawn in the same frame:
// no added display latency (the CPU route's one-frame pipeline is not used while the GPU path is up).
//
// Fall-back: init() builds every program; if any does not load or link (or a GL object cannot be made) nothing of the GPU path
// is used, the reason is returned, and ps4_filter_host.h keeps the CPU route (xBRZ 2x/3x pipelined, the CRT overlay). draw()
// returning false (a GL error) turns the GPU path off for the rest of the run the same way.
//
// Host desk twin (not __ORBIS__): with Options::twins the GLSL 4.10 twins of the same text (gpuf_shaders.h) are compiled instead
// of the binaries, in a GL 4.1 core context (ps4/tests/gpu_filter_test.cpp). The PS4 app's own desk twin draws with SDL's
// software renderer (no GL context): init() fails there and the twin runs the CPU route.
#pragma once

#include <SDL.h>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include "ui/ui_input.h"   // blt2::DisplayFilter

namespace ps4filter {

// the GPU scale of xBRZ / HQx for one DS screen shown at rect_w x rect_h: the nearest integer, clamped to 2..4 (the programs
// that exist; the desktop clamps xBRZ to 2..6, HQx to 2..4)
int gpu_scale(int rect_w, int rect_h);

class GpuFilters {
public:
    struct Options {
        bool twins = false;                   // host only: compile the GLSL 4.10 twins (desk tests)
        const char* fail_program = nullptr;   // tests: pretend this program does not link (the fall-back path)
    };

    // The renderer's GL context must be current. True when every program, texture, framebuffer and vertex buffer exists;
    // otherwise everything made so far is freed, why() says what failed, and up() stays false. `log` gets one line per program.
    bool init(const Options& o, std::vector<std::string>* log);
    void shutdown();   // the context must still be current
    bool up() const { return up_; }
    const std::string& why() const { return why_; }
    const std::string& variants() const { return variants_; }   // which wrapping each program uses ("A" PacBrew tail / "B" minimal)

    // Both screens (0xAARRGGBB 256x192, row 0 = DS line 0) through `f` (Xbrz, Hqx or Crt) into td (top) and bd (bottom) of the
    // framebuffer bound at the call (the window's), fb_w x fb_h pixels, y down as SDL. `fresh`: the pixels are new (uploaded);
    // otherwise the textures hold them already and xBRZ / HQx re-use their k-times image when f and k are unchanged. k: the
    // xBRZ / HQx scale (gpu_scale; ignored for CRT). False on a GL error (why() says which) or a filter it does not draw; the GL
    // state is restored in every case.
    bool draw(blt2::DisplayFilter f, int k, const uint32_t* top, const uint32_t* bottom, bool fresh, const SDL_Rect& td,
              const SDL_Rect& bd, int fb_w, int fb_h);

    // tests and the log
    unsigned scaled_texture(int screen) const { return scaled_[screen & 1]; }
    int scaled_k() const { return scaled_k_; }
    int passes_last() const { return passes_last_; }   // off-screen passes the last draw() ran (0: the k-times image was re-used)
    uint64_t uploads() const { return uploads_; }      // source uploads (one per fresh draw)

private:
    struct Prog {
        unsigned p = 0;
        int ntex = 0;
    };
    bool build(const char* name, Prog* out, std::vector<std::string>* log);
    bool ensure_scaled(int k);
    unsigned quad_vbo(int w, int h);
    unsigned rect_vbo(int which, const SDL_Rect& r, int fb_w, int fb_h);
    void bind_quad(unsigned vbo);
    void pass(const Prog& P, unsigned target, int w, int h, std::initializer_list<unsigned> texs);
    void rect(const Prog& P, unsigned tex, int which, const SDL_Rect& r, int fb_w, int fb_h);
    void fail(const std::string& why);

    bool up_ = false;
    bool twins_ = false;
    const char* o_fail_ = nullptr;
    std::string why_, variants_;
    Prog pre_, decide_, scale_[5], hpre_, hscale_[5], crt_, present_;
    unsigned src_[2] = {0, 0}, info_[2] = {0, 0}, code_[2] = {0, 0}, scaled_[2] = {0, 0};
    unsigned fix_ = 0, rules_[5] = {0, 0, 0, 0, 0};
    int scaled_k_ = 0;
    unsigned fbo_ = 0;
    unsigned vao_ = 0;   // host core profile only
    struct QuadVbo {
        int w = 0, h = 0;
        unsigned vbo = 0;
    };
    std::vector<QuadVbo> quads_;
    struct RectVbo {
        SDL_Rect r{0, 0, 0, 0};
        int fb_w = 0, fb_h = 0;
        unsigned vbo = 0;
    } rects_[2];
    // what the k-times images hold (re-used while nothing changed)
    blt2::DisplayFilter done_f_ = blt2::DisplayFilter::Standard;
    int done_k_ = 0;
    bool done_valid_ = false;
    int passes_last_ = 0;
    uint64_t uploads_ = 0;
    std::vector<uint32_t> rgba_;
};

}  // namespace ps4filter
