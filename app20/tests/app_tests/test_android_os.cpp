// app20/tests/app_tests/test_android_os.cpp -- [AND-OS] Os::Android: the platform flags, the local-play entries (refused by AND-OS, open again since
// PARTY-MOB: ruling 175, s63; the phone / tablet rules are in test_party_mob.cpp),
// "Videoya çevir" ([3.7 P-TELEFON] ruling 419 lifted s52 for phones: test_p_telefon.cpp), the app's own data folder, no "open folder" fix. Pure app/ logic: runs on every host.
#include <filesystem>
#include <optional>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {
app::AppConfig android_cfg(const std::string& base) {
  app::AppConfig c;
  c.os = app::Os::Android;
  c.v3_setup = false;
  c.base_dir = base;   // the host passes the app's own files folder
  return c;
}
}  // namespace

TEST(android_platform_flags) {
  test::Scratch s("and-os-flags");
  app::AppMachine m(android_cfg(s.dir.u8string()), app::AppServices{});
  const UiPlatform p = m.snapshot().platform;
  CHECK(p.kind == PlatformKind::Android);
  CHECK(p.has_touch);
  CHECK(!p.has_keyboard);
  CHECK(!p.has_mouse);
  CHECK(!p.can_open_folder);       // no "Klasörü aç"
  CHECK(p.can_export_video);       // [3.7 P-TELEFON] ruling 419 (was: none, s52)
  CHECK(p.can_local_play);         // [PARTY-MOB] Parti Modu / Tek Oyunculu are back (ruling 175)
  CHECK(p.online_party);           // [PARTY-MOB] s63: the Party players can be taken into a room
  CHECK(!p.is_switch && !p.is_windows && !p.is_macos);
  CHECK(!p.can_host_internet);     // the AppConfig default (console_inet_host off); the shipped phone sets it: machine_andkur_* (Y-ANDKUR)
  // the others keep the full set
  for (app::Os os : {app::Os::MacOs, app::Os::Windows, app::Os::Linux}) {
    app::AppConfig c = android_cfg(s.dir.u8string());
    c.os = os;
    app::AppMachine d(c, app::AppServices{});
    const UiPlatform q = d.snapshot().platform;
    CHECK(q.can_local_play && q.can_export_video && q.can_open_folder && q.online_party && !q.has_touch);
  }
}

TEST(android_opens_the_local_play_entries) {   // [PARTY-MOB] was android_refuses_the_local_play_entries (AND-OS)
  test::Scratch s("and-os-local");
  app::AppMachine m(android_cfg(s.dir.u8string()), app::AppServices{});
  CHECK(m.state() == AppState::Home);
  m.apply(nav_action(AppState::Party));
  CHECK(m.state() == AppState::Party);   // the board opens
  m.post_command("ui home");
  m.tick(0.1);
  m.post_command("ui party");
  m.tick(0.1);
  CHECK(m.state() == AppState::Party);
  bool refused = false;
  for (const auto& e : m.take_events())
    if (e.event == "local_play_refused") refused = true;
  CHECK(!refused);
  // LAN and İnternet open as before
  m.apply(nav_action(AppState::Lan));
  CHECK(m.state() == AppState::Lan);
}

TEST(android_has_video_export_and_no_open_folder_fix) {
  test::Scratch s("and-os-video");
  app::AppConfig c = android_cfg(s.dir.u8string());
  CHECK(!app::AppMachine(c, app::AppServices{}).snapshot().replay.list.can_export);   // a phone without an encoder
  c.video_export = true;
  c.replay_playback = true;
  app::AppMachine m(c, app::AppServices{});
  CHECK(m.snapshot().replay.list.can_export);   // [3.7 P-TELEFON] ruling 419
  app::AppConfig d = c;
  d.os = app::Os::MacOs;
  app::AppMachine dm(d, app::AppServices{});
  CHECK(dm.snapshot().replay.list.can_export);   // the desktop's unchanged
  // [E-FREEBIOS] ruling 283: no BIOS card names a folder anywhere (the code is never raised any more)
  CHECK(app::make_problem(ProblemCode::BiosMissing, app::Os::Android, "").fix == FixKind::None);
  CHECK(app::make_problem(ProblemCode::BiosMissing, app::Os::MacOs, "").fix == FixKind::None);
}

TEST(android_data_folder_is_the_apps_own) {
  test::Scratch s("and-os-data");
  CHECK(!app::user_data_dir_for(app::Os::Android, [](const std::string&) -> std::optional<std::string> { return std::nullopt; }).has_value());
  app::AppMachine m(android_cfg(s.dir.u8string()), app::AppServices{});
  const UiFrameInput in = m.snapshot();
  CHECK(!in.identity.data_dir_display.empty());
  CHECK(std::filesystem::exists(s.dir / "saves"));   // created in the folder the host named, like a console's
}

TEST(android_setup_uses_the_picker_not_drops_or_fixed_paths) {
  for (app::Os os : {app::Os::Android, app::Os::MacOs}) {
    test::Scratch s(os == app::Os::Android ? "and-os-setup-a" : "and-os-setup-m");
    app::AppConfig c;
    c.os = os;
    c.v3_setup = true;
    c.can_pick_files = true;   // the host's picker (SAF on Android: AND-7)
    c.env = test::env_of({{"BLT2_CONFIG_DIR", (s.dir / "data").u8string()}});
    app::AppMachine m(c, app::AppServices{});
    const UiFrameInput in = m.snapshot();
    CHECK(in.state == AppState::Setup);
    CHECK(in.setup.can_pick);               // "Dosya seç" on every row
    CHECK(!in.setup.fixed_paths);           // not the console's fixed SD paths
    CHECK_EQ(in.setup.can_drop, os != app::Os::Android);   // no drag and drop on a phone
  }
}
