// app20/ui/sonan/board_geom.h -- [3.5 SONAN-DAR] the Son An board's arrangement for narrow layouts (phones, portrait, any window with no
// side panels wide enough). Plain C++17, std only: the rules are checked ROM-free and ImGui-free in tests/app_tests/test_sonan_board.cpp.
//
// The wide board (sonan.cpp, draw_board_wide) takes both side panels; a narrow window has no such panels, so the narrow board is ONE
// panel laid over the DS picture's own area (the picture is not needed while the clips play: the round-end screen's marks and the
// countdown card are on the board). It never covers the strip (Adlar, menu button) nor the touch controller, so the game's A press (the
// round-end "OK") stays where it always was. Layouts:
//   * mobile portrait (phone or tablet): the free area between the strip's bottom edge and the touch controller's top edge, full width;
//     with a pad playing P1 (no controller) the free area runs to the window's bottom;
//   * everything else (phone landscape, a narrow desktop or tablet window): the DS picture's rectangle (2:3, centred).
// Inside the panel: a title row, the tiles in slot order (row by row) in the grid that gives the biggest tiles, the legend, the notice
// cards (countdown / reminder / toasts). All sizes in design points.
#pragma once

#include <algorithm>
#include <cmath>

namespace blt2::ui::sonan {

struct BoardRect {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  float w() const { return x1 - x0; }
  float h() const { return y1 - y0; }
  float cx() const { return 0.5f * (x0 + x1); }
};

// The panel's rectangle (see the top). `mobile_portrait`: Ctx::f.portrait() on a mobile window; strip_y1: the strip's bottom edge;
// touch_y0: the controller rectangle's top edge (<= 0 or >= win_h: no controller); ds: the DS picture; win_w/win_h: the window.
inline BoardRect narrow_board_area(bool mobile_portrait, float strip_y1, float touch_y0, const BoardRect& ds, float win_w, float win_h) {
  if (!mobile_portrait) return ds;
  BoardRect r;
  r.x0 = 0;
  r.x1 = win_w;
  r.y0 = strip_y1;
  r.y1 = (touch_y0 > strip_y1 && touch_y0 < win_h) ? touch_y0 : win_h;
  return r;
}

// A window with no room beside the picture (a portrait desktop window) lays the narrow layout's two strips (the players' dots, the menu
// button; overlay.cpp layout_for: x ranges left_x0..left_x1 and right_x0..right_x1) over the picture's edges: the panel keeps clear of them.
// A strip wholly outside the picture (960x720: the side areas) changes nothing.
inline BoardRect clear_of_strips(BoardRect r, float left_x1, float right_x0) {
  if (left_x1 > r.x0) r.x0 = left_x1 + 6;
  if (right_x0 < r.x1) r.x1 = right_x0 - 6;
  if (r.x1 < r.x0) r.x1 = r.x0;
  return r;
}

// the tile arrangement of a panel
struct BoardGrid {
  int cols = 1, rows = 1;
  float tile = 0;      // the picture's edge
  float label = 0;     // the row under a picture (colour dot, colour name, the OK mark)
  float gap = 0;       // between tiles (both ways)
  bool legend = true;  // the legend line fits under the grid (dropped when it would cost the tiles too much)
  float k = 1;         // scale of the tile's own text (badge, label): 1 at the wide board's size, down to kMinScale
};

constexpr float kPad = 12;            // panel margin
constexpr float kMinTile = 40;        // never smaller (the panel is then simply too small; nothing is drawn outside it)
constexpr float kMaxTile = 300;
constexpr float kMinScale = 0.6f;

inline float scale_for_tile(float tile) { return std::clamp(tile / 150.0f, kMinScale, 1.0f); }

// The biggest tiles for `n` clips (1..8) in a panel `w` x `h`: `head` = the title row, `legend_h` = the legend's height (0: none),
// `extra` = what the notice cards below take. Columns 1..4 are tried; the best one wins (ties: fewer columns). The legend is
// kept while it leaves tiles of >= 64 or >= 80 % of the ones without it.
// [3.6 D-SAHIP-CEVAP K9] `line`: the height (at scale 1) of a second label row under every tile (the death tile's "Vuran: <ad>" line); 0 = none
// (the label row is what it was)
inline BoardGrid narrow_grid(float w, float h, int n, float head, float legend_h, float extra, float line = 0) {
  n = std::clamp(n, 1, 8);
  auto solve = [&](bool with_legend) {
    BoardGrid best;
    float best_s = -1e9f;
    for (int cols = 1; cols <= std::min(4, n); ++cols) {
      const int rows = (n + cols - 1) / cols;
      // the label row and the gap shrink with the tiles: solve for the tile size with the full-size label first, then with its own
      float s = kMinTile, label = 26 + line, gap = 8;
      for (int it = 0; it < 3; ++it) {
        const float sw = (w - 2 * kPad - float(cols - 1) * gap) / float(cols);
        const float sh = (h - head - (with_legend ? legend_h : 0.0f) - extra - kPad - float(rows) * label - float(rows - 1) * gap) / float(rows);
        s = std::min({sw, sh, kMaxTile});
        const float k = scale_for_tile(s);
        label = 14 + 12 * k + line * k;   // 21.2 at the smallest scale, 26 at 1 (+ the killer line's row)
        gap = 5 + 3 * k;       // 6.8 .. 8
      }
      if (s > best_s + 0.5f) {
        best_s = s;
        best.cols = cols;
        best.rows = rows;
        best.label = label;
        best.gap = gap;
      }
    }
    best.tile = std::max(kMinTile, best_s);
    best.k = scale_for_tile(best.tile);
    best.legend = with_legend;
    return best;
  };
  const BoardGrid without = solve(false);
  if (legend_h <= 0) return without;
  const BoardGrid with = solve(true);
  return (with.tile >= 64.0f || with.tile >= 0.8f * without.tile) ? with : without;
}

// the n-th tile's top-left corner (x centred on `cx`, y from `y0`); slot order, row by row
inline void grid_tile_origin(const BoardGrid& g, float cx, float y0, int i, float* x, float* y) {
  const float gw = float(g.cols) * g.tile + float(g.cols - 1) * g.gap;
  const int col = i % g.cols, row = i / g.cols;
  *x = cx - gw * 0.5f + float(col) * (g.tile + g.gap);
  *y = y0 + float(row) * (g.tile + g.label + g.gap);
}

// height of the tile block
inline float grid_height(const BoardGrid& g) { return float(g.rows) * (g.tile + g.label) + float(g.rows - 1) * g.gap; }

}  // namespace blt2::ui::sonan
