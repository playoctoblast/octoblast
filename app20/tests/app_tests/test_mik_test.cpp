// app20/tests/app_tests/test_mik_test.cpp -- [3.6 MIK-TEST] (Açık İşler O-015) the app side of Ayarlar > Sesli sohbet's microphone
// test: the request starts only on that board with voice on, outside a room and a match; it is dropped when the board is left
// (Geri, any other screen), when voice goes off, when a room appears and when a match starts; its "Kendimi duyayım" box only
// while the test is asked and off at every new test; the automation verbs; the snapshot's fields and the reasons a test cannot
// start (4 room, 5 match, 6 voice off); nothing of it is saved (the player's voice settings stay as they were).
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class MtPlatform final : public PlatformServices {
 public:
  double t = 10.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "192.168.1.9"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class MtLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override { return {}; }
  void seat() {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:26900";
    s.room_id = "ODA-7";
    s.slot = 0;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.max_players = 8;
    LobbyPlayer p;
    p.slot = 0;
    p.name = "Ayşe";
    p.is_host = true;
    s.room.players.push_back(p);
    snap = s;
  }
};

struct MtRig {
  test::Scratch dir;
  MtPlatform plat;
  MtLobby lobby;
  std::unique_ptr<AppMachine> m;
  explicit MtRig(const std::string& name, bool voice = true) : dir(name) {
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.voice_available = voice;
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  void tick() { m->tick(plat.t += 0.1); }
  void to_board() {
    m->apply(nav_action(AppState::Settings));
    m->apply(nav_action(AppState::Voice));
    tick();
  }
  void act(UiActionKind k, int v) { m->apply(make_action(k, {}, v)); }
  UiVoice voice() const { return m->snapshot().voice; }
};

}  // namespace

TEST(mik_test_actions_names) {
  CHECK_EQ(std::string(to_string(UiActionKind::VoiceMicTest)), std::string("voice_mic_test"));
  CHECK_EQ(std::string(to_string(UiActionKind::VoiceMicTestListen)), std::string("voice_mic_test_listen"));
}

TEST(mik_test_starts_only_on_the_board_and_ends_when_it_is_left) {
  MtRig r("mt-board");
  // not on the board: refused
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(!r.voice().mic_test);
  CHECK(!r.m->voice_mic_test().asked);
  r.to_board();
  CHECK(r.m->state() == AppState::Voice);
  CHECK(r.m->voice_mic_test().board);
  CHECK_EQ(int(r.voice().mic_test_state), 0);   // nothing stops a test here
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test);
  CHECK(r.m->voice_mic_test().asked);
  CHECK(!r.voice().mic_test_listen);   // "Kendimi duyayım" starts off
  r.act(UiActionKind::VoiceMicTestListen, 1);
  CHECK(r.voice().mic_test_listen);
  CHECK(r.m->voice_mic_test().listen);
  r.act(UiActionKind::VoiceMicTestListen, 0);
  CHECK(!r.voice().mic_test_listen);
  r.act(UiActionKind::VoiceMicTestListen, 1);
  // "Geri" leaves the board: the test ends
  r.m->apply(make_action(UiActionKind::Back));
  r.tick();
  CHECK(r.m->state() != AppState::Voice);
  CHECK(!r.voice().mic_test && !r.voice().mic_test_listen);
  CHECK(!r.m->voice_mic_test().asked && !r.m->voice_mic_test().listen);
  // back on the board: no test until asked again, and a new test starts with the box off
  r.m->apply(nav_action(AppState::Voice));
  r.tick();
  CHECK(!r.voice().mic_test);
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test && !r.voice().mic_test_listen);
  // any other screen ends it too (Home)
  r.m->apply(nav_action(AppState::Home));
  CHECK(!r.voice().mic_test);
  // the stop button
  r.to_board();
  r.act(UiActionKind::VoiceMicTest, 1);
  r.act(UiActionKind::VoiceMicTestListen, 1);
  r.act(UiActionKind::VoiceMicTest, 0);
  CHECK(!r.voice().mic_test && !r.voice().mic_test_listen);
}

TEST(mik_test_box_alone_does_nothing_and_settings_are_untouched) {
  MtRig r("mt-box");
  r.to_board();
  const Settings before = r.m->settings();
  r.act(UiActionKind::VoiceMicTestListen, 1);   // no test asked: the box alone does nothing (the UI sends the test first)
  CHECK(!r.voice().mic_test_listen);
  r.act(UiActionKind::VoiceMicTest, 1);
  r.act(UiActionKind::VoiceMicTestListen, 1);
  r.tick();
  const Settings& after = r.m->settings();
  CHECK_EQ(after.voice_enabled, before.voice_enabled);
  CHECK_EQ(after.voice_always_on, before.voice_always_on);
  CHECK_EQ(after.voice_volume, before.voice_volume);
  CHECK_EQ(after.voice_mic_gain, before.voice_mic_gain);
  CHECK_EQ(after.voice_mic, before.voice_mic);
  CHECK_EQ(after.voice_ptt_key, before.voice_ptt_key);
  CHECK_EQ(after.voice_ptt_pad, before.voice_ptt_pad);
  CHECK(!r.m->voice_always_on_now());
}

TEST(mik_test_voice_off_stops_it_and_blocks_it) {
  MtRig r("mt-voiceoff");
  r.to_board();
  r.act(UiActionKind::VoiceMicTest, 1);
  r.act(UiActionKind::VoiceMicTestListen, 1);
  r.act(UiActionKind::SetVoiceEnabled, 0);
  CHECK(!r.voice().mic_test && !r.voice().mic_test_listen);
  CHECK_EQ(int(r.voice().mic_test_state), 6);
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(!r.voice().mic_test);
  r.act(UiActionKind::SetVoiceEnabled, 1);
  CHECK_EQ(int(r.voice().mic_test_state), 0);
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test);
  // `voice off` (automation) is caught by the next tick
  r.m->post_command("voice off");
  r.tick();
  CHECK(!r.voice().mic_test);
}

TEST(mik_test_a_room_stops_it_and_blocks_it) {
  MtRig r("mt-room");
  r.to_board();
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test);
  r.lobby.seat();   // a room appears (the board stays up)
  r.tick();
  CHECK(!r.voice().mic_test);
  CHECK(!r.m->voice_mic_test().asked);
  CHECK_EQ(int(r.voice().mic_test_state), 4);
  r.act(UiActionKind::VoiceMicTest, 1);   // refused while in the room
  CHECK(!r.voice().mic_test);
  r.lobby.snap.reset();
  r.tick();
  CHECK_EQ(int(r.voice().mic_test_state), 0);
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test);
}

TEST(mik_test_a_match_stops_it_and_blocks_it) {
  MtRig r("mt-match");
  r.to_board();
  r.act(UiActionKind::VoiceMicTest, 1);
  CHECK(r.voice().mic_test);
  r.act(UiActionKind::StartSingle, 0);   // a match starts (whatever path asked for it)
  r.tick();
  CHECK(!r.voice().mic_test);
  CHECK(r.m->voice_mic_test().in_match);
  // Ayarlar > Sesli sohbet opened from the Tab menu while the match runs: no test, reason 5
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::InGame;
  r.m->on_session_event(ev, {});
  r.m->apply(make_action(UiActionKind::MenuOpen));
  r.m->apply(nav_action(AppState::Settings));
  r.m->apply(nav_action(AppState::Voice));
  r.tick();
  if (r.m->state() == AppState::Voice) {
    CHECK_EQ(int(r.voice().mic_test_state), 5);
    r.act(UiActionKind::VoiceMicTest, 1);
    CHECK(!r.voice().mic_test);
  }
}

TEST(mik_test_automation_verbs_and_no_voice_build) {
  MtRig r("mt-auto");
  r.to_board();
  r.m->post_command("voice test on");
  r.tick();
  CHECK(r.voice().mic_test);
  r.m->post_command("voice testlisten on");
  r.tick();
  CHECK(r.voice().mic_test_listen);
  r.m->post_command("voice testlisten off");
  r.tick();
  CHECK(!r.voice().mic_test_listen);
  r.m->post_command("voice test off");
  r.tick();
  CHECK(!r.voice().mic_test);
  // a build without voice: never asked, no reason shown
  MtRig n("mt-novoice", false);
  n.to_board();
  n.act(UiActionKind::VoiceMicTest, 1);
  CHECK(!n.voice().mic_test);
  CHECK_EQ(int(n.voice().mic_test_state), 0);
}

// [3.6 S-HAZIRLIK, Y-027] the owner's English wording of the PS4 host's two warning toasts (14 Dec 2026); the Turkish
// texts are the ones of 6 Dec 2026, unchanged.
TEST(mik_test_host_notice_texts) {
  MtRig r("mt-hostnotice");
  const size_t before = r.m->snapshot().toasts.size();
  r.act(UiActionKind::HostNotice, 1);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.toasts.size() == before + 1 && in.toasts.back().kind == ToastKind::Warn);
  CHECK_EQ(in.toasts.back().text.tr, std::string("Mikrofon açılamadı. Diğerleri seni duyamıyor."));
  CHECK_EQ(in.toasts.back().text.en, std::string("Couldn't access the microphone. The others can't hear you."));
  r.act(UiActionKind::HostNotice, 2);
  in = r.m->snapshot();
  CHECK(in.toasts.size() == before + 2 && in.toasts.back().kind == ToastKind::Warn);
  CHECK_EQ(in.toasts.back().text.tr, std::string("Oyun sesi açılamadı. Uygulamayı kapatıp yeniden aç."));
  CHECK_EQ(in.toasts.back().text.en, std::string("Couldn't start the game sound. Close the app and open it again."));
}
