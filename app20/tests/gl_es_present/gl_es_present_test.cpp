// app20/tests/gl_es_present/gl_es_present_test.cpp -- the DS presenter on desktop GL 3.3 core vs OpenGL ES 3.x
// (SW-2D S2 on the Switch, docs/SW2D_S2_SWITCH.md).
//
//   gl_es_present_test render core|es OUT    one process per context (app20's GL table is loaded once per process)
//   gl_es_present_test compare A B           the two renders must be byte-identical
//   gl_es_present_test perf_unit             host/switch/sw2d_perf.* without GL
//
// `render` opens the window and context with the Switch host's own code (host/switch/switch_gl.cpp, a forced profile),
// starts ImGui exactly as the Switch does (the core tree's glad as imgui_impl_opengl3's loader, the GLSL version of the
// profile), and draws, at the Switch's two sizes and the desktop's matrix of odd ones:
//   * generated DS frames (gradients, 1-pixel checkerboards, seeded noise; never a game picture) uploaded from CPU
//     words (desktop: GL_BGRA, ES: the RGBA swizzle) and drawn by host/desktop/gl_present.*;
//   * the same frames as an outside GL_TEXTURE_2D_ARRAY (what GLRenderer::GetOutputTexture hands the host);
//   * a translucent fill over part of the DS rect (the Tab menu's dimmer);
//   * one ImGui frame (text, frames, filled shapes) over everything;
// and runs the test NROs' upscaling-filter cost probe (2x/3x, 9/25 taps) once each (no GL error, a timer result).
// Every DS pixel without a fill or ImGui over it is checked against the presenter's integer rule computed on the CPU
// (floor((p + 0.5) * 256 / w)), every other pixel outside the UI against the clear colour; `compare` then checks
// core == es for every pixel of every scene, the blended fill included; only ImGui's own antialiased pixels may differ
// by 1 (its ES fragment shader is mediump).
// The window is the SDL "offscreen" driver (EGL pbuffer, Mesa llvmpipe here): no X server needed.
#include "frontend/glad/glad.h"   // the core tree's glad (as on the Switch), before any other GL user

#include "host/desktop/gl_present.h"
#include "host/switch/sw2d_perf.h"
#include "host/switch/switch_gl.h"
#include "session/gl_readback.h"

#include "backends/imgui_impl_opengl3.h"
#include "imgui.h"

#include <SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using blt2::UiRect;
using blt2::host::GlDsPresenter;
namespace sgl = blt2::switch_host::gl;
namespace perf = blt2::switch_host::perf;

constexpr int kW = 256, kH = 192;
constexpr int kWinW = 2560, kWinH = 1440;
constexpr uint8_t kClear[3] = {13, 12, 20};   // the Switch host's clear colour
constexpr uint32_t kFillRgb = 0x203040;
constexpr uint8_t kFillA = 128;

int g_fail = 0;
void fail(const std::string& m) {
  std::fprintf(stderr, "FAIL: %s\n", m.c_str());
  ++g_fail;
}

// ── generated DS frames (0xFFRRGGBB words, like the soft renderer's) ─────────────────────────────────────────────────
uint32_t xorshift(uint32_t* s) {
  uint32_t x = *s;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return *s = x;
}

std::vector<uint32_t> make_frame(int kind, int layer) {
  std::vector<uint32_t> v(size_t(kW) * kH);
  uint32_t seed = 0x9E3779B9u ^ uint32_t(kind * 131 + layer * 7 + 1);
  for (int y = 0; y < kH; ++y)
    for (int x = 0; x < kW; ++x) {
      uint32_t r = 0, g = 0, b = 0;
      if (kind == 0) {   // gradients, distinct per layer
        r = uint32_t(x);
        g = uint32_t(y * 255 / (kH - 1));
        b = layer ? 255u - uint32_t(x) : uint32_t((x ^ y) & 0xFF);
      } else if (kind == 1) {   // 1-pixel checkerboard + a 16-pixel grid and a border: every texel edge shows
        const bool on = ((x + y + layer) & 1) != 0;
        r = on ? 250 : 5;
        g = (x % 16 == 0 || y % 16 == 0) ? 255 : (on ? 40 : 200);
        b = (x == 0 || y == 0 || x == kW - 1 || y == kH - 1) ? 255 : 100;
      } else {   // seeded noise, 6-bit colours expanded like the soft renderer's
        const uint32_t n = xorshift(&seed);
        r = ((n >> 0) & 63) << 2 | ((n >> 4) & 3);
        g = ((n >> 8) & 63) << 2 | ((n >> 12) & 3);
        b = ((n >> 16) & 63) << 2 | ((n >> 20) & 3);
      }
      v[size_t(y) * kW + size_t(x)] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }
  return v;
}

struct Scene {
  std::string name;
  int fb_w = 0, fb_h = 0;
  UiRect a, b;               // top, bottom screen (framebuffer pixels, y down)
  int frame_kind = 0;
  bool outside_tex = false;  // draw an outside texture array (the GL renderer's output path) instead of the upload
  bool fill = false;         // a translucent fill over the bottom screen's upper half
  bool ui = false;           // one ImGui frame on top
};

void split(const UiRect& d, UiRect* a, UiRect* b) {
  *a = {d.x, d.y, d.w, d.h / 2};
  *b = {d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
}

UiRect fill_rect(const Scene& s) { return {s.b.x, s.b.y, s.b.w, s.b.h / 2}; }

std::vector<Scene> scenes() {
  std::vector<Scene> s;
  const int sizes[][2] = {{1280, 720}, {1920, 1080}, {1366, 690}, {960, 720}, {1280, 800}, {2560, 1440}};
  int k = 0;
  for (const auto& sz : sizes) {
    for (int kind = 0; kind < 3; ++kind, ++k) {
      Scene sc;
      sc.fb_w = sz[0];
      sc.fb_h = sz[1];
      split(blt2::default_ds_rect(sz[0], sz[1]), &sc.a, &sc.b);
      sc.frame_kind = kind;
      sc.outside_tex = (k % 2) == 1;
      sc.fill = kind == 2;
      sc.ui = kind == 1;
      sc.name = std::to_string(sz[0]) + "x" + std::to_string(sz[1]) + "_k" + std::to_string(kind) +
                (sc.outside_tex ? "_tex" : "_upload") + (sc.fill ? "_fill" : "") + (sc.ui ? "_ui" : "");
      s.push_back(sc);
    }
  }
  // odd rects: downscales, a tiny one, uneven halves, rects on the framebuffer's edges
  auto add = [&](const char* n, int w, int h, UiRect a, UiRect b, int kind, bool tex, bool fill) {
    Scene sc;
    sc.name = n;
    sc.fb_w = w;
    sc.fb_h = h;
    sc.a = a;
    sc.b = b;
    sc.frame_kind = kind;
    sc.outside_tex = tex;
    sc.fill = fill;
    s.push_back(sc);
  };
  add("odd_down", 1280, 720, {10, 7, 200, 150}, {300, 400, 170, 131}, 2, false, false);
  add("odd_tiny", 640, 400, {0, 0, 31, 23}, {40, 40, 257, 193}, 1, true, false);
  add("odd_edge", 1366, 690, {1366 - 511, 0, 511, 345}, {0, 690 - 345, 511, 345}, 0, false, true);
  add("odd_3x", 1280, 1200, {0, 0, 768, 576}, {768, 576, 512, 624}, 1, true, false);
  return s;
}

uint32_t ref_texel(const std::vector<uint32_t>& f, const UiRect& r, int x, int y) {
  const int px = x - r.x, py = y - r.y;
  const int tx = std::clamp(((2 * px + 1) * 256) / (2 * std::max(1, r.w)), 0, 255);
  const int ty = std::clamp(((2 * py + 1) * 192) / (2 * std::max(1, r.h)), 0, 191);
  return f[size_t(ty) * kW + size_t(tx)];
}

bool inside(const UiRect& r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

// An outside texture array like GLRenderer's output: RGBA8, 2 layers, row y = DS line y, filled with R,G,B,A bytes.
unsigned make_outside_tex(const std::vector<uint32_t>& top, const std::vector<uint32_t>& bot) {
  std::vector<uint8_t> bytes(size_t(kW) * kH * 4 * 2);
  for (int l = 0; l < 2; ++l) {
    const std::vector<uint32_t>& f = l ? bot : top;
    for (size_t i = 0; i < f.size(); ++i) {
      uint8_t* p = &bytes[(size_t(l) * f.size() + i) * 4];
      p[0] = uint8_t(f[i] >> 16);
      p[1] = uint8_t(f[i] >> 8);
      p[2] = uint8_t(f[i]);
      p[3] = 255;
    }
  }
  unsigned t = 0;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D_ARRAY, t);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, kW, kH, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes.data());
  glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
  return t;
}

// One ImGui frame in a fixed place (no input, fixed time): what the Switch host draws over the DS screens.
void draw_ui(int fb_w, int fb_h) {
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(float(fb_w), float(fb_h));
  io.DisplayFramebufferScale = ImVec2(1, 1);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui_ImplOpenGL3_NewFrame();
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(24, 24));
  ImGui::SetNextWindowSize(ImVec2(360, 200));
  ImGui::Begin("SW-2D S2 Switch", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ImGui::TextUnformatted("Açılıyor… GL / GLES presenter test");
  ImGui::Button("Tamam", ImVec2(120, 40));
  ImGui::ProgressBar(0.4f);
  ImGui::End();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  dl->AddCircleFilled(ImVec2(float(fb_w) - 80, 80), 50, IM_COL32(230, 60, 40, 200), 40);
  dl->AddRectFilled(ImVec2(float(fb_w) - 300, float(fb_h) - 90), ImVec2(float(fb_w) - 20, float(fb_h) - 20),
                    IM_COL32(20, 200, 90, 160), 12.0f);
  ImGui::Render();
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

UiRect ui_box(const Scene&) { return {0, 0, 24 + 360 + 40, 24 + 200 + 40}; }   // the ImGui window and its shadow
bool ui_shape(const Scene& s, int x, int y) {
  return (x >= s.fb_w - 140 && y < 140) || (x >= s.fb_w - 310 && y >= s.fb_h - 100);
}

int render(const char* profile, const char* out_path) {
  if (SDL_getenv("SDL_VIDEODRIVER") == nullptr) SDL_setenv("SDL_VIDEODRIVER", "offscreen", 1);
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 2;
  }
  SDL_Window* win = nullptr;
  SDL_GLContext ctx = nullptr;
  sgl::ContextInfo info;
  std::string err;
  const sgl::Profile want = sgl::profile_from_text(profile);
  if (!sgl::open_window("gl_es_present", kWinW, kWinH, SDL_WINDOW_HIDDEN, want, &win, &ctx, &info, &err)) {
    std::fprintf(stderr, "open_window(%s): %s\n", profile, err.c_str());
    return 2;
  }
  std::printf("[%s] GL_VERSION=%s | GL_RENDERER=%s | GLSL=%s | es=%d | window+context %.1f ms\n", profile,
              info.version.c_str(), info.renderer.c_str(), info.glsl.c_str(), info.es ? 1 : 0, info.create_ms);
  if (info.es != (want == sgl::Profile::Es)) fail(std::string("profile ") + profile + " gave es=" + std::to_string(info.es));

  ImGui::CreateContext();
  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().Fonts->AddFontDefault();
  double imgui_ms = 0;
  if (!sgl::init_imgui(win, ctx, info.es, &imgui_ms, &err)) {
    fail("init_imgui: " + err);
    return 1;
  }

  GlDsPresenter pres;
  if (!pres.init(&err)) {
    fail("presenter init: " + err);
    return 1;
  }
  if (pres.es() != info.es) fail("presenter es() disagrees with the context");

  sgl::GpuTimer timer;
  const bool timer_ok = timer.init(info.es);
  std::printf("[%s] imgui init %.1f ms; GPU timer queries %s\n", profile, imgui_ms, timer_ok ? "available" : "not available");

  std::ofstream out(out_path, std::ios::binary);
  if (!out) {
    fail(std::string("cannot write ") + out_path);
    return 1;
  }
  int checked = 0, scenes_n = 0;
  uint64_t tag = 0;
  int64_t timed = 0;
  for (const Scene& s : scenes()) {
    const std::vector<uint32_t> top = make_frame(s.frame_kind, 0), bot = make_frame(s.frame_kind, 1);
    unsigned outside = 0;
    if (s.outside_tex) outside = make_outside_tex(top, bot);
    timer.begin(tag++);
    sgl::clear(s.fb_w, s.fb_h, kClear[0], kClear[1], kClear[2]);
    if (!s.outside_tex) pres.upload(top.data(), bot.data());
    pres.draw(outside, s.a, s.b, s.fb_w, s.fb_h);
    if (s.fill) pres.fill(fill_rect(s), kFillRgb, kFillA, s.fb_w, s.fb_h);
    if (s.ui) draw_ui(s.fb_w, s.fb_h);
    timer.end();
    const GLenum e = glGetError();
    if (e != GL_NO_ERROR) fail(s.name + ": GL error " + std::to_string(e));
    std::vector<uint8_t> px;
    if (!blt2::glrb::read_window(s.fb_w, s.fb_h, &px)) {
      fail(s.name + ": read_window");
      continue;
    }
    if (outside != 0) glDeleteTextures(1, &outside);
    // the CPU reference: every DS pixel not under the fill or the UI, every other pixel outside the UI = clear colour
    int bad = 0;
    const UiRect fr = fill_rect(s), ub = ui_box(s);
    for (int y = 0; y < s.fb_h; ++y)
      for (int x = 0; x < s.fb_w; ++x) {
        if (s.fill && inside(fr, x, y)) continue;
        if (s.ui && (inside(ub, x, y) || ui_shape(s, x, y))) continue;
        uint32_t want_rgb;
        if (inside(s.b, x, y)) want_rgb = ref_texel(bot, s.b, x, y) & 0xFFFFFF;   // drawn second: wins an overlap
        else if (inside(s.a, x, y)) want_rgb = ref_texel(top, s.a, x, y) & 0xFFFFFF;
        else want_rgb = (uint32_t(kClear[0]) << 16) | (uint32_t(kClear[1]) << 8) | kClear[2];
        const uint8_t* p = &px[(size_t(y) * size_t(s.fb_w) + size_t(x)) * 4];
        const uint32_t got = (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
        ++checked;
        if (got != want_rgb && bad++ < 3)
          std::fprintf(stderr, "  %s (%d,%d): got %06X want %06X\n", s.name.c_str(), x, y, got, want_rgb);
      }
    if (bad) fail(s.name + ": " + std::to_string(bad) + " pixels differ from the CPU reference");
    out << s.name << ' ' << s.fb_w << ' ' << s.fb_h << '\n';
    out.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size()));
    ++scenes_n;
    uint64_t t = 0;
    int64_t ns = 0;
    while (timer.take(&t, &ns)) ++timed;
  }
  glFinish();
  uint64_t t = 0;
  int64_t ns = 0;
  while (timer.take(&t, &ns)) ++timed;
  if (timer_ok && timed == 0) fail("GPU timer: no query result came back");

  // the upscaling-filter cost probe of the test NROs: both sizes, both tap counts, on the GL renderer's output path
  {
    const unsigned src = make_outside_tex(make_frame(2, 0), make_frame(2, 1));
    for (const int sc : {2, 3})
      for (const int taps : {9, 25}) {
        sgl::UpscaleProbe probe;
        if (!probe.init(info.es, sc, taps, &err)) {
          fail("upscale probe init: " + err);
          continue;
        }
        sgl::GpuTimer pt;
        const bool pt_ok = pt.init(info.es);
        pt.begin(0);
        probe.run(src);
        pt.end();
        glFinish();
        int64_t pns = -1;
        uint64_t ptag = 0;
        if (pt_ok && !pt.take(&ptag, &pns)) fail("upscale probe: no timer result after glFinish");
        if (glGetError() != GL_NO_ERROR) fail("upscale probe: GL error");
        std::printf("[%s] upscale probe %dx %2d taps: GPU %.3f ms on this machine (llvmpipe: CPU rasteriser, not a "
                    "Switch figure)\n", profile, sc, taps, double(pns) / 1e6);
        pt.shutdown();
        probe.shutdown();
      }
    glDeleteTextures(1, &src);
  }
  std::printf("[%s] %d scenes, %d pixels checked against the CPU reference, %lld GPU-timed frames, %d failures\n", profile,
              scenes_n, checked, static_cast<long long>(timed), g_fail);
  timer.shutdown();
  pres.shutdown();
  sgl::shutdown_imgui();
  ImGui::DestroyContext();
  SDL_GL_DeleteContext(ctx);
  SDL_DestroyWindow(win);
  SDL_Quit();
  return g_fail ? 1 : 0;
}

int compare(const char* a_path, const char* b_path) {
  std::ifstream a(a_path, std::ios::binary), b(b_path, std::ios::binary);
  if (!a || !b) {
    std::fprintf(stderr, "cannot read %s or %s\n", a_path, b_path);
    return 2;
  }
  int scenes_n = 0, bad_scenes = 0;
  long long pixels = 0, ui_px = 0;
  const std::vector<Scene> all = scenes();
  while (true) {
    std::string na, nb;
    int wa = 0, ha = 0, wb = 0, hb = 0;
    if (!(a >> na >> wa >> ha)) break;
    if (!(b >> nb >> wb >> hb) || na != nb || wa != wb || ha != hb) {
      std::fprintf(stderr, "FAIL: scene lists differ at %s\n", na.c_str());
      return 1;
    }
    a.get();
    b.get();
    std::vector<uint8_t> pa(size_t(wa) * size_t(ha) * 4), pb(pa.size());
    a.read(reinterpret_cast<char*>(pa.data()), std::streamsize(pa.size()));
    b.read(reinterpret_cast<char*>(pb.data()), std::streamsize(pb.size()));
    const Scene* sc = nullptr;
    for (const Scene& s : all)
      if (s.name == na) sc = &s;
    if (sc == nullptr) {
      std::fprintf(stderr, "FAIL: unknown scene %s\n", na.c_str());
      return 1;
    }
    // exact everywhere, except ImGui's own pixels: its ES fragment shader is "precision mediump float" (the 330 core
    // one has no precision), which moves antialiased edge pixels by 1 on llvmpipe. Those may differ by 1 at most.
    int diff = 0, ui_diff = 0, maxd = 0, fx = -1, fy = -1;
    for (size_t i = 0; i < pa.size(); i += 4) {
      int d = 0;
      for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(int(pa[i + size_t(c)]) - int(pb[i + size_t(c)])));
      if (d == 0) continue;
      const int x = int((i / 4) % size_t(wa)), y = int((i / 4) / size_t(wa));
      if (sc->ui && d <= 1 && (inside(ui_box(*sc), x, y) || ui_shape(*sc, x, y))) {
        ++ui_diff;
        continue;
      }
      if (diff == 0) {
        fx = x;
        fy = y;
      }
      ++diff;
      maxd = std::max(maxd, d);
    }
    pixels += (long long)wa * ha;
    ui_px += ui_diff;
    ++scenes_n;
    if (diff) {
      ++bad_scenes;
      std::fprintf(stderr, "FAIL: %s: %d pixels differ (max %d; first at %d,%d)\n", na.c_str(), diff, maxd, fx, fy);
    }
    if (ui_diff) std::printf("  %s: %d ImGui pixels differ by 1 (allowed)\n", na.c_str(), ui_diff);
  }
  if (b.peek() != EOF) {
    std::fprintf(stderr, "FAIL: %s has more scenes\n", b_path);
    return 1;
  }
  std::printf("compare: %d scenes, %lld pixels, %d scenes differ outside the allowance; %lld ImGui edge pixels differ "
              "by 1\n", scenes_n, pixels, bad_scenes, ui_px);
  return (scenes_n > 0 && bad_scenes == 0) ? 0 : 1;
}

int perf_unit() {
  using perf::name_has_token;
  if (!name_has_token("sdmc:/switch/blt2_app20_switch_a_gl_perf.nro", "perf")) fail("perf token");
  if (name_has_token("sdmc:/switch/blt2_app20_switch_a_gl.nro", "perf")) fail("no perf token");
  if (name_has_token("sdmc:/switch/perfect/blt2_app20_switch_a.nro", "perf")) fail("a folder name is no token");
  if (name_has_token("sdmc:/switch/blt2_superf.nro", "perf")) fail("a part of a word is no token");
  if (!name_has_token("blt2-up3x.crt.nro", "up3x") || !name_has_token("blt2-up3x.crt.nro", "crt")) fail("separators");
  std::vector<perf::FrameRec> v(100);
  for (int i = 0; i < 100; ++i) {
    v[size_t(i)].emu_us = (i + 1) * 100;   // 0.1 .. 10 ms
    v[size_t(i)].match = i < 90 ? 1 : 0;
  }
  const std::string st = perf::FrameLog::stats(v, &perf::FrameRec::emu_us);
  if (st != "n=90 mean=4.550 p50=4.600 p90=8.200 p99=9.000 max=9.000 ms") fail("stats: " + st);
  if (perf::FrameLog::stats(v, &perf::FrameRec::gpu_us) != "n=0") fail("stats of an empty column");
  perf::FrameLog off;
  if (off.push(v[0]) != UINT64_MAX || !off.flush("t").empty()) fail("a disabled log keeps nothing");
  std::printf("perf_unit: %d failures\n", g_fail);
  return g_fail ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::strcmp(argv[1], "render") == 0) return render(argv[2], argv[3]);
  if (argc == 4 && std::strcmp(argv[1], "compare") == 0) return compare(argv[2], argv[3]);
  if (argc == 2 && std::strcmp(argv[1], "perf_unit") == 0) return perf_unit();
  std::fprintf(stderr, "usage: %s render core|es OUT | compare A B | perf_unit\n", argv[0]);
  return 2;
}
