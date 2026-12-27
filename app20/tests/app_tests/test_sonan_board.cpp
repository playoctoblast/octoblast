// app20/tests/app_tests/test_sonan_board.cpp -- [3.5 SONAN-DAR] the Son An board's arrangement for narrow layouts (phones, portrait,
// narrow windows; ui/sonan/board_geom.h). Pure functions: no window, no ImGui frame, no ROM. The board's panel never covers the strip
// or the touch controller, every size of the acceptance list gets tiles for 1..8 clips that fit, the tiles keep slot order, and a window
// that changes size or turns round in the middle of a round gives a valid arrangement at every step (the recorder itself does not look
// at the layout at all: sonan.cpp's active_for takes the switch only; the resize and rotation run of ui_host checks that end to end).
#include <algorithm>
#include <cmath>
#include <vector>

#include "test_main.h"
#include "ui/sonan/board_geom.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::ui::sonan;

namespace {

struct Size {
  int w, h;
  bool pad;
  bool mobile;   // a mobile window (phone / tablet): the strip and the touch controller of ui_match_geom exist
};

// the legend's height at the panel's width: the TR text is 105 characters of about 6.3 points at 12 pt
float legend_height(float inner_w) {
  const float chars_per_line = std::max(8.0f, (inner_w - 6) / 6.3f);
  const int lines = int(std::ceil(105.0f / chars_per_line));
  return float(lines) * 16.0f;
}

struct Case {
  BoardRect area;
  BoardGrid grid;
  float head = 56, extra = 0, legend_h = 0;
};

// the panel of a window as overlay.cpp computes it (design points; dpi 1 and a window of at most 1280x800 give 1 pixel per point)
Case make_case(const Size& s, int n, float extra) {
  Case k;
  const UiMobileGeom g = mobile_match_geom(s.w, s.h, 1.0f, s.pad);
  BoardRect ds{float(g.ds.x), float(g.ds.y), float(g.ds.x + g.ds.w), float(g.ds.y + g.ds.h)};
  const bool portrait = s.mobile && g.portrait;
  const float strip_y1 = float(g.strip.y + g.strip.h);
  k.area = narrow_board_area(portrait, strip_y1, g.touch.h > 0 ? float(g.touch.y) : 0.0f, ds, float(s.w), float(s.h));
  if (!s.mobile) {   // overlay.cpp layout_for, the narrow strips of a desktop window
    const float side_l = ds.x0, side_r = float(s.w) - ds.x1, side = std::min(side_l, side_r);
    const float sw = std::clamp(side - 8, 40.0f, 64.0f);
    const float left_x1 = std::max(4.0f, side_l * 0.5f - sw * 0.5f) + sw;
    const float right_x0 = std::min(float(s.w) - 4 - sw, ds.x1 + side_r * 0.5f - sw * 0.5f);
    k.area = clear_of_strips(k.area, left_x1, right_x0);
  }
  k.extra = extra;
  k.legend_h = legend_height(k.area.w() - 2 * kPad) + 8;
  k.grid = narrow_grid(k.area.w(), k.area.h(), n, k.head, k.legend_h, extra > 0 ? extra + 8 : 0.0f);
  return k;
}

const Size kSizes[] = {
    {360, 800, false, true},    // phone portrait
    {360, 800, true, true},     // ... with a pad playing P1 (no controller)
    {412, 915, false, true},    // phone portrait, larger
    {500, 800, false, false},   // a narrow desktop window
    {800, 1280, false, true},   // tablet portrait
    {800, 360, false, true},    // phone landscape
    {915, 412, false, true},    // phone landscape, larger
    {960, 720, false, false},   // the narrow desktop window of the 3.5 list
    {800, 600, false, false},   // a narrow tablet / desktop landscape window
};

}  // namespace

TEST(sonan_board_panel_never_covers_the_strip_or_the_touch_controller) {
  for (const Size& s : kSizes) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, 1.0f, s.pad);
    const Case k = make_case(s, 8, 0);
    CHECK(k.area.w() > 0 && k.area.h() > 0);
    CHECK(k.area.x0 >= 0 && k.area.y0 >= 0 && k.area.x1 <= float(s.w) + 0.5f && k.area.y1 <= float(s.h) + 0.5f);
    if (s.mobile && g.portrait) {
      CHECK(k.area.y0 >= float(g.strip.y + g.strip.h) - 0.5f);                     // under the strip
      if (g.touch.h > 0) CHECK(k.area.y1 <= float(g.touch.y) + 0.5f);              // above the controller
      CHECK_EQ(int(k.area.w()), s.w);                                               // the full width
    } else {
      CHECK_EQ(int(k.area.x0), g.ds.x);                                             // the picture's rectangle (landscape / narrow window)
      CHECK_EQ(int(k.area.x1), g.ds.x + g.ds.w);
    }
    // never over a touch rectangle of the landscape bands either
    for (const UiMobileGeomRect* r : {&g.touch_left, &g.touch_right, &g.strip_left, &g.strip_right}) {
      if (r->w <= 0 || r->h <= 0) continue;
      const bool hit_x = k.area.x0 < float(r->x + r->w) && float(r->x) < k.area.x1;
      const bool hit_y = k.area.y0 < float(r->y + r->h) && float(r->y) < k.area.y1;
      if (s.mobile && !g.portrait) CHECK(!(hit_x && hit_y));
    }
  }
}

TEST(sonan_board_every_acceptance_size_fits_one_to_eight_clips) {
  for (const Size& s : kSizes) {
    for (int n = 1; n <= 8; ++n) {
      for (float extra : {0.0f, 64.0f}) {   // without and with a notice card (the countdown / reminder)
        const Case k = make_case(s, n, extra);
        const BoardGrid& g = k.grid;
        CHECK(g.cols >= 1 && g.cols <= 4);
        CHECK(g.cols * g.rows >= n);
        CHECK(g.tile >= kMinTile);
        const float gw = float(g.cols) * g.tile + float(g.cols - 1) * g.gap;
        CHECK(gw <= k.area.w() - 2 * kPad + 0.5f);
        // the block fits the panel unless the tile sits on its floor (a panel too small for anything better)
        const float used = k.head + grid_height(g) + (g.legend ? k.legend_h : 0.0f) + (extra > 0 ? extra + 8 : 0.0f) + kPad;
        if (g.tile > kMinTile + 0.5f) CHECK(used <= k.area.h() + 0.5f);
        // the text scale stays in its range and follows the tile
        CHECK(g.k >= kMinScale && g.k <= 1.0f);
      }
    }
  }
}

TEST(sonan_board_tiles_are_big_enough_to_read_on_phones) {
  // the owner's sizes (portrait): 8 clips, with the countdown card shown
  // (a landscape layout has a free band beside the picture for the notice cards, so the board carries none there: extra 0)
  struct Want {
    Size s;
    float extra;
    float min_tile;
  };
  const Want want[] = {{{360, 800, false, true}, 64, 90},  {{412, 915, false, true}, 64, 110}, {{500, 800, false, false}, 64, 100},
                       {{800, 1280, false, true}, 64, 170}, {{960, 720, false, false}, 0, 140}, {{800, 360, false, true}, 0, 60},
                       {{915, 412, false, true}, 0, 60}};
  for (const Want& w : want) {
    const Case k = make_case(w.s, 8, w.extra);
    CHECK(k.grid.tile >= w.min_tile);
  }
  // fewer clips never get smaller tiles than more clips
  for (const Size& s : kSizes) {
    float prev = 1e9f;
    for (int n = 1; n <= 8; ++n) {
      const float t = make_case(s, n, 0).grid.tile;
      CHECK(t <= prev + 0.5f);
      prev = t;
    }
  }
}

TEST(sonan_board_tiles_keep_slot_order_row_by_row_and_do_not_overlap) {
  for (const Size& s : kSizes) {
    for (int n = 1; n <= 8; ++n) {
      const Case k = make_case(s, n, 0);
      std::vector<float> xs(static_cast<size_t>(n));
      std::vector<float> ys(static_cast<size_t>(n));
      for (int i = 0; i < n; ++i) grid_tile_origin(k.grid, k.area.cx(), k.area.y0 + k.head, i, &xs[size_t(i)], &ys[size_t(i)]);
      for (int i = 0; i < n; ++i) {
        CHECK(xs[size_t(i)] >= k.area.x0 + kPad - 0.5f);
        CHECK(xs[size_t(i)] + k.grid.tile <= k.area.x1 - kPad + 0.5f);
        if (i > 0) {
          const bool same_row = ys[size_t(i)] == ys[size_t(i - 1)];
          if (same_row) CHECK(xs[size_t(i)] >= xs[size_t(i - 1)] + k.grid.tile - 0.01f);   // left to right
          else CHECK(ys[size_t(i)] >= ys[size_t(i - 1)] + k.grid.tile + k.grid.label - 0.01f);   // the next row starts under the label row
        }
      }
    }
  }
}

TEST(sonan_board_a_resize_or_rotation_mid_round_gives_a_valid_arrangement_at_every_step) {
  // one round's worth of windows: portrait phone -> landscape (rotation) -> a desktop-sized window -> portrait again, 8 and then 2 clips
  const Size path[] = {{360, 800, false, true}, {800, 360, false, true}, {960, 720, false, false}, {412, 915, false, true}, {800, 1280, false, true}, {360, 800, true, true}};
  for (int n : {8, 2, 1}) {
    for (const Size& s : path) {
      const Case k = make_case(s, n, 0);
      CHECK(k.grid.tile >= kMinTile);
      CHECK(k.grid.cols * k.grid.rows >= n);
      CHECK(std::isfinite(k.grid.tile) && std::isfinite(k.grid.gap) && std::isfinite(k.grid.label));
    }
  }
  // degenerate windows never divide by zero or give a negative tile (an arrangement is still returned; nothing is drawn outside the panel)
  for (float side : {0.0f, 10.0f, 60.0f, 100.0f}) {
    const BoardGrid g = narrow_grid(side, side, 8, 56, 40, 64);
    CHECK(g.tile >= kMinTile && std::isfinite(g.tile));
  }
  const BoardRect none = narrow_board_area(true, 56, 0, BoardRect{}, 0, 0);
  CHECK(std::isfinite(none.w()) && std::isfinite(none.h()));
}

TEST(sonan_board_the_legend_is_dropped_only_when_it_costs_the_tiles_much) {
  // phone landscape 800x360: the picture's strip is 240 wide, the legend would take 5-6 lines; the tiles stay >= 56 either way
  const Case a = make_case({800, 360, false, true}, 8, 0);
  CHECK(a.grid.tile >= 56);
  // roomy panels keep it
  CHECK(make_case({412, 915, false, true}, 8, 0).grid.legend);
  CHECK(make_case({800, 1280, false, true}, 8, 0).grid.legend);
}

TEST(sonan_board_a_desktop_window_with_no_side_room_keeps_clear_of_the_strips) {
  // 500x800: the picture fills the window; the dots column (left) and the menu button strip (right) lie over its edges
  const BoardRect ds{0, 25, 500, 775};
  const BoardRect a = clear_of_strips(ds, 44, 456);
  CHECK(a.x0 >= 50 - 0.01f && a.x1 <= 450 + 0.01f);
  // 960x720: the strips lie in the side areas, left of x 240 and right of x 720: nothing changes
  const BoardRect b = clear_of_strips(BoardRect{240, 0, 720, 720}, 152, 808);
  CHECK(b.x0 == 240 && b.x1 == 720);
  // a degenerate overlap never inverts the rectangle
  const BoardRect c = clear_of_strips(BoardRect{0, 0, 40, 40}, 60, 10);
  CHECK(c.x1 >= c.x0);
}
