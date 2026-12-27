// ps4/src/ps4_gpu_filter.cpp -- see ps4_gpu_filter.h ([3.7 Y-PS4GPU2]).
#include "ps4_gpu_filter.h"

#ifdef __ORBIS__
#include <GLES2/gl2.h>
#else
#include <SDL_opengl.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

#include "gen/gpuf_shaders.h"   // ps4/probes/gpufilter/gen: the programs (both wrappings) and their GLSL 4.10 twins
#include "present/hqx.h"        // the YUV-fix and rule tables (the same functions the desktop's passes use)

#ifdef __ORBIS__
extern "C" {
extern const char PS4_SHADER_VERTEX_DEFAULT[];   // PacBrew's default vertex shader, linked from libSDL2.a (as SDL draws with it)
extern const int PS4_SHADER_VERTEX_DEFAULT_LENGTH;
}
#endif

namespace ps4filter {

int gpu_scale(int rect_w, int rect_h) {
    const double k = std::max(double(rect_w) / 256.0, double(rect_h) / 192.0);
    return std::clamp(int(std::floor(k + 0.5)), 2, 4);
}

namespace {

// ── GL entry points through SDL_GL_GetProcAddress (as the probe: no new import in the eboot) ─────────────────────────────
#define GPUF_GL_LIST(X)                                                                                                    \
    X(void, glActiveTexture, (GLenum))                                                                                     \
    X(void, glAttachShader, (GLuint, GLuint))                                                                              \
    X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar*))                                                         \
    X(void, glBindBuffer, (GLenum, GLuint))                                                                                \
    X(void, glBindFramebuffer, (GLenum, GLuint))                                                                           \
    X(void, glBindTexture, (GLenum, GLuint))                                                                               \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void*, GLenum))                                                       \
    X(GLenum, glCheckFramebufferStatus, (GLenum))                                                                          \
    X(GLuint, glCreateProgram, (void))                                                                                     \
    X(GLuint, glCreateShader, (GLenum))                                                                                    \
    X(void, glDeleteBuffers, (GLsizei, const GLuint*))                                                                     \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint*))                                                                \
    X(void, glDeleteProgram, (GLuint))                                                                                     \
    X(void, glDeleteShader, (GLuint))                                                                                      \
    X(void, glDeleteTextures, (GLsizei, const GLuint*))                                                                    \
    X(void, glDisable, (GLenum))                                                                                           \
    X(void, glDisableVertexAttribArray, (GLuint))                                                                          \
    X(void, glDrawArrays, (GLenum, GLint, GLsizei))                                                                        \
    X(void, glEnable, (GLenum))                                                                                            \
    X(void, glEnableVertexAttribArray, (GLuint))                                                                           \
    X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                                               \
    X(void, glGenBuffers, (GLsizei, GLuint*))                                                                              \
    X(void, glGenFramebuffers, (GLsizei, GLuint*))                                                                         \
    X(void, glGenTextures, (GLsizei, GLuint*))                                                                             \
    X(GLenum, glGetError, (void))                                                                                          \
    X(void, glGetIntegerv, (GLenum, GLint*))                                                                               \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))                                                     \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint*))                                                                      \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint*))                                                                       \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar*))                                                                \
    X(void, glGetVertexAttribiv, (GLuint, GLenum, GLint*))                                                                 \
    X(GLboolean, glIsEnabled, (GLenum))                                                                                    \
    X(void, glLinkProgram, (GLuint))                                                                                       \
    X(void, glPixelStorei, (GLenum, GLint))                                                                                \
    X(void, glShaderBinary, (GLsizei, const GLuint*, GLenum, const void*, GLsizei))                                        \
    X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))                    \
    X(void, glTexParameteri, (GLenum, GLenum, GLint))                                                                      \
    X(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*))                 \
    X(void, glUniform1i, (GLint, GLint))                                                                                   \
    X(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*))                                               \
    X(void, glUseProgram, (GLuint))                                                                                        \
    X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))                               \
    X(void, glViewport, (GLint, GLint, GLsizei, GLsizei))

#define GPUF_GL_DECL(ret, name, args) ret(*f_##name) args = nullptr;
GPUF_GL_LIST(GPUF_GL_DECL)
#undef GPUF_GL_DECL

#ifndef __ORBIS__
void (*f_glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*) = nullptr;
void (*f_glCompileShader)(GLuint) = nullptr;
void (*f_glGenVertexArrays)(GLsizei, GLuint*) = nullptr;
void (*f_glBindVertexArray)(GLuint) = nullptr;
void (*f_glDeleteVertexArrays)(GLsizei, const GLuint*) = nullptr;
// PacBrew's default VS, written out as GLSL 4.10 (the probe's twin): v_texCoord = a_texCoord, v_color = a_color
const char* const kTwinVs =
    "#version 410\nuniform mat4 u_projection; in vec2 a_position; in vec4 a_color; in vec2 a_texCoord;\n"
    "out vec4 v_color; out vec2 v_texCoord;\n"
    "void main() { v_texCoord = a_texCoord; v_color = a_color; gl_Position = u_projection * vec4(a_position, 0.0, 1.0); }\n";
#endif

bool gl_load(std::string* missing) {
#define GPUF_GL_LOAD(ret, name, args)                                                                                      \
    f_##name = reinterpret_cast<ret(*) args>(SDL_GL_GetProcAddress(#name));                                                \
    if (!f_##name) *missing += std::string(" ") + #name;
    GPUF_GL_LIST(GPUF_GL_LOAD)
#undef GPUF_GL_LOAD
    return missing->empty();
}

std::string gl_errors() {
    std::string s;
    for (int i = 0; i < 16; ++i) {
        const GLenum e = f_glGetError();
        if (e == GL_NO_ERROR) break;
        char b[16];
        std::snprintf(b, sizeof b, "%s0x%04x", s.empty() ? "" : ",", unsigned(e));
        s += b;
    }
    return s;
}

const GpufProgram* find_prog(const char* name) {
    for (const GpufProgram& g : kGpufPrograms)
        if (std::strcmp(g.name, name) == 0) return &g;
    return nullptr;
}

GLuint mk_tex(int w, int h, const void* rgba, GLenum filter) {
    GLuint t = 0;
    f_glGenTextures(1, &t);
    f_glBindTexture(GL_TEXTURE_2D, t);
    f_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    f_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, int(filter));
    f_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, int(filter));
    f_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    f_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}
void del_tex(unsigned& t) {
    if (t) f_glDeleteTextures(1, &t);
    t = 0;
}

struct Vtx {
    float x, y, r, g, b, a, u, v;
};
// clip rect (x0, y0)-(x1, y1); texcoords (u0, v0)-(u1, v1) at the same corners; colour c on every vertex (the probe's quad())
void fill_vbo(GLuint vbo, float x0, float y0, float x1, float y1, const float* c, float u0, float v0, float u1, float v1) {
    const Vtx q[4] = {{x0, y0, c[0], c[1], c[2], c[3], u0, v0},
                      {x1, y0, c[0], c[1], c[2], c[3], u1, v0},
                      {x0, y1, c[0], c[1], c[2], c[3], u0, v1},
                      {x1, y1, c[0], c[1], c[2], c[3], u1, v1}};
    f_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    f_glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW);
}

// the GL state SDL's GLES2 renderer caches (SDL_render_gles2.c drawstate), saved before the passes and put back after them
struct SavedState {
    GLint fb = 0, vp[4] = {0, 0, 0, 0}, prog = 0, active = GL_TEXTURE0, tex[3] = {0, 0, 0}, abuf = 0, attr[3] = {0, 0, 0}, unpack = 4;
    GLboolean blend = GL_FALSE, scissor = GL_FALSE;
#ifndef __ORBIS__
    GLint vao = 0;
#endif
    void save() {
        f_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
        f_glGetIntegerv(GL_VIEWPORT, vp);
        f_glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
        f_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        for (int i = 0; i < 3; ++i) {
            f_glActiveTexture(GLenum(GL_TEXTURE0 + i));
            f_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex[i]);
        }
        f_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &abuf);
#ifndef __ORBIS__
        f_glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
#endif
        for (int i = 0; i < 3; ++i) f_glGetVertexAttribiv(GLuint(i), GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attr[i]);
        f_glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
        blend = f_glIsEnabled(GL_BLEND);
        scissor = f_glIsEnabled(GL_SCISSOR_TEST);
    }
    void restore() const {
        f_glBindFramebuffer(GL_FRAMEBUFFER, GLuint(fb));
        f_glViewport(vp[0], vp[1], vp[2], vp[3]);
        f_glUseProgram(GLuint(prog));
        for (int i = 2; i >= 0; --i) {
            f_glActiveTexture(GLenum(GL_TEXTURE0 + i));
            f_glBindTexture(GL_TEXTURE_2D, GLuint(tex[i]));
        }
        f_glActiveTexture(GLenum(active));
#ifndef __ORBIS__
        if (f_glBindVertexArray) f_glBindVertexArray(GLuint(vao));
#endif
        f_glBindBuffer(GL_ARRAY_BUFFER, GLuint(abuf));
        for (int i = 0; i < 3; ++i) {
            if (attr[i]) f_glEnableVertexAttribArray(GLuint(i));
            else f_glDisableVertexAttribArray(GLuint(i));
        }
        f_glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
        if (blend) f_glEnable(GL_BLEND);
        else f_glDisable(GL_BLEND);
        if (scissor) f_glEnable(GL_SCISSOR_TEST);
        else f_glDisable(GL_SCISSOR_TEST);
    }
};

const float kWhite[4] = {1, 1, 1, 1};

}  // namespace

// ── programs ─────────────────────────────────────────────────────────────────────────────────────────────────────────────
// VS = PacBrew's default (Sony-compiled, from libSDL2.a), FS = the generated binary: wrapping A (PacBrew's tail words; every program
// passed with it on the console in T-59) first, B (Y-PSBC's minimal tail) if A does not load or link. Samplers to units 0..n-1.
bool GpuFilters::build(const char* name, Prog* out, std::vector<std::string>* log) {
    const GpufProgram* g = find_prog(name);
    if (!g) {
        fail(std::string("no program ") + name);
        return false;
    }
    std::string notes;
    for (int v = 0; v < 2; ++v) {
        const char tag = v ? 'B' : 'A';
        GLuint vs = f_glCreateShader(GL_VERTEX_SHADER), fs = f_glCreateShader(GL_FRAGMENT_SHADER);
        gl_errors();
        GLint vok = 0, fok = 0;
#ifndef __ORBIS__
        if (twins_) {
            if (v == 1) {   // the twins have one form only
                f_glDeleteShader(vs);
                f_glDeleteShader(fs);
                break;
            }
            f_glShaderSource(vs, 1, &kTwinVs, nullptr);
            f_glCompileShader(vs);
            f_glShaderSource(fs, 1, &g->twin, nullptr);
            f_glCompileShader(fs);
        } else
#endif
        {
#ifdef __ORBIS__
            f_glShaderBinary(1, &vs, 0, PS4_SHADER_VERTEX_DEFAULT, PS4_SHADER_VERTEX_DEFAULT_LENGTH);
#else
            const unsigned char none = 0;
            f_glShaderBinary(1, &vs, 0, &none, 0);   // the host's GL has no format 0: refused (the fall-back path on the desk)
#endif
            f_glShaderBinary(1, &fs, 0, v ? g->bin_b : g->bin, v ? g->bin_b_size : g->bin_size);
        }
        std::string e = gl_errors();
        f_glGetShaderiv(vs, GL_COMPILE_STATUS, &vok);
        f_glGetShaderiv(fs, GL_COMPILE_STATUS, &fok);
        bool ok = e.empty() && vok && fok && !(o_fail_ && std::strcmp(o_fail_, name) == 0);
        GLuint p = 0;
        if (ok) {
            p = f_glCreateProgram();
            f_glAttachShader(p, vs);
            f_glAttachShader(p, fs);
            f_glBindAttribLocation(p, 0, "a_position");
            f_glBindAttribLocation(p, 1, "a_color");
            f_glBindAttribLocation(p, 2, "a_texCoord");
            f_glLinkProgram(p);
            GLint ls = 0;
            f_glGetProgramiv(p, GL_LINK_STATUS, &ls);
            e = gl_errors();
            ok = ls != 0 && e.empty();
            if (ok) {
                f_glUseProgram(p);
                const GLfloat ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                const GLint up = f_glGetUniformLocation(p, "u_projection");
                if (up >= 0) f_glUniformMatrix4fv(up, 1, GL_FALSE, ident);
                for (int i = 0; i < g->ntex; ++i) {
                    const GLint l = f_glGetUniformLocation(p, g->tex[i]);
                    if (l >= 0) f_glUniform1i(l, i);
                }
                f_glUseProgram(0);
                e = gl_errors();
                ok = e.empty();
            } else {
                char lb[256] = {0};
                GLsizei n = 0;
                f_glGetProgramInfoLog(p, sizeof lb - 1, &n, lb);
                notes += std::string(" ") + tag + ": link failed [" + lb + "] GL [" + e + "]";
            }
            if (!ok) {
                f_glDeleteProgram(p);
                p = 0;
            }
        } else {
            notes += std::string(" ") + tag + ": " + (e.empty() ? "" : "refused (GL " + e + ") ") + "compile vs " +
                     std::to_string(vok) + " fs " + std::to_string(fok) + (o_fail_ && std::strcmp(o_fail_, name) == 0 ? " (test: fail)" : "");
        }
        f_glDeleteShader(vs);
        f_glDeleteShader(fs);
        gl_errors();
        if (ok) {
            out->p = p;
            out->ntex = g->ntex;
            variants_ += std::string(variants_.empty() ? "" : " ") + name + "=" + (twins_ ? 'T' : tag);
            if (log) log->push_back(std::string("display filter GPU: program ") + name + " wrapping " + (twins_ ? 'T' : tag) + " ok" + notes);
            return true;
        }
    }
    if (log) log->push_back(std::string("display filter GPU: program ") + name + " NOT usable:" + notes);
    fail(std::string("program ") + name + " not usable:" + notes);
    return false;
}

void GpuFilters::fail(const std::string& why) {
    if (why_.empty()) why_ = why;
}

bool GpuFilters::init(const Options& o, std::vector<std::string>* log) {
    shutdown();
    why_.clear();
    variants_.clear();
    twins_ = false;
#ifndef __ORBIS__
    twins_ = o.twins;
#endif
    o_fail_ = o.fail_program;
    if (!SDL_GL_GetCurrentContext()) {
        why_ = "no GL context (the renderer is not OpenGL ES)";
        return false;
    }
    std::string missing;
    if (!gl_load(&missing)) {
        why_ = "GL functions not found:" + missing;
        return false;
    }
#ifndef __ORBIS__
    f_glShaderSource = reinterpret_cast<decltype(f_glShaderSource)>(SDL_GL_GetProcAddress("glShaderSource"));
    f_glCompileShader = reinterpret_cast<decltype(f_glCompileShader)>(SDL_GL_GetProcAddress("glCompileShader"));
    f_glGenVertexArrays = reinterpret_cast<decltype(f_glGenVertexArrays)>(SDL_GL_GetProcAddress("glGenVertexArrays"));
    f_glBindVertexArray = reinterpret_cast<decltype(f_glBindVertexArray)>(SDL_GL_GetProcAddress("glBindVertexArray"));
    f_glDeleteVertexArrays = reinterpret_cast<decltype(f_glDeleteVertexArrays)>(SDL_GL_GetProcAddress("glDeleteVertexArrays"));
    if (twins_ && !(f_glShaderSource && f_glCompileShader && f_glGenVertexArrays && f_glBindVertexArray)) {
        why_ = "host: no glShaderSource / vertex arrays";
        return false;
    }
#endif
    gl_errors();
    SavedState st;
    st.save();
    bool ok = build("xbrz_pre", &pre_, log) && build("xbrz_decide", &decide_, log);
    for (int k = 2; k <= 4 && ok; ++k) ok = build(("xbrz_scale" + std::to_string(k)).c_str(), &scale_[k], log);
    ok = ok && build("hqx_pre", &hpre_, log);
    for (int k = 2; k <= 4 && ok; ++k) ok = build(("hqx_scale" + std::to_string(k)).c_str(), &hscale_[k], log);
    ok = ok && build("crt", &crt_, log) && build("present", &present_, log);
    if (ok) {
        f_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int s = 0; s < 2; ++s) {
            src_[s] = mk_tex(256, 192, nullptr, GL_NEAREST);
            info_[s] = mk_tex(257, 193, nullptr, GL_NEAREST);
            code_[s] = mk_tex(256, 192, nullptr, GL_NEAREST);
        }
        fix_ = mk_tex(256, 256, blt2::present::hqx_yuv_fix().data(), GL_NEAREST);
        for (int k = 2; k <= 4; ++k) {
            const std::vector<uint8_t> lut = blt2::present::hqx_rule_lut(k);
            rules_[k] = mk_tex(256, 16 * k * k, lut.data(), GL_NEAREST);
        }
        f_glGenFramebuffers(1, &fbo_);
#ifndef __ORBIS__
        if (twins_) f_glGenVertexArrays(1, &vao_);
#endif
        // the framebuffer object takes each pass target (one complete check here, as the probe's setup)
        f_glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        f_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, info_[0], 0);
        const bool complete = f_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        const std::string e = gl_errors();
        if (!complete || !e.empty() || !fbo_ || !fix_ || !rules_[4] || !src_[1] || !info_[1] || !code_[1]) {
            fail("textures / framebuffer object: " + std::string(complete ? "complete" : "INCOMPLETE") + " GL [" + e + "]");
            ok = false;
        }
    }
    st.restore();
    gl_errors();
    if (!ok) {
        const std::string w = why_;
        shutdown();
        why_ = w;
        return false;
    }
    up_ = true;
    return true;
}

void GpuFilters::shutdown() {
    if (!f_glDeleteProgram) return;   // never initialised
    if (!SDL_GL_GetCurrentContext()) return;
    auto dp = [](Prog& P) {
        if (P.p) f_glDeleteProgram(P.p);
        P = Prog();
    };
    dp(pre_), dp(decide_), dp(hpre_), dp(crt_), dp(present_);
    for (int k = 0; k < 5; ++k) dp(scale_[k]), dp(hscale_[k]);
    for (int s = 0; s < 2; ++s) del_tex(src_[s]), del_tex(info_[s]), del_tex(code_[s]), del_tex(scaled_[s]);
    del_tex(fix_);
    for (unsigned& t : rules_) del_tex(t);
    if (fbo_) f_glDeleteFramebuffers(1, &fbo_);
    fbo_ = 0;
    for (QuadVbo& q : quads_)
        if (q.vbo) f_glDeleteBuffers(1, &q.vbo);
    quads_.clear();
    for (RectVbo& r : rects_) {
        if (r.vbo) f_glDeleteBuffers(1, &r.vbo);
        r = RectVbo();
    }
#ifndef __ORBIS__
    if (vao_ && f_glDeleteVertexArrays) f_glDeleteVertexArrays(1, &vao_);
#endif
    vao_ = 0;
    scaled_k_ = 0;
    done_valid_ = false;
    up_ = false;
    gl_errors();
}

bool GpuFilters::ensure_scaled(int k) {
    if (scaled_k_ == k && scaled_[0] && scaled_[1]) return true;
    for (unsigned& t : scaled_) del_tex(t);
    for (unsigned& t : scaled_) t = mk_tex(256 * k, 192 * k, nullptr, GL_LINEAR);   // drawn into the rect bilinearly (the desktop's present)
    scaled_k_ = k;
    done_valid_ = false;
    return scaled_[0] && scaled_[1];
}

unsigned GpuFilters::quad_vbo(int w, int h) {
    for (const QuadVbo& q : quads_)
        if (q.w == w && q.h == h) return q.vbo;
    QuadVbo q;
    q.w = w, q.h = h;
    f_glGenBuffers(1, &q.vbo);
    fill_vbo(q.vbo, -1, -1, 1, 1, kWhite, 0, 0, float(w), float(h));   // v_texCoord = the target's pixel coordinates
    quads_.push_back(q);
    return q.vbo;
}

unsigned GpuFilters::rect_vbo(int which, const SDL_Rect& r, int fb_w, int fb_h) {
    RectVbo& R = rects_[which & 1];
    if (R.vbo && R.fb_w == fb_w && R.fb_h == fb_h && R.r.x == r.x && R.r.y == r.y && R.r.w == r.w && R.r.h == r.h) return R.vbo;
    if (!R.vbo) f_glGenBuffers(1, &R.vbo);
    R.r = r, R.fb_w = fb_w, R.fb_h = fb_h;
    // v_color = (rect x, framebuffer height - rect y, rect w, rect h); v_texCoord = framebuffer pixel coordinates (gen_shaders.py R5/R6)
    const float c[4] = {float(r.x), float(fb_h - r.y), float(r.w), float(r.h)};
    const float X0 = 2.0f * float(r.x) / float(fb_w) - 1.0f, X1 = 2.0f * float(r.x + r.w) / float(fb_w) - 1.0f;
    const float Y0 = 1.0f - 2.0f * float(r.y + r.h) / float(fb_h), Y1 = 1.0f - 2.0f * float(r.y) / float(fb_h);
    fill_vbo(R.vbo, X0, Y0, X1, Y1, c, float(r.x), float(fb_h - r.y - r.h), float(r.x + r.w), float(fb_h - r.y));
    return R.vbo;
}

void GpuFilters::bind_quad(unsigned vbo) {
    f_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    f_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), reinterpret_cast<const void*>(0));
    f_glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), reinterpret_cast<const void*>(8));
    f_glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), reinterpret_cast<const void*>(24));
}

void GpuFilters::pass(const Prog& P, unsigned target, int w, int h, std::initializer_list<unsigned> texs) {
    f_glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    f_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    f_glViewport(0, 0, w, h);
    int i = 0;
    for (unsigned t : texs) {
        f_glActiveTexture(GLenum(GL_TEXTURE0 + i++));
        f_glBindTexture(GL_TEXTURE_2D, t);
    }
    f_glUseProgram(P.p);
    bind_quad(quad_vbo(w, h));
    f_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    ++passes_last_;
}

void GpuFilters::rect(const Prog& P, unsigned tex, int which, const SDL_Rect& r, int fb_w, int fb_h) {
    f_glActiveTexture(GL_TEXTURE0);
    f_glBindTexture(GL_TEXTURE_2D, tex);
    f_glUseProgram(P.p);
    bind_quad(rect_vbo(which, r, fb_w, fb_h));
    f_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

bool GpuFilters::draw(blt2::DisplayFilter f, int k, const uint32_t* top, const uint32_t* bottom, bool fresh, const SDL_Rect& td,
                      const SDL_Rect& bd, int fb_w, int fb_h) {
    passes_last_ = 0;
    if (!up_ || !top || !bottom || fb_w <= 0 || fb_h <= 0) return false;
    const bool scaled_filter = f == blt2::DisplayFilter::Xbrz || f == blt2::DisplayFilter::Hqx;
    if (!scaled_filter && f != blt2::DisplayFilter::Crt) return false;
    k = std::clamp(k, 2, 4);
    gl_errors();   // nothing of SDL's is ours to report
    SavedState st;
    st.save();
    f_glDisable(GL_BLEND);
    f_glDisable(GL_SCISSOR_TEST);
#ifndef __ORBIS__
    if (vao_) f_glBindVertexArray(vao_);
#endif
    for (GLuint i = 0; i < 3; ++i) f_glEnableVertexAttribArray(i);
    if (fresh) {   // 0xAARRGGBB words -> R, G, B, A bytes (the desktop's ES upload; the core's alpha byte as it is)
        f_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        rgba_.resize(size_t(256) * 192);
        const uint32_t* scr[2] = {top, bottom};
        for (int s = 0; s < 2; ++s) {
            const uint32_t* a = scr[s];
            for (size_t j = 0; j < rgba_.size(); ++j) {
                const uint32_t p = a[j];
                rgba_[j] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
            }
            f_glBindTexture(GL_TEXTURE_2D, src_[s]);
            f_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, rgba_.data());
        }
        ++uploads_;
        done_valid_ = false;
    }
    bool ok = true;
    if (scaled_filter) {
        ok = ensure_scaled(k);
        if (ok && !(done_valid_ && done_f_ == f && done_k_ == k)) {
            for (int s = 0; s < 2; ++s) {
                if (f == blt2::DisplayFilter::Xbrz) {
                    pass(pre_, info_[s], 257, 193, {src_[s]});
                    pass(decide_, code_[s], 256, 192, {src_[s], info_[s]});
                    pass(scale_[k], scaled_[s], 256 * k, 192 * k, {src_[s], code_[s]});
                } else {
                    pass(hpre_, code_[s], 256, 192, {src_[s], fix_});
                    pass(hscale_[k], scaled_[s], 256 * k, 192 * k, {src_[s], code_[s], rules_[k]});
                }
            }
            done_f_ = f, done_k_ = k, done_valid_ = true;
        }
    }
    if (ok) {
        f_glBindFramebuffer(GL_FRAMEBUFFER, GLuint(st.fb));   // the window's (whatever was bound at the call)
        f_glViewport(0, 0, fb_w, fb_h);
        const SDL_Rect* rs[2] = {&td, &bd};
        for (int s = 0; s < 2; ++s) {
            if (rs[s]->w <= 0 || rs[s]->h <= 0) continue;
            if (scaled_filter) rect(present_, scaled_[s], s, *rs[s], fb_w, fb_h);
            else rect(crt_, src_[s], s, *rs[s], fb_w, fb_h);
        }
    }
    const std::string e = gl_errors();
    st.restore();
    const std::string e2 = gl_errors();
    if (!ok || !e.empty() || !e2.empty()) {
        why_ = std::string("draw of ") + blt2::to_string(f) + (ok ? "" : ": the k-times textures could not be made") +
               (e.empty() ? "" : ": GL [" + e + "]") + (e2.empty() ? "" : " restore GL [" + e2 + "]");
        done_valid_ = false;
        return false;
    }
    return true;
}

}  // namespace ps4filter
