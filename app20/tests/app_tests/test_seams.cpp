// app20/tests/app_tests/test_seams.cpp -- the first tests: they pin the seam headers and the skeleton
// AppMachine. Track C adds the ported Rust tests next to this file; nothing here is to be deleted.
#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;

TEST(build_ports_are_separate_from_live) {
  // Rust: test_app_identity_is_separate / "port constant != 26700"
  // test channel: other port and folder than the live line; live channel (Canlı 2.0): the 1.0 app's port and folder
  if (app::kLiveChannel) {
    CHECK_EQ(app::kDefaultLobbyPort, app::kLiveLobbyPort);
    CHECK_EQ(app::kDefaultLobbyPort, 26700);
    // PKG-35-YALIN round 2: the v3 public channel's live folder is "Octoblast" (app_api.h); the 2.x live line keeps the 1.0 name
    CHECK_EQ(std::string(app::kAppDirName), std::string(app::kPublicBrand ? "Octoblast" : "Bomberman Land Touch 2"));
  } else {
    CHECK(app::kDefaultLobbyPort != app::kLiveLobbyPort);
    CHECK_EQ(app::kDefaultLobbyPort, 26790);
    CHECK_EQ(std::string(app::kAppDirName).find("TEST") != std::string::npos, true);
  }
}

TEST(ds_rect_is_centred_and_two_by_three) {
  const UiRect a = default_ds_rect(1280, 720);
  CHECK_EQ(a.x, 400);
  CHECK_EQ(a.y, 0);
  CHECK_EQ(a.w, 480);
  CHECK_EQ(a.h, 720);
  const UiRect b = default_ds_rect(1920, 1080);
  CHECK_EQ(b.w, 720);
  CHECK_EQ(b.x, 600);
  const UiRect narrow = default_ds_rect(600, 1000);  // too narrow for full height: fit by width
  CHECK_EQ(narrow.w, 600);
  CHECK_EQ(narrow.h, 900);
  CHECK_EQ(narrow.y, 50);
}

TEST(ui_text_follows_the_language) {
  const UiText t("Merhaba", "Hello");
  CHECK_EQ(t.get(Lang::Tr), std::string("Merhaba"));
  CHECK_EQ(t.get(Lang::En), std::string("Hello"));
  CHECK_EQ(UiText::same("Ayse").get(Lang::En), std::string("Ayse"));
  CHECK(UiText().empty());
}

TEST(action_and_state_names_are_stable) {
  CHECK_EQ(std::string(to_string(UiActionKind::StartMatch)), std::string("start_match"));
  CHECK_EQ(std::string(to_string(UiActionKind::SaveServerAddress)), std::string("save_server_address"));
  CHECK_EQ(std::string(to_string(AppState::MatchMenu)), std::string("match_menu"));
  const UiAction n = nav_action(AppState::Controls, 2);
  CHECK(n.kind == UiActionKind::Navigate);
  CHECK_EQ(n.value, static_cast<int>(AppState::Controls));
  CHECK_EQ(n.index, 2);
}

namespace {
app::AppConfig config_for(app::Os os) {
  app::AppConfig c;
  c.os = os;
  c.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
  return c;
}

// [v3.1 SW-TEST-SDMC] a Switch AppMachine without BLT2_CONFIG_DIR keeps its data in "sdmc:/switch/blt2" (the console's
// fixed folder), which on the desk is a path relative to the working folder: the test runs in a scratch working folder
// (removed afterwards) instead of leaving sdmc:/switch/blt2/launcher_settings.json in the build tree
struct ScratchCwd {
  test::Scratch scratch;
  std::filesystem::path old;
  explicit ScratchCwd(const std::string& name) : scratch(name), old(std::filesystem::current_path()) {
    std::filesystem::current_path(scratch.dir);
  }
  ~ScratchCwd() {
    std::error_code ec;
    std::filesystem::current_path(old, ec);   // before Scratch removes the folder (members go after this body)
  }
};
}  // namespace

TEST(machine_navigation_and_back_stack) {
  app::AppMachine m(config_for(app::Os::MacOs), app::AppServices{});
  CHECK(m.state() == AppState::Home);
  m.apply(nav_action(AppState::Settings));
  m.apply(nav_action(AppState::Advanced));
  CHECK(m.state() == AppState::Advanced);
  m.apply(make_action(UiActionKind::Back));
  CHECK(m.state() == AppState::Settings);  // Gelişmiş returns to Ayarlar ...
  m.apply(make_action(UiActionKind::Back));
  CHECK(m.state() == AppState::Home);      // ... which returns to where it was opened from
  m.apply(make_action(UiActionKind::Back));
  CHECK(m.state() == AppState::Home);
}

TEST(machine_settings_actions_reach_the_snapshot) {
  app::AppMachine m(config_for(app::Os::MacOs), app::AppServices{});
  m.apply(make_action(UiActionKind::SetPlayerName, "Ayse"));
  m.apply(make_action(UiActionKind::SetFpsCounter, {}, 1));
  m.apply(make_action(UiActionKind::SetLanguage, {}, static_cast<int>(Lang::En)));
  const UiFrameInput in = m.snapshot();
  CHECK_EQ(in.settings.player_name, std::string("Ayse"));
  CHECK(in.settings.fps_counter_on);
  CHECK(in.settings.language == Lang::En);
  CHECK(in.party.slots[0].joined);
}

TEST(switch_cannot_host_lan_desktop_can) {
  ScratchCwd cwd("seams-switch");   // the Switch machines below write sdmc:/switch/blt2/ under it
  app::AppMachine sw(config_for(app::Os::Switch), app::AppServices{});
  CHECK(sw.snapshot().platform.is_switch);
  CHECK(!sw.snapshot().platform.can_host_lan);
  CHECK(!sw.snapshot().platform.can_host_internet);   // B2-F1 (polish 2): the Switch only joins
  // [v3 T1] ruling 69 F3: the host-set field turns İnternet hosting on for a console; LAN stays off (F4)
  app::AppConfig swc = config_for(app::Os::Switch);
  swc.console_inet_host = true;
  app::AppMachine swi(swc, app::AppServices{});
  CHECK(swi.snapshot().platform.can_host_internet);
  CHECK(!swi.snapshot().platform.can_host_lan);
  app::AppMachine win(config_for(app::Os::Windows), app::AppServices{});
  CHECK(win.snapshot().platform.can_host_lan);
  CHECK(win.snapshot().platform.can_host_internet);
  CHECK(win.snapshot().platform.is_windows);
}

TEST(automation_verbs_drive_the_machine) {
  app::AppMachine m(config_for(app::Os::MacOs), app::AppServices{});
  m.post_command("ui lan");
  m.post_command("shot lan_empty");
  m.tick(1.0);
  CHECK(m.state() == AppState::Lan);
  const app::AppRequests r = m.take_requests();
  CHECK(r.screenshot_name.has_value());
  CHECK_EQ(r.screenshot_name.value_or(""), std::string("lan_empty"));
  const auto events = m.take_events();
  bool saw_screen = false;
  for (const auto& e : events) saw_screen = saw_screen || e.event == "ui_screen";
  CHECK(saw_screen);
}
