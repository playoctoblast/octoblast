// app20/tests/app_tests/test_v22_party_app.cpp -- [v22-party] V22 online party in AppMachine (docs/V22_PARTY_NET.md 8c),
// offline against mock services: "Odaya katıl / Oda kur" carries the Parti board's players to LAN / İnternet, the
// rooms that cannot take them, SetLocalPlayers right after the create/join, MAÇA BAŞLA waiting for the seats, the
// server's refusal on the card (the room is left), the launch that carries the virtual players into the session
// config (and the one that leaves them out, refused), the owner_slot rows, the automation verb and the chat lines.
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class PartyPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::MacOs;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class PartyLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::vector<std::vector<LocalPlayerSpec>> local_calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string& addr, const std::string&, const std::string&) override { calls.push_back("create " + addr); }
  void join_room(const std::string& addr, const std::string& room, const std::string&) override { calls.push_back("join " + addr + " " + room); }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override { calls.push_back("start"); }
  void poke() override {}
  void set_local_players(const std::vector<LocalPlayerSpec>& players) override { local_calls.push_back(players); }
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  // my_slot + (slot, name, host, owner_slot or -1)
  void seat(int my_slot, std::vector<std::tuple<int, std::string, bool, int>> players) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" DEFPORT;
    s.room_id = "ODA-7";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    for (auto& [slot, name, host, owner] : players) {
      LobbyPlayer p;
      p.slot = slot;
      p.name = name;
      p.is_host = host;
      if (owner >= 0) p.owner_slot = owner;
      s.room.players.push_back(p);
    }
    snap = s;
  }
  void push(LobbyEvent::Kind k, const std::string& job = "", const std::string& detail = "") {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.server_addr = "127.0.0.1:" DEFPORT;
    e.detail = detail;
    pending.push_back(e);
  }
};

class PartyLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct PRig {
  test::Scratch dir;
  PartyPlatform plat;
  PartyLobby lobby;
  PartyLan lan;
  std::unique_ptr<AppMachine> m;
  // [v3-r-app] `online_party`: AppConfig::console_online_party (V3-SWPARTY C1, the Switch's knob)
  explicit PRig(const std::string& name, Os os = Os::MacOs, bool online_party = false) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.console_online_party = online_party;
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  // the Parti board with `n` players (P1 + n-1 added without a pad press)
  void party(int n) {
    m->apply(nav_action(AppState::Party));
    for (int i = 1; i < n; ++i) m->apply(make_action(UiActionKind::PartyAdd));
  }
  bool has_event(const std::string& name) {
    for (const auto& e : m->take_events())
      if (e.event == name) return true;
    return false;
  }
};

RoomSummary summary(const std::string& id, int players, bool party) {
  RoomSummary r;
  r.room_id = id;
  r.room_name = id;
  r.host_name = "Mert";
  r.player_count = players;
  r.net_proto = kNetProto;
  if (party) r.features = std::vector<std::string>{"party"};
  return r;
}

LaunchInstruction launch(int slot, std::optional<std::vector<LaunchInstruction::PartySlot>> party) {
  LaunchInstruction li;
  li.assigned_slot = slot;
  li.player_name = "Ayse";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = slot == 0 ? "parent" : "child";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:" DEFPORT;
  li.party = std::move(party);
  return li;
}

}  // namespace

TEST(v22_party_to_room_carries_the_local_players) {
  PRig r("v22p-nav");
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));   // one player: nothing to carry
  CHECK(r.m->state() == AppState::Party && !r.m->snapshot().party_room.active);
  r.party(3);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  CHECK(r.m->state() == AppState::Lan);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.party_room.active);
  CHECK_EQ(in.party_room.local_players, 2);
  CHECK_EQ(in.party_room.names.size(), static_cast<size_t>(3));
  if (in.party_room.names.size() == 3) {
    CHECK_EQ(in.party_room.names[0], std::string("Ayşe"));
    CHECK_EQ(in.party_room.names[2], std::string("Oyuncu 3"));
  }
  CHECK(!in.party_room.seating);
  // the rows say which servers seat local players
  FoundServer srv;
  srv.addr = "192.168.1.20:" DEFPORT;
  srv.rooms = {summary("with", 2, true), summary("without", 2, false)};
  r.lan.snap.servers = {srv};
  in = r.m->snapshot();
  CHECK_EQ(in.lan.rooms.size(), static_cast<size_t>(2));
  if (in.lan.rooms.size() == 2) CHECK(in.lan.rooms[0].supports_party && !in.lan.rooms[1].supports_party);
  // Geri returns to the Parti board and stops carrying them
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Party);
  CHECK(!r.m->snapshot().party_room.active);
  // İnternetten Oyna, then the strip's Vazgeç: rooms without the local players again, the board stays
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(r.m->state() == AppState::Internet && r.m->snapshot().party_room.active);
  r.m->apply(make_action(UiActionKind::PartyRoomCancel));
  CHECK(r.m->state() == AppState::Internet && !r.m->snapshot().party_room.active);
  // the automation verb
  r.m->apply(nav_action(AppState::Party));
  r.m->post_command("party_room lan");
  r.tick();
  CHECK(r.m->state() == AppState::Lan && r.m->snapshot().party_room.active);
  json::Value st;
  CHECK(json::parse(r.m->state_json(), st));
  CHECK(st["party_room"]["active"].as_bool());
  r.m->post_command("party_room off");
  r.tick();
  CHECK(!r.m->snapshot().party_room.active);
  // Ana menü ends it as well
  r.m->post_command("party_room internet");
  r.tick();
  CHECK(r.m->state() == AppState::Internet && r.m->snapshot().party_room.active);
  r.m->apply(nav_action(AppState::Home));
  CHECK(!r.m->snapshot().party_room.active);
}

TEST(v22_party_host_seats_the_local_players_before_the_start) {
  PRig r("v22p-host");
  r.party(2);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  r.lobby.seat(0, {{0, "Ayşe", true, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "host");
  r.tick();
  CHECK(r.m->state() == AppState::Room);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  if (!r.lobby.local_calls.empty()) {
    CHECK_EQ(r.lobby.local_calls[0].size(), static_cast<size_t>(1));
    // [3.7 M-PARTI2 S2-2, ruling 306] an unnamed guest goes as "": the server names it after its room seat
    if (!r.lobby.local_calls[0].empty()) CHECK_EQ(r.lobby.local_calls[0][0].name, std::string());
  }
  UiFrameInput in = r.m->snapshot();
  CHECK(in.party_room.seating);
  CHECK(!in.room.start_enabled);   // MAÇA BAŞLA waits for the seats
  // a start before the room shows them is held back with a toast
  r.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(std::find(r.lobby.calls.begin(), r.lobby.calls.end(), "start") == r.lobby.calls.end());
  // the room state shows the local player (slot 1, owner 0): seated
  r.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Oyuncu 2", false, 0}});
  r.lobby.push(LobbyEvent::Kind::RoomChanged);
  r.tick();
  in = r.m->snapshot();
  CHECK(!in.party_room.seating);
  CHECK(in.room.start_enabled);
  CHECK_EQ(in.room.members[1].owner_slot, 0);
  CHECK_EQ(in.room.members[0].owner_slot, -1);
  r.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(std::find(r.lobby.calls.begin(), r.lobby.calls.end(), "start") != r.lobby.calls.end());
  // the launch carries the virtual player: the session config gets it, with the pads' input config
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  l.launch = launch(0, std::vector<LaunchInstruction::PartySlot>{{1, "Oyuncu 2"}});
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::RoomHost);
  if (q.start_session) {
    CHECK_EQ(q.start_session->room_party_players, 1);
    json::Value doc;
    CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
    CHECK_EQ(doc["players"].size(), static_cast<size_t>(2));
  }
  CHECK(r.m->snapshot().match.roster[1].owner_slot == 0);
}

TEST(v22_party_join_refused_by_the_server_leaves_with_its_text) {
  PRig r("v22p-refused");
  r.party(2);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join");
  r.tick();
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  const std::string text = "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.";
  r.lobby.push(LobbyEvent::Kind::Failed, "party", text);
  r.tick();
  CHECK(std::find(r.lobby.calls.begin(), r.lobby.calls.end(), "leave") != r.lobby.calls.end());
  CHECK(r.m->state() == AppState::Lan);
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::PartyRefused);
  if (in.problem) {
    CHECK_EQ(in.problem->detail, std::string("Bu sunucu aynı cihazdan birden fazla oyuncuyu desteklemiyor."));   // [KARNE-2, B11-R5] the shown text (the wire text is ASCII)
    // [KARNE-2, B11-R5] the card quotes the approved Turkish text (with the letter "ı"), the detail line carries the same shown text
    CHECK(in.problem->action.get(Lang::Tr).find("“Bu sunucu aynı cihazdan birden fazla oyuncuyu desteklemiyor.”") != std::string::npos);
    CHECK(in.problem->action.get(Lang::En).find("“This server does not support more than one player from the same device.”") != std::string::npos);
    CHECK(in.problem->title.get(Lang::Tr) == "Yerel oyuncular odaya alınamadı");
  }
  CHECK(in.party_room.active);   // still carrying them: another room may take them
  CHECK_EQ(std::string(problem_code(ProblemCode::PartyRefused)), std::string("party_refused"));
  CHECK(problem_from_code("party_refused") == std::optional<ProblemCode>(ProblemCode::PartyRefused));
}

TEST(v22_party_launch_without_the_local_players_is_refused) {
  PRig r("v22p-mismatch");
  r.party(2);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join");
  r.tick();
  r.lobby.push(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!r.m->snapshot().party_room.seating);
  // a launch without `party` (a server without the feature, a lobby that lost them): not started without them
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  l.launch = launch(1, std::nullopt);
  r.lobby.pending.push_back(l);
  r.tick();
  CHECK(!r.m->take_requests().start_session.has_value());
  CHECK(std::find(r.lobby.calls.begin(), r.lobby.calls.end(), "leave") != r.lobby.calls.end());
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::PartyRefused);
  // a device without local players follows the lobby: a plain launch starts as before
  PRig r2("v22p-plain");
  r2.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r2.lobby.push(LobbyEvent::Kind::Joined, "join");
  r2.tick();
  CHECK(r2.lobby.local_calls.empty());
  r2.lobby.pending.push_back(l);
  r2.tick();
  const AppRequests q = r2.m->take_requests();
  CHECK(q.start_session && q.start_session->room_party_players == 0);
}

TEST(v22_party_chat_lines_read_in_plain_turkish) {
  const UiText a = chat_system_text("Ayse ile ayni cihazdan: Oyuncu 2, Oyuncu 3.");
  CHECK_EQ(a.get(Lang::Tr), std::string("Ayse ile aynı cihazdan: Oyuncu 2, Oyuncu 3."));
  CHECK_EQ(a.get(Lang::En), std::string("From Ayse's device: Oyuncu 2, Oyuncu 3."));
  const UiText b = chat_system_text("Ayse yerel oyunculari cikardi.");
  CHECK_EQ(b.get(Lang::Tr), std::string("Ayse yerel oyuncularını çıkardı."));
}

// [v3-r-app] V3-SWPARTY C1 (V3_SWPARTY_PLAN.md §5.1): renamed from v22_party_not_offered_on_the_switch_yet; the body is
// unchanged (the knob is off by default), and the PS4 is refused too
TEST(v22_party_not_offered_on_the_switch_without_the_knob) {
  PRig r("v22p-switch", Os::Switch);
  r.party(2);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(r.m->state() == AppState::Party);
  CHECK(!r.m->snapshot().party_room.active);
  PRig ps4("v22p-ps4", Os::Ps4, false);   // [3.5 PS4-12] the PS4 follows the Switch: refused without the knob
  ps4.party(2);
  ps4.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(ps4.m->state() == AppState::Party);
  CHECK(!ps4.m->snapshot().party_room.active);
  ps4.m->post_command("party_room internet");   // the automation verb follows the same gate
  ps4.tick();
  CHECK(!ps4.m->snapshot().party_room.active);
}

// [3.5 PS4-12] PS4-10-PARTY: the PS4 with its knob on (ps4/src/main_ps4.cpp sets AppConfig::console_online_party) carries the Parti
// board's players into a LAN or an internet room, like the Switch with its knob (ruling 161: every host offers the same room options)
TEST(ps4_party_to_room_with_the_knob) {
  PRig ps4("v22p-ps4-knob", Os::Ps4, true);
  ps4.party(3);
  CHECK(ps4.m->snapshot().platform.online_party);
  ps4.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  CHECK(ps4.m->state() == AppState::Lan);
  UiFrameInput in = ps4.m->snapshot();
  CHECK(in.party_room.active);
  CHECK_EQ(in.party_room.local_players, 2);
  PRig p2("v22p-ps4-knob2", Os::Ps4, true);
  p2.party(2);
  p2.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(p2.m->state() == AppState::Internet);
  CHECK(p2.m->snapshot().party_room.active);
  p2.m->post_command("party_room internet");   // the automation verb follows the same gate (open now)
  p2.tick();
  CHECK(p2.m->snapshot().party_room.active);
}

namespace {

// [v3-r-app] the Switch host's PadAdded for SDL device index `index` (instance id 100 + index), as main_switch.cpp sends it:
// every pad "Switch Controller", one GUID, no path
PadInfo switch_pad(int index) {
  PadInfo p;
  p.id = 100 + index;
  p.index = index;
  p.name = "Switch Controller";
  p.guid = "0000000053776974636820436f6e7400";
  return p;
}
void pad_event(PRig& r, RawInput::Kind k, int index, const char* button = "b") {
  RawInput e;
  e.kind = k;
  e.pad = switch_pad(index);
  e.button_name = button;
  r.m->on_raw_input(e);
}
// the room input document of a launch with `party` slots: P1 + the local players
json::Value launch_input_doc(PRig& r, const std::vector<LaunchInstruction::PartySlot>& party) {
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  l.launch = launch(1, party);
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
  const AppRequests q = r.m->take_requests();
  json::Value doc;
  CHECK(q.start_session.has_value());
  if (q.start_session) {
    CHECK_EQ(q.start_session->room_party_players, static_cast<int>(party.size()));
    CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
  }
  return doc;
}

}  // namespace

// [v3-r-app] V3-SWPARTY C1: with the knob the Switch's Parti board goes to İnternet carrying its players, the seats come
// from the lobby, the launch carries them, and the room input document matches every player by the slot of the pad that
// joined (out of order, and with a gap), path / GUID / name empty, the button map kept
TEST(v22_party_switch_knob_room_and_seats) {
  PRig r("v22p-switch-knob", Os::Switch, true);
  for (int i = 0; i < 4; ++i) pad_event(r, RawInput::Kind::PadAdded, i);   // the host opens slots 0..3 at start
  r.m->apply(nav_action(AppState::Party));
  pad_event(r, RawInput::Kind::PadButtonDown, 2);   // P2: the light-3 controller
  pad_event(r, RawInput::Kind::PadButtonDown, 1);   // P3: the light-2 controller
  pad_event(r, RawInput::Kind::PadButtonDown, 2);   // a second press of a member's pad joins nobody
  pad_event(r, RawInput::Kind::PadButtonDown, 0);   // nor does P1's own pad
  CHECK_EQ(r.m->snapshot().party_room.names.size(), static_cast<size_t>(0));   // not carried yet
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(r.m->state() == AppState::Internet);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.party_room.active);
  CHECK_EQ(in.party_room.local_players, 2);
  CHECK(in.platform.online_party);
  // the join: the local players go to the lobby right after it
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join");
  r.tick();
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  if (!r.lobby.local_calls.empty()) {
    CHECK_EQ(r.lobby.local_calls[0].size(), static_cast<size_t>(2));
    if (r.lobby.local_calls[0].size() == 2) {
      // [3.7 M-PARTI2 S2-2, ruling 306] an unnamed guest goes as "": the server names it after its room seat
      CHECK_EQ(r.lobby.local_calls[0][0].name, std::string());
      CHECK_EQ(r.lobby.local_calls[0][1].name, std::string());
    }
  }
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}, {3, "Oyuncu 3", false, 1}});
  r.lobby.push(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!r.m->snapshot().party_room.seating);
  const json::Value doc = launch_input_doc(r, {{2, "Oyuncu 2"}, {3, "Oyuncu 3"}});
  CHECK_EQ(doc["players"].size(), static_cast<size_t>(3));
  if (doc["players"].size() == 3) {
    const int64_t want[3] = {0, 2, 1};   // P1 the first pad, P2 slot 2, P3 slot 1: who pressed, not the join order
    for (size_t i = 0; i < 3; ++i) {
      const json::Value& pl = doc["players"].items()[i];
      CHECK_EQ(pl["pad"]["match"]["index"].as_int(99), want[i]);
      CHECK(pl["pad"]["match"]["guid"].as_string().empty() && pl["pad"]["match"]["name"].as_string().empty() &&
            pl["pad"]["match"]["path"].as_string().empty());
      CHECK(pl["pad"]["buttons"].is_object() && pl["pad"]["buttons"].size() == 8);
    }
  }
  // the gap: only the pads on slots 0 and 2 (nothing on light 2); P2 is slot 2, not the empty slot 1
  PRig g("v22p-switch-gap", Os::Switch, true);
  pad_event(g, RawInput::Kind::PadAdded, 0);
  pad_event(g, RawInput::Kind::PadAdded, 2);
  g.m->apply(nav_action(AppState::Party));
  pad_event(g, RawInput::Kind::PadButtonDown, 2);
  g.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));
  CHECK(g.m->state() == AppState::Internet && g.m->snapshot().party_room.active);
  g.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  g.lobby.push(LobbyEvent::Kind::Joined, "join");
  g.tick();
  CHECK_EQ(g.lobby.local_calls.size(), static_cast<size_t>(1));
  if (!g.lobby.local_calls.empty()) CHECK_EQ(g.lobby.local_calls[0].size(), static_cast<size_t>(1));
  g.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  g.lobby.push(LobbyEvent::Kind::RoomChanged);
  g.tick();
  const json::Value gd = launch_input_doc(g, {{2, "Oyuncu 2"}});
  CHECK_EQ(gd["players"].size(), static_cast<size_t>(2));
  if (gd["players"].size() == 2) {
    CHECK_EQ(gd["players"].items()[0]["pad"]["match"]["index"].as_int(99), static_cast<int64_t>(0));
    CHECK_EQ(gd["players"].items()[1]["pad"]["match"]["index"].as_int(99), static_cast<int64_t>(2));
  }
  // the automation verb follows the knob (a Switch with it may; above: without it, nothing)
  PRig v("v22p-switch-verb", Os::Switch, true);
  v.party(2);
  v.m->post_command("party_room lan");
  v.tick();
  CHECK(v.m->state() == AppState::Lan && v.m->snapshot().party_room.active);
}

// [v3-r-app] V3-SWPARTY C1: the Switch's local Y1 party writes the same slot matches (one writer for both), the desktop's
// room party keeps its path / GUID / name matches and has no "index" at all
TEST(v22_party_input_config_index_only_on_the_switch) {
  PRig sw("v22p-switch-local", Os::Switch);   // the knob is not needed for the local party
  pad_event(sw, RawInput::Kind::PadAdded, 0);
  pad_event(sw, RawInput::Kind::PadAdded, 1);
  pad_event(sw, RawInput::Kind::PadAdded, 3);
  sw.m->apply(nav_action(AppState::Party));
  pad_event(sw, RawInput::Kind::PadButtonDown, 3);
  pad_event(sw, RawInput::Kind::PadButtonDown, 1);
  sw.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = sw.m->take_requests();
  CHECK(q.start_session.has_value());
  if (q.start_session) {
    json::Value doc;
    CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
    CHECK_EQ(doc["players"].size(), static_cast<size_t>(3));
    if (doc["players"].size() == 3) {
      const int64_t want[3] = {0, 3, 1};
      for (size_t i = 0; i < 3; ++i) CHECK_EQ(doc["players"].items()[i]["pad"]["match"]["index"].as_int(99), want[i]);
    }
  }
  // the desktop: a room party with two pads pressed in; no index, the pads' own names and paths as before
  PRig d("v22p-desk-index");
  RawInput a;
  a.kind = RawInput::Kind::PadAdded;
  a.pad.id = 5;
  a.pad.index = 0;
  a.pad.name = "Xbox Wireless Controller";
  a.pad.path = "/dev/hid/a";
  a.pad.guid = "g";
  d.m->on_raw_input(a);
  d.m->apply(nav_action(AppState::Party));
  RawInput b = a;
  b.kind = RawInput::Kind::PadButtonDown;
  b.button_name = "b";
  b.pad.id = 6;
  b.pad.index = 1;
  b.pad.path = "/dev/hid/b";
  d.m->on_raw_input(b);
  d.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  CHECK(d.m->state() == AppState::Lan);
  d.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  d.lobby.push(LobbyEvent::Kind::Joined, "join");
  d.tick();
  d.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  d.lobby.push(LobbyEvent::Kind::RoomChanged);
  d.tick();
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  l.launch = launch(1, std::vector<LaunchInstruction::PartySlot>{{2, "Oyuncu 2"}});
  d.lobby.pending.push_back(l);
  d.lobby.snap->room.in_game = true;
  d.tick();
  const AppRequests dq = d.m->take_requests();
  CHECK(dq.start_session.has_value());
  if (dq.start_session) {
    const std::string text = test::read_file(fs::u8path(dq.start_session->input_config_path));
    CHECK(text.find("\"index\"") == std::string::npos);
    json::Value doc;
    CHECK(json::parse(text, doc));
    if (doc["players"].size() == 2) {
      CHECK_EQ(doc["players"].items()[0]["pad"]["match"]["path"].as_string(), std::string("/dev/hid/a"));
      CHECK_EQ(doc["players"].items()[1]["pad"]["match"]["path"].as_string(), std::string("/dev/hid/b"));
      CHECK_EQ(doc["players"].items()[1]["pad"]["match"]["name"].as_string(), std::string("Xbox Wireless Controller"));
    }
  }
}

// [v3-r-app] V3-SWPARTY C1: UiPlatform::online_party for each OS and knob value (the test_machine.cpp platform pattern)
TEST(v22_party_platform_online_party_per_os_and_knob) {
  struct Case {
    Os os;
    bool knob;
    bool want;
  } cases[] = {{Os::MacOs, false, true},  {Os::MacOs, true, true},   {Os::Windows, false, true}, {Os::Windows, true, true},
               {Os::Linux, false, true},  {Os::Switch, false, false}, {Os::Switch, true, true},  {Os::Ps4, false, false},
               {Os::Ps4, true, true}};   // [3.5 PS4-12] the PS4 follows the Switch
  int n = 0;
  for (const Case& k : cases) {
    PRig r("v22p-online-party-" + std::to_string(n++), k.os, k.knob);
    CHECK_EQ(r.m->snapshot().platform.online_party, k.want);
  }
  CHECK(UiPlatform{}.online_party);   // the UI's default: a desktop
}
