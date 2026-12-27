// app20/tests/video_frame/video_frame_tests.cpp -- [3.5 VIDEO-CERCEVE] present/video_frame on the CPU, ROM-free (synthetic DS
// pictures only): the filters (banded = whole, the exact factors = the CPU ports, Filtresiz = the 3.1 nearest), the A1 frame
// (size, the DS rect, the app's theme colours from ui/theme.h, the fonts), the panel tracker (names, CPU, wins, eliminated, the
// key, round, clock) and the worker pool. [3.7 Y-CRT] the CRT's level curve: a flat colour gives Standart's mean light at every
// scale (ruling 377); crt() is the CPU copy of the CRT shader text, which present_tests --gl holds the GPU to.
//   video_frame_tests [FONTS_DIR]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <SDL.h>   // [3.7 Y-WINDOWS] a linked library brings SDL2main on Windows: SDL.h turns main() into SDL_main (as clip_win_tests.cpp)
#endif

#include "host/desktop/png_write.h"   // the --shot / --crops pictures (synthetic DS screens only)
#include "present/hqx.h"
#include "present/video_frame.h"
#include "present/xbrz.h"
#include "ui/theme.h"

using namespace blt2;
namespace pv = blt2::present::video;

namespace {

int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                \
  do {                                                                          \
    ++g_checks;                                                                 \
    if (!(c)) {                                                                 \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);                  \
      ++g_fail;                                                                 \
    }                                                                           \
  } while (0)

// a sprite-like synthetic screen: flat tiles, diagonal edges and a few single pixels (no game art)
std::vector<uint32_t> screen(int seed) {
  std::vector<uint32_t> s(size_t(pv::kDsW) * pv::kDsH);
  for (int y = 0; y < pv::kDsH; ++y)
    for (int x = 0; x < pv::kDsW; ++x) {
      uint32_t c = ((x / 16 + y / 16 + seed) % 2) ? 0xFF2F7D4Au : 0xFF358A52u;
      if ((x + y + seed) % 37 < 9) c = 0xFFE5484Du;
      if (((x * 7 + y * 3 + seed) % 53) == 0) c = 0xFFFFFFFFu;
      if (x > 100 && x < 140 && y > 60 && y < 100 && (x - 100) > (y - 60)) c = 0xFF3B82F6u;
      s[size_t(y) * pv::kDsW + size_t(x)] = c;
    }
  return s;
}

void filters() {
  const std::vector<uint32_t> src = screen(1);
  const DisplayFilter all[4] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
  CHECK(pv::filter_factor(DisplayFilter::Xbrz, 704, 528) == 3);
  CHECK(pv::filter_factor(DisplayFilter::Hqx, 704, 528) == 3);
  CHECK(pv::filter_factor(DisplayFilter::Xbrz, 1024, 768) == 4);
  CHECK(pv::filter_factor(DisplayFilter::Crt, 1024, 768) == 0);
  for (const int sc : {0, 1}) {
    const int w = sc ? 1024 : 704, h = sc ? 768 : 528;
    for (DisplayFilter f : all) {
      std::vector<uint32_t> whole(size_t(w) * h), banded(size_t(w) * h, 0);
      pv::filter_screen(f, src.data(), w, h, whole.data(), size_t(w), 0, h, 608);
      const int bands = 7, per = (h + bands - 1) / bands;
      for (int b = 0; b < bands; ++b) pv::filter_screen(f, src.data(), w, h, banded.data(), size_t(w), b * per, (b + 1) * per, 608);
      size_t diff = 0;
      for (size_t i = 0; i < whole.size(); ++i) diff += whole[i] != banded[i];
      if (diff) std::printf("  filter %d at %dx%d: %zu pixels differ banded vs whole\n", int(f), w, h, diff);
      CHECK(diff == 0);
    }
  }
  // the exact factor is the CPU port itself; Filtresiz at 4x is the 3.1 pixel copy (scale_stacked)
  {
    std::vector<uint32_t> a(size_t(1024) * 768), b(size_t(1024) * 768);
    pv::filter_screen(DisplayFilter::Xbrz, src.data(), 1024, 768, a.data(), 1024);
    present::xbrz_cpu(src.data(), 256, 192, 4, b.data());
    CHECK(a == b);
    pv::filter_screen(DisplayFilter::Hqx, src.data(), 1024, 768, a.data(), 1024);
    present::hqx_cpu(src.data(), 256, 192, 4, b.data());
    CHECK(a == b);
    pv::filter_screen(DisplayFilter::Standard, src.data(), 1024, 768, a.data(), 1024);
    bool same = true;
    for (int y = 0; y < 768; ++y)
      for (int x = 0; x < 1024; ++x) same = same && a[size_t(y) * 1024 + size_t(x)] == (src[size_t(y / 4) * 256 + size_t(x / 4)] | 0xFF000000u);
    CHECK(same);
  }
  // a filter changes the picture (and only xBRZ / HQx / CRT do)
  {
    std::vector<uint32_t> n(size_t(704) * 528), x(size_t(704) * 528), c(size_t(704) * 528);
    pv::filter_screen(DisplayFilter::Standard, src.data(), 704, 528, n.data(), 704);
    pv::filter_screen(DisplayFilter::Xbrz, src.data(), 704, 528, x.data(), 704);
    pv::filter_screen(DisplayFilter::Crt, src.data(), 704, 528, c.data(), 704);
    CHECK(n != x && n != c && x != c);
  }
}

// [3.7 Y-CRT] one flat colour through the CRT at w x h: per channel the mean light (display gamma 2.2) over whole periods of the
// scanlines and the grille, the darkest and brightest row of it (the scanlines), and how many subpixels sit at 255
struct Level {
  double light[3] = {0, 0, 0};
  double row_min = 1e9, row_max = 0;   // the three channels' mean
  double full = 0;                     // the share of the subpixels at 255
};
const double* light_of() {
  static double t[256];
  static bool made = false;
  if (!made) {
    for (int i = 0; i < 256; ++i) t[i] = std::pow(i / 255.0, 2.2);
    made = true;
  }
  return t;
}
Level crt_level(uint32_t rgb, int w, int h) {
  const double* lt = light_of();
  const int rows = h / std::gcd(h, pv::kDsH), cols = w / 3 * 3;   // the rows repeat after this many, the grille after 3 columns
  static std::vector<uint32_t> src, out;
  src.assign(size_t(pv::kDsW) * pv::kDsH, 0xFF000000u | rgb);
  out.assign(size_t(w) * size_t(rows), 0);
  pv::filter_screen(DisplayFilter::Crt, src.data(), w, h, out.data(), size_t(w), 0, rows);
  Level l;
  for (int y = 0; y < rows; ++y) {
    double row[3] = {0, 0, 0};
    for (int x = 0; x < cols; ++x) {
      const uint32_t v = out[size_t(y) * size_t(w) + size_t(x)];
      for (int k = 0; k < 3; ++k) {
        const uint32_t c = (v >> (16 - 8 * k)) & 0xFFu;
        row[k] += lt[c];
        l.full += c == 255;
      }
    }
    for (int k = 0; k < 3; ++k) l.light[k] += row[k] / cols / rows;
    const double r = (row[0] + row[1] + row[2]) / (3.0 * cols);
    l.row_min = std::min(l.row_min, r);
    l.row_max = std::max(l.row_max, r);
  }
  l.full /= 3.0 * cols * rows;
  return l;
}

// [3.7 Y-CRT] ruling 377: the CRT's brightness is Standart's. Flat greys and saturated colours at the scales the app draws
// (two screens on 720p / 1080p, the exported video's 2.75x and 4x, one screen up to 7x):
//   * inputs up to 0.7 of full: the mean light of every channel within 5 % of Standart's (or within one 8-bit step, for the
//     darkest codes); above: never brighter than +5 %, white at least 0.93 of Standart's;
//   * a brighter input is never darker (all 256 greys);
//   * from 2.5x up (where the scanlines are fully there) no flat colour sits at 255 on every subpixel, and white keeps its
//     scanlines: its darkest row gives at most 0.92 of the light of its brightest;
//   * saturated and DS-typical colours keep their hue: the CIELAB hue angle of the mean light moves by at most 5 degrees (the old CRT: up to 34).
double lab_hue(const double rgb[3]) {   // degrees, of linear light with the sRGB primaries (D65)
  const double x = (0.4124 * rgb[0] + 0.3576 * rgb[1] + 0.1805 * rgb[2]) / 0.9505, y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2],
               z = (0.0193 * rgb[0] + 0.1192 * rgb[1] + 0.9505 * rgb[2]) / 1.089;
  auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
  return std::atan2(200.0 * (f(y) - f(z)), 500.0 * (f(x) - f(y))) * 180.0 / 3.14159265358979;
}
void crt_levels() {
  const double* lt = light_of();
  const int sizes[][2] = {{384, 288}, {432, 324}, {480, 360}, {512, 384}, {576, 432}, {640, 480},  {704, 528},   {720, 540},
                          {768, 576}, {896, 672}, {960, 720}, {1024, 768}, {1280, 960}, {1440, 1080}, {1792, 1344}};
  const uint32_t colours[] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0x00FFFF, 0xFF00FF, 0xFF8000, 0xFFC72C,
                              0xE5484D, 0x3B82F6, 0x34C759, 0x2F7D4A, 0xF472B6, 0x7B3F10, 0xF8B888, 0x84C6FF};
  for (const auto& sz : sizes) {
    const int w = sz[0], h = sz[1];
    const double scale = double(h) / pv::kDsH;
    double worst = 0, prev = 0, peak = 0, white = 0, white_rows = 0, hue = 0;
    int bad_mid = 0, bad_high = 0, bad_mono = 0, bad_full = 0, bad_hue = 0;
    for (int c = 1; c < 256; ++c) {
      const Level l = crt_level(uint32_t(c) * 0x010101u, w, h);
      const double mean = (l.light[0] + l.light[1] + l.light[2]) / 3.0, ratio = mean / lt[c];
      const double code = 255.0 * std::pow(mean, 1.0 / 2.2);
      const bool step = std::fabs(code - c) <= 1.0;
      if (c <= 178) {
        for (int k = 0; k < 3; ++k) bad_mid += std::fabs(l.light[k] / lt[c] - 1.0) > 0.05 && !step;
        if (c >= 26) worst = std::max(worst, std::fabs(ratio - 1.0));
      } else {
        bad_high += ratio > 1.05 || ratio < 0.93;
        peak = std::max(peak, ratio);
      }
      bad_mono += mean < prev;
      prev = mean;
      if (scale >= 2.5) bad_full += l.full > 0.999;
      if (c == 255) white = ratio, white_rows = l.row_min / l.row_max;
    }
    for (uint32_t rgb : colours) {
      const Level l = crt_level(rgb, w, h);
      double std_light[3];
      for (int k = 0; k < 3; ++k) {
        const int c = int((rgb >> (16 - 8 * k)) & 0xFFu);
        if (c == 0) {
          bad_hue += l.light[k] != 0;
          std_light[k] = 0;
          continue;
        }
        std_light[k] = lt[c];
        const double r = l.light[k] / lt[c];
        if (c <= 178) bad_mid += std::fabs(r - 1.0) > 0.05 && std::fabs(255.0 * std::pow(l.light[k], 1.0 / 2.2) - c) > 1.0;
      }
      const double turn = std::fabs(std::remainder(lab_hue(l.light) - lab_hue(std_light), 360.0));
      hue = std::max(hue, turn);
      bad_hue += turn > 5.0;
      if (scale >= 2.5) bad_full += l.full > 0.999;
    }
    const bool rows_ok = scale < 2.5 || white_rows <= 0.92;
    if (bad_mid || bad_high || bad_mono || bad_full || bad_hue || !rows_ok) {
      std::printf("  crt level %dx%d (%.2fx): off by more than 5 %% up to 0.7: %d, above 0.7 outside 0.93..1.05: %d, not monotone: %d, "
                  "every subpixel 255: %d, hue: %d, white's rows %.2f\n", w, h, scale, bad_mid, bad_high, bad_mono, bad_full, bad_hue, white_rows);
    }
    std::printf("  crt level %4dx%-4d %.2fx: worst %.1f %% up to 0.7, highest %.2f above; white %.3f of Standart, its rows %.2f; hue %.1f deg\n", w,
                h, scale, 100.0 * worst, peak, white, white_rows, hue);
    CHECK(bad_mid == 0);
    CHECK(bad_high == 0);
    CHECK(bad_mono == 0);
    CHECK(bad_full == 0);
    CHECK(bad_hue == 0);
    CHECK(rows_ok);
  }
}

// ImU32 (IM_COL32: a b g r from the top byte) -> the word the frame writes (0xFFRRGGBB)
uint32_t word_of(ImU32 c) { return 0xFF000000u | ((c & 0xFFu) << 16) | (((c >> 8) & 0xFFu) << 8) | ((c >> 16) & 0xFFu); }
uint32_t over(ImU32 top, ImU32 bottom) {   // the canvas' blend of a translucent colour over an opaque one
  const float a = float((top >> 24) & 0xFF) / 255.0f;
  uint32_t out = 0xFF000000u;
  for (int k = 0; k < 3; ++k) {
    const float s = float((top >> (8 * k)) & 0xFF), d = float((bottom >> (8 * k)) & 0xFF);
    out |= uint32_t(d + (s - d) * a + 0.5f) << (16 - 8 * k);
  }
  return out;
}

void frame(const char* fonts) {
  const std::vector<uint32_t> top = screen(2), bot = screen(5);
  std::vector<uint32_t> stacked(top);
  stacked.insert(stacked.end(), bot.begin(), bot.end());
  pv::FrameText t;
  t.room = "Cuma akşamı";
  t.replay_line = "Tekrar · 26 Kas 20:35";
  t.names = {"tkn", "sinan", "ARDA", "Bade", "", "", "", ""};
  t.rounds = 5;
  // bare + Filtresiz: the 3.1 picture
  {
    pv::Renderer r(false, DisplayFilter::Standard, t, fonts, 0);
    CHECK(r.width() == 1024 && r.height() == 1536);
    std::vector<uint8_t> px(size_t(1024) * 1536 * 4);
    r.render(stacked.data(), nullptr, px.data(), 1024 * 4);
    bool same = true;
    for (int y = 0; y < 1536; y += 3)
      for (int x = 0; x < 1024; x += 5) {
        uint32_t v;
        std::memcpy(&v, &px[(size_t(y) * 1024 + size_t(x)) * 4], 4);
        same = same && v == (stacked[size_t(y / 4) * 256 + size_t(x / 4)] | 0xFF000000u);
      }
    CHECK(same);
  }
  // A1
  pv::Renderer r(true, DisplayFilter::Xbrz, t, fonts, 3);
  CHECK(r.width() == 1920 && r.height() == 1080);
  CHECK(r.fonts_ok());
  if (!r.fonts_ok()) std::printf("  fonts: %s\n", r.fonts_error().c_str());
  pv::PanelState st;
  st.players = 4;
  st.round = 3;
  st.clock_s = 134;
  for (int s = 0; s < 4; ++s) st.seat[size_t(s)].present = true, st.seat[size_t(s)].name = t.names[size_t(s)];
  st.seat[1].wins = 2;
  st.seat[2].dead = true;
  st.seat[3].key = true;
  std::vector<uint8_t> px(size_t(1920) * 1080 * 4, 0);
  r.render(stacked.data(), &st, px.data(), 1920 * 4);
  auto at = [&](int x, int y) {
    uint32_t v;
    std::memcpy(&v, &px[(size_t(y) * 1920 + size_t(x)) * 4], 4);
    return v;
  };
  // the DS rect = the filtered screens
  std::vector<uint32_t> ft(size_t(704) * 528), fb(size_t(704) * 528);
  pv::filter_screen(DisplayFilter::Xbrz, top.data(), 704, 528, ft.data(), 704, 0, 528, pv::kFramedDsX);
  pv::filter_screen(DisplayFilter::Xbrz, bot.data(), 704, 528, fb.data(), 704, 0, 528, pv::kFramedDsX);
  bool ds = true;
  for (int y = 0; y < 528; ++y)
    for (int x = 0; x < 704; ++x)
      ds = ds && at(pv::kFramedDsX + x, pv::kFramedDsY + y) == ft[size_t(y) * 704 + size_t(x)] &&
           at(pv::kFramedDsX + x, pv::kFramedDsY + 528 + y) == fb[size_t(y) * 704 + size_t(x)];
  CHECK(ds);
  // the app's colours (ui/theme.h): the background, a panel's inside, a row's fill
  CHECK(at(5, 5) == word_of(ui::col::kBg));
  CHECK(at(1900, 1075) == word_of(ui::col::kBg));
  CHECK(at(300, 1030) == over(ui::col::kPanel, ui::col::kBg));       // left panel, under the rows
  CHECK(at(1500, 900) == over(ui::col::kPanel, ui::col::kBg));       // right panel, between the mode line and the date
  CHECK(at(64 + 300, 150 + 4) == word_of(ui::col::kRow));            // row 1, top edge band (no text)
  CHECK(at(608 - 3, 300) == word_of(ui::col::kPanelBorder));         // the screens' frame line
  // the dot of seat 0 (P1 white) and seat 2 (P3 red, eliminated: dimmed)
  CHECK(at(64 + 46, 150 + 46 - 12) == word_of(ui::kPlayer[0]));
  CHECK(at(64 + 46, 150 + 2 * 108 + 46 - 12) != word_of(ui::kPlayer[2]));
  // texts: white pixels in "Oyuncular", gold in "3 / 5", the key row's gold edge
  int white = 0, gold = 0;
  for (int y = 76; y < 118; ++y)
    for (int x = 76; x < 300; ++x) white += at(x, y) == 0xFFFFFFFFu;
  for (int y = 480; y < 545; ++y)
    for (int x = 1388; x < 1700; ++x) gold += at(x, y) == word_of(ui::col::kAccent);
  CHECK(white > 200);
  CHECK(gold > 200);
  CHECK(at(64 + 240, 150 + 3 * 108 + 1) != word_of(ui::col::kRow));   // the carrier's row is gold-edged
  // the panel layer is cached: the same state draws the same pixels; another clock second changes only the clock
  std::vector<uint8_t> px2(px.size(), 0);
  r.render(stacked.data(), &st, px2.data(), 1920 * 4);
  CHECK(px == px2);
  st.clock_s = 135;
  r.render(stacked.data(), &st, px2.data(), 1920 * 4);
  size_t changed = 0, outside = 0;
  for (int y = 0; y < 1080; ++y)
    for (int x = 0; x < 1920; ++x) {
      const size_t i = (size_t(y) * 1920 + size_t(x)) * 4;
      if (std::memcmp(&px[i], &px2[i], 4) != 0) {
        ++changed;
        if (!(x >= 1388 && x < 1880 && y >= 640 && y < 740)) ++outside;
      }
    }
  CHECK(changed > 0 && outside == 0);
  // English texts with no names, no rounds known: still drawn, nothing outside the canvas
  pv::FrameText e;
  e.players = "Players";
  pv::Renderer r2(true, DisplayFilter::Crt, e, fonts, 0);
  pv::PanelState es;
  r2.render(stacked.data(), &es, px2.data(), 1920 * 4);
  CHECK(r2.fonts_ok());
  // missing fonts: the frame is still drawn
  pv::Renderer r3(true, DisplayFilter::Standard, t, "/nonexistent-fonts", 0);
  CHECK(!r3.fonts_ok());
  r3.render(stacked.data(), &st, px2.data(), 1920 * 4);
  CHECK(std::memcmp(&px2[(size_t(5) * 1920 + 5) * 4], &px[(size_t(5) * 1920 + 5) * 4], 4) == 0);
}

void tracker() {
  pv::FrameText t;
  t.names = {"Ayşe", "", "", "Mert", "", "", "", ""};
  t.seat_map = true;
  t.rounds = 3;
  pv::PanelTracker k(t);
  CHECK(k.state()->seat[0].present && k.state()->seat[3].present && !k.state()->seat[1].present);   // before the game: the named seats
  UiRamSnapshot ram;
  UiKarne kar;
  ram.valid = true;
  ram.n_players = 4;
  for (int s = 0; s < 4; ++s) ram.slot[size_t(s)].valid = true;
  ram.slot[0].kind = RamKind::Cpu;   // a named seat of a seat-mapped recording is that player's (KARNE-CPU)
  ram.slot[1].kind = RamKind::Cpu;
  kar.game = 1;
  kar.n_players = 4;
  k.update(ram, kar, 1, 1500);
  auto s1 = k.state();
  CHECK(s1->players == 4 && s1->round == 1 && s1->clock_s == 1);
  CHECK(s1->seat[0].name == "Ayşe" && !s1->seat[0].cpu);
  CHECK(s1->seat[1].name == "CPU" && s1->seat[1].cpu);
  CHECK(s1->seat[2].name == "P3");
  CHECK(s1->seat[3].name == "Mert");
  CHECK(!s1->seat[4].present);
  // unchanged input: the same object
  k.update(ram, kar, 1, 1900);
  CHECK(k.state() == s1);
  // eliminated in the battle; not between rounds; the CPU name stays
  ram.slot[2].alive = false;
  k.update(ram, kar, 1, 2000);
  CHECK(k.state()->seat[2].dead);
  UiRamSnapshot menus;   // not a battle frame
  k.update(menus, kar, 1, 2100);
  CHECK(!k.state()->seat[2].dead && k.state()->seat[1].name == "CPU" && k.state()->players == 4);
  // [3.7 Z-FILM] (H-498) a computer played the named seat until somebody took it: "CPU" once ten reads in a row say so, the name when he is there
  pv::PanelTracker h(t);
  ram.slot[3].kind = RamKind::Cpu;
  for (int i = 0; i < 9; ++i) h.update(ram, kar, 1, 2000);
  CHECK(h.state()->seat[3].name == "Mert" && h.state()->seat[1].name == "CPU");
  h.update(ram, kar, 1, 2000);
  CHECK(h.state()->seat[3].name == "CPU" && h.state()->seat[3].cpu);
  ram.slot[3].kind = RamKind::Human;
  h.update(ram, kar, 1, 2000);
  ram.slot[3].kind = RamKind::Cpu;
  h.update(ram, kar, 1, 2000);
  ram.slot[3].kind = RamKind::Human;
  for (int i = 0; i < 10; ++i) h.update(ram, kar, 1, 2000);
  CHECK(h.state()->seat[3].name == "Mert" && !h.state()->seat[3].cpu);
  // the key carrier
  kar.key_mode = true;
  kar.round_open = true;
  kar.key_holders = 1u << 3;
  k.update(ram, kar, 1, 2200);
  CHECK(k.state()->seat[3].key && !k.state()->seat[0].key && k.state()->mode == 2);
  kar.round_open = false;
  k.update(ram, kar, 1, 2300);
  CHECK(!k.state()->seat[3].key);
  // wins: each closed round of this game once (key = game << 8 | rounds), a draw counts for nobody, an undecided round neither
  kar.results[0] = UiBahisResult{uint16_t(1u << 8 | 0), uint8_t(1u << 3), true};
  kar.results_total = 1;
  k.update(ram, kar, 2, 60000);
  CHECK(k.state()->seat[3].wins == 1 && k.state()->round == 2 && k.state()->clock_s == 60);
  kar.results[1] = UiBahisResult{uint16_t(1u << 8 | 1), 0, true};   // a draw
  kar.results[2] = UiBahisResult{uint16_t(1u << 8 | 2), uint8_t(1u << 0), false};   // cut short
  kar.results_total = 3;
  k.update(ram, kar, 3, 61000);
  k.update(ram, kar, 3, 61100);   // read twice: counted once
  CHECK(k.state()->seat[3].wins == 1 && k.state()->seat[0].wins == 0);
  kar.results[3] = UiBahisResult{uint16_t(1u << 8 | 3), uint8_t((1u << 0) | (1u << 3)), true};   // two winners (teams)
  kar.results_total = 4;
  k.update(ram, kar, 3, 62000);
  CHECK(k.state()->seat[3].wins == 2 && k.state()->seat[0].wins == 1);
  // a ring overrun (a stall): only the last 8 are there; a new game starts from zero
  kar.game = 2;
  kar.results_total = 5;
  kar.results[4] = UiBahisResult{uint16_t(2u << 8 | 0), uint8_t(1u << 1), true};
  k.update(ram, kar, 4, 63000);
  CHECK(k.state()->seat[3].wins == 0 && k.state()->seat[1].wins == 1);
  // teams
  ram.teams.on = true;
  k.update(ram, kar, 4, 63000);
  CHECK(k.state()->mode == 1);
  // no seat map: the RAM kind names a named seat "CPU" (overlay.cpp seat_name)
  pv::FrameText t2 = t;
  t2.seat_map = false;
  pv::PanelTracker k2(t2);
  ram.teams.on = false;
  k2.update(ram, kar, 1, 0);
  CHECK(k2.state()->seat[0].name == "CPU");
}

void workers() {
  pv::Workers w(3);
  CHECK(w.size() == 4);
  for (int round = 0; round < 500; ++round) {
    std::vector<int> hit(13, 0);
    w.run(13, [&](int i) { hit[size_t(i)] += 1; });
    bool ok = true;
    for (int v : hit) ok = ok && v == 1;
    CHECK(ok);
    if (!ok) break;
  }
}

}  // namespace

// --shot FONTS OUT.png [en]: an A1 frame of a made-up 8-player round with the synthetic screens (the layout check; no game art)
// --crops FONTS DIR: the synthetic screen's middle, 4x enlarged, with each filter at A1's x2.75 (the filter comparison)
int shots(int argc, char** argv) {
  const std::string mode = argv[1], fonts = argv[2], out = argv[3];
  const std::vector<uint32_t> top = screen(2), bot = screen(5);
  std::vector<uint32_t> stacked(top);
  stacked.insert(stacked.end(), bot.begin(), bot.end());
  auto rgba_of = [](const std::vector<uint8_t>& bgra) {
    std::vector<uint8_t> o(bgra.size());
    for (size_t i = 0; i < bgra.size(); i += 4) o[i] = bgra[i + 2], o[i + 1] = bgra[i + 1], o[i + 2] = bgra[i], o[i + 3] = 255;
    return o;
  };
  if (mode == "--shot") {
    const bool en = argc >= 5 && std::string(argv[4]) == "en";
    pv::FrameText t;
    if (en) {
      t.players = "Players", t.room_label = "Room", t.round_label = "Round", t.clock_label = "Time", t.eliminated = "out";
      t.mode_battle = "Battle", t.players_fmt = "{n} players", t.replay_line = "Replay · 26 Nov 20:35";
    } else {
      t.replay_line = "Tekrar · 26 Kas 20:35";
    }
    t.room = "Cuma akşamı";
    t.names = {"tkn", "sinan", "ARDA", "Bade", "Sena", "", "", "Bomber8"};
    t.rounds = 5;
    pv::PanelState st;
    st.players = 8, st.round = 3, st.clock_s = 134;
    const int wins[8] = {2, 1, 0, 1, 3, 0, 0, 1};
    for (int s = 0; s < 8; ++s) {
      pv::SeatView& v = st.seat[size_t(s)];
      v.present = true, v.wins = uint16_t(wins[s]);
      v.name = t.names[size_t(s)].empty() ? "CPU" : t.names[size_t(s)];
    }
    st.seat[6].dead = true;
    st.seat[4].key = true;
    pv::Renderer r(true, DisplayFilter::Xbrz, t, fonts, 3);
    std::vector<uint8_t> px(size_t(1920) * 1080 * 4);
    r.render(stacked.data(), &st, px.data(), 1920 * 4);
    return host::write_png_rgba(out, 1920, 1080, rgba_of(px).data()) ? 0 : 1;
  }
  const DisplayFilter all[4] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
  const char* names[4] = {"filtresiz", "xbrz", "crt", "hqx"};
  for (int i = 0; i < 4; ++i) {
    std::vector<uint32_t> f(size_t(704) * 528);
    pv::filter_screen(all[i], top.data(), 704, 528, f.data(), 704, 0, 528, pv::kFramedDsX);
    const int cx = 250, cy = 150, cw = 180, ch = 120, z = 3;
    std::vector<uint8_t> o(size_t(cw * z) * size_t(ch * z) * 4);
    for (int y = 0; y < ch * z; ++y)
      for (int x = 0; x < cw * z; ++x) {
        const uint32_t v = f[size_t(cy + y / z) * 704 + size_t(cx + x / z)];
        uint8_t* p = &o[(size_t(y) * size_t(cw * z) + size_t(x)) * 4];
        p[0] = uint8_t(v >> 16), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v), p[3] = 255;
      }
    if (!host::write_png_rgba(out + "/synthetic_" + names[i] + ".png", cw * z, ch * z, o.data())) return 1;
  }
  return 0;
}

// [3.7 P-VIDEO1] the captions of a video of marked moments: the card stays off the two game screens (framed) and inside the picture, the letters stay
// big enough for a phone, a long text wraps and shrinks before anything is cut, the fade is even, and the arrow has a glyph
void captions(const char* fonts) {
  struct T {
    const char *title, *names;
  };
  const T texts[] = {{"Tur 3 \xC2\xB7 Çoklu öldürme", "Ali \xE2\x86\x92 Veli, Can"},
                     {"Round 3 \xC2\xB7 Multi-kill", "Ali \xE2\x86\x92 Veli, Can"},
                     {"Tur 12 \xC2\xB7 Tekme düellosu (6) + Çifte ölüm", "Ali, Veli"},
                     {"Tur 2 \xC2\xB7 Hırsız yakalandı", ""},
                     {"Tur 10 \xC2\xB7 Tekme kombosu + Çoklu öldürme + Son saniyede kaçış", "Ali \xE2\x86\x92 Veli, Can \xC2\xB7 Uzunisimli \xE2\x86\x92 Ali, Ayşegül, Ğüzide"}};
  for (const bool framed : {true, false}) {
    pv::CaptionPainter p(framed, fonts);
    CHECK(p.fonts_ok());
    const int w = framed ? 1920 : 1024, h = framed ? 1080 : 1536;
    const size_t stride = size_t(w) * 4;
    for (const T& t : texts) {
      const pv::CaptionText c{t.title, t.names};
      const pv::CaptionBox b = p.box(c);
      CHECK(b.x >= 0 && b.y >= 0 && b.x + b.w <= w && b.y + b.h <= h && b.w > 0 && b.h > 0);
      if (framed) CHECK(b.x >= 608 + 704 && b.y >= 740 && b.y <= 780);   // right of the DS screens, under the clock, over the whole mode line
      else CHECK(std::abs(b.y + b.h / 2 - 768) <= 1 && b.h <= 300);   // centred on the seam of the two screens
      CHECK(p.whole(c));
      CHECK(p.title_em(c) >= (framed ? 26.0f : 34.0f));
      std::vector<uint32_t> a(size_t(w) * h, 0xFF336699u), half = a;
      p.draw(c, 1.0f, reinterpret_cast<uint8_t*>(a.data()), stride);
      p.draw(c, 0.5f, reinterpret_cast<uint8_t*>(half.data()), stride);
      // [3.7 Q-CILA2 YAZI-USTUSTE] framed: at a half only the empty panel is there, before it only the panel's own lines, after it only the card
      const uint32_t panel = half[size_t(b.y + b.h / 2) * size_t(w) + size_t(b.x + b.w / 2)];
      size_t outside = 0, ink = 0, uneven = 0;
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
          if (framed && x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
            if (half[size_t(y) * w + x] != panel) ++uneven;
            const uint32_t v = a[size_t(y) * w + x];
            if (((v >> 8) & 0xFF) > 190 && ((v >> 16) & 0xFF) > 190) ++ink;
            continue;
          }
          const uint32_t v = a[size_t(y) * w + x], m = half[size_t(y) * w + x];
          const bool in = x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
          if (!in && (v != 0xFF336699u || m != 0xFF336699u)) ++outside;
          if (in && ((v >> 8) & 0xFF) > 190 && ((v >> 16) & 0xFF) > 190) ++ink;
          for (int sh = 0; sh <= 16; sh += 8) {
            const int full = int((v >> sh) & 0xFF), base = int((0xFF336699u >> sh) & 0xFF), mid = int((m >> sh) & 0xFF);
            if (std::abs(mid - (full + base) / 2) > 3) ++uneven;
          }
        }
      CHECK(outside == 0);
      CHECK(ink > 1500);
      CHECK(uneven == 0);
      if (framed) {   // a quarter and three quarters: the mean of the empty panel and the picture before / the card
        std::vector<uint32_t> q1(size_t(w) * h, 0xFF336699u), q3 = q1;
        p.draw(c, 0.25f, reinterpret_cast<uint8_t*>(q1.data()), stride);
        p.draw(c, 0.75f, reinterpret_cast<uint8_t*>(q3.data()), stride);
        size_t off = 0;
        for (int y = b.y; y < b.y + b.h; ++y)
          for (int x = b.x; x < b.x + b.w; ++x)
            for (int sh = 0; sh <= 16; sh += 8) {
              const size_t i = size_t(y) * size_t(w) + size_t(x);
              const auto ch = [&](uint32_t v) { return int((v >> sh) & 0xFF); };
              if (std::abs(ch(q1[i]) - (ch(0xFF336699u) + ch(panel)) / 2) > 3 || std::abs(ch(q3[i]) - (ch(a[i]) + ch(panel)) / 2) > 3) ++off;
            }
        CHECK(off == 0);
      }
    }
    CHECK(p.title_em({texts[0].title, texts[0].names}) >= (framed ? 34.0f : 50.0f));   // an ordinary caption: big
    // far too long: the last line says so, the card still fits
    std::string huge;
    for (int i = 0; i < 60; ++i) huge += "Uzunisimli ";
    const pv::CaptionBox b = p.box({texts[0].title, huge});
    CHECK(!p.whole({texts[0].title, huge}) && b.y >= 0 && b.y + b.h <= h && (!framed || b.y >= 740));
  }
}

// [3.7 P-VIDEO2] «Kalite: Yüksek»: the same layout at twice the size, the screens filtered at x5.5, the letters drawn at that size (not the Normal
// picture enlarged); the bare picture 6x; the caption at the place it has at Normal
void high(const char* fonts) {
  const std::vector<uint32_t> top = screen(2), bot = screen(5);
  std::vector<uint32_t> stacked(top);
  stacked.insert(stacked.end(), bot.begin(), bot.end());
  pv::FrameText t;
  t.room = "Cuma akşamı";
  t.replay_line = "Tekrar · 26 Kas 20:35";
  t.names = {"tkn", "sinan", "ARDA", "Bade", "", "", "", ""};
  t.rounds = 5;
  pv::PanelState st;
  st.players = 4, st.round = 3, st.clock_s = 134;
  for (int s = 0; s < 4; ++s) st.seat[size_t(s)].present = true, st.seat[size_t(s)].name = t.names[size_t(s)];
  st.seat[1].wins = 2, st.seat[2].dead = true, st.seat[3].key = true;
  pv::Renderer n(true, DisplayFilter::Xbrz, t, fonts, 3), h(true, DisplayFilter::Xbrz, t, fonts, 3, true);
  CHECK(h.width() == 3840 && h.height() == 2160);
  std::vector<uint32_t> a(size_t(1920) * 1080), b(size_t(3840) * 2160);
  n.render(stacked.data(), &st, reinterpret_cast<uint8_t*>(a.data()), 1920 * 4);
  h.render(stacked.data(), &st, reinterpret_cast<uint8_t*>(b.data()), 3840 * 4);
  std::vector<uint32_t> ft(size_t(1408) * 1056);
  pv::filter_screen(DisplayFilter::Xbrz, bot.data(), 1408, 1056, ft.data(), 1408, 0, 1056, pv::kFramedDsX * 2);
  bool ds = true;
  for (int y = 0; y < 1056; ++y)
    for (int x = 0; x < 1408; ++x) ds = ds && b[size_t(pv::kFramedDsY * 2 + 1056 + y) * 3840 + size_t(pv::kFramedDsX * 2 + x)] == ft[size_t(y) * 1408 + size_t(x)];
  CHECK(ds);
  const auto lum = [](uint32_t v) { return int(((v >> 16) & 0xFF) * 2 + ((v >> 8) & 0xFF) * 5 + (v & 0xFF)) / 8; };
  // the panels: every 2x2 block's mean is near the Normal pixel (the same layout) ...
  double err = 0;
  size_t cells = 0, flat = 0, ink = 0;
  for (int y = 0; y < 1080; ++y)
    for (int x = 0; x < 1920; ++x) {
      if (x >= 604 && x < 1316) continue;
      const uint32_t* q = &b[size_t(2 * y) * 3840 + size_t(2 * x)];
      const int v[4] = {lum(q[0]), lum(q[1]), lum(q[3840]), lum(q[3841])}, o = lum(a[size_t(y) * 1920 + size_t(x)]);
      err += std::abs((v[0] + v[1] + v[2] + v[3]) / 4 - o), ++cells;
      if (o > 40 && o < 200) ++ink, flat += v[0] == v[1] && v[0] == v[2] && v[0] == v[3];
    }
  std::printf("high: panel difference %.2f levels, %zu of %zu edge blocks flat\n", err / double(cells), flat, ink);
  CHECK(err / double(cells) < 2.0);
  CHECK(ink > 5000 && flat < ink * 9 / 10);   // ... but not that pixel four times
  // the bare picture: 6x, nearest without a filter; xBRZ's own pixels with it (factor 6, no resampling)
  pv::Renderer r(false, DisplayFilter::Standard, t, fonts, 0, true);
  CHECK(r.width() == 1536 && r.height() == 2304);
  std::vector<uint32_t> c(size_t(1536) * 2304);
  r.render(stacked.data(), nullptr, reinterpret_cast<uint8_t*>(c.data()), 1536 * 4);
  bool same = true;
  for (int y = 0; y < 2304; ++y)
    for (int x = 0; x < 1536; ++x) same = same && c[size_t(y) * 1536 + size_t(x)] == (stacked[size_t(y / 6) * 256 + size_t(x / 6)] | 0xFF000000u);
  CHECK(same);
  CHECK(pv::filter_factor(DisplayFilter::Xbrz, 1536, 1152) == 6);
  // the captions
  for (const bool framed : {true, false}) {
    pv::CaptionPainter p(framed, fonts), q(framed, fonts, true);
    const pv::CaptionText ct{"Tur 5 \xC2\xB7 Beleşçi", "Ali"};
    const pv::CaptionBox x = p.box(ct), y = q.box(ct);
    CHECK(x.x == y.x && x.y == y.y && x.w == y.w && x.h == y.h && p.title_em(ct) == q.title_em(ct));
    const int w = framed ? 3840 : 1536, hh = framed ? 2160 : 2304;
    const double u = framed ? 2.0 : 1.5;
    for (float al : {1.0f, 0.5f}) {
      std::vector<uint32_t> px(size_t(w) * size_t(hh), 0xFF336699u);
      q.draw(ct, al, reinterpret_cast<uint8_t*>(px.data()), size_t(w) * 4);
      size_t outside = 0, in = 0;
      for (int j = 0; j < hh; ++j)
        for (int i = 0; i < w; ++i) {
          if (px[size_t(j) * size_t(w) + size_t(i)] == 0xFF336699u) continue;
          const bool inside = i >= int(x.x * u) && i < int((x.x + x.w) * u) + 1 && j >= int(x.y * u) && j < int((x.y + x.h) * u) + 1;
          ++(inside ? in : outside);
        }
      CHECK(outside == 0 && in > size_t(x.w) * size_t(x.h));
    }
  }
}

// [3.7 Z-FILM] the commentator's bubble: inside the game picture in both corners, both films and both qualities; the longest lines the protocol allows
// (45 letters), wide names and one endless word fit in at most three lines, no letter is lost; an even fade; a line with a letter the font has not is refused
const char* const kSpoken[] = {"Veli'ye kargo var. Gönderen: ALİ.",
                               "Oldu.",
                               "Ğüzide kapıyı açtı, Şükrü'yü içeri almadı işte",   // 45
                               "WWWWWWWWWW gave MMMMMMMMMM the wrong bomb. Ha",
                               "MWMWMWMWMW, WMWMWMWMWM'ye bomba bıraktı: hop!",
                               "Aliaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                               "Delivery for Veli. Sender: Ali."};
void bubbles(const char* fonts) {
  for (const bool framed : {true, false})
    for (const bool high : {false, true}) {
      pv::BubblePainter p(framed, fonts, high);
      CHECK(p.fonts_ok());
      const int w = framed ? (high ? 3840 : 1920) : (high ? 1536 : 1024), h = framed ? (high ? 2160 : 1080) : (high ? 2304 : 1536);
      const double u = framed ? (high ? 2.0 : 1.0) : (high ? 1.5 : 1.0);
      const pv::CaptionBox g = pv::screens_box(framed, high);
      for (const char* text : kSpoken)
        for (const bool upper : {false, true}) {
          const pv::BubbleText t{text, upper};
          const pv::CaptionBox b = p.box(t);
          CHECK(p.can(text) && p.lines(t) >= 1 && p.lines(t) <= 3 && p.em(t) >= (framed ? 22.0f : 30.0f));
          CHECK(p.whole(t) == (std::strchr(text, ' ') != nullptr || std::strlen(text) < 10));
          CHECK(b.x * u >= g.x && b.y * u >= g.y && (b.x + b.w) * u <= g.x + g.w + 0.01 && (b.y + b.h) * u <= g.y + g.h + 0.01);   // over the game picture only
          CHECK(upper ? (b.y + b.h) * u < g.y + g.h * 0.25 : b.y * u > g.y + g.h * 0.75);
          std::vector<uint32_t> a(size_t(w) * size_t(h), 0xFF336699u), half = a;
          p.draw(t, 1.0f, reinterpret_cast<uint8_t*>(a.data()), size_t(w) * 4);
          p.draw(t, 0.5f, reinterpret_cast<uint8_t*>(half.data()), size_t(w) * 4);
          size_t outside = 0, uneven = 0, white = 0, ink = 0, red = 0;
          for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
              const uint32_t v = a[size_t(y) * size_t(w) + size_t(x)], m = half[size_t(y) * size_t(w) + size_t(x)];
              const bool in = x >= int(b.x * u) && x <= int((b.x + b.w) * u) && y >= int(b.y * u) && y <= int((b.y + b.h) * u);
              if (!in) outside += v != 0xFF336699u || m != 0xFF336699u;
              white += v == 0xFFFFFFFFu, ink += v == 0xFF11163Au, red += v == 0xFFE83E2Au;
              for (int sh = 0; sh <= 16; sh += 8) uneven += std::abs(int((m >> sh) & 0xFF) - (int((v >> sh) & 0xFF) + int((0xFF336699u >> sh) & 0xFF)) / 2) > 2;
            }
          CHECK(outside == 0 && uneven == 0 && white > 5000 * u * u && ink > 1000 * u * u && red > 1000 * u * u);
        }
      CHECK(p.em({kSpoken[0], false}) >= (framed ? 36.0f : 50.0f));   // an ordinary line: big
      CHECK(!p.can("ボン geldi") && !p.can("") && p.can("“Ali” – 3… «Ğ»"));
      const pv::CaptionBox x = p.box({kSpoken[2], true});
      pv::BubblePainter n(framed, fonts, !high);
      const pv::CaptionBox y = n.box({kSpoken[2], true});
      CHECK(x.x == y.x && x.y == y.y && x.w == y.w && x.h == y.h);   // the same layout in both qualities
    }
}
// [3.7 Z-ANAHTAR] a player speaks (rulings 464-466): his name on a yellow tag at the bubble's upper edge. Inside the game picture in both corners, the longest
// names too (cut with "…"); the bubble's lines stay what they are; without a speaker the picture is the one of before
const char* const kSpeakers[] = {"Ali", "bilgisayar", "the computer", "Ğüzide-ŞÖÇ", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"};
void speakers(const char* fonts) {
  for (const bool framed : {true, false})
    for (const bool high : {false, true}) {
      pv::BubblePainter p(framed, fonts, high);
      const int w = framed ? (high ? 3840 : 1920) : (high ? 1536 : 1024), h = framed ? (high ? 2160 : 1080) : (high ? 2304 : 1536);
      const double u = framed ? (high ? 2.0 : 1.0) : (high ? 1.5 : 1.0);
      const pv::CaptionBox g = pv::screens_box(framed, high);
      const auto gold = [&](const pv::BubbleText& t, int* outside) {
        std::vector<uint32_t> a(size_t(w) * size_t(h), 0xFF336699u);
        const pv::CaptionBox b = p.box(t);
        p.draw(t, 1.0f, reinterpret_cast<uint8_t*>(a.data()), size_t(w) * 4);
        int n = 0;
        for (int y = 0; y < h; ++y)
          for (int x = 0; x < w; ++x) {
            const uint32_t v = a[size_t(y) * size_t(w) + size_t(x)];
            if (x < int(b.x * u) || x > int((b.x + b.w) * u) || y < int(b.y * u) || y > int((b.y + b.h) * u)) *outside += v != 0xFF336699u;
            n += ((v >> 16) & 0xFF) > 230 && ((v >> 8) & 0xFF) > 170 && ((v >> 8) & 0xFF) < 230 && (v & 0xFF) < 90;
          }
        return n;
      };
      for (const char* text : {kSpoken[0], kSpoken[2], kSpoken[1]})
        for (const bool upper : {false, true}) {
          int outside = 0;
          const int none = gold({text, upper, ""}, &outside);
          for (const char* who : kSpeakers) {
            const pv::BubbleText t{text, upper, who};
            const pv::CaptionBox b = p.box(t);
            CHECK(p.can_name(who) && p.lines(t) == p.lines({text, upper, ""}) && p.em(t) == p.em({text, upper, ""}));
            CHECK(b.x * u >= g.x && b.y * u >= g.y && (b.x + b.w) * u <= g.x + g.w + 0.01 && (b.y + b.h) * u <= g.y + g.h + 0.01);
            CHECK(gold(t, &outside) - none > 600 * u * u);
          }
          CHECK(outside == 0);
        }
      CHECK(!p.can_name("") && !p.can_name("ボン"));
    }
}
// `--bubbles FONTS DIR`: every line in both corners of both films, for the eye
int bubble_shots(const char* fonts, const std::string& dir) {
  int n = 0;
  for (const bool framed : {true, false}) {
    pv::BubblePainter p(framed, fonts);
    const int w = framed ? 1920 : 1024, h = framed ? 1080 : 1536;
    for (const char* text : kSpoken) {
      std::vector<uint32_t> a(size_t(w) * size_t(h), 0xFF4A7050u);
      p.draw({text, false, kSpeakers[n % 5]}, 1.0f, reinterpret_cast<uint8_t*>(a.data()), size_t(w) * 4);
      p.draw({text, true, n % 2 ? "Ali" : ""}, 1.0f, reinterpret_cast<uint8_t*>(a.data()), size_t(w) * 4);
      std::FILE* f = std::fopen((dir + "/" + (framed ? "c" : "y") + std::to_string(n++) + ".ppm").c_str(), "wb");
      if (!f) return 1;
      std::fprintf(f, "P6 %d %d 255\n", w, h);
      for (uint32_t v : a) std::fputc(int(v >> 16) & 0xFF, f), std::fputc(int(v >> 8) & 0xFF, f), std::fputc(int(v) & 0xFF, f);
      std::fclose(f);
    }
  }
  return 0;
}

int main(int argc, char** argv) {
  if (argc >= 4 && std::string(argv[1]) == "--bubbles") return bubble_shots(argv[2], argv[3]);
  if (argc >= 4 && (std::string(argv[1]) == "--shot" || std::string(argv[1]) == "--crops")) return shots(argc, argv);
  const char* fonts = argc >= 2 ? argv[1] : "assets/fonts";
  filters();
  crt_levels();   // [3.7 Y-CRT]
  frame(fonts);
  captions(fonts);   // [3.7 P-VIDEO1]
  high(fonts);   // [3.7 P-VIDEO2]
  bubbles(fonts);   // [3.7 Z-FILM]
  speakers(fonts);  // [3.7 Z-ANAHTAR]
  tracker();
  workers();
  std::printf(g_fail == 0 ? "OK %d checks\n" : "FAILED %d of %d checks\n", g_fail == 0 ? g_checks : g_fail, g_checks);
  return g_fail == 0 ? 0 : 1;
}
