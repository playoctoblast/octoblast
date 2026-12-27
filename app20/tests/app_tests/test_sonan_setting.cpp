// app20/tests/app_tests/test_sonan_setting.cpp -- [3.5 SONAN-35] the Son An switch: "son_an" (Ayarlar "Son An", ruling 161: on in
// every mode by default, the player can turn it off). Default on, a default settings file stays byte-identical (the key is
// written only when off), round trip, lenient reading, the UiAction through AppMachine and the snapshot the UI reads. The save
// file and the room identity inputs of the game never see it (settings only).
#include <string>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class SonAnPlatform final : public PlatformServices {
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

struct SonAnRig {
  test::Scratch dir;
  SonAnPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit SonAnRig(const std::string& name) : dir(name) {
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

TEST(sonan_setting_defaults_on_and_the_file_stays_byte_identical) {
  Settings s;
  CHECK(s.son_an);
  CHECK(settings_to_json(s).find("son_an") == std::string::npos);   // not written while on: old and new files read the same
  UiSettings u;
  CHECK(u.son_an);
}

TEST(sonan_setting_round_trip_and_lenient_reading) {
  Settings s;
  s.son_an = false;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(!back.son_an);
  s.son_an = true;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK(back.son_an);
  Settings old;   // a 3.1 file (no key) means on
  CHECK(settings_from_json("{\"player_name\": \"Bomber7\", \"sound\": true}", old, &err));
  CHECK(old.son_an);
  Settings bad;   // a broken value keeps the default and never throws the rest of the file away
  CHECK(settings_from_json("{\"son_an\": \"no\", \"player_name\": \"Ayşe\"}", bad, &err));
  CHECK(bad.son_an);
  CHECK_EQ(bad.player_name, std::string("Ayşe"));
}

TEST(sonan_setting_action_through_the_machine) {
  SonAnRig r("sonan-machine");
  CHECK(r.m->snapshot().settings.son_an);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetSonAn, {}, 0));
  CHECK(!r.m->settings().son_an);
  CHECK(!r.m->snapshot().settings.son_an);
  Settings stored;   // saved at once
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK(!stored.son_an);
  r.m->apply(make_action(UiActionKind::SetSonAn, {}, 1));
  CHECK(r.m->snapshot().settings.son_an);
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK(stored.son_an);
  // it touches nothing else and asks the host for nothing
  CHECK(r.m->settings().sound);
  CHECK(r.m->settings().menu_sounds);
  CHECK_EQ(r.m->settings().volume, 100);
  const AppRequests q = r.m->take_requests();
  CHECK(!q.sound_on.has_value() && !q.volume.has_value());
  CHECK_EQ(std::string(to_string(UiActionKind::SetSonAn)), std::string("set_son_an"));
}
