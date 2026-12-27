// app20/tests/app_tests/test_kucuk2.cpp -- [3.5 KUCUK-2, rulings 239 and 243]
//   * Gelişmiş > "Yetişme payı": Settings::late_cushion_max (key "late_cushion_max": 4 or absent), written only when 4 (a default file stays
//     byte-identical), an old file / a bad value reads as 2, SetLateCushionMax through AppMachine (the settings file, the host request, the
//     snapshot), the action name;
//   * the "Patlatma skorları" shortcut (app/matris_keys.h): L3 and the key K are free unless a player's binding or push-to-talk uses them.
#include <string>

#include "app/app_api.h"
#include "app/matris_keys.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class K2Platform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return 50.0; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct K2Rig {
  test::Scratch dir;
  K2Platform plat;
  std::unique_ptr<AppMachine> m;
  explicit K2Rig(const std::string& name) : dir(name) {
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

TEST(kucuk2_cushion_setting_default_file_is_byte_identical) {
  Settings s;
  CHECK_EQ(s.late_cushion_max, 2);
  const std::string def = settings_to_json(s);
  CHECK(def.find("late_cushion_max") == std::string::npos);   // the default is never written: a default file is byte-identical to 3.1's
  s.late_cushion_max = 4;
  const std::string j = settings_to_json(s);
  CHECK(j.find("\"late_cushion_max\": 4") != std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.late_cushion_max, 4);
  // writing the default again after 4 drops the key
  back.late_cushion_max = 2;
  CHECK(settings_to_json(back).find("late_cushion_max") == std::string::npos);
  CHECK_EQ(settings_to_json(back), def);
}

TEST(kucuk2_cushion_setting_old_file_and_bad_values_read_as_2) {
  Settings out;
  std::string err;
  CHECK(settings_from_json("{\"player_name\": \"Ayşe\", \"volume\": 30}", out, &err));   // an old file: no key
  CHECK_EQ(out.late_cushion_max, 2);
  CHECK_EQ(out.player_name, std::string("Ayşe"));
  for (const char* bad : {"3", "5", "-4", "99", "\"4\"", "null", "true", "4.5", "[4]"}) {   // [KUCUK-3] 0 and 1 are choices now (test_kucuk3.cpp)
    Settings x;
    const std::string doc = std::string("{\"late_cushion_max\": ") + bad + ", \"volume\": 41}";
    CHECK(settings_from_json(doc, x, &err));
    CHECK_EQ(x.late_cushion_max, 2);
    CHECK_EQ(x.volume, 41);   // a bad value never throws the rest of the file away
  }
  Settings four;
  CHECK(settings_from_json("{\"late_cushion_max\": 4}", four, &err));
  CHECK_EQ(four.late_cushion_max, 4);
  // an old file loaded from disk
  test::Scratch d("kucuk2-old");
  test::write_file(d.dir / "launcher_settings.json", "{\"player_name\": \"Bomber7\", \"sound\": true, \"volume\": 60}");
  Settings loaded;
  CHECK(load_settings((d.dir / "launcher_settings.json").u8string(), loaded, &err));
  CHECK_EQ(loaded.late_cushion_max, 2);
  CHECK_EQ(loaded.volume, 60);
}

TEST(kucuk2_cushion_action_updates_settings_and_requests_the_session) {
  K2Rig r("kucuk2-machine");
  CHECK_EQ(r.m->snapshot().settings.late_cushion_max, 2);
  r.m->take_requests();
  r.m->apply(make_action(UiActionKind::SetLateCushionMax, {}, 4));
  CHECK_EQ(r.m->settings().late_cushion_max, 4);
  CHECK_EQ(r.m->snapshot().settings.late_cushion_max, 4);
  AppRequests q = r.m->take_requests();
  CHECK(q.late_cushion_max.has_value() && *q.late_cushion_max == 4);
  CHECK(!q.volume.has_value() && !q.mix_volume.has_value() && !q.sound_on.has_value());   // nothing else moves
  Settings stored;
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));   // written at once
  CHECK_EQ(stored.late_cushion_max, 4);
  // any value but 4 is the default 2
  r.m->apply(make_action(UiActionKind::SetLateCushionMax, {}, 3));
  CHECK_EQ(r.m->settings().late_cushion_max, 2);
  CHECK(r.m->take_requests().late_cushion_max.value_or(0) == 2);
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(stored.late_cushion_max, 2);
  CHECK_EQ(std::string(to_string(UiActionKind::SetLateCushionMax)), std::string("set_late_cushion_max"));
}

TEST(kucuk2_matris_shortcut_is_free_by_default_and_yields_to_bindings) {
  Settings s;
  MatrisShortcut m = matris_shortcut(s);
  CHECK(m.pad);
  CHECK_EQ(m.key, std::string("K"));
  // L3 bound to a DS key of ANY player's pad: the DS key wins, the pad shortcut is off
  Settings p1;
  p1.pads.pads[0].select = "leftstick";
  CHECK(!matris_shortcut(p1).pad);
  CHECK_EQ(matris_shortcut(p1).key, std::string("K"));   // the key is independent
  Settings p3;
  p3.pads.pads[2].x = "leftstick";
  CHECK(!matris_shortcut(p3).pad);
  // L3 as the push-to-talk button
  Settings ptt;
  ptt.voice_ptt_pad = "leftstick";
  CHECK(!matris_shortcut(ptt).pad);
  // the default push-to-talk (a trigger) and the movement mode never take it
  Settings mv;
  mv.pads.pads[0].movement = "lstick";
  CHECK(matris_shortcut(mv).pad);
  CHECK(matris_shortcut(Settings{}).pad);
  // the key: a DS key row or the push-to-talk key set to K (in any case) turns the key shortcut off
  Settings k1;
  k1.keybindings.l = "K";
  CHECK(matris_shortcut(k1).key.empty());
  CHECK(matris_shortcut(k1).pad);
  Settings k2;
  k2.keybindings.start = "k";
  CHECK(matris_shortcut(k2).key.empty());
  Settings k3;
  k3.voice_ptt_key = "K";
  CHECK(matris_shortcut(k3).key.empty());
  // the shipped default maps contain neither
  const KeyBindings kb;
  for (const std::string* b : {&kb.up, &kb.down, &kb.left, &kb.right, &kb.a, &kb.b, &kb.x, &kb.y, &kb.l, &kb.r, &kb.start, &kb.select})
    CHECK(!matris_iequals(*b, kMatrisKey));
  const PadBindings pb;
  for (const std::string* b : {&pb.a, &pb.b, &pb.x, &pb.y, &pb.l, &pb.r, &pb.start, &pb.select}) CHECK(*b != kMatrisPadButton);
  // and the snapshot tells the UI
  K2Rig r("kucuk2-shortcut");
  CHECK(r.m->snapshot().input.matris_pad);
  CHECK_EQ(r.m->snapshot().input.matris_key, std::string("K"));
}
