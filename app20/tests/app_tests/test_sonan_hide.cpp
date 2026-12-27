// app20/tests/app_tests/test_sonan_hide.cpp -- [3.6 D-SAHIP-CEVAP DAR-2, owner 9 Dec 2026] the key and pad button that hide / show the Son An board:
//   * Settings::sonan_hide_key ("H") / sonan_hide_pad ("rightstick"): written only when not the default (a default file stays byte-identical),
//     an old file or a bad value reads as the default, a changed value round-trips;
//   * app/sonan_keys.h: the shortcut is off where the player bound the key / button to the game, push-to-talk or another shortcut; the shipped
//     default maps contain neither default;
//   * Kontroller through AppMachine: the row's listening, the refusal of a taken key / button (listening stays), the accepted choice (saved at once),
//     Escape, "Varsayılana dön" on P1, the snapshot's labels for the board's hint.
#include <string>

#include "app/app_api.h"
#include "app/sonan_keys.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class SPlatform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return 50.0; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct SRig {
  test::Scratch dir;
  SPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit SRig(const std::string& name) : dir(name) {
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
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
  void listen(const char* target, bool pad) { m->apply(make_action(UiActionKind::ControlsBeginListen, target, pad ? 1 : 0, 0)); }
  void key(const char* name) {
    RawInput e;
    e.kind = RawInput::Kind::KeyDown;
    e.key_name = name;
    m->on_raw_input(e);
  }
  void button(const char* name) {
    RawInput e;
    e.kind = RawInput::Kind::PadButtonDown;
    e.button_name = name;
    e.pad.id = 5;
    e.pad.name = "Test pad";
    m->on_raw_input(e);
  }
};

}  // namespace

TEST(sonan_hide_settings_default_file_is_byte_identical_and_round_trips) {
  Settings s;
  CHECK_EQ(s.sonan_hide_key, std::string("H"));
  CHECK_EQ(s.sonan_hide_pad, std::string("rightstick"));
  const std::string def = settings_to_json(s);
  CHECK(def.find("sonan_hide") == std::string::npos);   // the defaults are never written
  s.sonan_hide_key = "J";
  s.sonan_hide_pad = "leftshoulder";
  const std::string j = settings_to_json(s);
  CHECK(j.find("\"sonan_hide_key\": \"J\"") != std::string::npos && j.find("\"sonan_hide_pad\": \"leftshoulder\"") != std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.sonan_hide_key, std::string("J"));
  CHECK_EQ(back.sonan_hide_pad, std::string("leftshoulder"));
  back.sonan_hide_key = "H";
  back.sonan_hide_pad = "rightstick";
  CHECK_EQ(settings_to_json(back), def);   // back to the default: the keys are dropped again
  // an old file, a bad value, a name that is no game-controller button
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Ayşe\"}", old, &err));
  CHECK_EQ(old.sonan_hide_key, std::string("H"));
  CHECK_EQ(old.sonan_hide_pad, std::string("rightstick"));
  Settings bad;
  CHECK(settings_from_json("{\"sonan_hide_key\": 4, \"sonan_hide_pad\": \"lefttrigger\", \"volume\": 33}", bad, &err));
  CHECK_EQ(bad.sonan_hide_key, std::string("H"));
  CHECK_EQ(bad.sonan_hide_pad, std::string("rightstick"));
  CHECK_EQ(bad.volume, 33);
  Settings empty;
  CHECK(settings_from_json("{\"sonan_hide_key\": \"\"}", empty, &err));
  CHECK_EQ(empty.sonan_hide_key, std::string("H"));
}

TEST(sonan_hide_shortcut_is_free_by_default_and_yields_to_bindings) {
  Settings s;
  SonanHideShortcut h = sonan_hide_shortcut(s);
  CHECK_EQ(h.key, std::string("H"));
  CHECK_EQ(h.pad, std::string("rightstick"));
  // the shipped default maps contain neither default (and the voice and "Patlatma skorları" defaults do not either)
  const KeyBindings kb;
  for (const std::string* b : {&kb.up, &kb.down, &kb.left, &kb.right, &kb.a, &kb.b, &kb.x, &kb.y, &kb.l, &kb.r, &kb.start, &kb.select})
    CHECK(!matris_iequals(*b, kSonanHideKeyDefault));
  CHECK(!matris_iequals(s.voice_ptt_key, kSonanHideKeyDefault) && !matris_iequals(s.voice_toggle_key, kSonanHideKeyDefault));
  const PadBindings pb;
  for (const std::string* b : {&pb.a, &pb.b, &pb.x, &pb.y, &pb.l, &pb.r, &pb.start, &pb.select}) CHECK(*b != kSonanHidePadDefault);
  CHECK(s.voice_ptt_pad != kSonanHidePadDefault);
  // a DS key row, push-to-talk or the toggle key bound to H (any case): the key shortcut is off, the pad one stays
  Settings k1;
  k1.keybindings.l = "h";
  CHECK(sonan_hide_shortcut(k1).key.empty() && sonan_hide_shortcut(k1).pad == "rightstick");
  Settings k2;
  k2.voice_ptt_key = "H";
  CHECK(sonan_hide_shortcut(k2).key.empty());
  Settings k3;
  k3.voice_toggle_key = "H";
  CHECK(sonan_hide_shortcut(k3).key.empty());
  // R3 bound to a DS key of ANY player's pad, or to push-to-talk: the pad shortcut is off
  Settings p1;
  p1.pads.pads[0].select = "rightstick";
  CHECK(sonan_hide_shortcut(p1).pad.empty() && sonan_hide_shortcut(p1).key == "H");
  Settings p3;
  p3.pads.pads[2].x = "rightstick";
  CHECK(sonan_hide_shortcut(p3).pad.empty());
  Settings pt;
  pt.voice_ptt_pad = "rightstick";
  CHECK(sonan_hide_shortcut(pt).pad.empty());
  // a chosen key / button that the host or another shortcut owns is no shortcut (the Kontroller row refuses them; a hand-edited file turns it off)
  Settings host;
  host.sonan_hide_key = "Tab";
  CHECK(sonan_hide_shortcut(host).key.empty());
  host.sonan_hide_key = "K";
  CHECK(sonan_hide_shortcut(host).key.empty());   // "Patlatma skorları"
  host.sonan_hide_pad = "leftstick";
  CHECK(sonan_hide_shortcut(host).pad.empty());   // L3
  host.sonan_hide_pad = "dpup";
  CHECK(sonan_hide_shortcut(host).pad.empty());
  host.sonan_hide_pad = "back";
  CHECK(sonan_hide_shortcut(host).pad.empty());
  // a free choice works
  Settings ok;
  ok.sonan_hide_key = "J";
  ok.sonan_hide_pad = "rightshoulder";
  CHECK(sonan_hide_shortcut(ok).pad.empty());   // every pad's R is on it by default: the game keeps it
  for (PadBindings& pb2 : ok.pads.pads) pb2.r = "x";   // every player's R is elsewhere now
  CHECK_EQ(sonan_hide_shortcut(ok).key, std::string("J"));
  CHECK_EQ(sonan_hide_shortcut(ok).pad, std::string("rightshoulder"));
  CHECK(sonan_hide_pad_taken(ok, "x") && !sonan_hide_pad_taken(ok, "rightshoulder"));
}

TEST(sonan_hide_kontroller_rows_listen_refuse_and_save) {
  SRig r("sonan-hide-controls");
  CHECK_EQ(r.m->snapshot().input.sonan_hide_key, std::string("H"));
  CHECK_EQ(r.m->snapshot().input.sonan_hide_pad, std::string("R3"));
  CHECK_EQ(r.m->snapshot().controls.sonan_key.key, std::string("H"));
  CHECK_EQ(r.m->snapshot().controls.sonan_pad.sdl_name, std::string("rightstick"));
  // the key row: a taken key (a DS key, Tab) is refused and the row keeps listening; a free key is taken and saved at once
  r.listen(kSonanKeyTarget, false);
  CHECK(r.m->snapshot().controls.listening.active && r.m->snapshot().controls.listening.target == kSonanKeyTarget);
  r.key("Z");
  CHECK(r.m->snapshot().controls.listening.active && r.m->settings().sonan_hide_key == "H");   // the DS A key: refused
  r.key("Tab");
  CHECK(r.m->snapshot().controls.listening.active && r.m->settings().sonan_hide_key == "H");
  r.key("K");
  CHECK(r.m->snapshot().controls.listening.active && r.m->settings().sonan_hide_key == "H");    // "Patlatma skorları"
  r.key("J");
  CHECK(!r.m->snapshot().controls.listening.active);
  CHECK_EQ(r.m->settings().sonan_hide_key, std::string("J"));
  CHECK_EQ(r.m->snapshot().input.sonan_hide_key, std::string("J"));
  CHECK_EQ(r.m->settings().keybindings.a, std::string("Z"));   // the game's keys are untouched
  Settings stored;
  std::string err;
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(stored.sonan_hide_key, std::string("J"));
  // Escape cancels
  r.listen(kSonanKeyTarget, false);
  r.key("Escape");
  CHECK(!r.m->snapshot().controls.listening.active && r.m->settings().sonan_hide_key == "J");
  // the pad row: a button the game uses (the default B = "a", L3, Select, the D-pad) is refused; a free one is taken
  r.listen(kSonanPadTarget, true);
  CHECK(r.m->snapshot().controls.listening.active && r.m->snapshot().controls.listening.is_pad);
  for (const char* taken : {"a", "b", "leftstick", "back", "dpup", "start"}) {
    r.button(taken);
    CHECK(r.m->snapshot().controls.listening.active && r.m->settings().sonan_hide_pad == "rightstick");
  }
  r.button("rightshoulder");   // the game's R: refused too
  CHECK(r.m->settings().sonan_hide_pad == "rightstick");
  r.key("Escape");   // the pad row listens on the pad, Escape cancels it as push-to-talk's
  CHECK(!r.m->snapshot().controls.listening.active);
  for (int pl = 0; pl < 8; ++pl) r.m->apply(make_action(UiActionKind::ControlsCommitBinding, "R", 1, pl, "x"));   // every player moves the game's R first ...
  r.listen(kSonanPadTarget, true);
  r.button("rightshoulder");   // ... so the right shoulder is free now
  CHECK(!r.m->snapshot().controls.listening.active);
  CHECK_EQ(r.m->settings().sonan_hide_pad, std::string("rightshoulder"));
  CHECK_EQ(r.m->snapshot().input.sonan_hide_pad, std::string("Sağ omuz"));
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(stored.sonan_hide_pad, std::string("rightshoulder"));
  // P1's "Varsayılana dön" brings both back (and the game's keys)
  r.m->apply(make_action(UiActionKind::ControlsResetDefaults, {}, 0, 0));
  CHECK_EQ(r.m->settings().sonan_hide_key, std::string("H"));
  CHECK_EQ(r.m->settings().sonan_hide_pad, std::string("rightstick"));
  CHECK(load_settings(r.settings_path(), stored, &err));
  CHECK_EQ(settings_to_json(stored).find("sonan_hide"), std::string::npos);   // the file is the default again
}

TEST(sonan_hide_taken_key_off_in_the_snapshot) {
  SRig r("sonan-hide-off");
  // the player binds H to a DS key (Kontroller): the board's key is off and its hint says nothing
  r.m->apply(make_action(UiActionKind::ControlsCommitBinding, "L", 0, 0, "H"));
  CHECK(r.m->snapshot().input.sonan_hide_key.empty());
  CHECK_EQ(r.m->snapshot().input.sonan_hide_pad, std::string("R3"));   // the pad one is independent
}
