// app20/tests/app_tests/test_c_pay_oda.cpp -- [3.6 C-PAY-ODA, owner 7 Dec 2026] the room's "Yetişme payı":
//   * the choice mapping: "Oyuncu" (-1, absent) -> the device's own Gelişmiş value; 0 | 1 | 2 | 4 -> that number whatever the own value;
//     3 and every other value read as "Oyuncu" (cushion_in force, room_cush_choice);
//   * the wire: RoomLcap.cush and the CreateRoom / SetRoomOptions `cush` (CUSH_PLAYER = 255) parsed and written back; a malformed or
//     out-of-choice value reads as absent; a room left at "Oyuncu" writes no field (the line before, byte for byte);
//   * the settings file: room_cush is never written and an old file's key is ignored (B-ONAY-278: the panel opens at "Oyuncu" every time);
//   * AppMachine: the owner's SetRoomCush (index 0 = the next room, 1 = the room -> SetRoomOptions), a member's cushion follows the
//     room's number and returns to its own value with "Oyuncu" / on leaving (AppRequests::late_cushion_max, late_cushion_in_force),
//     its own setting is never overwritten, an older server (no lcap) keeps the own value, CreateRoom carries the choice.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "session/net_late.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

TEST(c_pay_oda_choice_mapping) {
  // Oyuncu: the own value (itself read like Gelişmiş: anything outside 0 | 1 | 2 | 4 is 2)
  for (int own : {0, 1, 2, 4}) CHECK_EQ(cushion_in_force(own, kRoomCushPlayer), own);
  CHECK_EQ(cushion_in_force(3, kRoomCushPlayer), 2);
  // a number: that number whatever the own value
  for (int own : {0, 1, 2, 4})
    for (int room : {0, 1, 2, 4}) CHECK_EQ(cushion_in_force(own, room), room);
  // 3 and anything else are no room choice: Oyuncu
  for (int bad : {3, 5, 9, 255, -7}) {
    CHECK_EQ(room_cush_choice(bad), kRoomCushPlayer);
    CHECK_EQ(cushion_in_force(4, bad), 4);
  }
  // the session side reads the same four numbers (net_late.h cushion_max_of)
  for (int v : {0, 1, 2, 4}) CHECK_EQ(session::netlate::cushion_max_of(cushion_in_force(2, v)), v);
}

TEST(c_pay_oda_wire_lines) {
  // a room state with the room's number, and one at "Oyuncu" (no field)
  const std::string with =
      R"({"RoomState":{"room":{"room_id":"ODA-001","room_name":"Oda","max_players":8,"in_game":false,"players":[],"chat":[],"lcap":{"l_max":5,"bound":9,"cush":4}},"launch":null}})";
  ServerResponse r;
  std::string err;
  CHECK(parse_response(with, r, &err));
  CHECK(r.room.lcap.has_value() && r.room.lcap->cush == std::optional<int>(4));
  CHECK_EQ(to_json_line(r), with);
  const std::string without =
      R"({"RoomState":{"room":{"room_id":"ODA-001","room_name":"Oda","max_players":8,"in_game":false,"players":[],"chat":[],"lcap":{"l_max":5,"bound":9}},"launch":null}})";
  CHECK(parse_response(without, r, &err));
  CHECK(r.room.lcap.has_value() && !r.room.lcap->cush);
  CHECK_EQ(to_json_line(r), without);
  // 3, 255 or a string from a server: "Oyuncu" (never an error)
  for (const char* bad : {"3", "255", "\"4\"", "-1"}) {
    const std::string line = std::string(R"({"RoomState":{"room":{"room_id":"ODA-001","room_name":"Oda","max_players":8,"in_game":false,"players":[],"chat":[],"lcap":{"l_max":5,"bound":9,"cush":)") +
                             bad + "}},\"launch\":null}}";
    CHECK(parse_response(line, r, &err));
    CHECK(r.room.lcap.has_value() && !r.room.lcap->cush);
  }
  // requests: SetRoomOptions cush alone, and "Oyuncu" (255)
  ClientRequest q;
  q.kind = ClientRequest::Kind::SetRoomOptions;
  q.room_id = "ODA-001";
  q.slot = 0;
  q.player_token = "t";
  q.cush = 0;
  CHECK_EQ(to_json_line(q), std::string(R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","cush":0}})"));
  q.cush = kCushPlayerWire;
  q.l_max = 3;
  const std::string both = R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","l_max":3,"cush":255}})";
  CHECK_EQ(to_json_line(q), both);
  ClientRequest back;
  CHECK(parse_request(both, back, &err));
  CHECK(back.cush == std::optional<int>(255) && back.l_max == std::optional<int>(3));
  CHECK(parse_request(R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"cush":3}})", back, &err));
  CHECK(!back.cush);   // no choice: absent (the lobby leaves the room as it is)
  // CreateRoom: after speed; a bad value reads as absent
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "Oda";
  c.player_name = "Ali";
  c.net_proto = 2;
  c.l_max = 5;
  c.speed = true;
  c.cush = 4;
  const std::string cl = to_json_line(c);
  CHECK(cl.find(R"("speed":true,"cush":4}})") != std::string::npos);
  CHECK(parse_request(cl, back, &err));
  CHECK(back.cush == std::optional<int>(4));
  CHECK(parse_request(R"({"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null,"cush":"4"}})", back, &err));
  CHECK(!back.cush);
  c.cush.reset();
  CHECK(to_json_line(c).find("cush") == std::string::npos);   // "Oyuncu": the line before
}

TEST(c_pay_oda_settings_file) {
  Settings s;
  CHECK_EQ(s.room_cush, kRoomCushPlayer);
  CHECK(settings_to_json(s).find("room_cush") == std::string::npos);   // the default is never written
  for (const int v : {0, 1, 2, 4}) {   // [B-ONAY-278] nor is a pick: it lives for one room only
    s.room_cush = v;
    CHECK(settings_to_json(s).find("room_cush") == std::string::npos);
  }
  // an older file (a 3.6 pre-release that saved the pick, or garbage) still loads; the key is ignored
  for (const char* old : {"0", "1", "2", "4", "3", "9", "-1", "\"2\""}) {
    Settings back;
    std::string err;
    CHECK(settings_from_json(std::string("{\"room_cush\": ") + old + "}", back, &err));
    CHECK_EQ(back.room_cush, kRoomCushPlayer);
  }
  Settings fresh;
  std::string err;
  CHECK(settings_from_json("{\"room_cush\": 4}", fresh, &err));
  CHECK_EQ(fresh.room_cush, kRoomCushPlayer);   // after an app restart with an old file holding 4: Oyuncu
}

namespace {

class CpPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class CpLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  std::vector<std::optional<int>> cush_set;
  std::vector<int> room_cush_set;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_caps(const std::optional<SeatCaps>&) override {}
  void set_server_lost_rule(int, int) override {}
  void set_cush(const std::optional<int>& c) override { cush_set.push_back(c); }
  void set_room_cush(int c) override { room_cush_set.push_back(c); }
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void event(LobbyEvent::Kind k) {
    LobbyEvent e;
    e.kind = k;
    e.job = "host";
    e.server_addr = "127.0.0.1:26790";
    pending.push_back(e);
  }
};

class CpLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct CpRig {
  test::Scratch dir;
  CpPlatform plat;
  CpLobby lobby;
  CpLan lan;
  std::unique_ptr<AppMachine> m;
  explicit CpRig(const std::string& name, const std::string& settings_file = std::string()) : dir(name) {
    if (!settings_file.empty()) {   // an older launcher_settings.json already on disk (an app restart)
      std::filesystem::create_directories(dir.dir / "data");
      std::ofstream(dir.dir / "data" / "launcher_settings.json") << settings_file;
    }
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  void tick() { m->tick(plat.t += 0.1); }
  // this device in a two-player room (slot 0 = the owner) on a server with lcap (cush: the room's number) or an older one
  void seat(int my_slot, bool lcap, std::optional<int> cush) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:26790";
    s.room_id = "ODA-001";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    const char* names[2] = {"Ali", "Ekin"};
    for (int i = 0; i < 2; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = names[i];
      p.is_host = i == 0;
      s.room.players.push_back(p);
    }
    if (lcap) {
      RoomLcap lc;
      lc.cush = cush;
      s.room.lcap = lc;
    }
    lobby.snap = s;
    lobby.event(LobbyEvent::Kind::Joined);
    tick();
  }
  void room_cush(std::optional<int> c) {
    lobby.snap->room.lcap->cush = c;
    lobby.event(LobbyEvent::Kind::RoomChanged);
    tick();
  }
  UiAction act(UiActionKind k, int v, int index = 0) {
    UiAction a;
    a.kind = k;
    a.value = v;
    a.index = index;
    return a;
  }
};

}  // namespace

// a member whose own value differs: the room's 0 and 4 are in force; "Oyuncu" and leaving give the own value back; the own value is
// never overwritten
TEST(c_pay_oda_member_follows_the_room) {
  CpRig r("cpay-member");
  r.m->apply(r.act(UiActionKind::SetLateCushionMax, 1));   // the member's own Gelişmiş value: 1
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 1);
  CHECK_EQ(r.m->late_cushion_in_force(), 1);
  r.seat(1, true, 4);
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 4);
  CHECK_EQ(r.m->late_cushion_in_force(), 4);
  CHECK_EQ(r.m->settings().late_cushion_max, 1);   // kept
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.room.lcap.cush, 4);
  CHECK(!in.room.lcap.can_edit);
  CHECK_EQ(in.settings.late_cushion_max, 1);
  CHECK_EQ(in.settings.late_cushion_room, 4);   // Gelişmiş's note
  r.room_cush(0);
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 0);
  CHECK_EQ(r.m->late_cushion_in_force(), 0);
  // the member changes its own value in the room: kept for later, the room's 0 stays in force
  r.m->apply(r.act(UiActionKind::SetLateCushionMax, 4));
  CHECK_EQ(r.m->settings().late_cushion_max, 4);
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 0);
  // the member cannot change the room's choice
  r.m->apply(r.act(UiActionKind::SetRoomCush, 2, 1));
  CHECK(r.lobby.room_cush_set.empty());
  // "Oyuncu": its own value again
  r.room_cush(std::nullopt);
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 4);
  CHECK_EQ(r.m->late_cushion_in_force(), 4);
  CHECK_EQ(r.m->snapshot().settings.late_cushion_room, -1);
  r.room_cush(2);
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 2);
  // leaving the room: its own value again
  r.lobby.snap.reset();
  r.tick();
  CHECK_EQ(r.m->take_requests().late_cushion_max.value_or(-9), 4);
  CHECK_EQ(r.m->late_cushion_in_force(), 4);
  CHECK_EQ(r.m->snapshot().settings.late_cushion_room, -1);
}

TEST(c_pay_oda_owner_picks_for_room_and_next_room) {
  CpRig r("cpay-owner");
  CHECK_EQ(r.m->snapshot().settings.room_cush, -1);   // "Oyuncu" by default
  r.m->apply(r.act(UiActionKind::SetRoomCush, 0, 0));   // the "Oda kur" panel
  CHECK_EQ(r.m->snapshot().settings.room_cush, 0);
  CHECK(r.lobby.room_cush_set.empty());
  r.m->apply(r.act(UiActionKind::SetRoomCush, 3, 0));   // no choice: Oyuncu
  CHECK_EQ(r.m->snapshot().settings.room_cush, -1);
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));
  r.seat(0, true, std::nullopt);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.lcap.can_edit);
  CHECK_EQ(in.room.lcap.cush, -1);
  // [B-ONAY-278] the owner's pick in the open room applies to that room only: the panel's value is not touched
  r.m->apply(r.act(UiActionKind::SetRoomCush, 0, 1));   // the room's
  CHECK(r.lobby.room_cush_set == std::vector<int>{0});
  CHECK_EQ(r.m->snapshot().settings.room_cush, 4);   // the panel's own pick, not the room's
  r.m->apply(r.act(UiActionKind::SetRoomCush, -1, 1));
  CHECK(r.lobby.room_cush_set == (std::vector<int>{0, -1}));
  // during a match nothing is sent
  r.lobby.snap->room.in_game = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!r.m->snapshot().room.lcap.can_edit);
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 1));
  CHECK(r.lobby.room_cush_set.size() == 2);
  CHECK_EQ(std::string(to_string(UiActionKind::SetRoomCush)), std::string("set_room_cush"));
}

// [B-ONAY-278, ruling 278] the "Oda kur" panel opens at "Oyuncu" every time: a pick made for one room (or ignored by the server, REV-1)
// never reaches the next one
TEST(c_pay_oda_panel_opens_at_oyuncu_every_time) {
  CpRig r("cpay-reset");
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));
  CHECK_EQ(r.m->snapshot().settings.room_cush, 4);
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Internet)));   // [3.7 X-ODA H-237] the other panel is opened anew too
  CHECK_EQ(r.m->snapshot().settings.room_cush, -1);
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Home)));
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));   // opened again: Oyuncu
  CHECK_EQ(r.m->snapshot().settings.room_cush, -1);
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Settings)));
  r.m->apply(make_action(UiActionKind::Back));   // "Geri" to the panel: opened again too
  CHECK_EQ(r.m->snapshot().settings.room_cush, -1);
}

// an older server (no lcap, or lcap without cush): the own value, nothing sent
TEST(c_pay_oda_older_server_keeps_the_own_value) {
  CpRig r("cpay-old");
  r.m->apply(r.act(UiActionKind::SetLateCushionMax, 0));
  (void)r.m->take_requests();
  r.seat(0, false, std::nullopt);
  CHECK(!r.m->take_requests().late_cushion_max.has_value());   // nothing changed
  CHECK_EQ(r.m->late_cushion_in_force(), 0);
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 1));
  CHECK(r.lobby.room_cush_set.empty());
  CHECK_EQ(r.m->state_json().find("\"cush_in_force\":0") != std::string::npos, true);
}

// [B-ONAY-278] after an app restart with an old settings file holding 4: the panel opens at "Oyuncu"
TEST(c_pay_oda_old_settings_file_is_ignored_at_start) {
  CpRig r("cpay-oldfile", "{\"room_cush\": 4}");
  CHECK_EQ(r.m->snapshot().settings.room_cush, kRoomCushPlayer);
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));
  CHECK_EQ(r.m->snapshot().settings.room_cush, kRoomCushPlayer);
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));   // a pick; then another setting makes the app write the file: no room_cush in it
  r.m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  std::ifstream in(r.dir.dir / "data" / "launcher_settings.json");
  const std::string disk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(disk.find("Ali") != std::string::npos);
  CHECK(disk.find("room_cush") == std::string::npos);
}

// [B-ONAY-278] REV-1: a pick that the server refuses or ignores can never reach the next room: creating the room spends it
TEST(c_pay_oda_creating_a_room_spends_the_pick) {
  CpRig r("cpay-create", "{\"internet_server\": \"127.0.0.1:26790\"}");   // a fake lobby: nothing is sent anywhere
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Internet)));
  r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));
  CHECK_EQ(r.m->snapshot().settings.room_cush, 4);
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK_EQ(r.lobby.cush_set.size(), size_t(1));   // this room asked for 4 ...
  CHECK(r.lobby.cush_set.back().has_value() && *r.lobby.cush_set.back() == 4);
  CHECK_EQ(r.m->snapshot().settings.room_cush, kRoomCushPlayer);   // ... and the next one starts at "Oyuncu"
  r.lobby.snap.reset();   // the room never came up / was left
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Internet)));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK_EQ(r.lobby.cush_set.size(), size_t(2));
  CHECK(!r.lobby.cush_set.back().has_value());   // "Oyuncu": nothing on the wire
}

// [3.7 X-ODA H-240 / H-275 / H-276] the screens reached WITHOUT go() or back(): Kontroller's "Geri" and leaving a room both set the
// state directly; the "Oda kur" panel still opens at "Oyuncu" (and turbo Kapalı)
TEST(x_oda_panel_opens_at_oyuncu_on_the_direct_ways_too) {
  auto picks = [](CpRig& r) {
    r.m->apply(r.act(UiActionKind::SetRoomCush, 4, 0));
    r.m->apply(r.act(UiActionKind::SetRoomTurbo, 1, 0));
    CHECK_EQ(r.m->snapshot().settings.room_cush, 4);
    CHECK_EQ(r.m->snapshot().settings.room_turbo, 1);
  };
  auto fresh = [](CpRig& r) {
    r.tick();
    CHECK(r.m->state() == AppState::Lan);
    CHECK_EQ(r.m->snapshot().settings.room_cush, -1);
    CHECK_EQ(r.m->snapshot().settings.room_turbo, 0);
  };
  {   // H-276: Kontroller opened from the panel's screen, then "Geri"
    CpRig r("xoda-controls");
    r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));
    r.tick();
    picks(r);
    r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Controls)));
    r.tick();
    CHECK(r.m->state() == AppState::Controls);
    r.m->apply(make_action(UiActionKind::Back));
    fresh(r);
  }
  {   // H-275: a pick made while the room is being made (or in somebody's room), then leaving it
    CpRig r("xoda-leave");
    r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));
    r.tick();
    picks(r);
    r.seat(1, true, std::nullopt);
    CHECK(r.m->state() == AppState::Room);
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    fresh(r);
  }
}
