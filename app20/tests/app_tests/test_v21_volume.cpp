// app20/tests/app_tests/test_v21_volume.cpp -- v2.1 (task E): the game volume (V21-SES). The settings key "volume"
// (round trip, clamp, old files), SetVolume through AppMachine (settings, the host request, unmute), Back from Ayarlar
// opened from the Tab menu (back_to), and the host-side gain of session/audio_gain.h (curve endpoints, monotonic,
// bit-exact at 100, silent at 0, int16 extremes).
#include <cstdint>
#include <limits>
#include <vector>

#include "app/app_api.h"
#include "session/audio_gain.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class V21Platform final : public PlatformServices {
 public:
  double t = 50.0;
  Os os() const override { return Os::Linux; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct V21Rig {
  test::Scratch dir;
  V21Platform plat;
  std::unique_ptr<AppMachine> m;
  explicit V21Rig(const std::string& name) : dir(name) {
    AppConfig cfg;
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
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

TEST(v21_volume_settings_round_trip) {
  Settings s;
  CHECK_EQ(s.volume, 100);   // the default
  s.volume = 35;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK_EQ(back.volume, 35);
  CHECK(settings_to_json(s).find("\"volume\": 35") != std::string::npos);
  s.volume = 0;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK_EQ(back.volume, 0);
}

TEST(v21_volume_clamped_and_lenient) {
  Settings out;
  std::string err;
  CHECK(settings_from_json("{\"volume\": 250}", out, &err));
  CHECK_EQ(out.volume, 100);
  CHECK(settings_from_json("{\"volume\": -7}", out, &err));
  CHECK_EQ(out.volume, 0);
  CHECK(settings_from_json("{\"volume\": 42.6}", out, &err));
  CHECK_EQ(out.volume, 43);
  // a broken volume never throws the rest of the file away
  CHECK(settings_from_json("{\"volume\": \"loud\", \"player_name\": \"Ayşe\"}", out, &err));
  CHECK_EQ(out.volume, 100);
  CHECK_EQ(out.player_name, std::string("Ayşe"));
  // the writer clamps too
  Settings s;
  s.volume = 900;
  CHECK(settings_to_json(s).find("\"volume\": 100") != std::string::npos);
}

TEST(v21_volume_old_file_means_full_volume) {
  // a 2.0 settings file (no "volume" key) keeps every other value and plays at 100
  const std::string old = "{\"player_name\": \"Bomber7\", \"sound\": false, \"show_fps\": true, \"language\": \"en\"}";
  Settings out;
  std::string err;
  CHECK(settings_from_json(old, out, &err));
  CHECK_EQ(out.volume, 100);
  CHECK(!out.sound);
  CHECK(out.show_fps);
  test::Scratch d("v21-old");
  test::write_file(d.dir / "launcher_settings.json", old);
  Settings loaded;
  CHECK(load_settings((d.dir / "launcher_settings.json").u8string(), loaded, &err));
  CHECK_EQ(loaded.volume, 100);
}

TEST(v21_set_volume_updates_settings_and_requests) {
  V21Rig r("v21-machine");
  CHECK_EQ(r.m->snapshot().settings.volume, 100);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetVolume, {}, 40));
  CHECK_EQ(r.m->settings().volume, 40);
  CHECK_EQ(r.m->snapshot().settings.volume, 40);
  AppRequests q = r.m->take_requests();
  CHECK(q.volume.has_value() && *q.volume == 40);
  CHECK(!q.sound_on.has_value());   // the sound was already on
  // written to the settings file at once
  Settings stored;
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(stored.volume, 40);
  // out of range is clamped
  r.m->apply(make_action(UiActionKind::SetVolume, {}, 140));
  CHECK_EQ(r.m->settings().volume, 100);
  CHECK_EQ(*r.m->take_requests().volume, 100);
  // moving the slider while the sound is off turns it on
  r.m->apply(make_action(UiActionKind::SetSound, {}, 0));
  CHECK(!r.m->settings().sound);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetVolume, {}, 55));
  q = r.m->take_requests();
  CHECK(r.m->settings().sound);
  CHECK(r.m->snapshot().settings.sound_on);
  CHECK(q.sound_on.has_value() && *q.sound_on);
  CHECK(q.volume.has_value() && *q.volume == 55);
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK(stored.sound);
  CHECK_EQ(stored.volume, 55);
  // the action name the automation port and the logs use
  CHECK_EQ(std::string(to_string(UiActionKind::SetVolume)), std::string("set_volume"));
}

TEST(v21_back_to_names_where_settings_was_opened_from) {
  V21Rig r("v21-backto");
  CHECK(r.m->snapshot().back_to == AppState::Home);
  r.m->apply(nav_action(AppState::Settings));
  CHECK(r.m->state() == AppState::Settings);
  CHECK(r.m->snapshot().back_to == AppState::Home);
  r.m->apply(nav_action(AppState::Advanced));
  CHECK(r.m->snapshot().back_to == AppState::Settings);
  r.m->apply(make_action(UiActionKind::Back));
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Home);
  CHECK(r.m->snapshot().back_to == AppState::Home);
}

TEST(v21_gain_curve_endpoints_and_monotonic) {
  using session::volume_to_q15;
  CHECK_EQ(volume_to_q15(0), 0u);
  CHECK_EQ(volume_to_q15(100), 32768u);
  CHECK_EQ(volume_to_q15(50), 8192u);   // (1/2)^2: about -12 dB, the perceptual middle
  CHECK_EQ(volume_to_q15(-5), 0u);
  CHECK_EQ(volume_to_q15(500), 32768u);
  uint32_t prev = 0;
  for (int p = 1; p <= 100; ++p) {
    CHECK(volume_to_q15(p) > prev);   // strictly rising: every 1 % step is heard as a change
    prev = volume_to_q15(p);
  }
  static_assert(session::volume_to_q15(100) == session::kGainUnity, "100 % is unity");
}

TEST(v21_gain_bit_exact_at_100_silent_at_0_and_extremes) {
  using session::apply_gain_q15;
  using session::volume_to_q15;
  std::vector<int16_t> src;
  for (int i = -32768; i <= 32767; i += 257) src.push_back(int16_t(i));
  src.push_back(std::numeric_limits<int16_t>::min());
  src.push_back(std::numeric_limits<int16_t>::max());
  src.push_back(0);
  src.push_back(-1);
  src.push_back(1);
  std::vector<int16_t> v = src;
  apply_gain_q15(v.data(), v.size(), volume_to_q15(100));
  CHECK(v == src);   // bit for bit
  v = src;
  apply_gain_q15(v.data(), v.size(), 40000);   // above unity: still a pass-through (no amplification)
  CHECK(v == src);
  v = src;
  apply_gain_q15(v.data(), v.size(), volume_to_q15(0));
  bool silent = true;
  for (int16_t x : v) silent = silent && x == 0;
  CHECK(silent);
  // extremes at every volume: no overflow, the sign kept, never louder than the input
  for (int p = 1; p < 100; ++p) {
    int16_t e[4] = {std::numeric_limits<int16_t>::min(), std::numeric_limits<int16_t>::max(), -1, 1};
    apply_gain_q15(e, 4, volume_to_q15(p));
    CHECK(e[0] <= 0 && e[0] >= -32768);
    CHECK(e[1] >= 0 && e[1] <= 32767);
    CHECK(e[2] <= 0 && e[3] >= 0);
  }
  int16_t h[2] = {std::numeric_limits<int16_t>::min(), std::numeric_limits<int16_t>::max()};
  apply_gain_q15(h, 2, volume_to_q15(50));
  CHECK_EQ(int(h[0]), -8192);
  CHECK_EQ(int(h[1]), 8192);   // 32767 * 8192 / 32768 = 8191.75, rounded
  // a null buffer or n = 0 is a no-op
  apply_gain_q15(nullptr, 10, volume_to_q15(50));
  apply_gain_q15(h, 0, volume_to_q15(0));
  CHECK_EQ(int(h[1]), 8192);
}
