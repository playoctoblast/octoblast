// app20/tests/app_tests/test_turbo_bomba.cpp -- [3.6 TURBO-BOMBA, owner 3 Dec 2026] the room's "Turbo bomba" and [3.6 TURBO-AYAR,
// ruling 292] the player's "Turbo bomba" setting on the bomb key itself (no separate turbo key):
//   * the wire: RoomLcap.turbo and the CreateRoom / SetRoomOptions `turbo` (after cush) parsed and written back; 0 = off, 1..4 = on; a
//     room with turbo off writes no field (the line before, byte for byte); a malformed or out-of-range value reads as off / absent;
//   * the settings file: bomb_turbo off by default and written only when on; room_turbo never written; a TURBO-BOMBA build's file with
//     turbo_key / turbo_pad loads without error (the old keys are ignored);
//   * the rhythm (session_api.h bomb_turbo_pressed): a tap is one press as it was; a hold repeats 2 down / 2 up from the first held frame (ruling 302);
//   * AppMachine: the owner's SetRoomTurbo (index 0 = the next room, memory only; 1 = the room -> SetRoomOptions), the member cannot,
//     the room's value in the snapshot / state, CreateRoom carries the pick and spends it, the panel opens at Kapalı every time, an older
//     server keeps it off, outside a match nothing is in force; in a room match the turbo is in force only with the room on AND the
//     player's setting on; SetBombTurbo saves the setting.
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/replay/replay_io.h"
#include "session/session_api.h"
#include "session/v22_ram.h"   // [3.7 T-CILA6] the turbo rule
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

TEST(turbo_bomba_wire_lines) {
  const std::string with =
      R"({"RoomState":{"room":{"room_id":"ODA-001","room_name":"Oda","max_players":8,"in_game":false,"players":[],"chat":[],"lcap":{"l_max":5,"bound":9,"cush":4,"turbo":2}},"launch":null}})";
  ServerResponse r;
  std::string err;
  CHECK(parse_response(with, r, &err));
  CHECK(r.room.lcap.has_value() && r.room.lcap->turbo == std::optional<int>(2) && r.room.lcap->cush == std::optional<int>(4));
  CHECK_EQ(to_json_line(r), with);
  // off / bad values: no turbo (never an error)
  for (const char* bad : {"0", "5", "255", "\"2\"", "-1", "null"}) {
    const std::string line = std::string(R"({"RoomState":{"room":{"room_id":"ODA-001","room_name":"Oda","max_players":8,"in_game":false,"players":[],"chat":[],"lcap":{"l_max":5,"bound":9,"turbo":)") +
                             bad + "}},\"launch\":null}}";
    CHECK(parse_response(line, r, &err));
    CHECK(r.room.lcap.has_value() && !r.room.lcap->turbo);
  }
  ClientRequest q;
  q.kind = ClientRequest::Kind::SetRoomOptions;
  q.room_id = "ODA-001";
  q.slot = 0;
  q.player_token = "t";
  q.turbo = 0;
  CHECK_EQ(to_json_line(q), std::string(R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","turbo":0}})"));
  q.cush = 1;
  q.turbo = 2;
  const std::string both = R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","cush":1,"turbo":2}})";
  CHECK_EQ(to_json_line(q), both);
  ClientRequest back;
  CHECK(parse_request(both, back, &err));
  CHECK(back.turbo == std::optional<int>(2) && back.cush == std::optional<int>(1));
  CHECK(parse_request(R"({"SetRoomOptions":{"room_id":"ODA-001","slot":0,"turbo":9}})", back, &err));
  CHECK(!back.turbo);   // out of range: absent (the lobby leaves the room as it is)
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "Oda";
  c.player_name = "Ali";
  c.net_proto = 2;
  c.l_max = 5;
  c.cush = 4;
  c.turbo = 2;
  const std::string cl = to_json_line(c);
  CHECK(cl.find(R"("cush":4,"turbo":2}})") != std::string::npos);
  CHECK(parse_request(cl, back, &err));
  CHECK(back.turbo == std::optional<int>(2));
  CHECK(parse_request(R"({"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null,"turbo":"2"}})", back, &err));
  CHECK(!back.turbo);
  c.turbo.reset();
  CHECK(to_json_line(c).find("turbo") == std::string::npos);   // off: the line before
  // the choice rule the app and the lansrv share (proto/lobby.rs turbo_choice)
  for (int v : {1, 2, 3, 4}) CHECK_EQ(turbo_choice(v), v);
  for (int v : {0, -1, 5, 255}) CHECK_EQ(turbo_choice(v), 0);
  CHECK(kTurboHalfDefault >= 1 && kTurboHalfDefault <= kTurboHalfMax);
  CHECK_EQ(std::string(to_string(UiActionKind::SetRoomTurbo)), std::string("set_room_turbo"));
  CHECK_EQ(kUiTurboHalfDefault, kTurboHalfDefault);   // the UI's switch sends the app's default
}

TEST(turbo_bomba_settings_file) {
  Settings s;
  CHECK(!s.bomb_turbo);   // [TURBO-AYAR] Kapalı by default
  CHECK_EQ(s.room_turbo, 0);
  const std::string def = settings_to_json(s);
  CHECK(def.find("turbo") == std::string::npos);   // no default and no pick is ever written
  s.room_turbo = kTurboHalfDefault;
  CHECK(settings_to_json(s).find("turbo") == std::string::npos);
  s.bomb_turbo = true;
  const std::string j = settings_to_json(s);
  CHECK(j.find("\"bomb_turbo\": true") != std::string::npos);
  CHECK(j.find("room_turbo") == std::string::npos);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK(back.bomb_turbo);
  CHECK_EQ(back.room_turbo, 0);
  // a file written by a TURBO-BOMBA build (the separate turbo key): loads, the old keys are ignored, nothing else changes
  Settings old;
  CHECK(settings_from_json("{\"player_name\": \"Ali\", \"turbo_key\": \"J\", \"turbo_pad\": \"lefttrigger\", \"son_an\": false}", old, &err));
  CHECK(!old.bomb_turbo);
  CHECK_EQ(old.player_name, std::string("Ali"));
  CHECK(!old.son_an);
  CHECK(settings_to_json(old).find("turbo") == std::string::npos);
  Settings bad;
  CHECK(settings_from_json("{\"bomb_turbo\": 1, \"room_turbo\": 2}", bad, &err));   // not a bool: the default
  CHECK(!bad.bomb_turbo);
  CHECK_EQ(bad.room_turbo, 0);
  CHECK_EQ(std::string(to_string(UiActionKind::SetBombTurbo)), std::string("set_bomb_turbo"));
}

// [TURBO-AYAR] the rhythm of a held bomb key: presses (rising edges) and frames pressed over a hold of `n` frames
namespace {
struct Presses {
  int edges = 0, down = 0;
};
Presses hold_for(uint32_t n, int half) {
  Presses p;
  bool prev = false;
  for (uint32_t f = 0; f < n; ++f) {
    const bool a = session::bomb_turbo_pressed(f, half);
    if (a && !prev) ++p.edges;
    if (a) ++p.down;
    prev = a;
  }
  return p;
}
}  // namespace

TEST(turbo_ayar_tap_is_one_press_and_hold_repeats) {
  // [ruling 302, 14 Dec 2026] no first-press window: the repeat starts on the first held frame, `half` down then `half` up, again and
  // again. The constant is 0 (it was 10: a tap of up to 10 frames stayed one press).
  CHECK_EQ(session::kBombTurboFirstPress, 0u);
  // frame 0 of a hold is already pressed, for every room speed (the first press is the first press of the rhythm)
  for (int half : {1, 2, 3, 4}) CHECK(session::bomb_turbo_pressed(0, half));
  // the default speed: down on frames 0-1, up on 2-3, down on 4-5 ... (15 presses a second at 60 frames)
  for (uint32_t f = 0; f < 40; ++f) CHECK_EQ(session::bomb_turbo_pressed(f, 2), (f / 2) % 2 == 0);
  // a tap of up to `half` frames is exactly the press it was (the same frames down as with the setting off)
  for (int half : {1, 2, 3, 4}) {
    for (uint32_t n = 1; n <= uint32_t(half); ++n) {
      const Presses p = hold_for(n, half);
      CHECK_EQ(p.edges, 1);
      CHECK_EQ(p.down, int(n));
    }
    // the owner's known consequence: a tap of more than 2 * half frames puts down a second press
    CHECK_EQ(hold_for(uint32_t(2 * half), half).edges, 1);
    CHECK_EQ(hold_for(uint32_t(2 * half) + 1, half).edges, 2);
  }
  // a normal tap (5 frames) at the default speed: two presses (frames 0-1 and 4)
  CHECK_EQ(hold_for(5, 2).edges, 2);
  const Presses sec = hold_for(60, 2);   // one second of holding
  CHECK_EQ(sec.edges, 15);
  CHECK_EQ(sec.down, 30);
  // the other room speeds (1..4: the wire's range) follow the same rule; outside it the hold is left as it is
  for (int half : {1, 3, 4}) {
    const Presses p = hold_for(uint32_t(2 * half) * 10, half);
    CHECK_EQ(p.edges, 10);
    CHECK_EQ(p.down, 10 * half);
  }
  for (int half : {0, 5, -1}) CHECK_EQ(hold_for(100, half).edges, 1);
}

namespace {

class TbPlatform final : public PlatformServices {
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

class TbLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  std::vector<std::optional<int>> turbo_set;
  std::vector<int> room_turbo_set;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_caps(const std::optional<SeatCaps>&) override {}
  void set_server_lost_rule(int, int) override {}
  void set_turbo(const std::optional<int>& t) override { turbo_set.push_back(t); }
  void set_room_turbo(int t) override { room_turbo_set.push_back(t); }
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

class TbLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct TbRig {
  test::Scratch dir;
  TbPlatform plat;
  TbLobby lobby;
  TbLan lan;
  std::unique_ptr<AppMachine> m;
  explicit TbRig(const std::string& name, const std::string& settings_file = std::string()) : dir(name) {
    if (!settings_file.empty()) {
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
  void seat(int my_slot, bool lcap, std::optional<int> turbo) {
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
      lc.turbo = turbo;
      s.room.lcap = lc;
    }
    lobby.snap = s;
    lobby.event(LobbyEvent::Kind::Joined);
    tick();
  }
  void room_turbo(std::optional<int> t) {
    lobby.snap->room.lcap->turbo = t;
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

TEST(turbo_bomba_owner_sets_room_member_sees_it) {
  TbRig r("turbo-owner");
  CHECK_EQ(r.m->snapshot().settings.room_turbo, 0);   // Kapalı by default
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, 1, 0));   // the "Oda kur" panel: 1..4 is taken as it is (the gates' speed runs)
  CHECK_EQ(r.m->snapshot().settings.room_turbo, 1);
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, 7, 0));   // out of range: Kapalı
  CHECK_EQ(r.m->snapshot().settings.room_turbo, 0);
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 0));
  CHECK_EQ(r.m->snapshot().settings.room_turbo, kTurboHalfDefault);
  CHECK(r.lobby.room_turbo_set.empty());
  r.seat(0, true, std::nullopt);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.lcap.can_edit);
  CHECK_EQ(in.room.lcap.turbo, 0);
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 1));   // the room's own
  CHECK(r.lobby.room_turbo_set == std::vector<int>{kTurboHalfDefault});
  r.room_turbo(kTurboHalfDefault);
  CHECK_EQ(r.m->snapshot().room.lcap.turbo, kTurboHalfDefault);
  CHECK(r.m->state_json().find("\"turbo\":2") != std::string::npos);
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);   // still no match
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, 0, 1));
  CHECK(r.lobby.room_turbo_set == (std::vector<int>{kTurboHalfDefault, 0}));
  // during a match nothing is sent
  r.lobby.snap->room.in_game = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 1));
  CHECK_EQ(r.lobby.room_turbo_set.size(), size_t(2));
}

TEST(turbo_bomba_member_cannot_and_older_server_is_off) {
  TbRig r("turbo-member");
  r.seat(1, true, 2);
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.room.lcap.can_edit);
  CHECK_EQ(in.room.lcap.turbo, 2);
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, 0, 1));
  CHECK(r.lobby.room_turbo_set.empty());
  r.room_turbo(std::nullopt);
  CHECK_EQ(r.m->snapshot().room.lcap.turbo, 0);
  TbRig o("turbo-old");
  o.seat(0, false, std::nullopt);   // an older server: no lcap at all
  CHECK(!o.m->snapshot().room.lcap.present);
  o.m->apply(o.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 1));
  CHECK(o.lobby.room_turbo_set.empty());
  CHECK(o.m->state_json().find("\"turbo_in_force\":0") != std::string::npos);
}

// ruling 278 like the cush: the panel opens at Kapalı every time; creating a room spends the pick
TEST(turbo_bomba_panel_resets_and_create_spends_the_pick) {
  TbRig r("turbo-create", "{\"internet_server\": \"127.0.0.1:26790\"}");   // a fake lobby: nothing is sent anywhere
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Lan)));
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 0));
  CHECK_EQ(r.m->snapshot().settings.room_turbo, kTurboHalfDefault);
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Home)));
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Internet)));
  CHECK_EQ(r.m->snapshot().settings.room_turbo, 0);
  r.m->apply(r.act(UiActionKind::SetRoomTurbo, kTurboHalfDefault, 0));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK_EQ(r.lobby.turbo_set.size(), size_t(1));
  CHECK(r.lobby.turbo_set.back() == std::optional<int>(kTurboHalfDefault));
  CHECK_EQ(r.m->snapshot().settings.room_turbo, 0);
  r.lobby.snap.reset();
  r.m->apply(r.act(UiActionKind::Navigate, static_cast<int>(AppState::Internet)));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK_EQ(r.lobby.turbo_set.size(), size_t(2));
  CHECK(!r.lobby.turbo_set.back().has_value());   // off: nothing on the wire
  std::ifstream in(r.dir.dir / "data" / "launcher_settings.json");
  const std::string disk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(disk.find("turbo") == std::string::npos);
}

// [TURBO-AYAR] Ayarlar "Turbo bomba": SetBombTurbo saves it, the snapshot and the state show it; no Kontroller turbo rows any more
TEST(turbo_ayar_setting_saved_and_shown) {
  TbRig r("turbo-setting");
  CHECK(!r.m->settings().bomb_turbo);
  CHECK(!r.m->snapshot().settings.bomb_turbo);
  r.m->apply(r.act(UiActionKind::SetBombTurbo, 1));
  CHECK(r.m->settings().bomb_turbo);
  CHECK(r.m->snapshot().settings.bomb_turbo);
  CHECK(r.m->state_json().find("\"bomb_turbo\":true") != std::string::npos);
  Settings stored;
  std::string err;
  CHECK(load_settings((r.dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK(stored.bomb_turbo);
  // the next start reads it back
  TbRig again("turbo-setting2", "{\"bomb_turbo\": true, \"turbo_key\": \"J\", \"turbo_pad\": \"righttrigger\"}");
  CHECK(again.m->settings().bomb_turbo);
  again.m->apply(again.act(UiActionKind::SetBombTurbo, 0));
  CHECK(!again.m->settings().bomb_turbo);
  CHECK(load_settings((again.dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK(!stored.bomb_turbo);
  // "Varsayılana dön" on Kontroller is about the keys: it leaves the setting alone
  r.m->apply(make_action(UiActionKind::ControlsResetDefaults, std::string(), 0, 0));
  CHECK(r.m->settings().bomb_turbo);
}

namespace {
// a room match on the rig: the launch instruction for `slot`, then the session's start
void launch(TbRig& r, int slot) {
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:26790";
  LaunchInstruction li;
  li.assigned_slot = slot;
  li.player_name = "Ekin";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "child";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:26790";
  l.launch = li;
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
}
}  // namespace

// [TURBO-AYAR] the in-force rule of a room match: room off / on x setting off / on; an older server (no field) is off
TEST(turbo_ayar_in_force_room_x_setting) {
  struct Case {
    std::optional<int> room;
    bool setting;
    int want;
  } cases[] = {{std::nullopt, false, 0}, {std::nullopt, true, 0}, {2, false, 0}, {2, true, 2}, {1, true, 1}, {4, true, 4}};
  int k = 0;
  for (const Case& cs : cases) {
    for (int slot : {1}) {   // (a member; the owner reads the same room value: AppMachine::bomb_turbo_in_force has no seat rule)
      TbRig r("turbo-force-" + std::to_string(k++));
      if (cs.setting) r.m->apply(r.act(UiActionKind::SetBombTurbo, 1));
      r.seat(slot, true, cs.room);
      CHECK_EQ(r.m->bomb_turbo_in_force(), 0);   // in the room, before the match: nothing
      launch(r, slot);
      const AppRequests q = r.m->take_requests();
      CHECK(q.start_session.has_value());
      CHECK_EQ(r.m->bomb_turbo_in_force(), cs.want);
      CHECK(r.m->state_json().find("\"turbo_in_force\":" + std::to_string(cs.want)) != std::string::npos);
      // the setting follows at once, in the match too (the room stays as it is)
      r.m->apply(r.act(UiActionKind::SetBombTurbo, cs.setting ? 0 : 1));
      CHECK_EQ(r.m->bomb_turbo_in_force(), cs.setting ? 0 : (cs.room ? *cs.room : 0));
    }
  }
  // an older server (no lcap at all): off even with the setting on
  TbRig o("turbo-force-old");
  o.m->apply(o.act(UiActionKind::SetBombTurbo, 1));
  o.seat(1, false, std::nullopt);
  launch(o, 1);
  CHECK(o.m->take_requests().start_session.has_value());
  CHECK_EQ(o.m->bomb_turbo_in_force(), 0);
}

// [TURBO-AYAR] a replay never repeats the bomb key: in force 0 with the setting on (the session also skips it: g_replay_in)
TEST(turbo_ayar_replay_is_off) {
  test::Scratch dir("turbo-replay");
  TbPlatform plat;
  std::map<std::string, std::string> env;
  env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::MacOs;
  cfg.rom_path = "/rom/game.nds";
  cfg.env = test::env_of(env);
  cfg.static_identity = std::string(64, 'a');
  cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
  cfg.replay_playback = true;
  AppServices svc;
  svc.platform = &plat;
  AppMachine m(cfg, svc);
  m.apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  m.apply(make_action(UiActionKind::SetBombTurbo, {}, 1));
  // a finished room replay in the folder (one seed, a few sets)
  const std::filesystem::path rdir = dir.dir / "data" / "replays";
  std::filesystem::create_directories(rdir);
  const std::string path = (rdir / "20261213-120000_oda.blt2rep").u8string();
  {
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {replay::ReplayPlayer{0, "Ayşe"}, replay::ReplayPlayer{1, "Mert"}};
    replay::RecorderSink rs(path, h);
    rs.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplayBlob b1{"melonds_state", std::vector<uint8_t>(4096, 0x5A)};
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n";
    session::ReplayBlob b2{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())};
    const std::string meta = "blt2-replay-meta 1\nconsumed 1\n";
    session::ReplayBlob b3{"meta", std::vector<uint8_t>(meta.begin(), meta.end())};
    session::ReplaySeedPoint at;
    at.ds_epoch = 7;
    at.next_n = 1;
    at.frame = 100;
    rs.seed(at, {b1, b2, b3});
    for (uint32_t n = 1; n <= 40; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 3;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
      rs.set(st);
    }
    CHECK(rs.finish(true));
  }
  m.apply(nav_action(AppState::Replays));
  m.tick(plat.t += 0.1);
  m.apply(make_action(UiActionKind::ReplayPlay, path));
  CHECK(m.take_requests().start_session.has_value());
  CHECK_EQ(m.bomb_turbo_in_force(), 0);
  CHECK(m.state_json().find("\"turbo_in_force\":0") != std::string::npos);
}

// [3.7 T-CILA1 REV-TA-3] the kinds of session that are not a room match or a single game. A watcher's session is built as a Party
// session (app_state.cpp spect_session_start: begin_session(c, MatchKind::Party)) and its own DS takes no device input at all (the
// session's g_input_blocked), so nothing can be held there; the app side of that is the Party kind: no turbo even with the setting on.
// Single player is the only non-room kind that has it (kTurboHalfDefault), and only with the setting.
TEST(turbo_ayar_single_has_it_party_and_watcher_kinds_do_not) {
  TbRig r("turbo-kinds");
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(r.act(UiActionKind::SetBombTurbo, 0));
  r.m->apply(make_action(UiActionKind::StartSingle));
  CHECK(r.m->take_requests().start_session.has_value());
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);                      // single, setting off
  r.m->apply(r.act(UiActionKind::SetBombTurbo, 1));
  CHECK_EQ(r.m->bomb_turbo_in_force(), kTurboHalfDefault);     // single, setting on
  r.m->apply(r.act(UiActionKind::SetBombTurbo, 0));
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  session::SessionEvent quit;
  quit.kind = session::SessionEventKind::GameQuit;
  r.m->on_session_event(quit, {});
  r.m->take_requests();
  // a local Party session (and a plain watcher's, whose own DS takes no input): never, even with the setting on. [3.7 M-PARTI2] A
  // returning player's and a newcomer's Party session follow the room instead: test_rejoin_sw.cpp parti2_*
  r.m->apply(r.act(UiActionKind::SetBombTurbo, 1));
  r.m->post_command("party_add Test pad");
  r.tick();
  r.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Party);
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  CHECK(r.m->state_json().find("\"turbo_in_force\":0") != std::string::npos);
}

// ── [3.7 T-CILA6 TURBO-FIRLATMA, ruling 357] the turbo only PUTS DOWN bombs (session/v22_ram.h BombTurboRule, read_turbo_seat) ──
namespace {
using blt2::session::v22::BombTurboRule;
using blt2::session::v22::TurboSeat;
TurboSeat tile(uint16_t placed, bool stand = false, bool carry = false) {
  TurboSeat s;
  s.valid = true;
  s.counter_ok = true;
  s.placed = placed;
  s.stand = stand;
  s.carry = carry;
  return s;
}
}  // namespace

TEST(t_cila6_turbo_rule_off_and_not_held_leave_a_alone) {
  BombTurboRule r;
  for (int half : {0, 5, -1}) CHECK(!r.step(true, true, half, tile(0)).on);
  CHECK(!r.step(false, true, 2, tile(0)).on);
  CHECK(!r.step(true, false, 2, tile(0)).on);   // not the battle scene / turbo off
}

// on an empty tile: down until the bomb shows (the counter rose), then up `half`, then down again
TEST(t_cila6_turbo_rule_empty_tile_presses_until_the_bomb_shows) {
  BombTurboRule r;
  const int half = 2;
  uint16_t placed = 0;
  // the press: the bomb shows in the RAM read before frame 5 (the key delay), the player has walked on (no stand)
  for (int f = 0; f < 5; ++f) {
    const auto o = r.step(true, true, half, tile(placed));
    CHECK(o.on && o.a);
  }
  placed = 1;
  auto o = r.step(true, true, half, tile(placed));   // seen: up
  CHECK(o.on && !o.a);
  CHECK_EQ(r.learned(), uint32_t(5));
  o = r.step(true, true, half, tile(placed));
  CHECK(o.on && !o.a);
  o = r.step(true, true, half, tile(placed));   // `half` frames up: down again (a new press)
  CHECK(o.on && o.a);
  CHECK_EQ(r.placed_seen(), uint64_t(1));
  CHECK_EQ(r.passes(), uint64_t(0));
}

// the bomb just put down lies under the player: the turbo stops at once (no second press onto it); the real key passes through
TEST(t_cila6_turbo_rule_on_a_bomb_passes_the_real_key) {
  BombTurboRule r;
  const int half = 2;
  for (int f = 0; f < 3; ++f) CHECK(r.step(true, true, half, tile(0)).a);
  for (int f = 0; f < 40; ++f) {   // standing on it, key held (with the glove: lifted and kept by the player's own key)
    const auto o = r.step(true, true, half, tile(1, true));
    CHECK(!o.on);
  }
  CHECK_EQ(r.stands(), uint64_t(40));
  CHECK_EQ(r.placed_seen(), uint64_t(1));
  // stepped off with the key still down: first up `half` frames (so the next press is a new press on an empty tile), then down
  auto o = r.step(true, true, half, tile(1));
  CHECK(o.on && !o.a);
  o = r.step(true, true, half, tile(1));
  CHECK(o.on && !o.a);
  o = r.step(true, true, half, tile(1));
  CHECK(o.on && o.a);
}

TEST(t_cila6_turbo_rule_carrying_passes_the_real_key) {
  BombTurboRule r;
  for (int f = 0; f < 10; ++f) CHECK(!r.step(true, true, 3, tile(0, false, true)).on);
  CHECK_EQ(r.carries(), uint64_t(10));
  const auto o = r.step(true, true, 3, tile(0));   // thrown (the player let go and holds again): up first
  CHECK(o.on && !o.a);
}

// no bomb comes (the limit is reached): the press is let up after the wait; then after the learned frames + the slack
TEST(t_cila6_turbo_rule_waits_then_learns_the_delay) {
  BombTurboRule r;
  const int half = 2;
  int down = 0;
  while (r.step(true, true, half, tile(0)).a) ++down;
  CHECK_EQ(down, int(BombTurboRule::kWaitUnknown));
  CHECK_EQ(r.timeouts(), uint64_t(1));
  BombTurboRule j;   // a returning seat waits longer before it knows
  down = 0;
  while (j.step(true, true, half, tile(0), true).a) ++down;
  CHECK_EQ(down, int(BombTurboRule::kWaitUnknownRejoin));
  // learned 4: the next press without a bomb is let up after 4 + kWaitSlack frames
  BombTurboRule k;
  for (int f = 0; f < 4; ++f) CHECK(k.step(true, true, half, tile(0)).a);
  CHECK(!k.step(true, true, half, tile(1)).a);
  CHECK(!k.step(true, true, half, tile(1)).a);
  down = 0;
  while (k.step(true, true, half, tile(1)).a) ++down;
  CHECK_EQ(k.learned(), uint32_t(4));
  CHECK_EQ(down, int(4 + BombTurboRule::kWaitSlack));
  // a press always lasts at least `half` frames, even when the bomb shows sooner
  BombTurboRule q;
  CHECK(q.step(true, true, 4, tile(0)).a);
  CHECK(q.step(true, true, 4, tile(1)).a);
  CHECK(q.step(true, true, 4, tile(1)).a);
  CHECK(q.step(true, true, 4, tile(1)).a);
  CHECK(!q.step(true, true, 4, tile(1)).a);
}

// the RAM reader over a synthetic 4 MiB main RAM: the seat's cell, a bomb at rest on it, a held one, one in flame, the counter
TEST(t_cila6_turbo_seat_reads_the_game_ram) {
  namespace v = blt2::session::v22;
  std::vector<uint8_t> ram(v::kRamSize, 0);
  auto w32 = [&](uint32_t a, uint32_t x) { for (int i = 0; i < 4; ++i) ram[(a + i) & 0x3FFFFF] = uint8_t(x >> (8 * i)); };
  auto w16 = [&](uint32_t a, uint16_t x) { ram[a & 0x3FFFFF] = uint8_t(x); ram[(a + 1) & 0x3FFFFF] = uint8_t(x >> 8); };
  const int seat = 3;
  const uint32_t bomber = 0x02200000u, bomb = 0x02210000u, bomb2 = 0x02211000u;
  CHECK(!v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).valid);   // no bomber: nothing
  w32(v::kTbSlotTable + 4 * seat, bomber);
  w16(bomber + 0x04, uint16_t(5 * 16 + 8));   // cell (5, 7)
  w16(bomber + 0x06, uint16_t(7 * 16 + 3));
  auto t = v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat);
  CHECK(t.valid && !t.stand && !t.carry && !t.counter_ok && t.col == 5 && t.row == 7);
  w32(v::kTbBombTable + 4 * 10, bomb);
  w32(bomb + 0x10, (5u * 16 + 8) << 8);
  w32(bomb + 0x14, (7u * 16 + 8) << 8);
  ram[(bomb + 0x42) & 0x3FFFFF] = 1;   // at rest
  CHECK(v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).stand);
  for (uint8_t st : {2, 3, 5, 8}) {
    ram[(bomb + 0x42) & 0x3FFFFF] = st;
    CHECK(!v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).stand);
  }
  ram[(bomb + 0x42) & 0x3FFFFF] = 1;
  w32(bomb + 0x10, (6u * 16 + 8) << 8);   // the next cell: not under the player
  CHECK(!v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).stand);
  w32(v::kTbBombTable + 4 * 11, bomb2);   // held by another seat, then by this one
  ram[(bomb2 + 0x42) & 0x3FFFFF] = 4;
  ram[(bomb2 + 0x189) & 0x3FFFFF] = uint8_t(seat + 2);
  CHECK(!v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).carry);
  ram[(bomb2 + 0x189) & 0x3FFFFF] = uint8_t(seat + 1);
  CHECK(v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat).carry);
  w32(v::kTbBlockPtr, v::kTbBlockSelf);
  w16(v::kTbBombsSet + 2 * seat, 9);
  t = v::read_turbo_seat(ram.data(), uint32_t(ram.size()), seat);
  CHECK(t.counter_ok && t.placed == 9);
  // the own seat: WLWork +0x12E in a room session only
  CHECK_EQ(v::read_own_seat(ram.data(), uint32_t(ram.size())), 0);
  const uint32_t wl = 0x02220000u;
  w32(v::kWlWorkPtr, wl);
  ram[(wl + 0x12E) & 0x3FFFFF] = 5;
  ram[(wl + 0x12F) & 0x3FFFFF] = 6;
  CHECK_EQ(v::read_own_seat(ram.data(), uint32_t(ram.size())), 0);
  ram[(wl + 0x12F) & 0x3FFFFF] = 7;
  CHECK_EQ(v::read_own_seat(ram.data(), uint32_t(ram.size())), 5);
}

// a bomb that shows under the player while the turbo has A up (its press was let up first): A stays up while the key is held (the
// release never becomes a press on that bomb: no lift); a new press of the real key there is the player's own (passed through)
TEST(t_cila6_turbo_rule_a_late_bomb_under_a_released_key_is_not_pressed) {
  BombTurboRule r;
  const int half = 2;
  while (r.step(true, true, half, tile(0)).a) {}   // the press timed out: A up now
  for (int f = 0; f < 10; ++f) {
    const auto o = r.step(true, true, half, tile(1, true));   // the late bomb under the player, key still held
    CHECK(o.on && !o.a);
  }
  CHECK_EQ(r.stands(), uint64_t(10));
  CHECK(!r.step(false, true, half, tile(1, true)).on);   // the key let go
  for (int f = 0; f < 5; ++f) CHECK(!r.step(true, true, half, tile(1, true)).on);   // pressed again on the bomb: the real key
}
