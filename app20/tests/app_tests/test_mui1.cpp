// app20/tests/app_tests/test_mui1.cpp -- [MUI-1] the mobile match geometry (strip, DS picture, touch controller's reserved rectangle),
// the size classes and the "a pad plays player 1" rule. Pure functions of ui_input.h / ui/theme.h; no window, no ImGui frame.
#include <cstdlib>

#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {

bool inside(const UiMobileGeomRect& a, int fb_w, int fb_h) { return a.x >= 0 && a.y >= 0 && a.x + a.w <= fb_w && a.y + a.h <= fb_h; }
bool overlap(const UiMobileGeomRect& a, const UiMobileGeomRect& b) {
  return a.w > 0 && a.h > 0 && b.w > 0 && b.h > 0 && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
struct Win {
  int w, h;
  float dpi;
};

}  // namespace

TEST(mui1_portrait_phone_geometry_360x800) {
  const UiMobileGeom g = mobile_match_geom(360, 800, 1.0f, false);
  CHECK(g.portrait);
  CHECK_EQ(g.strip.h, 56);
  CHECK_EQ(g.strip.w, 360);
  CHECK_EQ(g.touch.h, 176);   // round(0.22 * 800)
  CHECK_EQ(g.touch.y, 800 - 176);
  CHECK_EQ(g.ds.w, 360);      // as wide as the window
  CHECK_EQ(g.ds.h, 540);      // 2:3
  CHECK_EQ(g.ds.x, 0);
  CHECK(g.ds.y >= g.strip.h);
  CHECK(g.ds.y + g.ds.h <= g.touch.y);
}

TEST(mui1_pad_for_player_one_frees_the_touch_area_and_recentres_the_picture) {
  const UiMobileGeom g = mobile_match_geom(360, 800, 1.0f, true);
  CHECK_EQ(g.touch.w, 0);
  CHECK_EQ(g.touch_left.w, 0);
  CHECK_EQ(g.touch_right.w, 0);
  CHECK_EQ(g.ds.w, 360);
  CHECK_EQ(g.ds.h, 540);
  // centred in the whole area under the strip (56..800)
  CHECK_EQ(g.ds.y, 56 + (744 - 540) / 2);
  // a short screen: the picture grows into the freed controller area (width-limited it would not, height-limited it does)
  const UiMobileGeom a = mobile_match_geom(360, 640, 1.0f, false);
  const UiMobileGeom b = mobile_match_geom(360, 640, 1.0f, true);
  CHECK(b.ds.w > a.ds.w);
  CHECK(b.ds.w <= 360);
}

TEST(mui1_geometry_invariants_on_every_acceptance_size) {
  const Win sizes[] = {{360, 800, 1}, {412, 915, 1}, {800, 1280, 1}, {800, 360, 1}, {915, 412, 1}, {1280, 800, 1}, {1080, 2400, 3}, {1600, 2560, 2}};
  for (const Win& s : sizes) {
    for (int pad = 0; pad < 2; ++pad) {
      const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, pad != 0);
      CHECK(inside(g.ds, s.w, s.h));
      CHECK(inside(g.strip, s.w, s.h));
      CHECK(inside(g.touch, s.w, s.h));
      CHECK(inside(g.touch_left, s.w, s.h));
      CHECK(inside(g.touch_right, s.w, s.h));
      CHECK(!overlap(g.ds, g.strip));
      CHECK(!overlap(g.ds, g.touch));
      CHECK(!overlap(g.ds, g.touch_left));
      CHECK(!overlap(g.ds, g.touch_right));
      CHECK(g.ds.w * 3 - g.ds.h * 2 >= -2 && g.ds.w * 3 - g.ds.h * 2 <= 2);   // 2:3 (integer rounding)
      CHECK(g.ds.w > 0);
      if (pad) {
        CHECK_EQ(g.touch.w, 0);
        CHECK_EQ(g.touch_left.w + g.touch_right.w, 0);
      } else if (g.portrait) {
        CHECK(g.touch.h >= int(150.0f * g.px_per_pt) - 1);
        CHECK(g.touch.h <= int(300.0f * g.px_per_pt) + 1);
      } else {
        CHECK(g.touch_left.w > 0 && g.touch_right.w > 0);
      }
    }
  }
}

// [MUI-1B] phone landscape: the top strip parts sit above the touch bands, so the bands hold the controller and nothing else.
TEST(mui1b_phone_landscape_touch_bands_start_under_the_strip) {
  for (const Win& s : {Win{800, 360, 1}, Win{915, 412, 1}, Win{1640, 720, 2}, Win{2400, 1080, 3}}) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const float px = g.px_per_pt;
    CHECK(!g.portrait);
    CHECK_EQ(g.strip.w, 0);   // the picture lies in the middle of the full-width band: only the two side parts exist
    CHECK_EQ(g.strip_left.x, 0);
    CHECK_EQ(g.strip_left.w, g.ds.x);
    CHECK_EQ(g.strip_right.x, g.ds.x + g.ds.w);
    CHECK_EQ(g.strip_right.x + g.strip_right.w, s.w);
    CHECK(std::abs(g.strip_left.h - int(100.0f * px + 0.5f)) <= 1);   // Adlar pill (y 8..56) + the one row of dots
    CHECK(std::abs(g.strip_right.h - int(64.0f * px + 0.5f)) <= 1);   // FPS badge + menu button; the toast starts under it
    CHECK_EQ(g.touch_left.y, g.strip_left.h);
    CHECK_EQ(g.touch_left.y + g.touch_left.h, s.h);
    CHECK_EQ(g.touch_right.y, g.strip_right.h);
    CHECK_EQ(g.touch_right.y + g.touch_right.h, s.h);
    CHECK(!overlap(g.touch_left, g.strip_left));
    CHECK(!overlap(g.touch_right, g.strip_right));
    CHECK(!overlap(g.ds, g.strip_left));
    CHECK(!overlap(g.ds, g.strip_right));
    CHECK(g.touch_left.h >= int(250.0f * px));    // room left for the stick
    CHECK(g.touch_right.h >= int(250.0f * px));
    // the dots row (8 seats at a 22 pt step, from x = 20) fits the left strip part
    CHECK(float(g.strip_left.w) / px >= 20.0f + 12.0f + 8 * 22.0f);
  }
}

TEST(mui1b_pad_player_one_keeps_the_strips_and_empties_the_bands) {
  const UiMobileGeom g = mobile_match_geom(800, 360, 1.0f, true);
  CHECK(g.strip_left.w > 0 && g.strip_right.w > 0);
  CHECK_EQ(g.touch_left.w + g.touch_right.w, 0);
}

TEST(mui1b_tablet_landscape_bands_are_the_bottom_250pt_only) {
  const UiMobileGeom g = mobile_match_geom(1280, 800, 1.0f, false);
  CHECK(!g.portrait);
  CHECK_EQ(g.strip_left.w + g.strip_right.w, 0);
  CHECK_EQ(g.touch_left.h, 250);
  CHECK_EQ(g.touch_left.y, 550);
  CHECK_EQ(g.touch_right.h, 250);
  CHECK_EQ(g.touch_left.x + g.touch_left.w, g.ds.x);
  CHECK_EQ(g.touch_right.x, g.ds.x + g.ds.w);
}

TEST(mui1b_no_strip_part_meets_a_touch_rectangle_on_any_size) {
  const Win sizes[] = {{360, 800, 1}, {412, 915, 1}, {800, 1280, 1}, {800, 360, 1}, {915, 412, 1}, {1280, 800, 1}, {1080, 2400, 3}, {1600, 2560, 2}, {1640, 720, 2}};
  for (const Win& s : sizes) {
    for (int pad = 0; pad < 2; ++pad) {
      const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, pad != 0);
      const UiMobileGeomRect* strips[] = {&g.strip, &g.strip_left, &g.strip_right};
      const UiMobileGeomRect* touch[] = {&g.touch, &g.touch_left, &g.touch_right};
      for (const UiMobileGeomRect* a : strips)
        for (const UiMobileGeomRect* b : touch) CHECK(!overlap(*a, *b));
    }
  }
}

TEST(mui1_landscape_keeps_the_desktop_picture_rule) {
  const UiMobileGeom g = mobile_match_geom(800, 360, 1.0f, false);
  CHECK(!g.portrait);
  const UiRect d = [] {
    UiMobileState& s = ui_mobile_state();
    const bool was = s.enabled;
    s.enabled = false;
    const UiRect r = default_ds_rect(800, 360);
    s.enabled = was;
    return r;
  }();
  CHECK_EQ(g.ds.x, d.x);
  CHECK_EQ(g.ds.y, d.y);
  CHECK_EQ(g.ds.w, d.w);
  CHECK_EQ(g.ds.h, d.h);
  CHECK_EQ(g.touch_left.x + g.touch_left.w, g.ds.x);
  CHECK_EQ(g.touch_right.x, g.ds.x + g.ds.w);
}

TEST(mui1_dpi_scales_the_geometry) {
  const UiMobileGeom a = mobile_match_geom(360, 800, 1.0f, false);
  const UiMobileGeom b = mobile_match_geom(1080, 2400, 3.0f, false);   // the same dp window at 3x
  CHECK(std::abs(b.ds.w - 3 * a.ds.w) <= 3);
  CHECK(std::abs(b.ds.h - 3 * a.ds.h) <= 3);
  CHECK(std::abs(b.strip.h - 3 * a.strip.h) <= 3);
  CHECK(std::abs(b.touch.h - 3 * a.touch.h) <= 3);
}

TEST(mui1_default_ds_rect_follows_the_mobile_switch_only_when_it_is_on) {
  UiMobileState& s = ui_mobile_state();
  const UiMobileState saved = s;
  s = UiMobileState{};
  const UiRect desk = default_ds_rect(360, 800);   // a portrait desktop window: the old rule, fitted by width, centred
  CHECK_EQ(desk.w, 360);
  CHECK_EQ(desk.h, 540);
  CHECK_EQ(desk.y, 130);
  s.enabled = true;
  s.dpi = 1.0f;
  s.pad = false;
  const UiRect mob = default_ds_rect(360, 800);
  CHECK_EQ(mob.w, 360);
  CHECK(mob.y != desk.y);
  s.pad = true;
  const UiRect mob_pad = default_ds_rect(360, 800);
  CHECK(mob_pad.y > mob.y - 1);
  s = saved;
}

TEST(mui1_size_classes) {
  CHECK(ui::mobile_class(360, 800, 1.0f) == ui::Mob::PhoneP);
  CHECK(ui::mobile_class(412, 915, 1.0f) == ui::Mob::PhoneP);
  CHECK(ui::mobile_class(800, 360, 1.0f) == ui::Mob::PhoneL);
  CHECK(ui::mobile_class(915, 412, 1.0f) == ui::Mob::PhoneL);
  CHECK(ui::mobile_class(800, 1280, 1.0f) == ui::Mob::TabletP);
  CHECK(ui::mobile_class(1280, 800, 1.0f) == ui::Mob::TabletL);
  CHECK(ui::mobile_class(1080, 2400, 3.0f) == ui::Mob::PhoneP);   // dp, not pixels
  CHECK(ui::mobile_class(1600, 2560, 2.0f) == ui::Mob::TabletP);
}

TEST(mui1_a_pad_plays_p1_rule) {
  UiFrameInput in;
  in.window.fb_w = 360, in.window.fb_h = 800, in.window.dpi_scale = 1.0f;
  in.platform.kind = PlatformKind::Android;
  in.input.pads_connected = 0;
  CHECK(!ui_pad_plays_p1(in));
  in.input.pads_connected = 1;
  CHECK(ui_pad_plays_p1(in));   // phone: a pad plays P1, the touch controller goes
  in.match.kind = MatchKind::Party;
  CHECK(ui_pad_plays_p1(in));   // a phone's Party is single player
  in.window.fb_w = 800, in.window.fb_h = 1280;
  CHECK(ui_pad_plays_p1(in));   // ruling 450: a tablet's too, the first pad is P1
  in.input.touch_p1 = true;
  CHECK(!ui_pad_plays_p1(in));  // ... unless no connected pad is P1's (the app says so)
  in.input.touch_p1 = false;
  in.match.kind = MatchKind::Room;
  CHECK(ui_pad_plays_p1(in));
  in.match.kind = MatchKind::Replay;
  CHECK(!ui_pad_plays_p1(in));  // a replay has no input: its bar takes the controller's area
  UiFrameInput none;
  none.platform.kind = PlatformKind::Mac;
  ui_mobile_sync(none);
  CHECK(!ui_mobile_state().enabled);
}
