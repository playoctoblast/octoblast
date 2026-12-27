// app20/tests/app_tests/test_tdpad.cpp -- [3.7 T-DPAD] the floating d-pad (rulings 358, 359; docs/v37/T-DPAD.md): the "Yön tuşu" setting
// (default Sabit, persisted only when Serbest, lenient), its action through the machine, and the pure floating-stick rules of
// ui/touch_pad.h (touch_float_*): the movement area, buttons first; [3.7 Q-CUBUK, ruling 460, docs/v37/Q-CUBUK.md] the ring opens under the finger, stands
// still inside its rim, is dragged by the overshoot only, never jumps; the upright tablet's buttons one gap apart; «kaydırma»; `touch tune`.
// The router (host/desktop/touch_pad_input.*) and the haptic tick are tested in host_tests (touch_router_floating).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/touch_pad.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class TdPlatform final : public PlatformServices {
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

TouchLayout layout_of(int w, int h, float dpi) {
  UiFrameInput in;
  in.platform.kind = PlatformKind::Android;
  in.window.fb_w = w;
  in.window.fb_h = h;
  in.window.dpi_scale = dpi;
  in.state = AppState::Match;
  in.match.kind = MatchKind::Room;
  return touch_layout(ui_match_geom(in), true);
}

struct Sz {
  int w, h;
  float dpi;
};
// phone portrait, tablet portrait, phone landscape, tablet landscape, a hi-dpi phone both ways
const Sz kSizes[] = {{360, 800, 1.0f}, {800, 1280, 1.0f}, {800, 360, 1.0f}, {1280, 800, 1.0f}, {1080, 2400, 3.0f}, {2400, 1080, 3.0f}};

// a point inside the zone, away from every button: the middle of the zone's rectangle
void zone_point(const TouchLayout& L, float* x, float* y) {
  const UiMobileGeomRect& a = L.area[0];
  const float w = L.n_area >= 2 ? float(a.w) : 0.5f * float(a.w);
  *x = float(a.x) + 0.4f * w;
  *y = float(a.y) + 0.5f * float(a.h);
}

}  // namespace

TEST(tdpad_setting_default_fixed_roundtrip_lenient) {
  Settings s;
  CHECK_EQ(s.touch_dpad, 0);   // ruling 359: the default stays the fixed d-pad
  CHECK(settings_to_json(s).find("touch_dpad") == std::string::npos);   // not written while default: a default file stays byte-identical
  UiSettings u;
  CHECK_EQ(u.touch_dpad, 0);
  Settings w;
  w.touch_dpad = 1;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(w), back, &err));
  CHECK_EQ(back.touch_dpad, 1);
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Bomber7\"}", old, &err));   // a 3.6 file: Sabit
  CHECK_EQ(old.touch_dpad, 0);
  for (const char* bad : {"{\"touch_dpad\": 2, \"player_name\": \"Ayşe\"}", "{\"touch_dpad\": -1}", "{\"touch_dpad\": \"Serbest\"}", "{\"touch_dpad\": true}"}) {
    Settings b;
    CHECK(settings_from_json(bad, b, &err));
    CHECK_EQ(b.touch_dpad, 0);
  }
  CHECK(UiActionKind::SetTouchDpad != UiActionKind::SetTouchHaptic);
  CHECK_EQ(std::string(to_string(UiActionKind::SetTouchDpad)), std::string("set_touch_dpad"));
}

TEST(tdpad_action_through_the_machine) {
  test::Scratch dir("tdpad-machine");
  TdPlatform plat;
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::Android;
  cfg.base_dir = dir.dir.u8string();
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
  AppServices svc;
  svc.platform = &plat;
  AppMachine m(cfg, svc);
  CHECK_EQ(m.snapshot().settings.touch_dpad, 0);
  m.apply(make_action(UiActionKind::SetTouchDpad, {}, 1));
  CHECK_EQ(m.snapshot().settings.touch_dpad, 1);
  CHECK_EQ(m.settings().touch_dpad, 1);
  Settings stored;
  std::string err;
  CHECK(load_settings((dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK_EQ(stored.touch_dpad, 1);
  m.apply(make_action(UiActionKind::SetTouchDpad, {}, 7));   // clamped
  CHECK_EQ(m.snapshot().settings.touch_dpad, 1);
  m.apply(make_action(UiActionKind::SetTouchDpad, {}, 0));
  CHECK_EQ(m.snapshot().settings.touch_dpad, 0);
  CHECK(load_settings((dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK_EQ(stored.touch_dpad, 0);
}

TEST(tdpad_zone_and_buttons_first) {
  for (const Sz& z : kSizes) {
    const TouchLayout L = layout_of(z.w, z.h, z.dpi);
    CHECK(L.any);
    if (!L.any) continue;
    // every button's centre is that button, never the stick (also the L button inside the portrait zone)
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      if (!L.btn[i].shown) continue;
      const TouchTarget t = touch_hit_float(L, L.btn[i].cx, L.btn[i].cy);
      CHECK(t.kind == TouchHitKind::Button && t.btn == int(i));
    }
    // the fixed ring's centre and the zone's middle are the stick
    CHECK(touch_hit_float(L, L.stick.cx, L.stick.cy).kind == TouchHitKind::Stick);
    float x = 0, y = 0;
    zone_point(L, &x, &y);
    CHECK(touch_hit_float(L, x, y).kind == TouchHitKind::Stick);
    // outside the controller's rectangles: nothing
    const UiMobileGeomRect& a = L.area[0];
    CHECK(touch_hit_float(L, float(a.x + a.w) + 1.0f, float(a.y) - 2.0f).kind == TouchHitKind::None || L.n_area >= 2);
    CHECK(!touch_float_zone(L, float(a.x) - 1.0f, float(a.y + 1)));
    if (L.n_area >= 2) {   // landscape: the right band is never the stick
      const UiMobileGeomRect& r = L.area[1];
      CHECK(!touch_float_zone(L, float(r.x) + 2.0f, float(r.y) + 2.0f));
    } else {               // portrait: the right half is never the stick
      CHECK(!touch_float_zone(L, float(a.x) + 0.75f * float(a.w), float(a.y) + 0.5f * float(a.h)));
      CHECK(touch_float_zone(L, float(a.x) + 0.25f * float(a.w), float(a.y) + 0.5f * float(a.h)));
    }
  }
}

// ---- [3.7 Q-CUBUK] ruling 460 ------------------------------------------------------------------------------------------------------------------
namespace {

struct Device {
  const char* name;
  int w, h;        // the window, upright, points
  float dpi, pt_per_mm;
};
// (the windows are the ones inside the safe area where that matters)
const Device kDevices[] = {{"iPhone 17", 402, 778, 3.0f, 6.037f},          {"iPhone SE", 375, 647, 2.0f, 6.417f},
                           {"Redmi A5", 423, 925, 1.7f, 6.299f},           {"iPad Air 11", 820, 1136, 2.0f, 5.197f},
                           {"iPad mini", 744, 1089, 2.0f, 6.417f},         {"iPad Pro 13", 1032, 1332, 2.0f, 5.197f},
                           {"Android tablet 10", 800, 1280, 1.5f, 5.9f},   {"Android tablet 7", 600, 1024, 2.0f, 6.3f}};

struct MmScope {   // the device's millimetres for this scope, the built-in tuning afterwards
  explicit MmScope(float v) { ui_mobile_state().pt_per_mm = v; }
  ~MmScope() { ui_mobile_state().pt_per_mm = 0, touch_tune() = TouchTune{}; }
};

TouchLayout device_layout(const Device& d, bool upright) {
  const int w = int(float(upright ? d.w : d.h) * d.dpi), h = int(float(upright ? d.h : d.w) * d.dpi);
  return touch_layout(mobile_match_geom(w, h, d.dpi, false), true);
}

float ring_gap(const TouchLayout& L, float x, float y, int i) { return std::hypot(x - L.btn[i].cx, y - L.btn[i].cy) - L.btn[i].r - L.fr; }

// the rule before ruling 460 (c38f1432): the pivot trails 0.7 R behind the finger and jumps to its other side after 0.3 R in another sector
struct OldStick {
  float px = 0, py = 0, kx = 0, ky = 0;
  uint8_t dirs = 0;
};
void old_move(const TouchLayout& L, OldStick* s, float x, float y) {
  const float R = L.stick.r, trail = 0.7f * R;
  if (s->dirs != 0) {
    const float wx = x - s->kx, wy = y - s->ky, wl = std::hypot(wx, wy);
    if (wl > 0) {
      if (touch_stick_dirs(L, wx * R / wl, wy * R / wl, s->dirs) == s->dirs) s->kx = x, s->ky = y;
      else if (wl >= 0.3f * R) s->px = x - wx / wl * trail, s->py = y - wy / wl * trail, s->kx = x, s->ky = y;
    }
  }
  float vx = x - s->px, vy = y - s->py, vl = std::hypot(vx, vy);
  if (vl > trail) s->px = x - vx / vl * trail, s->py = y - vy / vl * trail, vx = x - s->px, vy = y - s->py, vl = trail;
  const uint8_t nd = touch_stick_dirs(L, vx, vy, s->dirs);
  if (nd != 0 && s->dirs == 0 && vl > 0) s->px = x - vx / vl * trail, s->py = y - vy / vl * trail, s->kx = x, s->ky = y;
  else if (nd != s->dirs) s->kx = x, s->ky = y;
  s->dirs = nd;
}

// Two made-up strokes of a thumb that never lifts and turns back and forth, a point every 100 ms, in ring radii from the fixed ring's centre: a long
// sideways one and a shorter, slanted one. This way of playing is what made the ring jump under the old rule.
struct Stroke {
  float p[84][2];
  size_t n;
};
Stroke made_stroke(size_t n, float cx, float ax, float fx, float cy, float ay, float fy) {
  Stroke s{};
  s.n = n;
  for (size_t i = 0; i < n; ++i) s.p[i][0] = cx + ax * std::sin(fx * float(i)), s.p[i][1] = cy + ay * std::sin(fy * float(i));
  return s;
}

}  // namespace

TEST(qcubuk_directions_sixty_and_thirty_degrees) {
  auto at = [](float deg, float r, uint8_t prev) { return touch_float_dirs(std::cos(deg * 3.14159265f / 180) * r, std::sin(deg * 3.14159265f / 180) * r, prev); };
  for (int s = 0; s < 8; ++s) {
    const uint8_t me = touch_stick_bits_of_sector(s), next = touch_stick_bits_of_sector(s + 1), before = touch_stick_bits_of_sector(s + 7);
    const float mid = 45.0f * float(s), half = (s & 1) ? 15.0f : 30.0f;
    for (float f : {-0.97f, 0.0f, 0.97f}) CHECK_EQ(int(at(mid + f * half, 0.6f, 0)), int(me));
    CHECK_EQ(int(at(mid + half + 1, 0.6f, 0)), int(next));
    CHECK_EQ(int(at(mid - half - 1, 0.6f, 0)), int(before));
    CHECK_EQ(int(at(mid + half + 4.5f, 0.6f, me)), int(me));      // held 5 degrees past the border
    CHECK_EQ(int(at(mid + half + 5.5f, 0.6f, me)), int(next));
    CHECK_EQ(int(at(mid - half - 4.5f, 0.6f, me)), int(me));
    CHECK_EQ(int(at(mid - half - 5.5f, 0.6f, me)), int(before));
    CHECK_EQ(int(at(mid, 0.249f, 0)), 0);                          // taken at 0.25 R, let go inside 0.17 R
    CHECK_EQ(int(at(mid, 0.251f, 0)), int(me));
    CHECK_EQ(int(at(mid, 0.171f, me)), int(me));
    CHECK_EQ(int(at(mid, 0.169f, me)), 0);
    CHECK_EQ(int(at(mid + 180, 0.6f, me)), int(touch_stick_bits_of_sector(s + 4)));   // straight across
  }
}

TEST(qcubuk_ring_opens_under_the_finger_and_only_the_overshoot_drags_it) {
  for (const Device& d : kDevices)
    for (const bool upright : {true, false}) {
      const MmScope mm(d.pt_per_mm);
      const TouchLayout L = device_layout(d, upright);
      const float R = L.fr;
      CHECK(std::fabs(R / (d.pt_per_mm * d.dpi) - 8.0f) < 0.01f);   // 8 mm on every device, both ways round
      const float x0 = L.fhx, y0 = L.fhy;
      TouchFloatStick s;
      touch_float_down(L, &s, x0, y0);
      CHECK(s.px == x0 && s.py == y0 && s.dirs == 0);
      CHECK_EQ(int(touch_float_move(L, &s, x0, y0)), 0);
      // inside the ring, round and round and straight through: the ring does not move by one bit
      for (int k = 0; k < 400; ++k) {
        const float a = 0.31f * float(k), q = 0.999f * R * std::fabs(std::sin(0.77f * float(k)));
        touch_float_move(L, &s, x0 + q * std::cos(a), y0 + q * std::sin(a));
        CHECK(s.px == x0 && s.py == y0);
      }
      // past the rim (up: there is room everywhere): the overshoot and nothing more, the finger on the rim
      touch_float_move(L, &s, x0, y0 - 1.3f * R);
      CHECK(std::fabs(s.wy - (y0 - 0.3f * R)) < 0.01f && std::fabs(s.wx - x0) < 0.01f);
    }
}

TEST(qcubuk_turns_travel) {
  // What a straight thumb travels from the rim until a turn is taken, in ring radii; docs/v37/Q-CUBUK.md compares it with the two other sticks
  TouchLayout L;
  L.fr = 1000;
  auto travel = [&](float ux, float uy, uint8_t want, bool off) {
    TouchFloatStick s;
    touch_float_down(L, &s, 0, 0);
    for (TouchHalf& h : s.keep) h = TouchHalf{0, 0, 1};   // no edges
    float x = 0;
    for (; x < 3000; x += 2) touch_float_move(L, &s, x, 0);
    x -= 2;
    for (int k = 1; k < 4000; ++k) {
      const uint8_t g = touch_float_move(L, &s, x + ux * float(k), uy * float(k));
      if (off ? g != kStickRight : g == want) return float(k) / 1000.0f;
    }
    return 99.0f;
  };
  CHECK(std::fabs(travel(-1, 0, 0, true) - 0.83f) < 0.01f);            // back: right is let go
  CHECK(std::fabs(travel(-1, 0, kStickLeft, false) - 1.25f) < 0.01f);  // ... and left is taken
  CHECK(std::fabs(travel(0, -1, kStickRight | kStickUp, false) - 0.65f) < 0.01f);   // a quarter turn: the diagonal, then the new way alone
  CHECK(std::fabs(travel(0, -1, kStickUp, false) - 1.51f) < 0.01f);
}

TEST(qcubuk_no_event_moves_the_ring_farther_than_the_finger) {
  std::mt19937 rng(460);
  auto u = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
  int paths = 0, moved_n = 0, held_n = 0;
  float worst = 0;
  for (const Device& d : kDevices)
    for (const bool upright : {true, false})
      for (const float r_mm : {7.0f, 8.0f, 10.0f, 14.0f}) {
        const MmScope mm(d.pt_per_mm);
        CHECK(touch_tune_command("r=" + std::to_string(r_mm)));
        const TouchLayout L = device_layout(d, upright);
        const float R = L.fr;
        const UiMobileGeomRect& a = L.fzone;
        for (int n = 0; n < 120; ++n) {
          float x = u(float(a.x), float(a.x + a.w) - 0.01f), y = u(float(a.y), float(a.y + a.h) - 0.01f);
          if (touch_hit_float(L, x, y).kind != TouchHitKind::Stick) continue;
          ++paths;
          TouchFloatStick s;
          touch_float_down(L, &s, x, y);
          CHECK(s.px == x && s.py == y);
          const float ox = x, oy = y;
          float dir = u(0, 6.28f);
          const float step = u(0.02f, 0.9f) * R;   // from a creep to a flick
          for (int k = 0; k < 90; ++k) {
            if (u(0, 1) < 0.12f) dir += u(-3.2f, 3.2f);
            dir += u(-0.3f, 0.3f);
            const float q = u(0, 1) < 0.1f ? 0 : step * u(0.2f, 1.0f), nx = x + std::cos(dir) * q, ny = y + std::sin(dir) * q;
            const float px = s.px, py = s.py, wx = s.wx, wy = s.wy;
            const uint8_t b = touch_float_move(L, &s, nx, ny);
            const float mv = std::hypot(s.px - px, s.py - py), fm = std::hypot(nx - x, ny - y);
            worst = std::max(worst, mv - fm);
            CHECK(mv <= fm + 0.02f);
            if (std::hypot(nx - wx, ny - wy) <= R) CHECK(mv == 0.0f);   // inside the ring: whatever the turn, nothing
            moved_n += mv > 0;
            CHECK(!((b & kStickUp) && (b & kStickDown)) && !((b & kStickLeft) && (b & kStickRight)));
            CHECK(std::hypot(nx - s.wx, ny - s.wy) <= R * 1.0001f);   // the knob never leaves the ring's rim
            held_n += s.px != s.wx || s.py != s.wy;
            // the centre stays in the movement area; the ring stays inside it and off every button, or no farther over them than where it opened
            CHECK(s.px >= float(a.x) - 0.05f && s.px <= float(a.x + a.w) + 0.05f && s.py >= float(a.y) - 0.05f && s.py <= float(a.y + a.h) + 0.05f);
            CHECK(s.px >= std::min(ox, float(a.x) + R) - 0.05f && s.py >= std::min(oy, float(a.y) + R) - 0.05f && s.py <= std::max(oy, float(a.y + a.h) - R) + 0.05f);
            bool opened_inside = true;
            for (const TouchHalf& h : L.fkeep) opened_inside = opened_inside && h.nx * ox + h.ny * oy <= h.c;
            for (int i = 0; i < int(TouchBtn::Count); ++i)
              if (opened_inside) CHECK(ring_gap(L, s.px, s.py, i) >= -0.5f);
            // the same event again changes nothing
            const TouchFloatStick was = s;
            touch_float_move(L, &s, nx, ny);
            CHECK(std::hypot(s.px - was.px, s.py - was.py) <= 0.001f * R && s.dirs == was.dirs);
            x = nx, y = ny;
          }
        }
      }
  std::printf("  %d paths; the ring moved in %d events, was stopped at an edge or a button in %d; the most it moved beyond the finger: %.4f px\n", paths, moved_n, held_n, double(worst));
  CHECK(paths > 4000 && moved_n > 10000 && held_n > 1000);
}

TEST(qcubuk_strokes_back_and_forth) {
  const Device& pad = kDevices[3];
  const MmScope mm(pad.pt_per_mm);
  const TouchLayout L = device_layout(pad, true);
  const float F = L.stick.r;
  float old_jump = 0, new_beyond = 0;
  int old_jumps = 0, new_dirs = 0;
  auto stroke = [&](const float (*p)[2], size_t n) {
    const float x0 = L.stick.cx + p[0][0] * F, y0 = L.stick.cy + p[0][1] * F;
    OldStick o;
    o.px = o.kx = x0, o.py = o.ky = y0;
    TouchFloatStick s;
    touch_float_down(L, &s, x0, y0);
    float x = x0, y = y0;
    uint8_t seen = 0;
    for (size_t i = 1; i < n; ++i)
      for (int k = 1; k <= 6; ++k) {   // 60 events a second
        const float t = float(k) / 6.0f, nx = L.stick.cx + (p[i - 1][0] + t * (p[i][0] - p[i - 1][0])) * F, ny = L.stick.cy + (p[i - 1][1] + t * (p[i][1] - p[i - 1][1])) * F;
        const float fm = std::hypot(nx - x, ny - y), opx = o.px, opy = o.py, px = s.px, py = s.py;
        old_move(L, &o, nx, ny);
        const float oj = std::hypot(o.px - opx, o.py - opy);
        old_jump = std::max(old_jump, oj);
        old_jumps += oj > fm + 0.5f * F;
        const uint8_t b = touch_float_move(L, &s, nx, ny);
        new_beyond = std::max(new_beyond, std::hypot(s.px - px, s.py - py) - fm);
        if (b != seen && b != 0) ++new_dirs;
        seen = b;
        x = nx, y = ny;
      }
  };
  const Stroke one = made_stroke(84, 0.95f, 0.85f, 0.45f, 0.10f, 0.35f, 0.29f), two = made_stroke(50, 0.30f, 0.90f, 0.55f, -0.10f, 0.60f, 0.40f);
  stroke(one.p, one.n);
  stroke(two.p, two.n);
  std::printf("  before: the ring jumped %d times, by up to %.2f R (%.0f mm); now: never farther than the finger (%.4f px), %d direction changes\n", old_jumps, double(old_jump / F),
              double(old_jump / L.mm), double(new_beyond), new_dirs);
  CHECK(old_jumps >= 8 && old_jump > 1.0f * F && old_jump < 1.45f * F);   // the fault, by the rule of that build
  CHECK(new_beyond <= 0.02f);
  CHECK(new_dirs >= 10);   // and the turns are turns
}

TEST(qcubuk_tablet_buttons_keep_their_size_one_gap_apart) {
  static const char* kName[] = {"bomb", "stop", "talk", "Y", "R", "L"};
  for (const Device& d : kDevices) {
    const MmScope mm(d.pt_per_mm);
    const TouchLayout L = device_layout(d, true);
    const TouchDisc &bomb = L.btn[size_t(TouchBtn::Bomb)], &stop = L.btn[size_t(TouchBtn::Stop)];
    const float px_mm = d.pt_per_mm * d.dpi, W = float(L.area[0].x + L.area[0].w), H = float(L.area[0].y + L.area[0].h);
    auto gap = [&](TouchBtn i, TouchBtn j) {
      const TouchDisc &p = L.btn[size_t(i)], &q = L.btn[size_t(j)];
      return (std::hypot(p.cx - q.cx, p.cy - q.cy) - p.r - q.r) / px_mm;
    };
    const float dist = std::hypot(bomb.cx - stop.cx, bomb.cy - stop.cy) / px_mm, g = gap(TouchBtn::Bomb, TouchBtn::Stop);
    const UiMobileGeom geom = mobile_match_geom(int(float(d.w) * d.dpi), int(float(d.h) * d.dpi), d.dpi, false);
    std::printf("  %-18s bomb %.1f mm across, stop %.1f, %.1f mm centre to centre, gap %.1f; from the right / bottom edge:", d.name, double(2 * bomb.r / px_mm), double(2 * stop.r / px_mm), double(dist), double(g));
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) std::printf(" %s %.0f/%.0f", kName[i], double((W - L.btn[i].cx) / px_mm), double((H - L.btn[i].cy) / px_mm));
    std::printf("; left half begins at %.0f; fixed pad R %.1f mm, floating %.1f mm\n", double(0.5f * float(L.area[0].w) / px_mm), double(L.stick.r / px_mm), double(L.fr / px_mm));
    // what stays, on a phone and on a tablet: the bomb's place and every size (the numbers of the approved drawing)
    const float k = L.k * L.px, X = float(geom.touch.x), w = float(geom.touch.w);
    CHECK(std::fabs(bomb.cx - (X + 0.85f * w)) < 0.01f && std::fabs(bomb.cy - (float(geom.touch.y) + 0.705f * float(geom.touch.h))) < 0.01f);
    const float r[] = {46, 31, 30, 23, 23, 23};
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) CHECK(std::fabs(L.btn[i].r - r[i] * k) < 0.01f);
    if (!geom.tablet) {   // a phone: to the pixel
      CHECK(std::fabs(stop.cx - (X + 0.594f * w)) < 0.001f);
      continue;
    }
    if (d.name == std::string("iPad Air 11")) {   // the sizes of the approved drawing
      CHECK(std::fabs(2 * bomb.r / px_mm - 25.1f) < 0.1f && std::fabs(2 * stop.r / px_mm - 16.9f) < 0.1f);
      CHECK(std::fabs(g - 6.0f) < 0.05f && std::fabs(dist - 27.0f) < 0.1f);
    }
    CHECK(g > 3.8f && g < 6.01f);   // the narrowest, a 7 inch tablet: 3.9
    for (const auto& n : {std::pair<TouchBtn, TouchBtn>{TouchBtn::Bomb, TouchBtn::Talk}, {TouchBtn::Bomb, TouchBtn::Y}, {TouchBtn::Talk, TouchBtn::Y}, {TouchBtn::Y, TouchBtn::R}, {TouchBtn::R, TouchBtn::L}})
      CHECK(std::fabs(gap(n.first, n.second) - g) < 0.06f);   // one and the same clear gap between neighbours
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      CHECK(L.btn[i].cy - L.btn[i].r >= float(L.area[0].y) && L.btn[i].cy + L.btn[i].r <= H && L.btn[i].cx + L.btn[i].r <= W);
      CHECK(L.hit_r[i] >= 23.99f * L.px);
      for (size_t j = i + 1; j < size_t(TouchBtn::Count); ++j) CHECK(gap(TouchBtn(i), TouchBtn(j)) >= g - 0.06f);
    }
    // the live knobs never put a button over another or out of the band
    for (const char* t : {"buttons=0.6", "buttons=1.3", "buttons=2", "gap=12", "gap=1", "buttons=2 gap=12"}) {
      CHECK(touch_tune_command(std::string("reset ") + t));
      const TouchLayout K = device_layout(d, true);
      for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
        CHECK(K.btn[i].cx - K.btn[i].r >= float(K.area[0].x) && K.btn[i].cx + K.btn[i].r <= W && K.btn[i].cy - K.btn[i].r >= float(K.area[0].y) && K.btn[i].cy + K.btn[i].r <= H);
        for (size_t j = i + 1; j < size_t(TouchBtn::Count); ++j) CHECK(std::hypot(K.btn[i].cx - K.btn[j].cx, K.btn[i].cy - K.btn[j].cy) > K.btn[i].r + K.btn[j].r);
      }
    }
    touch_tune() = TouchTune{};
  }
}

// ---- «kaydırma», the second variant of the trial (touch_drag_move) ------------------------------------------------------------------------------
namespace {
struct Drag {   // a finger in millimetres and seconds
  TouchLayout L;
  TouchFloatStick s;
  float x = 0, y = 0;
  double t = 1.0;
  explicit Drag(const TouchLayout& l) : L(l) { touch_tune().drag = true; }
  void down(float mx, float my) {
    x = mx, y = my;
    touch_float_down(L, &s, x * L.mm, y * L.mm, ms());
    CHECK(s.drag && s.dirs == 0 && touch_float_move(L, &s, x * L.mm, y * L.mm, ms()) == 0);
  }
  uint32_t ms() const { return uint32_t(t * 1000); }
  uint8_t to(float mx, float my, double dt) {   // one event
    t += dt, x = mx, y = my;
    const uint8_t b = touch_float_move(L, &s, x * L.mm, y * L.mm, ms());
    CHECK(s.px == x * L.mm && s.py == y * L.mm);   // the mark on the glass is the finger
    CHECK(!((b & kStickUp) && (b & kStickDown)) && !((b & kStickLeft) && (b & kStickRight)));
    return b;
  }
  // goes on by (dx, dy) mm at `v` mm/s, 120 events a second; returns the mm until the directions were `want` (-1: never)
  float go(float dx, float dy, float v, int want = -1) {
    const float l = std::hypot(dx, dy), x0 = x, y0 = y, step = v / 120.0f;
    float hit = -1;
    for (float q = step; q < l + step; q += step) {
      const float f = std::min(q, l) / l;
      if (to(x0 + dx * f, y0 + dy * f, 1.0 / 120) == want && hit < 0) hit = std::min(q, l);
    }
    return hit;
  }
};
}  // namespace

TEST(qcubuk_drag_starts_turns_and_holds_from_anywhere) {
  const MmScope mm(kDevices[3].pt_per_mm);
  const TouchLayout L = device_layout(kDevices[3], true);
  for (int s = 0; s < 8; ++s) {
    const float a = 45.0f * float(s) * 3.14159265f / 180, ux = std::cos(a), uy = std::sin(a);
    const int me = touch_stick_bits_of_sector(s), back = touch_stick_bits_of_sector(s + 4), side = touch_stick_bits_of_sector(s + 2);
    Drag d(L);
    d.down(20, 20);
    CHECK_EQ(int(d.go(1.9f * ux, 1.9f * uy, 200)), -1);
    CHECK_EQ(int(d.s.dirs), 0);                       // 1.9 mm: nothing yet
    d.go(0.3f * ux, 0.3f * uy, 200);
    CHECK_EQ(int(d.s.dirs), me);                      // 2.2 mm: walks
    for (int k = 0; k < 600; ++k) CHECK_EQ(int(d.to(d.x, d.y, 1.0 / 60)), me);   // the finger rests ten seconds: walks on
    d.go(17 * ux, 17 * uy, 200);
    CHECK_EQ(int(d.s.dirs), me);
    const float r1 = d.go(-9 * ux, -9 * uy, 200, back);   // back, from wherever the finger is
    CHECK(r1 > 3.0f && r1 < 5.0f);
    const float r2 = d.go(9 * ux, 9 * uy, 200, me);
    CHECK(r2 > 3.0f && r2 < 5.0f);
    const float r3 = d.go(-9 * uy, 9 * ux, 200, side);    // a quarter turn
    CHECK(r3 > 3.0f && r3 < 5.0f);
  }
  // the way is the movement's: 60 degrees a main direction, 30 a diagonal
  for (int deg = 0; deg < 360; deg += 3) {
    if (deg % 45 == 15 || deg % 45 == 30) continue;   // on a border
    const float a = float(deg) * 3.14159265f / 180;
    Drag d(L);
    d.down(20, 20);
    d.go(4 * std::cos(a), 4 * std::sin(a), 200);
    CHECK_EQ(int(d.s.dirs), int(touch_float_dirs(std::cos(a), std::sin(a), 0)));
  }
}

TEST(qcubuk_drag_tremor_and_slow_drift_do_not_turn) {
  std::mt19937 rng(461);
  auto u = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
  int events = 0;
  for (const Device& dev : {kDevices[0], kDevices[2], kDevices[3], kDevices[4]}) {
    const MmScope mm(dev.pt_per_mm);
    const TouchLayout L = device_layout(dev, true);
    for (int n = 0; n < 200; ++n) {
      const int s = n % 8, want = touch_stick_bits_of_sector(s);
      const float a = 45.0f * float(s) * 3.14159265f / 180;
      auto tremble = [&](Drag& d, float r, int dirs) {   // a thumb that rolls r mm to every side of where it is, 5 s
        const float cx = d.x, cy = d.y;
        for (int k = 0; k < 300; ++k, ++events) {
          const float q = r * std::sqrt(u(0, 1)), w = u(0, 6.2832f);
          CHECK_EQ(int(d.to(cx + q * std::cos(w), cy + q * std::sin(w), 1.0 / 60)), dirs);
        }
        d.to(cx, cy, 1.0 / 60);
      };
      Drag d(L);
      d.down(20, 20);
      tremble(d, 1.5f, 0);                                  // resting before a start: nothing
      d.go(6 * std::cos(a), 6 * std::sin(a), 150);
      CHECK_EQ(int(d.s.dirs), want);
      tremble(d, 1.5f, want);                               // resting with a direction held: the same one
      // slow drift, any way at all, 5 mm a second for 6 s = 30 mm
      const float w = u(0, 6.2832f), x0 = d.x, y0 = d.y;
      for (int k = 1; k <= 360; ++k, ++events) CHECK_EQ(int(d.to(x0 + 5 * std::cos(w) * float(k) / 60, y0 + 5 * std::sin(w) * float(k) / 60, 1.0 / 60)), want);
      // ... and a real turn after it still takes its 3 mm
      const float back = d.go(-8 * std::cos(a), -8 * std::sin(a), 200, touch_stick_bits_of_sector(s + 4));
      CHECK(back > 1.5f && back < 5.1f);
    }
  }
  std::printf("  %d events of tremor (1.5 mm to every side) and drift (5 mm a second): no start by tremor, no turn by either\n", events);
}

TEST(qcubuk_drag_random_paths) {
  std::mt19937 rng(462);
  auto u = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
  int turns = 0;
  for (const Device& dev : kDevices) {
    const MmScope mm(dev.pt_per_mm);
    const TouchLayout L = device_layout(dev, true);
    for (int n = 0; n < 200; ++n) {
      Drag d(L);
      d.down(u(0, 60), u(0, 40));
      float dir = u(0, 6.28f), len = 0;   // the path since the last change
      uint8_t was = 0;
      const float step = u(0.05f, 6.0f);
      for (int k = 0; k < 200; ++k) {
        if (u(0, 1) < 0.1f) dir += u(-3.2f, 3.2f);
        dir += u(-0.3f, 0.3f);
        const float q = step * u(0.0f, 1.0f);
        len += q;
        const uint8_t b = d.to(d.x + q * std::cos(dir), d.y + q * std::sin(dir), 1.0 / 60);
        if (b != was) {
          CHECK(b != 0);                                              // only the lift stops
          CHECK(len >= (was ? 3.2f : 2.0f) - 0.01f);                  // never for less movement than the rule says
          ++turns, len = 0;
        }
        was = b;
        const TouchFloatStick keep = d.s;                             // the same event again changes nothing
        CHECK_EQ(int(touch_float_move(L, &d.s, d.x * L.mm, d.y * L.mm, d.ms())), int(b));
        CHECK(d.s.px == keep.px && d.s.dirs == keep.dirs);
      }
    }
  }
  CHECK(turns > 3000);
}

TEST(qcubuk_travel_and_time_of_the_three_sticks) {
  // The report's table: a straight thumb at the speed of a quick turn (about 200 mm/s); mm of glass and ms.
  for (const int di : {0, 3}) {
    const Device& dev = kDevices[di];
    std::printf("  %s\n", dev.name);
    for (const char* kind : {"fixed", "r=8", "r=10", "r=14", "mode=drag"}) {
      const MmScope mm(dev.pt_per_mm);
      const std::string k = kind;
      if (k != "fixed") CHECK(touch_tune_command(k));
      TouchLayout L = device_layout(dev, true);
      for (TouchHalf& h : L.fkeep) h = TouchHalf{0, 0, 1};
      std::printf("    %-9s", kind);
      float got[5] = {};
      for (int c = 0; c < 5; ++c) {   // start | back: the old way ends | back: the new way starts | 90 degrees: another direction | 90 degrees: the new way alone
        TouchFloatStick s;
        uint8_t dirs = 0;
        double t = 1;
        touch_float_down(L, &s, 0, 0, 1000);
        const float step = 0.05f;   // mm
        auto ev = [&](float x, float y) {
          t += double(step) / 200.0;
          dirs = k == "fixed" ? touch_stick_dirs(L, x * L.mm, y * L.mm, dirs) : touch_float_move(L, &s, x * L.mm, y * L.mm, uint32_t(t * 1000));
          return dirs;
        };
        const float out = 12.0f;   // how far out the thumb is when it turns
        if (c > 0) for (float q = step; q <= out; q += step) ev(q, 0);
        float q = step;
        for (; q < 80; q += step) {
          const uint8_t b = c == 0 ? ev(q, 0) : c <= 2 ? ev(out - q, 0) : ev(out, -q);
          if (c == 0 ? b == kStickRight : c == 1 ? b != kStickRight : c == 2 ? b == kStickLeft : c == 3 ? b != kStickRight : b == kStickUp) break;
        }
        got[c] = q;
        std::printf(" | %5.1f mm %4.0f ms", double(q), double(q) / 0.2);
      }
      std::printf("\n");
      const float R = L.fr / L.mm;
      if (k == "mode=drag") CHECK(std::fabs(got[0] - 2.0f) < 0.15f && got[1] == got[2] && got[2] < 3.45f && got[3] == got[4] && got[4] < 3.45f);
      else if (k != "fixed" && R < 12.0f) CHECK(std::fabs(got[0] - 0.25f * R) < 0.1f && std::fabs(got[2] - 1.25f * R) < 0.15f);
    }
  }
}

TEST(qcubuk_millimetres_never_nonsense_and_tune) {
  for (float bad : {0.0f, -3.0f, 0.4f, 60.0f, std::nanf("")}) {
    const MmScope mm(bad);
    CHECK(std::fabs(ui_pt_per_mm() - 6.299f) < 0.001f);
  }
  const MmScope mm(5.197f);
  const TouchLayout a = device_layout(kDevices[3], true);
  CHECK(touch_tune_command(" r=10 dead=0.3 release=0.2 lift=fade buttons=0.9"));
  const TouchLayout b = device_layout(kDevices[3], true);
  CHECK(std::fabs(b.fr / a.fr - 1.25f) < 0.001f && std::fabs(b.btn[0].r / a.btn[0].r - 0.9f) < 0.001f && touch_tune().fade_out);
  CHECK_EQ(int(touch_float_dirs(0.28f, 0, 0)), 0);
  CHECK(b.stick.r == a.stick.r && b.stick.cx == a.stick.cx);   // the fixed pad has no part in it
  for (const char* no : {"r=90", "r=abc", "dead=2", "x=1", "dead=0.1 release=0.2", "lift=gone"}) CHECK(!touch_tune_command(no));
  CHECK(touch_tune().r_mm == 10.0f);   // a refused line changes nothing
  CHECK(touch_tune_command("") && touch_tune().r_mm == 10.0f);
  for (const char* no : {"mode=", "mode=stick", "start=0", "turn=90", "gap=0", "gap=40"}) CHECK(!touch_tune_command(no));
  CHECK(touch_tune_command("mode=drag start=1.5 turn=4 gap=5 r=14") && touch_tune().drag && touch_tune().start_mm == 1.5f && touch_tune().turn_mm == 4.0f && touch_tune().gap == 5.0f);
  CHECK(touch_tune_json().find("\"mode\":\"drag\"") != std::string::npos && touch_tune_json().back() == '}');
  // 14 mm (Call of Duty Mobile's ring on his iPad) fits an upright 11 inch iPad; on an upright iPhone SE the area is too low: the ring is cut, and L.fr says so
  CHECK(std::fabs(device_layout(kDevices[3], true).fr / (5.197f * 2) - 14.0f) < 0.01f);
  ui_mobile_state().pt_per_mm = kDevices[1].pt_per_mm;
  CHECK(std::fabs(device_layout(kDevices[1], true).fr / (kDevices[1].pt_per_mm * 2) - 10.5f) < 0.1f);
  CHECK(touch_tune_command("mode=ring") && !touch_tune().drag);
  CHECK(touch_tune_command("reset") && touch_tune().r_mm == 8.0f && !touch_tune().fade_out && !touch_tune().drag && touch_tune().gap == 6.0f);
}
