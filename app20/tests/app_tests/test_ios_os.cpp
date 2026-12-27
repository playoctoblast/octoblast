// app20/tests/app_tests/test_ios_os.cpp -- [IOS-OS] Os::IOS and PlatformKind::IOS: the enums' values, the platform flags (touch, no
// "open folder", no video export, Kurulum through the picker, Parti Modu and single player open: ruling 173), the app's own data
// folder, no "open folder" fix, the mobile() helper. Pure app/ logic: runs on every host.
#include <filesystem>
#include <optional>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;

namespace {
app::AppConfig ios_cfg(const std::string& base) {
  app::AppConfig c;
  c.os = app::Os::IOS;
  c.v3_setup = false;
  c.base_dir = base;   // the host passes the app's own folder
  return c;
}
}  // namespace

TEST(ios_enums_are_appended_without_renumbering) {
  CHECK_EQ(int(app::Os::Windows), 0);
  CHECK_EQ(int(app::Os::MacOs), 1);
  CHECK_EQ(int(app::Os::Linux), 2);
  CHECK_EQ(int(app::Os::Switch), 3);
  CHECK_EQ(int(app::Os::Ps4), 4);
  CHECK_EQ(int(app::Os::Android), 5);
  CHECK_EQ(int(app::Os::IOS), 6);
  CHECK_EQ(int(PlatformKind::Mac), 0);
  CHECK_EQ(int(PlatformKind::Windows), 1);
  CHECK_EQ(int(PlatformKind::Linux), 2);
  CHECK_EQ(int(PlatformKind::Switch), 3);
  CHECK_EQ(int(PlatformKind::Ps4), 4);
  CHECK_EQ(int(PlatformKind::Android), 5);
  CHECK_EQ(int(PlatformKind::IOS), 6);
  CHECK(app::is_mobile_os(app::Os::Android) && app::is_mobile_os(app::Os::IOS));
  CHECK(!app::is_mobile_os(app::Os::MacOs) && !app::is_mobile_os(app::Os::Windows) && !app::is_mobile_os(app::Os::Linux) &&
        !app::is_mobile_os(app::Os::Switch) && !app::is_mobile_os(app::Os::Ps4));
  for (PlatformKind k : {PlatformKind::Mac, PlatformKind::Windows, PlatformKind::Linux, PlatformKind::Switch, PlatformKind::Ps4}) {
    UiPlatform p;
    p.kind = k;
    CHECK(!p.mobile());
  }
  UiPlatform a, i;
  a.kind = PlatformKind::Android;
  i.kind = PlatformKind::IOS;
  CHECK(a.mobile() && i.mobile());
}

TEST(ios_platform_flags) {
  test::Scratch s("ios-os-flags");
  app::AppMachine m(ios_cfg(s.dir.u8string()), app::AppServices{});
  const UiPlatform p = m.snapshot().platform;
  CHECK(p.kind == PlatformKind::IOS);
  CHECK(p.has_touch);
  CHECK(!p.has_keyboard);
  CHECK(!p.has_mouse);
  CHECK(!p.can_open_folder);       // no "Klasörü aç"
  CHECK(p.can_export_video);       // [3.7 P-TELEFON] ruling 419 (was: none, s52)
  CHECK(p.can_local_play);         // ruling 173: Parti Modu and single player
  CHECK(p.online_party);
  CHECK(!p.is_switch && !p.is_windows && !p.is_macos);
  CHECK(!p.can_host_internet);     // no relay child process on an iPhone / iPad (console_inet_host is off)
  CHECK(p.mobile());
}

TEST(ios_opens_the_local_play_entries) {
  test::Scratch s("ios-os-local");
  app::AppMachine m(ios_cfg(s.dir.u8string()), app::AppServices{});
  CHECK(m.state() == AppState::Home);
  m.apply(nav_action(AppState::Party));
  CHECK(m.state() == AppState::Party);
  bool refused = false;
  for (const auto& e : m.take_events())
    if (e.event == "local_play_refused") refused = true;
  CHECK(!refused);
  m.apply(nav_action(AppState::Lan));
  CHECK(m.state() == AppState::Lan);
}

TEST(ios_has_video_export_and_no_open_folder_fix) {
  test::Scratch s("ios-os-video");
  app::AppConfig c = ios_cfg(s.dir.u8string());
  CHECK(!app::AppMachine(c, app::AppServices{}).snapshot().replay.list.can_export);   // a phone without an encoder
  c.video_export = true;
  c.replay_playback = true;
  app::AppMachine m(c, app::AppServices{});
  CHECK(m.snapshot().replay.list.can_export);   // [3.7 P-TELEFON] ruling 419
  // [E-FREEBIOS] ruling 283: no BIOS card names a folder anywhere (the code is never raised any more)
  CHECK(app::make_problem(ProblemCode::BiosMissing, app::Os::IOS, "").fix == FixKind::None);
  CHECK(app::make_problem(ProblemCode::BiosMissing, app::Os::MacOs, "").fix == FixKind::None);
}

TEST(ios_data_folder_is_the_apps_own) {
  test::Scratch s("ios-os-data");
  CHECK(!app::user_data_dir_for(app::Os::IOS, [](const std::string&) -> std::optional<std::string> { return std::nullopt; }).has_value());
  app::AppMachine m(ios_cfg(s.dir.u8string()), app::AppServices{});
  const UiFrameInput in = m.snapshot();
  CHECK(!in.identity.data_dir_display.empty());
  CHECK(std::filesystem::exists(s.dir / "saves"));
}

TEST(ios_setup_uses_the_picker_not_drops_or_fixed_paths) {
  test::Scratch s("ios-os-setup");
  app::AppConfig c;
  c.os = app::Os::IOS;
  c.v3_setup = true;
  c.can_pick_files = true;   // the host's picker (UIDocumentPicker: IOS-1)
  c.env = test::env_of({{"BLT2_CONFIG_DIR", (s.dir / "data").u8string()}});
  app::AppMachine m(c, app::AppServices{});
  const UiFrameInput in = m.snapshot();
  CHECK(in.state == AppState::Setup);
  CHECK(in.setup.can_pick);
  CHECK(!in.setup.fixed_paths);
  CHECK(!in.setup.can_drop);   // no window to drop files on
}
