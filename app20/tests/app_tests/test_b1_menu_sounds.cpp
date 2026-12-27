// app20/tests/app_tests/test_b1_menu_sounds.cpp -- [B1] the menu sounds' settings: "menu_sounds" (Ayarlar "Menü sesleri") and
// "menu_sound_set" (the TEST channel's candidate sets 1..3). Round trip, defaults (a default settings file stays
// byte-identical: the keys are written only when changed), lenient reading, the two UiActions through AppMachine, the
// snapshot the UI and the hosts read.
#include <string>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class B1Platform final : public PlatformServices {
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

struct B1Rig {
  test::Scratch dir;
  B1Platform plat;
  std::unique_ptr<AppMachine> m;
  explicit B1Rig(const std::string& name) : dir(name) {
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

TEST(b1_defaults_on_and_set_one_and_the_file_stays_byte_identical) {
  Settings s;
  CHECK(s.menu_sounds);
  CHECK_EQ(s.menu_sound_set, 1);
  const std::string json = settings_to_json(s);
  CHECK(json.find("menu_sound") == std::string::npos);   // not written while default: old and new files read the same
  UiSettings u;
  CHECK(u.menu_sounds);
  CHECK_EQ(u.menu_sound_set, 1);
}

TEST(b1_round_trip_and_lenient_reading) {
  Settings s;
  s.menu_sounds = false;
  s.menu_sound_set = 3;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(!back.menu_sounds);
  CHECK_EQ(back.menu_sound_set, 3);
  s.menu_sounds = true;
  s.menu_sound_set = 2;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(back.menu_sounds);
  CHECK_EQ(back.menu_sound_set, 2);
  // an old file (no keys) means on, set 1
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Bomber7\", \"sound\": true}", old, &err));
  CHECK(old.menu_sounds);
  CHECK_EQ(old.menu_sound_set, 1);
  // a broken value keeps the default and never throws the rest of the file away; the set is clamped to 1..3
  Settings bad;
  CHECK(settings_from_json("{\"menu_sounds\": \"yes\", \"menu_sound_set\": \"two\", \"player_name\": \"Ayşe\"}", bad, &err));
  CHECK(bad.menu_sounds);
  CHECK_EQ(bad.menu_sound_set, 1);
  CHECK_EQ(bad.player_name, std::string("Ayşe"));
  CHECK(settings_from_json("{\"menu_sound_set\": 9}", bad, &err));
  CHECK_EQ(bad.menu_sound_set, 3);
  CHECK(settings_from_json("{\"menu_sound_set\": 0}", bad, &err));
  CHECK_EQ(bad.menu_sound_set, 1);
  // the writer never writes a set outside 1..3
  Settings w;
  w.menu_sound_set = 7;
  CHECK(settings_to_json(w).find("menu_sound_set") == std::string::npos);
}

TEST(b1_actions_through_the_machine) {
  B1Rig r("b1-machine");
  CHECK(r.m->snapshot().settings.menu_sounds);
  CHECK_EQ(r.m->snapshot().settings.menu_sound_set, 1);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetMenuSounds, {}, 0));
  CHECK(!r.m->settings().menu_sounds);
  CHECK(!r.m->snapshot().settings.menu_sounds);
  r.m->apply(make_action(UiActionKind::SetMenuSoundSet, {}, 2));
  CHECK_EQ(r.m->settings().menu_sound_set, 2);
  CHECK_EQ(r.m->snapshot().settings.menu_sound_set, 2);
  // saved at once
  Settings stored;
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK(!stored.menu_sounds);
  CHECK_EQ(stored.menu_sound_set, 2);
  // out of range is clamped
  r.m->apply(make_action(UiActionKind::SetMenuSoundSet, {}, 12));
  CHECK_EQ(r.m->settings().menu_sound_set, 3);
  r.m->apply(make_action(UiActionKind::SetMenuSoundSet, {}, -4));
  CHECK_EQ(r.m->settings().menu_sound_set, 1);
  r.m->apply(make_action(UiActionKind::SetMenuSounds, {}, 1));
  CHECK(r.m->snapshot().settings.menu_sounds);
  // they never touch the game's own sound settings or ask the host for anything
  CHECK(r.m->settings().sound);
  CHECK_EQ(r.m->settings().volume, 100);
  const AppRequests q = r.m->take_requests();
  CHECK(!q.sound_on.has_value() && !q.volume.has_value());
  CHECK_EQ(std::string(to_string(UiActionKind::SetMenuSounds)), std::string("set_menu_sounds"));
  CHECK_EQ(std::string(to_string(UiActionKind::SetMenuSoundSet)), std::string("set_menu_sound_set"));
}
