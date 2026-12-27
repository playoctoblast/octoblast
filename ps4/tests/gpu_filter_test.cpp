// ps4/tests/gpu_filter_test.cpp -- [3.7 Y-PS4GPU2] the desk twin of the PS4 GPU present path (ps4/src/ps4_gpu_filter.*), run by
// ps4/tools/host_tests.sh on this Mac. The module is compiled as for the console except that it loads the GLSL 4.10 twins of the
// same generated text (gpuf_shaders.h) into a GL 4.1 core context instead of the binaries (no console, no ROM, no network).
//
// A 1920x1080 texture stands in for the window framebuffer; before every call the test sets GL state the way SDL's GLES2 renderer
// leaves it (a program, textures on units 0 and 1, active unit 1, a viewport, blend and scissor on, attributes 0/1 on and 2 off,
// an array buffer, unpack alignment 4) and checks that the module puts back every one of them. Checks:
//   1. xBRZ 2x/3x/4x and HQx 2x/3x/4x: the k-times image equals the app's CPU reference (xbrz_cpu / hqx_cpu) bit for bit on both
//      screens of the probe's synthetic DS frame (ps4/probes/gpufilter/refs.h), and the image drawn into the DS rect equals a CPU
//      bilinear draw of that reference within 2 per channel;
//   2. CRT (with rule R8) at the console's real rects (600,0 / 600,540, 720x540 in 1920x1080) and at the desk window's
//      (960x540: 360x270 at 300,0 / 300,270) and at 3x (768x576): within 3 of crt_ref (the grille phase from the rect's column);
//   3. a draw with fresh = false re-uses the textures (no upload, no pass) and draws the same picture; fresh = true runs the passes;
//   4. the fall-back: a program that does not link (Options::fail_program) leaves the path down with the program named in why(),
//      the GL state untouched and draw() refusing; the binaries (no twins) are refused by the Mac's GL the same way;
//   5. gpu_scale: the desktop's rounding, clamped to 2..4.
// Exit 0 = all passed; 1 = a failure (printed); 0 with "SKIPPED" when no GL 4.1 core context can be made (headless machine).
#include <SDL.h>
#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION 1
#include <OpenGL/gl3.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "present/hqx.h"
#include "present/xbrz.h"
#include "ps4_gpu_filter.h"
#include "refs.h"

#ifndef __APPLE__
int main() {
    std::printf("gpu_filter_test: SKIPPED (the desk twin needs macOS's GL 4.1 core headers)\n");
    return 0;
}
#else

namespace {

int g_fail = 0;
#define CHECK(c)                                                                                                         \
    do {                                                                                                                 \
        if (!(c)) {                                                                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                     \
            ++g_fail;                                                                                                    \
        }                                                                                                                \
    } while (0)

const char* kVs = "#version 410\nin vec2 a_position; void main() { gl_Position = vec4(a_position, 0.0, 1.0); }\n";
const char* kFs = "#version 410\nout vec4 o; void main() { o = vec4(1.0); }\n";
GLuint mk_prog() {
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &kVs, nullptr);
    glCompileShader(v);
    glShaderSource(f, 1, &kFs, nullptr);
    glCompileShader(f);
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_position");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}
GLuint mk_tex(int w, int h, GLenum filter) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, int(filter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, int(filter));
    return t;
}

// the "SDL" state before a call, and what the module must leave
struct Sdl {
    GLuint prog = 0, tex0 = 0, tex1 = 0, vao = 0, vbo = 0, win_fbo = 0, win_tex = 0;
    int fb_w = 1920, fb_h = 1080;
    void make() {
        prog = mk_prog();
        tex0 = mk_tex(4, 4, GL_NEAREST);
        tex1 = mk_tex(4, 4, GL_NEAREST);
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        const float z[16] = {0};
        glBufferData(GL_ARRAY_BUFFER, sizeof z, z, GL_STATIC_DRAW);
        glGenFramebuffers(1, &win_fbo);
        window(1920, 1080);
    }
    void window(int w, int h) {
        fb_w = w, fb_h = h;
        if (win_tex) glDeleteTextures(1, &win_tex);
        win_tex = mk_tex(w, h, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, win_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, win_tex, 0);
        glClearColor(0.05f, 0.05f, 0.08f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    void set() {
        glBindFramebuffer(GL_FRAMEBUFFER, win_fbo);
        glViewport(10, 20, 300, 400);
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, tex1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glDisableVertexAttribArray(2);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glEnable(GL_BLEND);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 50, 50);
    }
    bool same(const char* where) const {
        GLint v[4], x = 0;
        bool ok = true;
        auto want = [&](GLenum e, GLint w, const char* n) {
            glGetIntegerv(e, &x);
            if (x != w) std::printf("  state %s: %s = %d, want %d\n", where, n, x, w), ok = false;
        };
        want(GL_FRAMEBUFFER_BINDING, GLint(win_fbo), "framebuffer");
        glGetIntegerv(GL_VIEWPORT, v);
        if (v[0] != 10 || v[1] != 20 || v[2] != 300 || v[3] != 400) std::printf("  state %s: viewport\n", where), ok = false;
        want(GL_CURRENT_PROGRAM, GLint(prog), "program");
        want(GL_ACTIVE_TEXTURE, GL_TEXTURE1, "active texture");
        want(GL_VERTEX_ARRAY_BINDING, GLint(vao), "vertex array");
        want(GL_ARRAY_BUFFER_BINDING, GLint(vbo), "array buffer");
        want(GL_UNPACK_ALIGNMENT, 4, "unpack alignment");
        const GLuint tw[3] = {tex0, tex1, 0};
        for (int i = 0; i < 3; ++i) {
            glActiveTexture(GLenum(GL_TEXTURE0 + i));
            want(GL_TEXTURE_BINDING_2D, GLint(tw[i]), i == 0 ? "texture unit 0" : i == 1 ? "texture unit 1" : "texture unit 2");
        }
        glActiveTexture(GL_TEXTURE1);
        for (int i = 0; i < 3; ++i) {
            GLint en = 0;
            glGetVertexAttribiv(GLuint(i), GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
            if ((en != 0) != (i < 2)) std::printf("  state %s: attribute %d enabled %d\n", where, i, en), ok = false;
        }
        if (!glIsEnabled(GL_BLEND) || !glIsEnabled(GL_SCISSOR_TEST)) std::printf("  state %s: blend / scissor\n", where), ok = false;
        if (glGetError() != GL_NO_ERROR) std::printf("  state %s: a GL error is left\n", where), ok = false;
        return ok;
    }
};

// RGBA bytes of a texture (GL row 0 first)
std::vector<uint8_t> read(GLuint tex, int w, int h) {
    static GLuint fbo = 0;
    if (!fbo) glGenFramebuffers(1, &fbo);
    GLint prev = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    std::vector<uint8_t> px(size_t(w) * size_t(h) * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev));
    return px;
}
// the rect (y down from the framebuffer's top) of the window texture as 0x00RRGGBB words, row 0 = the rect's top
std::vector<uint32_t> rect_px(const Sdl& S, const SDL_Rect& r) {
    const std::vector<uint8_t> all = read(S.win_tex, S.fb_w, S.fb_h);
    std::vector<uint32_t> o(size_t(r.w) * size_t(r.h));
    for (int y = 0; y < r.h; ++y)
        for (int x = 0; x < r.w; ++x) {
            const uint8_t* p = &all[(size_t(S.fb_h - 1 - (r.y + y)) * size_t(S.fb_w) + size_t(r.x + x)) * 4];
            o[size_t(y) * size_t(r.w) + size_t(x)] = uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
        }
    return o;
}
int max_delta(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, long* over, int tol) {
    int m = 0;
    *over = 0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        int d = 0;
        for (int sh = 0; sh < 24; sh += 8) d = std::max(d, std::abs(int((a[i] >> sh) & 255u) - int((b[i] >> sh) & 255u)));
        m = std::max(m, d);
        if (d > tol) ++*over;
    }
    return m;
}
// a bilinear draw (GL_LINEAR, clamp to edge) of a W x H image into a w x h rect: the present pass's uv = (p + 0.5) / size
std::vector<uint32_t> bilinear(const std::vector<uint32_t>& img, int W, int H, int w, int h) {
    std::vector<uint32_t> o(size_t(w) * size_t(h));
    auto at = [&](int x, int y) { return img[size_t(std::clamp(y, 0, H - 1)) * size_t(W) + size_t(std::clamp(x, 0, W - 1))]; };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float tx = (float(x) + 0.5f) / float(w) * float(W) - 0.5f, ty = (float(y) + 0.5f) / float(h) * float(H) - 0.5f;
            const int x0 = int(std::floor(tx)), y0 = int(std::floor(ty));
            const float fx = tx - float(x0), fy = ty - float(y0);
            uint32_t v = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                auto c = [&](int xx, int yy) { return float((at(xx, yy) >> sh) & 255u); };
                const float r = (c(x0, y0) * (1 - fx) + c(x0 + 1, y0) * fx) * (1 - fy) + (c(x0, y0 + 1) * (1 - fx) + c(x0 + 1, y0 + 1) * fx) * fy;
                v |= uint32_t(std::lround(r)) << sh;
            }
            o[size_t(y) * size_t(w) + size_t(x)] = v;
        }
    return o;
}

}  // namespace

int main() {
    using blt2::DisplayFilter;
    using ps4filter::GpuFilters;
    // 5. gpu_scale
    CHECK(ps4filter::gpu_scale(720, 540) == 3);
    CHECK(ps4filter::gpu_scale(360, 270) == 2);
    CHECK(ps4filter::gpu_scale(256, 192) == 2);
    CHECK(ps4filter::gpu_scale(640, 480) == 3);
    CHECK(ps4filter::gpu_scale(1024, 768) == 4);
    CHECK(ps4filter::gpu_scale(1280, 960) == 4);

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::printf("gpu_filter_test: SKIPPED (SDL video: %s)\n", SDL_GetError());
        return g_fail ? 1 : 0;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_Window* win = SDL_CreateWindow("gpu_filter_test", 0, 0, 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    SDL_GLContext ctx = win ? SDL_GL_CreateContext(win) : nullptr;
    if (!ctx) {
        std::printf("gpu_filter_test: SKIPPED (no GL 4.1 core context: %s)\n", SDL_GetError());
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
        return g_fail ? 1 : 0;
    }
    Sdl S;
    S.make();

    // 4. the fall-back paths first: a program that does not link, and the binaries on the Mac's GL
    {
        S.set();
        GpuFilters g;
        GpuFilters::Options o;
        o.twins = true;
        o.fail_program = "hqx_scale3";
        std::vector<std::string> log;
        CHECK(!g.init(o, &log));
        CHECK(!g.up());
        CHECK(g.why().find("hqx_scale3") != std::string::npos);
        CHECK(S.same("after a failed init"));
        gpuf::Pic pic;
        gpuf::draw_pic(pic, 0);
        CHECK(!g.draw(DisplayFilter::Xbrz, 3, pic.top.data(), pic.bot.data(), true, SDL_Rect{600, 0, 720, 540}, SDL_Rect{600, 540, 720, 540},
                      1920, 1080));
        std::printf("fall-back (test program fails): %s\n", g.why().c_str());
        GpuFilters b;
        S.set();
        CHECK(!b.init(GpuFilters::Options(), &log));   // binaries: the Mac's GL has no format 0
        CHECK(!b.up() && !b.why().empty());
        CHECK(S.same("after the binaries were refused"));
        std::printf("fall-back (binaries on the Mac): %s\n", b.why().c_str());
    }

    GpuFilters g;
    GpuFilters::Options o;
    o.twins = true;
    std::vector<std::string> log;
    S.set();
    const bool up = g.init(o, &log);
    CHECK(up);
    CHECK(S.same("after init"));
    if (!up) {
        for (const std::string& l : log) std::printf("  %s\n", l.c_str());
        std::printf("gpu_filter_test: FAILED (init: %s)\n", g.why().c_str());
        return 1;
    }
    gpuf::Pic pic;
    gpuf::draw_pic(pic, 0);
    const uint32_t* src[2] = {pic.top.data(), pic.bot.data()};
    const SDL_Rect td{600, 0, 720, 540}, bd{600, 540, 720, 540};

    // 1. xBRZ / HQx
    for (DisplayFilter f : {DisplayFilter::Xbrz, DisplayFilter::Hqx})
        for (int k = 2; k <= 4; ++k) {
            S.set();
            CHECK(g.draw(f, k, src[0], src[1], true, td, bd, 1920, 1080));
            CHECK(S.same(blt2::to_string(f)));
            CHECK(g.scaled_k() == k);
            CHECK(g.passes_last() == (f == DisplayFilter::Xbrz ? 6 : 4));
            const int W = 256 * k, H = 192 * k;
            std::vector<uint32_t> ref(size_t(W) * size_t(H));
            for (int s = 0; s < 2; ++s) {
                if (f == DisplayFilter::Xbrz) blt2::present::xbrz_cpu(src[s], 256, 192, k, ref.data());
                else blt2::present::hqx_cpu(src[s], 256, 192, k, ref.data());
                const std::vector<uint8_t> px = read(g.scaled_texture(s), W, H);
                long mism = 0;
                for (size_t i = 0; i < ref.size(); ++i) {
                    const uint32_t r = ref[i];
                    const uint8_t* p = &px[i * 4];
                    if (p[0] != ((r >> 16) & 255u) || p[1] != ((r >> 8) & 255u) || p[2] != (r & 255u)) ++mism;
                }
                CHECK(mism == 0);
                std::vector<uint32_t> ref_rgb(ref.size());
                for (size_t i = 0; i < ref.size(); ++i) ref_rgb[i] = ref[i] & 0xFFFFFFu;
                const SDL_Rect& r = s ? bd : td;
                long over = 0;
                const int md = max_delta(rect_px(S, r), bilinear(ref_rgb, W, H, r.w, r.h), &over, 2);
                CHECK(over == 0);
                std::printf("%s %dx screen %d: k-times image %ld mismatching pixels; drawn rect max delta %d vs CPU bilinear (%ld over 2)\n",
                            blt2::to_string(f), k, s, mism, md, over);
            }
        }

    // 2. CRT at the console's rects, the desk window's and 3x
    struct C {
        int fb_w, fb_h;
        SDL_Rect a, b;
    };
    const C crts[] = {{1920, 1080, {600, 0, 720, 540}, {600, 540, 720, 540}},
                      {960, 540, {300, 0, 360, 270}, {300, 270, 360, 270}},
                      {1536, 1152, {384, 0, 768, 576}, {384, 576, 768, 576}}};
    for (const C& c : crts) {
        S.window(c.fb_w, c.fb_h);
        S.set();
        CHECK(g.draw(DisplayFilter::Crt, 0, src[0], src[1], true, c.a, c.b, c.fb_w, c.fb_h));
        CHECK(S.same("crt"));
        CHECK(g.passes_last() == 0);
        for (int s = 0; s < 2; ++s) {
            const SDL_Rect& r = s ? c.b : c.a;
            std::vector<uint32_t> ref;
            gpuf::crt_ref(src[s], r.w, r.h, ref, r.x);
            for (uint32_t& v : ref) v &= 0xFFFFFFu;
            long over = 0;
            const int md = max_delta(rect_px(S, r), ref, &over, 3);
            CHECK(over == 0);
            std::printf("CRT %dx%d at %d,%d in %dx%d: max delta %d vs crt_ref (%ld over 3)\n", r.w, r.h, r.x, r.y, c.fb_w, c.fb_h, md, over);
        }
    }

    // 3. fresh = false re-uses the k-times image; fresh = true runs the passes again
    {
        S.window(1920, 1080);
        S.set();
        CHECK(g.draw(DisplayFilter::Xbrz, 3, src[0], src[1], true, td, bd, 1920, 1080));
        const std::vector<uint32_t> first = rect_px(S, td);
        const uint64_t up0 = g.uploads();
        gpuf::Pic next;
        gpuf::draw_pic(next, 37);   // other pixels, but not fresh: the textures still hold frame 0
        S.window(1920, 1080);
        S.set();
        CHECK(g.draw(DisplayFilter::Xbrz, 3, next.top.data(), next.bot.data(), false, td, bd, 1920, 1080));
        CHECK(g.passes_last() == 0 && g.uploads() == up0);
        CHECK(rect_px(S, td) == first);
        CHECK(S.same("re-use"));
        S.set();
        CHECK(g.draw(DisplayFilter::Xbrz, 3, next.top.data(), next.bot.data(), true, td, bd, 1920, 1080));
        CHECK(g.passes_last() == 6 && g.uploads() == up0 + 1);
        CHECK(rect_px(S, td) != first);
        S.set();
        CHECK(g.draw(DisplayFilter::Hqx, 3, next.top.data(), next.bot.data(), false, td, bd, 1920, 1080));   // another filter: passes, no upload
        CHECK(g.passes_last() == 4 && g.uploads() == up0 + 1);
        CHECK(!g.draw(DisplayFilter::Standard, 3, next.top.data(), next.bot.data(), false, td, bd, 1920, 1080));   // not drawn here
        std::printf("re-use: fresh=false ran %d passes, %llu uploads in all\n", 0, (unsigned long long)g.uploads());
    }

    g.shutdown();
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    if (g_fail) {
        std::printf("gpu_filter_test: FAILED (%d checks)\n", g_fail);
        return 1;
    }
    std::printf("gpu_filter_test: OK (xBRZ/HQx 2x-4x bit-exact + drawn, CRT at 6 rects, re-use, fall-back, GL state restored; %s)\n",
                g.variants().empty() ? "twins" : g.variants().c_str());
    return 0;
}
#endif
