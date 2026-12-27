// app20/tests/app_tests/test_kucuk3.cpp -- [3.5 KUCUK-3] Gelişmiş > "Yetişme payı" with four choices: 0 (kapalı), 1 kare, 2 kare (önerilen, the
// default), 4 kare.
//   * session/net_late.h: cushion_max_of keeps 0, 1, 2, 4 and reads everything else as 2; with the maximum 0 the cushion never rises (the
//     tracker then behaves as a tracker with the cushion pinned to 0); with 1 it reaches +1 and never +2; release, the maximum lowered
//     and raised mid-game; the process-wide device setting;
//   * app: Settings::late_cushion_max (key written only when not 2; a default file stays byte-identical; a missing key or any value outside
//     {0, 1, 2, 4} reads as 2; a KUCUK-2 file with 4 keeps 4), SetLateCushionMax with every value (a set, never a toggle).
// The tests of the default maximum 2 (l26s_*, kucuk2_max2_is_unchanged) are untouched: 2 is today's behaviour bit for bit.
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

#include "app/app_api.h"
#include "session/net_late.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace nl = blt2::session::netlate;

namespace {

// the estimator alone, offsets set exactly (as CSim / MSim of test_l26_yastik_ses.cpp): one set per frame whose offset spreads over
// [0, w] (30 values evenly: p75 - p25 = 15 / 29 w, so w = J * 29 / 15 gives a spread J)
struct K3Sim {
  nl::Cushion c;
  int max_level = 2;
  long long i = 0;
  void sets(int frames, double w) {
    for (int k = 0; k < frames; ++k, ++i) {
      const double t_s = double(i) / 59.8261;
      const double off = double((i * 7) % 30) * w / 29.0;
      c.arrival(t_s * 1000.0 + off, i);
      c.update(t_s, max_level);
    }
  }
};
constexpr double kW = 29.0 / 15.0;

// a late station seen through the tracker's frame polls (as JSim of test_l26_yastik_ses.cpp): armed, L = 5, sets arriving with a uniform
// jitter
struct K3Track {
  nl::Tracker t;
  nl::LayerC c;
  double now = 100.0, t0 = 0.0, next_set_ms = 0.0;
  long long set_i = 0;
  uint32_t x = 4242;
  explicit K3Track(bool arm = true) {
    c.ds_epoch = 3;
    c.L = 5;
    c.sets_rx = 1000;
    c.sets_consumed = 995;
    c.srtt_ms = 40.0;
    t.frame(now, c);
    t0 = now * 1000.0;
    if (arm) {
      c.own_lag_bad += 1;
      t.frame(now, c);
    }
  }
  double rnd() {
    x = x * 1664525u + 1013904223u;
    return double(x >> 8) / double(1u << 24);
  }
  void frame(double jitter_ms) {
    now += 1.0 / 59.8261;
    const double tm = now * 1000.0 - t0;
    while (true) {
      const double due = double(set_i) * (1000.0 / 59.8261) + next_set_ms;
      if (due > tm) break;
      ++c.sets_rx;
      ++set_i;
      next_set_ms = rnd() * jitter_ms;
    }
    if (c.sets_rx - c.sets_consumed > 1) ++c.sets_consumed;
    t.frame(now, c);
  }
};

class K3Platform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return 50.0; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct K3Rig {
  test::Scratch dir;
  K3Platform plat;
  std::unique_ptr<AppMachine> m;
  explicit K3Rig(const std::string& name) : dir(name) {
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::Linux;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  std::string settings_path() const { return (dir.dir / "data" / "launcher_settings.json").u8string(); }
};

}  // namespace

// ── the cushion ──

TEST(kucuk3_cushion_max_of_four_choices) {
  CHECK_EQ(nl::cushion_max_of(0), 0);
  CHECK_EQ(nl::cushion_max_of(1), 1);
  CHECK_EQ(nl::cushion_max_of(2), 2);
  CHECK_EQ(nl::cushion_max_of(4), 4);
  for (int v : {3, 5, 6, 8, -1, -2, 99, 1 << 30}) CHECK_EQ(nl::cushion_max_of(v), 2);
  CHECK_EQ(late_cushion_max_choice(0), 0);
  CHECK_EQ(late_cushion_max_choice(1), 1);
  CHECK_EQ(late_cushion_max_choice(4), 4);
  for (int v : {2, 3, 5, -1, 99}) CHECK_EQ(late_cushion_max_choice(v), 2);
  nl::Tracker t;
  t.set_cushion_max(0);
  CHECK_EQ(t.cushion_max(), 0);
  t.set_cushion_max(1);
  CHECK_EQ(t.cushion_max(), 1);
  t.set_cushion_max(7);
  CHECK_EQ(t.cushion_max(), 2);
}

// Max 0: the level never leaves 0, whatever the spread (every band of every level, also far above the last threshold).
TEST(kucuk3_max0_never_rises) {
  K3Sim z;
  z.max_level = 0;
  for (double j : {5.0, 25.0, 40.0, 55.0, 70.0, 90.0, 150.0, 300.0, 5.0}) {
    for (int f = 0; f < 400; ++f) {
      z.sets(1, j * kW);
      CHECK_EQ(z.c.level(), 0);
    }
  }
  CHECK(z.c.jitter_ms() > 0.0);   // the estimator still measures (only the level stays 0)
}

// Max 1: +1 from T1 on, never +2 (J between T2 and far above); below T2's band it is the default exactly; release 1 -> 0 after
// kCushReleaseS ([C-AKIS-2] 5 s, was 10 s).
TEST(kucuk3_max1_levels_and_release) {
  K3Sim one, two;
  one.max_level = 1;
  // below T2 (35 ms): the bands of 0 and +1 are the default's
  for (double j : {5.0, 25.0, 30.0, 5.0, 26.0, 12.0}) {
    for (int f = 0; f < 300; ++f) {
      one.sets(1, j * kW), two.sets(1, j * kW);
      CHECK_EQ(one.c.level(), two.c.level());
      CHECK(one.c.level() <= 1);
    }
  }
  // J = 28 ms (between T1 22 and T2 35): +1 on both
  K3Sim a, b;
  a.max_level = 1;
  a.sets(200, 28.0 * kW), b.sets(200, 28.0 * kW);
  CHECK_EQ(a.c.level(), 1);
  CHECK_EQ(b.c.level(), 1);
  // J = 90 ms: +1 on the 1 (its hard maximum), +2 on the 2
  int reach1 = -1;
  K3Sim c;
  c.max_level = 1;
  c.sets(600, 5.0 * kW);
  CHECK_EQ(c.c.level(), 0);
  for (int f = 0; f < 300; ++f) {
    c.sets(1, 90.0 * kW), b.sets(1, 90.0 * kW);
    if (reach1 < 0 && c.c.level() == 1) reach1 = f;
    CHECK(c.c.level() <= 1);
  }
  CHECK(reach1 >= 0 && reach1 <= 62);   // the same fast attack (about a second)
  CHECK_EQ(c.c.level(), 1);
  CHECK_EQ(b.c.level(), 2);
  // release: kCushReleaseS of calm after the newer half window turned calm
  const int R = int(nl::kCushReleaseS * 59.8261);
  int down = -1;
  for (int f = 0; f < 1500; ++f) {
    c.sets(1, 5.0 * kW);
    if (down < 0 && c.c.level() == 0) down = f;
  }
  CHECK(down >= R && down <= R + 42);
  // hysteresis: J alternating every 1.5 s between 0.85 and 1.1 x T1 keeps level 1 (as with the default)
  K3Sim h;
  h.max_level = 1;
  h.sets(120, 1.1 * nl::kCushT1Ms * kW);
  CHECK_EQ(h.c.level(), 1);
  int changes = 0, last = h.c.level();
  for (int f = 0; f < 3600; ++f) {
    h.sets(1, ((f / 90) % 2 ? 0.85 : 1.1) * nl::kCushT1Ms * kW);
    if (h.c.level() != last) ++changes, last = h.c.level();
  }
  CHECK_EQ(changes, 0);
}

// The value lowered while a higher level is held: the level drops to the new maximum at the next update (4 -> 1 -> 0); raised again,
// the estimator climbs again (0 -> 2 -> 4).
TEST(kucuk3_max_lowered_and_raised_midgame) {
  K3Sim m;
  m.max_level = 4;
  m.sets(200, 90.0 * kW);
  CHECK_EQ(m.c.level(), 4);
  m.max_level = 1;
  m.sets(1, 90.0 * kW);
  CHECK_EQ(m.c.level(), 1);
  m.max_level = 0;
  m.sets(1, 90.0 * kW);
  CHECK_EQ(m.c.level(), 0);
  m.sets(300, 90.0 * kW);
  CHECK_EQ(m.c.level(), 0);
  m.max_level = 2;
  m.sets(2, 90.0 * kW);
  CHECK_EQ(m.c.level(), 2);   // the window is already jittery: the rise is taken at once
  m.max_level = 4;
  m.sets(2, 90.0 * kW);
  CHECK_EQ(m.c.level(), 4);
  m.max_level = 1;
  m.sets(1, 90.0 * kW);
  CHECK_EQ(m.c.level(), 1);
}

// Through the tracker: with the maximum 0 the late side keeps no set in hand (min_q 1, lag_q of level 0), exactly as a tracker whose
// cushion is pinned to 0 by the test knob, at every frame; with 1 min_q is at most 2.
TEST(kucuk3_tracker_max0_is_no_cushion_max1_caps) {
  K3Track zero, ref, one;
  zero.t.set_cushion_max(0);
  ref.t.set_cushion_override(true, 0);
  one.t.set_cushion_max(1);
  int one_at1 = -1;
  for (int f = 0; f < 2400; ++f) {
    const double j = (f / 300) % 2 ? 700.0 : 2.0;
    zero.frame(j), ref.frame(j), one.frame(j);
    CHECK_EQ(zero.t.cushion(), 0);
    CHECK_EQ(zero.t.min_q(), ref.t.min_q());
    CHECK_EQ(zero.t.lag_q(), ref.t.lag_q());
    CHECK_EQ(zero.t.catchup(), ref.t.catchup());
    CHECK_EQ(zero.t.lagging(), ref.t.lagging());
    CHECK_EQ(zero.t.min_q(), 1LL);
    CHECK(one.t.cushion() <= 1);
    CHECK(one.t.min_q() <= 2LL);
    if (one_at1 < 0 && one.t.cushion() == 1) one_at1 = f;
  }
  CHECK(one_at1 >= 0);
  CHECK(zero.t.jitter_ms() >= nl::kCushT4Ms);   // it measured a link that would have taken +4
}

// The device setting (what the hosts store at start and on change) drives an unpinned tracker: 0 and 1 too; restored to 2 at the end.
TEST(kucuk3_device_setting_0_and_1) {
  K3Track live;
  nl::set_cushion_max_setting(1);
  CHECK_EQ(nl::cushion_max_setting().load(), 1);
  for (int f = 0; f < 400; ++f) live.frame(700.0);
  CHECK_EQ(live.t.cushion(), 1);
  nl::set_cushion_max_setting(0);
  live.frame(700.0);
  CHECK_EQ(live.t.cushion(), 0);
  nl::set_cushion_max_setting(3);   // outside the four: the default
  CHECK_EQ(nl::cushion_max_setting().load(), 2);
  live.frame(700.0);
  CHECK_EQ(live.t.cushion(), 2);
  nl::set_cushion_max_setting(2);   // restore: the other tests expect the default
  CHECK_EQ(live.t.cushion_max(), 2);
}

// ── the settings file ──

// Every choice round-trips; only 2 is never written, so a default file is byte-identical to one written before KUCUK-2 / KUCUK-3.
TEST(kucuk3_settings_every_value_and_default_file) {
  const Settings def_s;
  const std::string def = settings_to_json(def_s);
  CHECK(def.find("late_cushion_max") == std::string::npos);
  for (int v : {0, 1, 2, 4}) {
    Settings s;
    s.late_cushion_max = v;
    const std::string j = settings_to_json(s);
    if (v == 2) {
      CHECK_EQ(j, def);   // byte for byte
    } else {
      CHECK(j.find("\"late_cushion_max\": " + std::to_string(v)) != std::string::npos);
    }
    Settings back;
    std::string err;
    CHECK(settings_from_json(j, back, &err));
    CHECK_EQ(back.late_cushion_max, v);
    back.late_cushion_max = 2;   // back to the default: the key goes, the file is the default file again
    CHECK_EQ(settings_to_json(back), def);
  }
  // a value outside the four held in memory is written as the default (never as itself)
  Settings odd;
  odd.late_cushion_max = 3;
  CHECK_EQ(settings_to_json(odd), def);
}

// Migration: a 3.1 file (no key) and a KUCUK-2 file (4) read as before; junk reads as 2 and never costs the rest of the file; huge numbers
// do not wrap into a choice.
TEST(kucuk3_settings_migration_and_junk) {
  std::string err;
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Ayşe\", \"volume\": 30}", old, &err));
  CHECK_EQ(old.late_cushion_max, 2);
  Settings k2;
  CHECK(settings_from_json("{\"late_cushion_max\": 4, \"volume\": 30}", k2, &err));
  CHECK_EQ(k2.late_cushion_max, 4);
  for (const char* v : {"0", "1"}) {
    Settings x;
    CHECK(settings_from_json(std::string("{\"late_cushion_max\": ") + v + "}", x, &err));
    CHECK_EQ(x.late_cushion_max, std::atoi(v));
  }
  for (const char* bad : {"3", "5", "-1", "-4", "99", "4294967296", "4294967297", "4294967300", "-4294967296", "9223372036854775807",
                          "\"0\"", "\"1\"", "\"4\"", "null", "true", "false", "0.5", "1.5", "4.5", "[0]", "{}"}) {
    Settings x;
    const std::string doc = std::string("{\"late_cushion_max\": ") + bad + ", \"volume\": 41}";
    CHECK(settings_from_json(doc, x, &err));
    CHECK_EQ(x.late_cushion_max, 2);
    CHECK_EQ(x.volume, 41);
  }
  // from disk: a file with 0 written by this build loads as 0
  test::Scratch d("kucuk3-disk");
  test::write_file(d.dir / "launcher_settings.json", "{\"player_name\": \"Bomber7\", \"late_cushion_max\": 0, \"volume\": 60}");
  Settings loaded;
  CHECK(load_settings((d.dir / "launcher_settings.json").u8string(), loaded, &err));
  CHECK_EQ(loaded.late_cushion_max, 0);
  CHECK_EQ(loaded.volume, 60);
}

// ── the action ──

// SetLateCushionMax sets the value it carries (0, 1, 2, 4), asks the session for it, writes the file at once and shows it in the snapshot;
// the same value twice stays (a set, never a toggle); a value outside the four is the default 2.
TEST(kucuk3_action_every_value) {
  K3Rig r("kucuk3-machine");
  r.m->take_requests();
  std::string err;
  for (int v : {0, 0, 1, 4, 1, 2, 0}) {
    r.m->apply(make_action(UiActionKind::SetLateCushionMax, {}, v));
    CHECK_EQ(r.m->settings().late_cushion_max, v);
    CHECK_EQ(r.m->snapshot().settings.late_cushion_max, v);
    AppRequests q = r.m->take_requests();
    CHECK(q.late_cushion_max.has_value() && *q.late_cushion_max == v);
    CHECK(!q.volume.has_value() && !q.mix_volume.has_value() && !q.sound_on.has_value());
    Settings stored;
    CHECK(load_settings(r.settings_path(), stored, &err));
    CHECK_EQ(stored.late_cushion_max, v);
  }
  for (int bad : {3, -1, 7, 99}) {
    r.m->apply(make_action(UiActionKind::SetLateCushionMax, {}, 0));
    r.m->take_requests();
    r.m->apply(make_action(UiActionKind::SetLateCushionMax, {}, bad));
    CHECK_EQ(r.m->settings().late_cushion_max, 2);
    CHECK(r.m->take_requests().late_cushion_max.value_or(-1) == 2);
  }
}
