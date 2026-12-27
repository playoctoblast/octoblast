// app20/tests/app_tests/test_mui2.cpp -- [MUI-2] the touch controller's rules that live in app/ and ui/: the mode setting (persisted,
// default file byte-identical), the three modes in the geometry (Otomatik / Hep açık / Kapalı), the one pad rule, the controller
// layout of ui/touch_pad.h (numbers per layout), ruling 175 (a phone's Party has no extra local player: the tablet rule only).
#include <cmath>
#include <string>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/touch_pad.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class M2Platform final : public PlatformServices {
 public:
  double t = 50.0;
  Os os() const override { return Os::Android; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

UiFrameInput frame(int w, int h, float dpi, TouchMode m, int pads, MatchKind kind = MatchKind::Room) {
  UiFrameInput in;
  in.platform.kind = PlatformKind::Android;
  in.window.fb_w = w;
  in.window.fb_h = h;
  in.window.dpi_scale = dpi;
  in.settings.touch_mode = m;
  in.input.pads_connected = pads;
  in.match.kind = kind;
  in.state = AppState::Match;
  return in;
}

}  // namespace

TEST(mui2_setting_defaults_roundtrip_and_old_files) {
  Settings s;
  CHECK_EQ(s.touch_mode, 0);
  CHECK(s.touch_haptic);
  const std::string json = settings_to_json(s);
  CHECK(json.find("touch_") == std::string::npos);   // not written while default: a default settings file stays byte-identical
  UiSettings u;
  CHECK(u.touch_mode == TouchMode::Auto && u.touch_haptic);
  Settings w;
  w.touch_mode = 2;
  w.touch_haptic = false;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(w), back, &err));
  CHECK_EQ(back.touch_mode, 2);
  CHECK(!back.touch_haptic);
  w.touch_mode = 1;
  w.touch_haptic = true;
  CHECK(settings_from_json(settings_to_json(w), back, &err));
  CHECK_EQ(back.touch_mode, 1);
  CHECK(back.touch_haptic);
  // an old file and a broken value keep the defaults, the rest of the file is read
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Bomber7\"}", old, &err));
  CHECK_EQ(old.touch_mode, 0);
  Settings bad;
  CHECK(settings_from_json("{\"touch_mode\": 7, \"touch_haptic\": \"yes\", \"player_name\": \"Ayşe\"}", bad, &err));
  CHECK_EQ(bad.touch_mode, 0);
  CHECK(bad.touch_haptic);
  CHECK_EQ(bad.player_name, std::string("Ayşe"));
}

TEST(mui2_actions_through_the_machine) {
  test::Scratch dir("mui2-machine");
  M2Platform plat;
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::Android;
  cfg.base_dir = dir.dir.u8string();
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
  AppServices svc;
  svc.platform = &plat;
  AppMachine m(cfg, svc);
  CHECK(m.snapshot().settings.touch_mode == TouchMode::Auto);
  m.apply(make_action(UiActionKind::SetTouchMode, {}, 1));
  CHECK(m.snapshot().settings.touch_mode == TouchMode::Always);
  m.apply(make_action(UiActionKind::SetTouchMode, {}, 2));
  CHECK(m.snapshot().settings.touch_mode == TouchMode::Off);
  m.apply(make_action(UiActionKind::SetTouchMode, {}, 9));   // clamped
  CHECK(m.snapshot().settings.touch_mode == TouchMode::Off);
  m.apply(make_action(UiActionKind::SetTouchHaptic, {}, 0));
  CHECK(!m.snapshot().settings.touch_haptic);
  Settings stored;
  std::string err;
  CHECK(load_settings((dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK_EQ(stored.touch_mode, 2);
  CHECK(!stored.touch_haptic);
}

TEST(mui2_three_modes_decide_the_controller_and_the_picture) {
  // Otomatik: the controller is there until a pad connects (the pad is P1, the picture takes the freed area)
  UiFrameInput a0 = frame(360, 800, 1.0f, TouchMode::Auto, 0);
  UiFrameInput a1 = frame(360, 800, 1.0f, TouchMode::Auto, 1);
  CHECK(!ui_pad_plays_p1(a0));
  CHECK(ui_pad_plays_p1(a1));
  const UiMobileGeom g0 = ui_match_geom(a0), g1 = ui_match_geom(a1);
  CHECK(g0.touch.w > 0 && g1.touch.w == 0);
  CHECK(g1.ds.h >= g0.ds.h);
  // Hep açık: the controller stays whatever pads there are
  UiFrameInput h0 = frame(360, 800, 1.0f, TouchMode::Always, 0), h2 = frame(360, 800, 1.0f, TouchMode::Always, 2);
  CHECK(!ui_pad_plays_p1(h0) && !ui_pad_plays_p1(h2));
  CHECK(ui_match_geom(h2).touch.w > 0);
  CHECK(ui_match_geom(h2).ds.h == g0.ds.h);   // the same picture as without a pad
  // Kapalı: never, pad or not; the picture fills the area
  UiFrameInput k0 = frame(360, 800, 1.0f, TouchMode::Off, 0);
  CHECK(ui_pad_plays_p1(k0));
  const UiMobileGeom gk = ui_match_geom(k0);
  CHECK(gk.touch.w == 0 && gk.ds.h == g1.ds.h && gk.ds.y == g1.ds.y);   // exactly the picture of a pad
  // landscape: the bands empty with a pad / Kapalı, full otherwise
  CHECK(ui_match_geom(frame(800, 360, 1.0f, TouchMode::Auto, 0)).touch_left.w > 0);
  CHECK(ui_match_geom(frame(800, 360, 1.0f, TouchMode::Auto, 1)).touch_left.w == 0);
  CHECK(ui_match_geom(frame(800, 360, 1.0f, TouchMode::Off, 0)).touch_right.w == 0);
  CHECK(ui_match_geom(frame(800, 360, 1.0f, TouchMode::Always, 3)).touch_right.w > 0);
  // a replay has no controller in any mode (its bar takes the area)
  CHECK(!ui_pad_plays_p1(frame(360, 800, 1.0f, TouchMode::Off, 0, MatchKind::Replay)));
  // ruling 450: a pad takes P1 in Party Mode on a tablet as on a phone (Otomatik), unless touch holds P1 (UiInputInfo::touch_p1)
  CHECK(ui_pad_plays_p1(frame(800, 1280, 1.0f, TouchMode::Auto, 2, MatchKind::Party)));
  CHECK(ui_pad_plays_p1(frame(360, 800, 1.0f, TouchMode::Auto, 1, MatchKind::Party)));
  CHECK(ui_pad_plays_p1_for(TouchMode::Auto, 1, false, MatchKind::Room));
  CHECK(!ui_pad_plays_p1_for(TouchMode::Auto, 1, true, MatchKind::Party));
  CHECK(ui_pad_plays_p1_for(TouchMode::Off, 1, true, MatchKind::Party) && !ui_pad_plays_p1_for(TouchMode::Always, 1, false, MatchKind::Party));
}

TEST(mui2_controller_layout_numbers) {
  // phone portrait 360x800 (layout A): the approved drawing, numbers in px = pt
  {
    const UiMobileGeom g = mobile_match_geom(360, 800, 1.0f, false);
    const TouchLayout L = touch_layout(g, true);
    CHECK(L.any && L.n_area == 1);
    CHECK(std::fabs(L.k - 1.0f) < 0.001f);
    CHECK(std::fabs(L.stick.r - 63.6f) < 0.01f);   // [DPAD-SIZE] 1.2 x 53 (the others are where they were; the stick's rules: test_dpadsize.cpp)
    CHECK(std::fabs(L.btn[size_t(TouchBtn::Bomb)].r - 46.0f) < 0.01f);
    CHECK(std::fabs(L.btn[size_t(TouchBtn::Bomb)].cx - 306.0f) < 0.6f);
    CHECK(std::fabs(L.btn[size_t(TouchBtn::Stop)].r - 31.0f) < 0.01f);
    CHECK(L.btn[size_t(TouchBtn::Talk)].shown);
    CHECK(L.btn[size_t(TouchBtn::Y)].cx > L.btn[size_t(TouchBtn::R)].cx && L.btn[size_t(TouchBtn::R)].cx > L.btn[size_t(TouchBtn::L)].cx);   // L R Y left to right
    CHECK(!touch_layout(g, false).btn[size_t(TouchBtn::Talk)].shown);   // no voice on this device: the talk button is not drawn (its place stays)
    CHECK(touch_hit(touch_layout(g, false), L.btn[size_t(TouchBtn::Talk)].cx, L.btn[size_t(TouchBtn::Talk)].cy).kind == TouchHitKind::None);
  }
  // phone landscape 800x360 (C): bands 280 pt wide, right band 296 pt high, k = 1
  {
    const UiMobileGeom g = mobile_match_geom(800, 360, 1.0f, false);
    const TouchLayout L = touch_layout(g, true);
    CHECK(L.any && L.n_area == 2);
    CHECK(std::fabs(L.k - 1.0f) < 0.001f);
    const UiMobileGeomRect r = g.touch_right;
    CHECK(std::fabs(L.btn[size_t(TouchBtn::Bomb)].cx - float(r.x + r.w - 60)) < 0.01f);
    CHECK(std::fabs(L.btn[size_t(TouchBtn::Bomb)].cy - float(r.y + r.h - 56)) < 0.01f);
    CHECK(std::fabs(L.stick.r - 72.0f) < 0.01f);   // [DPAD-SIZE] 1.2 x 60, its left edge where it was: centre 0.4 w + 12
    CHECK(std::fabs(L.stick.cx - (float(g.touch_left.x) + 0.4f * float(g.touch_left.w) + 12.0f)) < 0.01f);
    // the topmost button is 164 pt over the band's bottom, i.e. y 196 in the window: under the notice cards' column (they start at 64)
    float top = 1e9f;
    for (const TouchDisc& d : L.btn) top = std::min(top, d.cy - d.r);
    CHECK(std::fabs(top - 196.0f) < 0.6f);
  }
  // size and place follow the screen, not the finger: the same window in another density is the same drawing in dp
  {
    const TouchLayout a = touch_layout(mobile_match_geom(800, 360, 1.0f, false), true);
    const TouchLayout b = touch_layout(mobile_match_geom(1600, 720, 2.0f, false), true);
    CHECK(std::fabs(a.btn[size_t(TouchBtn::Bomb)].r * 2.0f - b.btn[size_t(TouchBtn::Bomb)].r) < 0.5f);
    CHECK(std::fabs(a.btn[size_t(TouchBtn::Bomb)].cx * 2.0f - b.btn[size_t(TouchBtn::Bomb)].cx) < 1.0f);
  }
  // no controller: nothing to hit
  const TouchLayout none = touch_layout(mobile_match_geom(800, 360, 1.0f, true), true);
  CHECK(!none.any);
  CHECK(touch_hit(none, 100, 100).kind == TouchHitKind::None);
}

// [AND-FIX1] the stick's output is an 8-way digital pad: exact 45 degree sectors, a dead zone, hysteresis on the radius and on the angle.
// (The numbers and why: ui/touch_pad.h, docs/v35/AND-FIX1.md. The router that feeds the result to the DS d-pad is host/desktop/touch_pad_input.cpp.)
TEST(and_fix1_touch_stick_8way) {
  for (const bool portrait : {false, true}) {
    const UiMobileGeom g = portrait ? mobile_match_geom(360, 800, 1.0f, false) : mobile_match_geom(800, 360, 1.0f, false);
    const TouchLayout L = touch_layout(g, true);
    CHECK(L.any && L.stick.r > 0);
    const float R = L.stick.r;
    const auto at = [&](float deg, float rad_in_R, uint8_t prev) {
      const float a = deg * 3.14159265f / 180.0f;   // 0 = east, 90 = south (screen y grows downwards)
      return touch_stick_dirs(L, std::cos(a) * rad_in_R * R, std::sin(a) * rad_in_R * R, prev);
    };
    const uint8_t E = kStickRight, SE = kStickRight | kStickDown, S = kStickDown, SW = kStickLeft | kStickDown, W = kStickLeft,
                  NW = kStickLeft | kStickUp, N = kStickUp, NE = kStickRight | kStickUp;
    const uint8_t want[8] = {E, SE, S, SW, W, NW, N, NE};
    // all 8 sectors, in the middle and 20 degrees either side of the middle, at the knob's full travel and far outside the ring
    for (int i = 0; i < 8; ++i)
      for (const float off : {-20.0f, 0.0f, 20.0f})
        for (const float rad : {0.55f, 1.0f, 1.4f}) CHECK(at(45.0f * float(i) + off, rad, 0) == want[i]);
    // the dead zone: nothing below the press radius (0.45 R) from rest, in any direction; a tremor of 0.18 R (1.5 mm) makes nothing
    for (int d = 0; d < 360; d += 5) {
      CHECK(at(float(d), 0.44f, 0) == 0);
      CHECK(at(float(d), 0.18f, 0) == 0);
    }
    CHECK(touch_stick_dirs(L, 0, 0, 0) == 0 && touch_stick_dirs(L, 0, 0, E) == 0);
    CHECK(at(0, 0.46f, 0) == E);
    // hysteresis on the radius: held, a direction stays down to 0.33 R and is released below it; a finger that never pressed stays neutral
    CHECK(at(0, 0.40f, E) == E && at(0, 0.34f, E) == E && at(0, 0.32f, E) == 0);
    CHECK(at(0, 0.40f, 0) == 0);
    CHECK(at(90, 0.34f, S) == S && at(45, 0.34f, SE) == SE && at(45, 0.32f, SE) == 0);
    // the borders with nothing held: the nearest sector (22.5 degrees is the border E | SE)
    CHECK(at(22.0f, 1.0f, 0) == E && at(23.0f, 1.0f, 0) == SE);
    CHECK(at(-22.0f, 1.0f, 0) == E && at(-23.0f, 1.0f, 0) == NE);
    CHECK(at(67.0f, 1.0f, 0) == SE && at(68.0f, 1.0f, 0) == S);
    CHECK(at(337.0f, 1.0f, 0) == NE && at(338.0f, 1.0f, 0) == E);   // the wrap through 360
    // hysteresis on the angle, both ways (7 degrees): from E the border to SE is crossed at 29.5 degrees, back from SE to E at 15.5
    CHECK(at(25.0f, 1.0f, E) == E && at(29.0f, 1.0f, E) == E && at(30.0f, 1.0f, E) == SE);
    CHECK(at(20.0f, 1.0f, SE) == SE && at(16.0f, 1.0f, SE) == SE && at(15.0f, 1.0f, SE) == E);
    CHECK(at(-25.0f, 1.0f, E) == E && at(-30.0f, 1.0f, E) == NE && at(-16.0f, 1.0f, NE) == NE && at(-15.0f, 1.0f, NE) == E);
    // a finger resting on a border does not flicker: wiggles of +-4 degrees around any of the 8 borders keep what was held
    for (int i = 0; i < 8; ++i) {
      for (const uint8_t start : {want[i], want[(i + 1) & 7]}) {
        uint8_t cur = start;
        for (int k = 0; k < 40; ++k) cur = at(45.0f * float(i) + 22.5f + ((k & 1) ? 4.0f : -4.0f), 1.0f, cur);
        CHECK(cur == start);
      }
    }
    // a thumb that turns slowly through the whole circle walks the 8 sectors in order, never an illegal state (Up|Down, Left|Right)
    {
      uint8_t cur = 0, last = 0;
      int changes = 0;
      for (int d = 0; d <= 360; ++d) {
        cur = at(float(d), 1.0f, cur);
        CHECK(!((cur & kStickUp) && (cur & kStickDown)) && !((cur & kStickLeft) && (cur & kStickRight)));
        if (cur != last) ++changes, last = cur;
      }
      CHECK(changes == 9);   // E SE S SW W NW N NE, then E again at 360
    }
    // back to the centre from any held direction: neutral (the finger lifting is the router's business: finger_up clears the keys)
    for (int i = 0; i < 8; ++i) CHECK(touch_stick_dirs(L, 0.0f, 0.0f, want[i]) == 0);
    // the bits the router sends: a diagonal is two d-pad keys
    CHECK(SE == (kStickRight | kStickDown) && NW == (kStickLeft | kStickUp));
  }
}
