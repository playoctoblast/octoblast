// app20/host/switch/tests/test_gl_standard_gl.cpp -- [v3.1 PRES34] the picture of Standart-in-GL ("glstd") against the
// SDL_Renderer window's Standart, on a desktop host (SDL2 + a GL driver; docs/v31/w1_PRES34.md).
//
// Both sides draw the same synthetic DS frames (pixel art, noise, gradients; never a game picture) the way the Switch host
// does (host/switch/main_switch.cpp):
//   reference  a hidden window with an SDL_Renderer (driver "opengl" first: SDL's GL renderer goes through the same
//              SDL_RenderCopy -> geometry path as the console's "opengles2", two triangles with texture coordinates 0..1;
//              then "metal"), the hint SDL_HINT_RENDER_SCALE_QUALITY + SDL_SetTextureScaleMode nearest / linear on two
//              streaming ARGB8888 256x192 textures, SDL_RenderClear (13, 12, 20), SDL_RenderCopy into the two halves of
//              default_ds_rect, SDL_RenderReadPixels (render target texture, and the window itself when it reads back)
//   glstd      a hidden OpenGL 3.3 core window: host/desktop/gl_present.cpp's upload (unchanged) and
//              host/switch/gl_standard.cpp's StandardDraw (sharp and smooth), after the same clear, into an FBO and into
//              the window's own framebuffer (what the host draws into) when this host reads it back
// Checks, per frame size (handheld 1280x720, docked 1920x1080, an integer 2x 1152x768), picture and mode:
//   glstd == SDL_RenderCopy into the window, byte for byte (inside and outside the DS rect); the FBO == framebuffer 0
//   SDL into a render target (its projection flipped): sharp differences only on texel-edge tie lines, smooth within
//           kLinearTol
//   the presenter's own nearest (the fallback; Standart in the GL mode up to 3.1): equals its integer formula, and
//           differs from SDL's picture only on the tie lines (a pixel centre exactly on a texel edge)
//   smooth  within kModelTol of an exact CPU bilinear model
//   [v3.1 CILA3] stdsync: the host's "stdsync" frame order (upload, early_flush, clear, draw) against glstd's (clear,
//           upload, draw), each after a frame of another picture, into the FBO and framebuffer 0: byte for byte equal
// Needs a real video driver: exit 0 with "skipped" without one (SDL_VIDEODRIVER=dummy, no GL, no SDL_Renderer driver).
// The windows are hidden and never take the focus (SDL_HINT_MAC_BACKGROUND_APP).
#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "gl_standard.h"
#include "host/desktop/gl_present.h"
#include "session/gl_api.h"
#include "session/gl_consts.h"

namespace {

using blt2::UiRect;
namespace glapi = blt2::glapi;

constexpr int kDsW = 256, kDsH = 192;
constexpr int kLinearTol = 2;   // per channel, glstd linear vs SDL linear
constexpr int kModelTol = 2;    // per channel, glstd linear vs the exact CPU bilinear model
constexpr uint32_t kClear = 0xFF0D0C14u;   // SDL_SetRenderDrawColor(13, 12, 20) / switch_host::gl::clear(13, 12, 20)

int g_fail = 0;
#define EXPECT(c, ...)                                         \
  do {                                                         \
    if (!(c)) {                                                \
      ++g_fail;                                                \
      std::printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
      std::printf(__VA_ARGS__);                                \
      std::printf("\n");                                       \
    }                                                          \
  } while (0)

struct Frame {
  const char* name;
  std::vector<uint32_t> top, bot;   // 0xAARRGGBB, alpha 0xFF (melonDS's soft renderer output)
};

uint32_t rgb(int r, int g, int b) { return 0xFF000000u | (uint32_t(r & 255) << 16) | (uint32_t(g & 255) << 8) | uint32_t(b & 255); }

Frame make_frame(int kind) {
  Frame f;
  f.top.resize(size_t(kDsW) * kDsH);
  f.bot.resize(size_t(kDsW) * kDsH);
  uint32_t s = 0x9E3779B9u;
  auto next = [&s]() {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  };
  for (int screen = 0; screen < 2; ++screen) {
    std::vector<uint32_t>& px = screen == 0 ? f.top : f.bot;
    for (int y = 0; y < kDsH; ++y) {
      for (int x = 0; x < kDsW; ++x) {
        uint32_t c = 0;
        if (kind == 0) {   // pixel art: 1-texel checkers, 8x8 palette blocks, lines (every texel edge visible)
          const int bx = x / 8, by = y / 8;
          if (((bx + by + screen) & 3) == 0) c = ((x + y) & 1) ? rgb(255, 255, 255) : rgb(0, 0, 0);
          else c = rgb(bx * 37 + screen * 90, by * 53, (bx ^ by) * 29);
          if (x == y || x == 255 - y || (y % 24) == 0) c = rgb(255, 32, 0);
        } else if (kind == 1) {   // noise
          c = 0xFF000000u | (next() & 0xFFFFFFu);
        } else {   // gradients
          c = rgb(x, (y * 255) / (kDsH - 1), screen == 0 ? (x + y) : (x * 3 - y));
        }
        px[size_t(y) * kDsW + x] = c;
      }
    }
  }
  f.name = kind == 0 ? "pixel-art" : (kind == 1 ? "noise" : "gradients");
  return f;
}

void ds_rects(int fb_w, int fb_h, UiRect* a, UiRect* b) {
  const UiRect r = blt2::default_ds_rect(fb_w, fb_h);
  *a = UiRect{r.x, r.y, r.w, r.h / 2};
  *b = UiRect{r.x, r.y + r.h / 2, r.w, r.h - r.h / 2};
}

// ── the reference: SDL_Renderer as main_switch.cpp's Renderer mode draws Standart ──
struct SdlShot {
  std::string driver;
  std::vector<uint32_t> target, window;   // render-target texture readback; the window's own (empty: not readable)
};

bool sdl_reference(const char* driver, const Frame& fr, int fb_w, int fb_h, bool linear, SdlShot* out, std::string* why) {
  SDL_SetHint(SDL_HINT_RENDER_DRIVER, driver);
  SDL_Window* win = SDL_CreateWindow("test_gl_standard_gl sdl", 0, 0, fb_w, fb_h, SDL_WINDOW_HIDDEN);
  SDL_Renderer* ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE) : nullptr;
  SDL_RendererInfo info{};
  if (ren == nullptr || SDL_GetRendererInfo(ren, &info) != 0 || info.name == nullptr || std::strcmp(info.name, driver) != 0) {
    *why = std::string("no SDL_Renderer \"") + driver + "\": " + SDL_GetError();
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    return false;
  }
  int ow = 0, oh = 0;
  SDL_GetRendererOutputSize(ren, &ow, &oh);
  out->driver = info.name;
  // as ensure_ds_textures(): the hint, then the textures, then their scale mode; the default blend mode (ARGB8888: blend)
  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, linear ? "linear" : "nearest");
  SDL_Texture* tex[2];
  for (int i = 0; i < 2; ++i) {
    tex[i] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, kDsW, kDsH);
    SDL_SetTextureScaleMode(tex[i], linear ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    SDL_UpdateTexture(tex[i], nullptr, i == 0 ? fr.top.data() : fr.bot.data(), kDsW * 4);
  }
  UiRect a, b;
  ds_rects(fb_w, fb_h, &a, &b);
  const SDL_Rect top_dst{a.x, a.y, a.w, a.h}, bot_dst{b.x, b.y, b.w, b.h};
  auto draw = [&]() {
    SDL_SetRenderDrawColor(ren, 13, 12, 20, 255);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex[0], nullptr, &top_dst);
    SDL_RenderCopy(ren, tex[1], nullptr, &bot_dst);
  };
  bool ok = true;
  SDL_Texture* target = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, fb_w, fb_h);
  if (target != nullptr && SDL_SetRenderTarget(ren, target) == 0) {
    draw();
    out->target.assign(size_t(fb_w) * fb_h, 0);
    if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, out->target.data(), fb_w * 4) != 0) {
      *why = std::string("SDL_RenderReadPixels (target): ") + SDL_GetError();
      ok = false;
    }
    SDL_SetRenderTarget(ren, nullptr);
  } else {
    *why = std::string("no render target: ") + SDL_GetError();
    ok = false;
  }
  if (target) SDL_DestroyTexture(target);
  // the window itself, as the console draws (readable only when the hidden window has a real back buffer here)
  out->window.clear();
  if (ok && ow == fb_w && oh == fb_h) {
    draw();
    std::vector<uint32_t> w(size_t(fb_w) * fb_h, 0);
    if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, w.data(), fb_w * 4) == 0 && w[0] == kClear &&
        w[size_t(fb_w) * fb_h - 1] == kClear) {
      out->window.swap(w);
    }
  }
  for (SDL_Texture* t : tex) SDL_DestroyTexture(t);
  SDL_DestroyRenderer(ren);
  SDL_DestroyWindow(win);
  return ok;
}

// ── glstd: the presenter's nearest and gl_standard.cpp's linear in an OpenGL 3.3 core context ──
struct Gl {
  SDL_Window* win = nullptr;
  SDL_GLContext ctx = nullptr;
  blt2::host::GlDsPresenter pres;
  blt2::switch_host::glstd::StandardDraw std_draw;
  unsigned fbo = 0, fbo_tex = 0;
  int w = 0, h = 0;
  bool fb0_readable = false;
  std::string info;

  bool open(int fb_w, int fb_h, std::string* why) {
    w = fb_w;
    h = fb_h;
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    win = SDL_CreateWindow("test_gl_standard_gl gl", 0, 0, fb_w, fb_h, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    ctx = win ? SDL_GL_CreateContext(win) : nullptr;
    if (ctx == nullptr || SDL_GL_MakeCurrent(win, ctx) != 0) {
      *why = std::string("no OpenGL 3.3 core context: ") + SDL_GetError();
      return false;
    }
    glapi::reset();
    const glapi::Api* gl = glapi::get();
    if (gl == nullptr) {
      *why = "GL entry points missing";
      return false;
    }
    info = std::string(glapi::string(GL_RENDERER)) + " | " + glapi::string(GL_VERSION);
    std::string e;
    if (!pres.init(&e) || !std_draw.init(&e)) {
      *why = e;
      return false;
    }
    // an FBO of the frame's size (a one-layer RGBA8 array: app20's GL table has FramebufferTextureLayer)
    gl->GenTextures(1, &fbo_tex);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, fbo_tex);
    gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, fb_w, fb_h, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl->BindTexture(GL_TEXTURE_2D_ARRAY, 0);
    gl->GenFramebuffers(1, &fbo);
    gl->BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl->FramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, fbo_tex, 0, 0);
    const bool complete = gl->CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!complete) {
      *why = "FBO incomplete";
      return false;
    }
    // can this host read the hidden window's own framebuffer back (the presenter draws only into framebuffer 0)?
    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(win, &dw, &dh);
    if (dw == fb_w && dh == fb_h && gl->CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
      clear(0);
      const std::vector<uint32_t> px = read(0);
      fb0_readable = px.front() == kClear && px.back() == kClear;
    }
    return true;
  }

  void clear(unsigned target) {
    const glapi::Api* gl = glapi::get();
    gl->BindFramebuffer(GL_FRAMEBUFFER, target);
    gl->Viewport(0, 0, w, h);
    gl->Disable(GL_SCISSOR_TEST);
    gl->ColorMask(1, 1, 1, 1);
    gl->ClearColor(13.0f / 255.0f, 12.0f / 255.0f, 20.0f / 255.0f, 1.0f);
    gl->Clear(GL_COLOR_BUFFER_BIT);
  }

  // rows top-down, 0xFFRRGGBB
  std::vector<uint32_t> read(unsigned target) {
    const glapi::Api* gl = glapi::get();
    gl->BindFramebuffer(GL_READ_FRAMEBUFFER, target);
    gl->ReadBuffer(target == 0 ? GL_BACK : GL_COLOR_ATTACHMENT0);
    gl->PixelStorei(GL_PACK_ALIGNMENT, 4);
    gl->PixelStorei(GL_PACK_ROW_LENGTH, 0);
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    gl->ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    gl->BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    std::vector<uint32_t> out(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const uint8_t* p = &rgba[(size_t(h - 1 - y) * w + x) * 4];
        out[size_t(y) * w + x] = 0xFF000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
      }
    }
    return out;
  }

  void close() {
    if (ctx) {
      const glapi::Api* gl = glapi::get();
      if (gl) {
        if (fbo) gl->DeleteFramebuffers(1, &fbo);
        if (fbo_tex) gl->DeleteTextures(1, &fbo_tex);
      }
      std_draw.shutdown();
      pres.shutdown();
      SDL_GL_DeleteContext(ctx);
    }
    if (win) SDL_DestroyWindow(win);
    ctx = nullptr;
    win = nullptr;
    fbo = fbo_tex = 0;
    glapi::reset();
  }
};

// ── CPU models ──
// the presenter's nearest (gl_present.cpp kFs): texel = ((2p + 1) * 256) / (2w), clamped
int nearest_texel(int p, int n_tex, int size) { return std::clamp(((2 * p + 1) * n_tex) / (2 * size), 0, n_tex - 1); }
// a pixel centre exactly on a texel edge: (2p + 1) * n_tex divisible by 2 * size (and not the left / top edge)
bool tie(int p, int n_tex, int size) { return ((2 * p + 1) * n_tex) % (2 * size) == 0; }

std::vector<uint32_t> model_nearest(const Frame& fr, int fb_w, int fb_h) {
  std::vector<uint32_t> out(size_t(fb_w) * fb_h, kClear);
  UiRect r[2];
  ds_rects(fb_w, fb_h, &r[0], &r[1]);
  for (int s = 0; s < 2; ++s) {
    const std::vector<uint32_t>& src = s == 0 ? fr.top : fr.bot;
    for (int y = 0; y < r[s].h; ++y)
      for (int x = 0; x < r[s].w; ++x)
        out[size_t(r[s].y + y) * fb_w + r[s].x + x] =
            0xFF000000u | src[size_t(nearest_texel(y, kDsH, r[s].h)) * kDsW + nearest_texel(x, kDsW, r[s].w)];
  }
  return out;
}

// exact bilinear at (p + 0.5) / size with CLAMP_TO_EDGE, rounded per channel
std::vector<uint32_t> model_linear(const Frame& fr, int fb_w, int fb_h) {
  std::vector<uint32_t> out(size_t(fb_w) * fb_h, kClear);
  UiRect r[2];
  ds_rects(fb_w, fb_h, &r[0], &r[1]);
  for (int s = 0; s < 2; ++s) {
    const std::vector<uint32_t>& src = s == 0 ? fr.top : fr.bot;
    auto at = [&](int x, int y) {
      return src[size_t(std::clamp(y, 0, kDsH - 1)) * kDsW + std::clamp(x, 0, kDsW - 1)];
    };
    for (int y = 0; y < r[s].h; ++y) {
      const double ty = (y + 0.5) * kDsH / r[s].h - 0.5;
      const int y0 = int(std::floor(ty));
      const double fy = ty - y0;
      for (int x = 0; x < r[s].w; ++x) {
        const double tx = (x + 0.5) * kDsW / r[s].w - 0.5;
        const int x0 = int(std::floor(tx));
        const double fx = tx - x0;
        uint32_t c = 0xFF000000u;
        for (int sh = 0; sh <= 16; sh += 8) {
          auto ch = [&](uint32_t v) { return double((v >> sh) & 255u); };
          const double top = ch(at(x0, y0)) * (1 - fx) + ch(at(x0 + 1, y0)) * fx;
          const double bot = ch(at(x0, y0 + 1)) * (1 - fx) + ch(at(x0 + 1, y0 + 1)) * fx;
          c |= uint32_t(std::lround(top * (1 - fy) + bot * fy)) << sh;
        }
        out[size_t(r[s].y + y) * fb_w + r[s].x + x] = c;
      }
    }
  }
  return out;
}

int channel_diff(uint32_t a, uint32_t b) {
  int m = 0;
  for (int sh = 0; sh <= 16; sh += 8) m = std::max(m, std::abs(int((a >> sh) & 255u) - int((b >> sh) & 255u)));
  return m;
}

bool in_rects(int x, int y, const UiRect* r) {
  for (int s = 0; s < 2; ++s)
    if (x >= r[s].x && x < r[s].x + r[s].w && y >= r[s].y && y < r[s].y + r[s].h) return true;
  return false;
}

struct Cmp {
  size_t ds = 0, differ = 0, off_tie = 0, ties = 0, outside_bad = 0, over1 = 0;
  int max_diff = 0;
};

// `ref` vs `got`; sharp: differences must lie on tie columns / rows
Cmp compare(const std::vector<uint32_t>& ref, const std::vector<uint32_t>& got, int fb_w, int fb_h) {
  Cmp c;
  UiRect r[2];
  ds_rects(fb_w, fb_h, &r[0], &r[1]);
  for (int y = 0; y < fb_h; ++y) {
    for (int x = 0; x < fb_w; ++x) {
      const uint32_t a = ref[size_t(y) * fb_w + x] | 0xFF000000u, b = got[size_t(y) * fb_w + x] | 0xFF000000u;
      if (!in_rects(x, y, r)) {
        if (a != kClear || b != kClear) ++c.outside_bad;
        continue;
      }
      ++c.ds;
      const int s = y >= r[1].y ? 1 : 0;
      const bool on_tie = tie(x - r[s].x, kDsW, r[s].w) || tie(y - r[s].y, kDsH, r[s].h);
      if (on_tie) ++c.ties;
      if (a == b) continue;
      ++c.differ;
      const int d = channel_diff(a, b);
      c.max_diff = std::max(c.max_diff, d);
      if (d > 1) ++c.over1;
      if (!on_tie) ++c.off_tie;
    }
  }
  return c;
}

// [v3.1 CILA3] one frame as the host draws it: "stdsync" = main_switch.cpp's early path (xbrzperf_before_clear), else
// glstd's order (draw_ds_gl uploads after the clear)
void draw_frame(Gl& g, unsigned target, const Frame& fr, const UiRect& a, const UiRect& b, bool linear, bool stdsync) {
  if (stdsync) {
    g.pres.upload(fr.top.data(), fr.bot.data());
    g.std_draw.early_flush();
    g.clear(target);
  } else {
    g.clear(target);
    g.pres.upload(fr.top.data(), fr.bot.data());
  }
  g.std_draw.draw(g.pres.own_texture(), a, b, g.w, g.h, linear, target);
}

size_t count_differ(const std::vector<uint32_t>& x, const std::vector<uint32_t>& y) {
  if (x.size() != y.size()) return x.size() + y.size();
  size_t n = 0;
  for (size_t i = 0; i < x.size(); ++i) n += x[i] != y[i] ? 1 : 0;
  return n;
}

void report(const char* what, const Cmp& c) {
  std::printf("    %-44s %7zu of %7zu DS pixels differ (%.3f %%), max channel diff %3d, >1: %zu; off-tie %zu (tie pixels %zu); "
              "outside the rect wrong %zu\n", what, c.differ, c.ds, c.ds ? 100.0 * double(c.differ) / double(c.ds) : 0.0,
              c.max_diff, c.over1, c.off_tie, c.ties, c.outside_bad);
}

int run() {
  if (const char* vd = std::getenv("SDL_VIDEODRIVER"); vd != nullptr && std::string(vd) == "dummy") {
    std::printf("test_gl_standard_gl: skipped (SDL_VIDEODRIVER=dummy: no GL)\n");
    return 0;
  }
  SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    std::printf("test_gl_standard_gl: skipped (SDL_Init: %s)\n", SDL_GetError());
    return 0;
  }
  const struct {
    int w, h;
    const char* what;
  } sizes[] = {{1280, 720, "handheld 1280x720 (screens 480x360)"},
               {1920, 1080, "docked 1920x1080 (screens 720x540)"},
               {1152, 768, "integer 2x 1152x768 (screens 512x384)"}};
  const char* const drivers[] = {"opengl", "metal"};
  const Frame frames[] = {make_frame(0), make_frame(1), make_frame(2)};
  int ran = 0, stdsync_runs = 0;
  bool told_fb0 = false;
  size_t sharp_gl_differ = 0, sharp_metal_differ = 0, stdsync_pixels = 0, stdsync_differ = 0;
  for (const auto& sz : sizes) {
    std::printf("  %s\n", sz.what);
    for (const char* drv : drivers) {
      for (int lin = 0; lin < 2; ++lin) {
        for (const Frame& fr : frames) {
          SdlShot ref;
          std::string why;
          if (!sdl_reference(drv, fr, sz.w, sz.h, lin != 0, &ref, &why)) {
            if (lin == 0 && &fr == &frames[0]) std::printf("    SDL_Renderer \"%s\": not here (%s)\n", drv, why.c_str());
            continue;
          }
          Gl g;
          if (!g.open(sz.w, sz.h, &why)) {
            std::printf("test_gl_standard_gl: FAIL (glstd side: %s)\n", why.c_str());
            g.close();
            SDL_Quit();
            return 1;
          }
          if (!told_fb0) {
            std::printf("  glstd side: %s; the hidden window's framebuffer %s\n", g.info.c_str(),
                        g.fb0_readable ? "reads back (the presenter's own draw is compared)"
                                       : "does not read back here (the presenter's nearest is compared through its formula)");
            told_fb0 = true;
          }
          g.pres.upload(fr.top.data(), fr.bot.data());
          UiRect a, b;
          ds_rects(sz.w, sz.h, &a, &b);
          char what[96];
          const char* kind = lin ? "smooth" : "sharp";
          // glstd: gl_standard.cpp's StandardDraw into the window's own framebuffer, as the host draws (when this host
          // reads it back), else into the test's FBO
          g.clear(g.fbo);
          g.std_draw.draw(g.pres.own_texture(), a, b, sz.w, sz.h, lin != 0, g.fbo);
          const std::vector<uint32_t> in_fbo = g.read(g.fbo);
          std::vector<uint32_t> got = in_fbo;
          if (g.fb0_readable) {
            g.clear(0);
            g.std_draw.draw(g.pres.own_texture(), a, b, sz.w, sz.h, lin != 0);
            got = g.read(0);
          }
          const std::vector<uint32_t>& console_like = ref.window.empty() ? ref.target : ref.window;
          std::snprintf(what, sizeof what, "%s %-9s SDL(%s, %s) vs glstd (%s)", kind, fr.name, ref.driver.c_str(),
                        ref.window.empty() ? "target" : "window", g.fb0_readable ? "window" : "FBO");
          const Cmp c = compare(console_like, got, sz.w, sz.h);
          report(what, c);
          if (lin) {
            EXPECT(c.differ == 0 && c.outside_bad == 0, "%s %s %s %s: glstd differs from SDL_RenderCopy in %zu pixels",
                   sz.what, drv, kind, fr.name, c.differ);
          } else {   // sharp: a tie line's texel is the GPU's rounding (see below); nothing may differ elsewhere
            EXPECT(c.off_tie == 0 && c.outside_bad == 0, "%s %s %s %s: %zu differences off the tie lines", sz.what, drv, kind,
                   fr.name, c.off_tie);
            if (std::strcmp(drv, "metal") == 0) sharp_metal_differ += c.differ;
            else sharp_gl_differ += c.differ;
          }
          if (!ref.window.empty()) {   // SDL into a render target: information
            std::snprintf(what, sizeof what, "%s %-9s SDL(%s, target) vs glstd (%s)", kind, fr.name, ref.driver.c_str(),
                          g.fb0_readable ? "window" : "FBO");
            const Cmp ct = compare(ref.target, got, sz.w, sz.h);
            report(what, ct);
            EXPECT((lin ? ct.max_diff <= kLinearTol : ct.off_tie == 0) && ct.outside_bad == 0,
                   "%s %s %s %s (target): %zu differ, %zu off the tie lines, max %d", sz.what, drv, kind, fr.name, ct.differ,
                   ct.off_tie, ct.max_diff);
          }
          if (g.fb0_readable) {   // the same draw into an FBO: only the tie lines may round the other way
            const Cmp same = compare(got, in_fbo, sz.w, sz.h);
            if (same.differ != 0 && std::strcmp(drv, drivers[0]) == 0) {
              std::snprintf(what, sizeof what, "%s %-9s glstd window vs glstd FBO", kind, fr.name);
              report(what, same);
            }
            EXPECT((lin ? same.differ == 0 : same.off_tie == 0), "%s %s %s: framebuffer 0 and the FBO: %zu differ, %zu off tie",
                   sz.what, kind, fr.name, same.differ, same.off_tie);
          }
          if (std::strcmp(drv, drivers[0]) == 0) {   // once per frame: the models
            if (!lin) {
              // the presenter's own nearest (the fallback, and Standart in the GL mode up to 3.1): its formula, and how
              // far it is from SDL's picture (only on the tie lines)
              const std::vector<uint32_t> model = model_nearest(fr, sz.w, sz.h);
              if (g.fb0_readable) {
                g.clear(0);
                g.pres.draw(0, a, b, sz.w, sz.h);
                const Cmp self = compare(model, g.read(0), sz.w, sz.h);
                EXPECT(self.differ == 0 && self.outside_bad == 0, "%s %s: the presenter differs from its formula in %zu",
                       sz.what, fr.name, self.differ);
              }
              std::snprintf(what, sizeof what, "%s %-9s SDL(%s) vs presenter nearest", kind, fr.name, ref.driver.c_str());
              const Cmp cp = compare(console_like, model, sz.w, sz.h);
              report(what, cp);
              EXPECT(cp.off_tie == 0 && cp.outside_bad == 0, "%s %s: presenter vs SDL off the tie lines: %zu", sz.what,
                     fr.name, cp.off_tie);
            } else {
              std::snprintf(what, sizeof what, "%s %-9s exact CPU bilinear vs glstd", kind, fr.name);
              const Cmp cm = compare(model_linear(fr, sz.w, sz.h), got, sz.w, sz.h);
              report(what, cm);
              EXPECT(cm.max_diff <= kModelTol && cm.outside_bad == 0, "%s %s: model max diff %d", sz.what, fr.name,
                     cm.max_diff);
            }
          }
          if (std::strcmp(drv, drivers[0]) == 0) {   // [v3.1 CILA3] once per frame: stdsync against glstd, byte for byte
            const Frame& prev = frames[(size_t(&fr - frames) + 1) % (sizeof frames / sizeof frames[0])];
            for (int to_fb0 = 0; to_fb0 < (g.fb0_readable ? 2 : 1); ++to_fb0) {
              const unsigned target = to_fb0 ? 0 : g.fbo;
              draw_frame(g, target, prev, a, b, lin != 0, false);
              const std::vector<uint32_t> before = g.read(target);
              draw_frame(g, target, fr, a, b, lin != 0, false);
              const std::vector<uint32_t> glstd_px = g.read(target);
              draw_frame(g, target, prev, a, b, lin != 0, true);
              const std::vector<uint32_t> sync_before = g.read(target);
              draw_frame(g, target, fr, a, b, lin != 0, true);
              const std::vector<uint32_t> sync_px = g.read(target);
              const size_t d = count_differ(glstd_px, sync_px);
              EXPECT(d == 0, "%s %s %s (%s): stdsync differs from glstd in %zu pixels", sz.what, kind, fr.name,
                     to_fb0 ? "framebuffer 0" : "FBO", d);
              EXPECT(count_differ(before, sync_before) == 0, "%s %s %s: the first frame differs", sz.what, kind, fr.name);
              EXPECT(count_differ(glstd_px, before) != 0, "%s %s: the two pictures are the same: a stale upload would pass",
                     sz.what, fr.name);
              stdsync_differ += d;
              stdsync_pixels += glstd_px.size();
              ++stdsync_runs;
            }
          }
          g.close();
          ++ran;
        }
      }
    }
  }
  SDL_Quit();
  if (ran == 0) {
    std::printf("test_gl_standard_gl: skipped (no SDL_Renderer GL/Metal driver here)\n");
    return 0;
  }
  if (stdsync_runs == 0) {   // [v3.1 CILA3] no silent pass: the byte comparison must have run wherever the rest did
    ++g_fail;
    std::printf("  FAIL: the stdsync comparison never ran (no SDL_Renderer \"%s\" here?)\n", drivers[0]);
  }
  std::printf("test_gl_standard_gl: stdsync order vs glstd order: %d runs, %zu pixels, %zu differ\n", stdsync_runs, stdsync_pixels,
              stdsync_differ);
  std::printf("test_gl_standard_gl: %d comparisons; sharp tie-line pixels that differ from SDL: %zu (opengl), %zu (metal); %s\n",
              ran, sharp_gl_differ, sharp_metal_differ, g_fail == 0 ? "OK" : "FAILED");
  return g_fail == 0 ? 0 : 1;
}

}  // namespace

int main() { return run(); }
