// app20/tests/app_tests/test_ses_ayri_mix.cpp -- [3.5 SES-AYRI-1] Ayarlar > Ses "Müzik" / "Efektler". The settings keys
// "music_volume" / "effects_volume" (round trip, clamp, lenient, written only when not 100, an old file means 100 / 100),
// SetMusicVolume / SetEffectsVolume through AppMachine (settings file, the host request with both values, unmute, the snapshot),
// the action names, and the session's priority list (audio_gain.h).
#include <string>

#include "app/app_api.h"
#include "session/audio_gain.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class MixPlatform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return 50.0; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct MixRig {
  test::Scratch dir;
  MixPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit MixRig(const std::string& name) : dir(name) {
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

TEST(ses_ayri_settings_round_trip_and_default_file) {
  Settings s;
  CHECK_EQ(s.music_volume, 100);
  CHECK_EQ(s.effects_volume, 100);
  // at 100 / 100 neither key is written: a default settings file stays byte-identical to the one before the sliders
  const std::string def = settings_to_json(s);
  CHECK(def.find("music_volume") == std::string::npos);
  CHECK(def.find("effects_volume") == std::string::npos);
  s.music_volume = 35;
  s.effects_volume = 0;
  const std::string j = settings_to_json(s);
  CHECK(j.find("\"music_volume\": 35") != std::string::npos);
  CHECK(j.find("\"effects_volume\": 0") != std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.music_volume, 35);
  CHECK_EQ(back.effects_volume, 0);
  CHECK_EQ(back.volume, 100);   // the game volume is its own key
}

TEST(ses_ayri_settings_clamped_and_lenient) {
  Settings out;
  std::string err;
  CHECK(settings_from_json("{\"music_volume\": 250, \"effects_volume\": -4}", out, &err));
  CHECK_EQ(out.music_volume, 100);
  CHECK_EQ(out.effects_volume, 0);
  CHECK(settings_from_json("{\"music_volume\": 42.6, \"effects_volume\": 7.4}", out, &err));
  CHECK_EQ(out.music_volume, 43);
  CHECK_EQ(out.effects_volume, 7);
  // a broken value never throws the rest of the file away
  CHECK(settings_from_json("{\"music_volume\": \"loud\", \"effects_volume\": null, \"player_name\": \"Ayşe\", \"volume\": 30}", out, &err));
  CHECK_EQ(out.music_volume, 100);
  CHECK_EQ(out.effects_volume, 100);
  CHECK_EQ(out.volume, 30);
  CHECK_EQ(out.player_name, std::string("Ayşe"));
  Settings s;
  s.music_volume = 900;
  s.effects_volume = -9;
  const std::string j = settings_to_json(s);
  CHECK(j.find("music_volume") == std::string::npos);   // clamped to 100: the default, not written
  CHECK(j.find("\"effects_volume\": 0") != std::string::npos);
}

TEST(ses_ayri_old_file_means_full_music_and_effects) {
  // a 3.1 settings file (no keys) keeps every other value and plays music and effects at 100
  const std::string old = "{\"player_name\": \"Bomber7\", \"sound\": true, \"volume\": 60, \"menu_sounds\": false}";
  test::Scratch d("ses-ayri-old");
  test::write_file(d.dir / "launcher_settings.json", old);
  Settings loaded;
  std::string err;
  CHECK(load_settings((d.dir / "launcher_settings.json").u8string(), loaded, &err));
  CHECK_EQ(loaded.music_volume, 100);
  CHECK_EQ(loaded.effects_volume, 100);
  CHECK_EQ(loaded.volume, 60);
  CHECK(!loaded.menu_sounds);
}

TEST(ses_ayri_actions_update_settings_and_request_both) {
  MixRig r("ses-ayri-machine");
  CHECK_EQ(r.m->snapshot().settings.music_volume, 100);
  CHECK_EQ(r.m->snapshot().settings.effects_volume, 100);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetMusicVolume, {}, 40));
  CHECK_EQ(r.m->settings().music_volume, 40);
  CHECK_EQ(r.m->snapshot().settings.music_volume, 40);
  AppRequests q = r.m->take_requests();
  CHECK(q.mix_volume.has_value() && q.mix_volume->first == 40 && q.mix_volume->second == 100);
  CHECK(!q.volume.has_value());     // the game volume is untouched
  CHECK(!q.sound_on.has_value());   // the sound was on
  r.m->apply(make_action(UiActionKind::SetEffectsVolume, {}, 15));
  q = r.m->take_requests();
  CHECK(q.mix_volume.has_value() && q.mix_volume->first == 40 && q.mix_volume->second == 15);
  Settings stored;
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));   // written at once
  CHECK_EQ(stored.music_volume, 40);
  CHECK_EQ(stored.effects_volume, 15);
  // out of range is clamped
  r.m->apply(make_action(UiActionKind::SetEffectsVolume, {}, 140));
  CHECK_EQ(r.m->settings().effects_volume, 100);
  CHECK_EQ(r.m->take_requests().mix_volume->second, 100);
  // moving a slider while the sound is off turns it on (as the game volume's)
  r.m->apply(make_action(UiActionKind::SetSound, {}, 0));
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetMusicVolume, {}, 0));
  q = r.m->take_requests();
  CHECK(r.m->settings().sound);
  CHECK(q.sound_on.has_value() && *q.sound_on);
  CHECK(q.mix_volume.has_value() && q.mix_volume->first == 0 && q.mix_volume->second == 100);
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(stored.music_volume, 0);
  CHECK(stored.sound);
  // the names the automation port and the logs use
  CHECK_EQ(std::string(to_string(UiActionKind::SetMusicVolume)), std::string("set_music_volume"));
  CHECK_EQ(std::string(to_string(UiActionKind::SetEffectsVolume)), std::string("set_effects_volume"));
}

TEST(ses_ayri_priority_list_is_data) {
  using blt2::session::mix_music_priorities;
  CHECK(mix_music_priorities(nullptr) == std::vector<uint8_t>{64});
  CHECK((mix_music_priorities("64,98") == std::vector<uint8_t>{64, 98}));
  CHECK(mix_music_priorities("none").empty());   // a list without numbers: nothing is music (every classified sound is an effect)
  CHECK_EQ(blt2::session::volume_to_q15(100), blt2::session::kGainUnity);   // 100 % is unity: the stock mixer path
}
