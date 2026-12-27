// app20/host/switch/tools/cursor_sheet/main.cpp -- SW30-CUR: renders the docked-stylus cursor styles of stylus_cursor.h over
// three synthetic, ROM-free "lower DS screen" pictures (bright, dark, busy), at the size the docked 1080p TV shows (the
// lower screen is 720 x 540 window pixels, cursor_radius() = ~19.7), by running the very ImDrawList calls the Switch host
// runs and rasterising their triangles in software. Output: <out>/<style>_<scene>.png (one normal and one pressed cursor
// in each frame) and <out>/sheet.png (every style x scene x state side by side, labelled). Nothing here is from the game.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "png_writer.h"
#include "docked_stylus.h"
#include "stylus_cursor.h"

namespace {

using blt2::switch_host::stylus_cursor::Style;

struct Img {
  int w = 0, h = 0;
  std::vector<float> px;   // RGB float 0..255
  Img(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * h_ * 3, 0.0f) {}
  float* at(int x, int y) { return &px[(size_t(y) * w + x) * 3]; }
};

// ---- the DS-like synthetic screens (256 x 192) ----
struct Ds {
  uint8_t c[192][256][3];
  void rect(int x, int y, int w, int h, int r, int g, int b) {
    for (int j = std::max(0, y); j < std::min(192, y + h); ++j)
      for (int i = std::max(0, x); i < std::min(256, x + w); ++i) { c[j][i][0] = r; c[j][i][1] = g; c[j][i][2] = b; }
  }
  void rrect(int x, int y, int w, int h, int r, int g, int b, int rad = 5) {
    for (int j = y; j < y + h; ++j)
      for (int i = x; i < x + w; ++i) {
        const int dx = std::max({x + rad - i, i - (x + w - 1 - rad), 0});
        const int dy = std::max({y + rad - j, j - (y + h - 1 - rad), 0});
        if (dx * dx + dy * dy > rad * rad || i < 0 || j < 0 || i > 255 || j > 191) continue;
        c[j][i][0] = r; c[j][i][1] = g; c[j][i][2] = b;
      }
  }
  void disc(int cx, int cy, int rad, int r, int g, int b) {
    for (int j = cy - rad; j <= cy + rad; ++j)
      for (int i = cx - rad; i <= cx + rad; ++i)
        if ((i - cx) * (i - cx) + (j - cy) * (j - cy) <= rad * rad && i >= 0 && j >= 0 && i < 256 && j < 192) {
          c[j][i][0] = r; c[j][i][1] = g; c[j][i][2] = b;
        }
  }
};

void scene_bright(Ds& d) {
  for (int j = 0; j < 192; ++j)
    for (int i = 0; i < 256; ++i) {
      const bool st = ((i + j) / 12) & 1;
      d.c[j][i][0] = st ? 253 : 247; d.c[j][i][1] = st ? 244 : 236; d.c[j][i][2] = st ? 212 : 200;
    }
  d.rrect(14, 14, 108, 40, 60, 140, 255);  d.rrect(134, 14, 108, 40, 70, 200, 110);
  d.rrect(14, 66, 108, 40, 255, 120, 160); d.rrect(134, 66, 108, 40, 255, 170, 60);
  d.rrect(14, 118, 228, 26, 255, 255, 255); d.rrect(14, 152, 228, 26, 235, 235, 235);
  for (int k = 0; k < 4; ++k) { d.rect(24 + k * 120 % 100, 26, 60, 4, 255, 255, 255); d.rect(144, 26 + k * 6, 70, 3, 255, 255, 255); }
  d.rect(24, 128, 150, 5, 120, 120, 130); d.rect(24, 162, 100, 5, 150, 150, 160);
}

void scene_dark(Ds& d) {
  uint32_t s = 12345;
  for (int j = 0; j < 192; ++j)
    for (int i = 0; i < 256; ++i) { d.c[j][i][0] = 8 + j / 14; d.c[j][i][1] = 10 + j / 16; d.c[j][i][2] = 30 + j / 5; }
  for (int k = 0; k < 90; ++k) {
    s = s * 1664525u + 1013904223u; const int x = (s >> 8) % 256;
    s = s * 1664525u + 1013904223u; const int y = (s >> 8) % 192;
    d.rect(x, y, 1 + (k % 5 == 0), 1 + (k % 5 == 0), 220, 225, 255);
  }
  d.rrect(14, 14, 228, 56, 24, 28, 58); d.rrect(14, 82, 108, 44, 22, 40, 100); d.rrect(134, 82, 108, 44, 22, 40, 100);
  d.rrect(40, 140, 176, 34, 255, 199, 44); d.rect(60, 154, 100, 6, 35, 26, 0);
  d.rect(26, 28, 140, 4, 150, 160, 210); d.rect(26, 40, 100, 3, 100, 110, 170); d.rect(26, 50, 120, 3, 100, 110, 170);
}

void scene_busy(Ds& d) {
  for (int j = 0; j < 192; ++j)
    for (int i = 0; i < 256; ++i) {
      const bool st = ((i / 16) + (j / 16)) & 1;
      d.c[j][i][0] = st ? 58 : 70; d.c[j][i][1] = st ? 158 : 176; d.c[j][i][2] = st ? 62 : 72;
    }
  for (int gy = 0; gy < 12; ++gy)
    for (int gx = 0; gx < 16; ++gx) {
      if (gx % 2 == 1 && gy % 2 == 1) d.rect(gx * 16, gy * 16, 16, 16, 120, 124, 140);
      else if ((gx * 7 + gy * 3) % 5 == 0) d.rect(gx * 16 + 1, gy * 16 + 1, 14, 14, 150, 96, 56);
    }
  d.disc(40, 40, 7, 30, 30, 40); d.disc(168, 104, 7, 30, 30, 40); d.disc(104, 152, 7, 30, 30, 40);
  d.disc(37, 37, 2, 255, 255, 255);
  d.disc(88, 56, 6, 245, 245, 250); d.disc(88, 52, 3, 229, 72, 77);
  d.disc(200, 152, 6, 255, 199, 44); d.disc(136, 24, 6, 240, 140, 190);
}

Img render_scene(void (*fn)(Ds&), int W, int H) {
  static Ds d;
  fn(d);
  Img im(W, H);
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const int sx = std::min(255, x * 256 / W), sy = std::min(191, y * 192 / H);
      for (int k = 0; k < 3; ++k) im.at(x, y)[k] = d.c[sy][sx][k];
    }
  return im;
}

// ---- software rasteriser for the draw list's triangles (vertex colours, alpha blend) ----
void raster(Img& im, const ImDrawList& dl) {
  const ImDrawVert* vb = dl.VtxBuffer.Data;
  for (int i = 0; i + 2 < dl.IdxBuffer.Size; i += 3) {
    const ImDrawVert& a = vb[dl.IdxBuffer[i]];
    const ImDrawVert& b = vb[dl.IdxBuffer[i + 1]];
    const ImDrawVert& c = vb[dl.IdxBuffer[i + 2]];
    const float minx = std::min({a.pos.x, b.pos.x, c.pos.x}), maxx = std::max({a.pos.x, b.pos.x, c.pos.x});
    const float miny = std::min({a.pos.y, b.pos.y, c.pos.y}), maxy = std::max({a.pos.y, b.pos.y, c.pos.y});
    const float area = (b.pos.x - a.pos.x) * (c.pos.y - a.pos.y) - (b.pos.y - a.pos.y) * (c.pos.x - a.pos.x);
    if (std::fabs(area) < 1e-6f) continue;
    for (int y = std::max(0, int(std::floor(miny))); y <= std::min(im.h - 1, int(std::ceil(maxy))); ++y)
      for (int x = std::max(0, int(std::floor(minx))); x <= std::min(im.w - 1, int(std::ceil(maxx))); ++x) {
        const float px = x + 0.5f, py = y + 0.5f;
        float w0 = ((b.pos.x - px) * (c.pos.y - py) - (b.pos.y - py) * (c.pos.x - px)) / area;
        float w1 = ((c.pos.x - px) * (a.pos.y - py) - (c.pos.y - py) * (a.pos.x - px)) / area;
        float w2 = 1.0f - w0 - w1;
        const float e = -1e-4f;
        if (w0 < e || w1 < e || w2 < e) continue;
        float col[4];
        for (int k = 0; k < 4; ++k) {
          const int sh = 8 * k;
          col[k] = w0 * float((a.col >> sh) & 255) + w1 * float((b.col >> sh) & 255) + w2 * float((c.col >> sh) & 255);
        }
        const float al = col[3] / 255.0f;
        float* d = im.at(x, y);
        for (int k = 0; k < 3; ++k) d[k] = col[k] * al + d[k] * (1.0f - al);
      }
  }
}

void draw_cursor(Img& im, Style st, float cx, float cy, bool pressed, float alpha) {
  ImDrawListSharedData sd;
  sd.InitialFlags = ImDrawListFlags_AntiAliasedLines | ImDrawListFlags_AntiAliasedFill;
  sd.TexUvWhitePixel = ImVec2(0.0f, 0.0f);
  sd.SetCircleTessellationMaxError(0.3f);
  sd.ClipRectFullscreen = ImVec4(-8192, -8192, 8192, 8192);
  ImDrawList dl(&sd);
  dl._ResetForNewFrame();
  const float rad = blt2::switch_host::stylus::cursor_radius(im.w);
  blt2::switch_host::stylus_cursor::draw(&dl, st, ImVec2(cx, cy), rad, pressed, alpha);
  raster(im, dl);
}

// ---- 5x7 labels ----
struct Glyph { char ch; uint8_t rows[7]; };
const Glyph kFont[] = {
  {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
  {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}}, {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
  {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}}, {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
  {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
  {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}, {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
  {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}}, {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
  {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}}, {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
  {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}}, {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
  {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
  {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}}, {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
  {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}}, {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
  {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
};

void label(Img& im, int x, int y, const char* s, int sc, int r, int g, int b) {
  for (; *s; ++s, x += 6 * sc) {
    for (const Glyph& gl : kFont) {
      if (gl.ch != *s) continue;
      for (int j = 0; j < 7; ++j)
        for (int i = 0; i < 5; ++i)
          if (gl.rows[j] & (1 << (4 - i)))
            for (int dy = 0; dy < sc; ++dy)
              for (int dx = 0; dx < sc; ++dx) {
                const int px = x + i * sc + dx, py = y + j * sc + dy;
                if (px >= 0 && py >= 0 && px < im.w && py < im.h) { float* d = im.at(px, py); d[0] = r; d[1] = g; d[2] = b; }
              }
    }
  }
}

bool save(const Img& im, const std::string& path) {
  std::vector<uint8_t> rgba(size_t(im.w) * im.h * 4);
  for (size_t i = 0; i < size_t(im.w) * im.h; ++i) {
    for (int k = 0; k < 3; ++k) rgba[i * 4 + k] = uint8_t(std::clamp(im.px[i * 3 + k] + 0.5f, 0.0f, 255.0f));
    rgba[i * 4 + 3] = 255;
  }
  return blt2::tools::write_png_rgba(path.c_str(), im.w, im.h, rgba.data());
}

Img crop(Img& im, int x0, int y0, int w, int h) {
  Img o(w, h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int sx = std::clamp(x0 + x, 0, im.w - 1), sy = std::clamp(y0 + y, 0, im.h - 1);
      for (int k = 0; k < 3; ++k) o.at(x, y)[k] = im.at(sx, sy)[k];
    }
  return o;
}

void paste(Img& dst, const Img& src, int x0, int y0) {
  for (int y = 0; y < src.h; ++y)
    for (int x = 0; x < src.w; ++x)
      if (x0 + x < dst.w && y0 + y < dst.h)
        for (int k = 0; k < 3; ++k) dst.at(x0 + x, y0 + y)[k] = const_cast<Img&>(src).at(x, y)[k];
}

}  // namespace

// Self checks (also run by ctest): the NRO tokens pick the style, an alpha 0 cursor draws nothing, every style marks the
// hot spot area and stays inside the lower screen's neighbourhood of its hot spot, pressed differs from normal.
int selftest() {
  using namespace blt2::switch_host::stylus_cursor;
  int bad = 0;
  const auto check = [&](bool ok, const char* what) { if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++bad; } };
  check(style_from_tokens(false, false, false) == Style::Arrow, "no token = arrow (ruling 110)");
  check(style_from_tokens(true, false, false) == Style::Arrow, "cur1");
  check(style_from_tokens(true, true, true, true) == Style::Classic, "curclassic wins (the way back)");
  check(style_from_tokens(false, true, false) == Style::Ring, "cur2");
  check(style_from_tokens(false, false, true) == Style::Pen, "cur3");
  check(style_from_tokens(true, true, true) == Style::Pen, "3 wins over 2 and 1");
  const int W = 720, H = 540;
  const Style all[4] = {Style::Classic, Style::Arrow, Style::Ring, Style::Pen};
  for (Style st : all) {
    Img base = render_scene(scene_bright, W, H);
    Img zero = render_scene(scene_bright, W, H), n = render_scene(scene_bright, W, H), pr = render_scene(scene_bright, W, H);
    draw_cursor(zero, st, 300.5f, 300.5f, false, 0.0f);
    draw_cursor(n, st, 300.5f, 300.5f, false, 1.0f);
    draw_cursor(pr, st, 300.5f, 300.5f, true, 1.0f);
    check(zero.px == base.px, "alpha 0 leaves the picture untouched");
    bool diff_near = false, pressed_differs = n.px != pr.px, outside = false;
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x)
        for (int k = 0; k < 3; ++k) {
          if (n.at(x, y)[k] == base.at(x, y)[k]) continue;
          if (std::abs(x - 300) <= 3 && std::abs(y - 300) <= 3) diff_near = true;
          if (x < 300 - 70 || x > 300 + 90 || y < 300 - 90 || y > 300 + 80) outside = true;
        }
    check(diff_near, "the hot spot area is drawn");
    check(pressed_differs, "pressed differs from normal");
    check(!outside, "the cursor stays within ~4 radii of its hot spot");
  }
  return bad;
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--selftest") {
    const int bad = selftest();
    std::printf(bad ? "cursor_sheet selftest: %d failures\n" : "cursor_sheet selftest: OK\n", bad);
    return bad ? 1 : 0;
  }
  const std::string out = argc > 1 ? argv[1] : ".";
  const int W = 720, H = 540;   // the lower screen on a docked 1080p TV (default_ds_rect: 720 x 1080, bottom half)
  struct SceneDef { const char* name; const char* lab; void (*fn)(Ds&); };
  const SceneDef scenes[3] = {{"bright", "BRIGHT", scene_bright}, {"dark", "DARK", scene_dark}, {"busy", "BUSY", scene_busy}};
  struct StyleDef { Style st; const char* file; const char* lab; };
  const StyleDef styles[4] = {{Style::Classic, "classic", "CLASSIC"}, {Style::Arrow, "cur1", "CUR1 ARROW"},
                              {Style::Ring, "cur2", "CUR2 RING"}, {Style::Pen, "cur3", "CUR3 PEN"}};
  // DS-pixel positions of the normal and the pressed cursor in every frame
  const float nx = 62.0f, ny = 40.0f, px = 168.0f, py = 100.0f;
  const float sx = float(W) / 256.0f, sy = float(H) / 192.0f;
  const int cw = 230, ch = 170;   // sheet cell
  Img sheet(24 + 3 * 2 * (cw + 6) + 90, 30 + 4 * (ch + 6) + 10);
  for (float& v : sheet.px) v = 40.0f;
  for (int s = 0; s < 4; ++s) {
    for (int c = 0; c < 3; ++c) {
      Img im = render_scene(scenes[c].fn, W, H);
      const float cx0 = (nx + 0.5f) * sx, cy0 = (ny + 0.5f) * sy, cx1 = (px + 0.5f) * sx, cy1 = (py + 0.5f) * sy;
      draw_cursor(im, styles[s].st, cx0, cy0, false, 1.0f);
      draw_cursor(im, styles[s].st, cx1, cy1, true, 1.0f);
      if (!save(im, out + "/" + styles[s].file + "_" + scenes[c].name + ".png")) { std::fprintf(stderr, "cannot write\n"); return 1; }
      // sheet cells: the cursor in the upper-left part of its cell (the pen and the arrow lean to the right / down)
      paste(sheet, crop(im, int(cx0) - 60, int(cy0) - 64, cw, ch), 90 + c * 2 * (cw + 6), 30 + s * (ch + 6));
      paste(sheet, crop(im, int(cx1) - 60, int(cy1) - 64, cw, ch), 90 + c * 2 * (cw + 6) + cw + 6, 30 + s * (ch + 6));
    }
    label(sheet, 4, 30 + s * (ch + 6) + 70, styles[s].st == Style::Classic ? "CLASSIC" : (s == 1 ? "CUR1" : (s == 2 ? "CUR2" : "CUR3")), 2, 255, 255, 255);
  }
  for (int c = 0; c < 3; ++c) {
    label(sheet, 90 + c * 2 * (cw + 6) + 4, 8, scenes[c].lab, 2, 255, 220, 120);
    label(sheet, 90 + c * 2 * (cw + 6) + cw + 10, 8, "PRESSED", 2, 255, 220, 120);
  }
  if (!save(sheet, out + "/sheet.png")) return 1;
  {   // sheet_zoom.png: the bright and the dark frames, normal and pressed, cut around the cursor and magnified 3x
    const int zw = 120, zh = 110, z = 3;
    Img zs(4 * zw * z + 5 * 6, 4 * zh * z + 5 * 6);
    for (float& v : zs.px) v = 40.0f;
    for (int s = 0; s < 4; ++s)
      for (int c = 0; c < 2; ++c) {
        Img im = render_scene(scenes[c].fn, W, H);
        draw_cursor(im, styles[s].st, (nx + 0.5f) * sx, (ny + 0.5f) * sy, false, 1.0f);
        draw_cursor(im, styles[s].st, (px + 0.5f) * sx, (py + 0.5f) * sy, true, 1.0f);
        for (int k = 0; k < 2; ++k) {
          const Img cell = crop(im, int((k ? px : nx) * sx) - 30, int((k ? py : ny) * sy) - 62, zw, zh);
          for (int y = 0; y < zh * z; ++y)
            for (int x = 0; x < zw * z; ++x)
              for (int q = 0; q < 3; ++q)
                zs.at(6 + (c * 2 + k) * (zw * z + 6) + x, 6 + s * (zh * z + 6) + y)[q] = const_cast<Img&>(cell).at(x / z, y / z)[q];
        }
      }
    if (!save(zs, out + "/sheet_zoom.png")) return 1;
  }
  std::printf("wrote %s/{classic,cur1,cur2,cur3}_{bright,dark,busy}.png and sheet.png\n", out.c_str());
  return 0;
}
