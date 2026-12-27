// app20/tests/app_tests/test_machine.cpp -- AppMachine against mock services (offline): the launches it asks the
// host for (single byte-for-byte, party with its input config, room with ticket + relay), session events, the
// problem mapping of lobby failures, the Kontroller rebinding through raw input, the party join by a pad press.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "app/strings.h"
#include "test_main.h"
#include "test_util.h"
// the build's default lobby port as a string literal (TEST channel 26790, live channel 26700): the machine normalises
// typed server addresses with it
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class FakePlatform final : public PlatformServices {
 public:
  Os os_ = Os::MacOs;
  double t = 100.0;
  std::vector<FixKind> fixes;
  std::vector<std::string> folders;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string& p) override { folders.push_back(p); }
  void open_fix(FixKind f) override { fixes.push_back(f); }
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class FakeLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string& addr, const std::string& name, const std::string& player) override {
    calls.push_back("create " + addr + " " + name + " " + player);
  }
  void join_room(const std::string& addr, const std::string& room, const std::string& player) override {
    calls.push_back("join " + addr + " " + room + " " + player);
  }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool r) override { calls.push_back(r ? "ready on" : "ready off"); }
  void send_chat(const std::string& m) override { calls.push_back("chat " + m); }
  void start_game() override { calls.push_back("start"); }
  void close_room() override {   // [3.5 ODA-YETKI] the session ends here at once, as with leave
    calls.push_back("close");
    snap.reset();
  }
  void transfer_host(int slot) override { calls.push_back("transfer " + std::to_string(slot)); }   // [3.5 ODA-YETKI]
  void poke() override {}
  std::vector<std::optional<SeatCaps>> caps_set;   // [v3 T2] every set_caps call
  void set_caps(const std::optional<SeatCaps>& c) override { caps_set.push_back(c); }
  std::vector<std::pair<int, int>> rules;          // [v3 T2] every set_server_lost_rule call
  void set_server_lost_rule(int n, int ms) override { rules.emplace_back(n, ms); }
  void create_room_rehome(const std::string& addr, const std::string& name, const std::string& player, const std::string& tag) override {
    calls.push_back("create_rehome " + addr + " " + name + " " + player + " " + tag);
  }
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  // test helpers
  void seat(const std::string& addr, int my_slot, bool in_game, std::vector<std::tuple<int, std::string, bool>> players) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = addr;
    s.room_id = "ODA-001";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    s.room.in_game = in_game;
    for (auto& [slot, name, host] : players) {
      LobbyPlayer p;
      p.slot = slot;
      p.name = name;
      p.is_host = host;
      s.room.players.push_back(p);
    }
    snap = s;
  }
  void event(LobbyEvent::Kind k, const std::string& job = "", const std::string& addr = "", ProblemCode p = ProblemCode::Other,
             bool net = false) {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.server_addr = addr;
    e.problem = p;
    e.net_error = net;
    e.detail = "detail";
    pending.push_back(e);
  }
};

class FakeLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  bool enabled = false;
  int wakes = 0;
  void start(const std::string&, int) override {}
  void set_enabled(bool on) override { enabled = on; }
  void wake() override { ++wakes; }
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct Rig {
  test::Scratch dir;
  FakePlatform plat;
  FakeLobby lobby;
  FakeLan lan;
  std::unique_ptr<AppMachine> m;
  // `with_bios`: [E-FREEBIOS] ignored (ruling 283: FreeBIOS only, no BIOS folder anywhere); kept so call sites stay
  // [v3 T1] `tweak` edits the config last (console_inet_host); `relay` is the relay-child service (none by default)
  explicit Rig(const std::string& name, Os os = Os::MacOs, std::map<std::string, std::string> env = {}, bool with_bios = true,
               const std::function<void(AppConfig&)>& tweak = {}, RelayChild* relay = nullptr, LobbyClient* client = nullptr)
      : dir(name) {
    plat.os_ = os;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
    (void)with_bios;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    if (tweak) tweak(cfg);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.relay = relay;
    svc.lobby_client = client;   // [v3 T2] the re-home's ListRooms
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  void tick() { m->tick(plat.t += 0.1); }
};

// [v3 T1] a relay-child stand-in for the ruling 69 seams: `avail` / `host` override available() / connect_host() when set
class FakeRelay final : public RelayChild {
 public:
  std::optional<bool> avail;
  std::optional<std::string> host;
  std::atomic<int> ensured{0};
  RelayChildOptions last_opt;   // [v3 T2] read after wait_lobby_call (the job wrote it before the lobby call)
  bool available() const override { return avail ? *avail : RelayChild::available(); }
  std::string connect_host() const override { return host ? *host : RelayChild::connect_host(); }
  bool ensure_local_server(const RelayChildOptions& opt, const std::function<void(const std::string&)>& log, std::string*) override {
    last_opt = opt;
    ++ensured;
    if (log) log("[server] fake");
    return true;
  }
  bool running() const override { return ensured > 0; }
  void stop() override {}
};

// the host_prep job runs on a worker thread: tick until the lobby saw a call (or give up after ~2 s)
bool wait_lobby_call(Rig& r) {
  for (int i = 0; i < 200; ++i) {
    r.tick();
    if (!r.lobby.calls.empty()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

}  // namespace

TEST(machine_single_launch_is_the_old_launch) {
  Rig r("m-single");
  r.m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe Nur Çağ"));   // 12 chars: kept to 10
  CHECK_EQ(r.m->settings().player_name, std::string("Ayşe Nur Ç"));
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(make_action(UiActionKind::StartSingle));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session.has_value());
  if (!q.start_session) return;
  const session::SessionConfig& c = *q.start_session;
  CHECK(c.kind == session::SessionKind::Single);
  CHECK(!c.auto_battle_walk);   // no battle-lobby walk, no network, no party
  CHECK_EQ(c.party_players, 0);
  CHECK(c.ticket.empty() && c.relay_addr.empty());
  CHECK_EQ(c.player_name, std::string("Ayse Nur C"));
  CHECK_EQ(c.rom_path, std::string("/rom/game.nds"));
  CHECK(c.save_path.find("blt2_slot0.sav") != std::string::npos);
  CHECK_EQ(c.keymap, KeyBindings{}.to_env_string());
  CHECK(r.m->state() == AppState::Booting);
  // the session reaches the game; the game quits itself -> back to Bu Bilgisayarda Oyna's origin
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::InGame;
  r.m->on_session_event(ev, {});
  CHECK(r.m->state() == AppState::Match);
  // [3.6 TURBO-BOMBA, TURBO-AYAR] single player: the player's "Turbo bomba" alone decides (default off)
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  r.m->apply(make_action(UiActionKind::SetBombTurbo, std::string(), 1, 0));
  CHECK_EQ(r.m->bomb_turbo_in_force(), kTurboHalfDefault);
  r.m->apply(make_action(UiActionKind::SetBombTurbo, std::string(), 0, 0));
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);
  r.m->apply(make_action(UiActionKind::MenuOpen));
  const AppRequests menu = r.m->take_requests();
  CHECK(menu.input_blocked == std::optional<bool>(true) && menu.paused == std::optional<bool>(true));   // single may pause
  CHECK(!r.m->snapshot().match.menu_runs);   // [3.7 M-DONUS] the hosts pause a single game under the menu as before
  CHECK(r.m->state_json().find("\"menu_pauses\":true") != std::string::npos);
  session::SessionEvent quit;
  quit.kind = session::SessionEventKind::GameQuit;
  r.m->on_session_event(quit, {});
  CHECK(r.m->take_requests().stop_session);
  CHECK(r.m->state() == AppState::Home);
}

TEST(machine_party_writes_the_input_config_and_starts_n_players) {
  Rig r("m-party");
  r.m->apply(nav_action(AppState::Party));
  PadInfo first;
  first.id = 10;
  first.name = "Xbox Wireless Controller";
  first.path = "/dev/p10";
  RawInput add;
  add.kind = RawInput::Kind::PadAdded;
  add.pad = first;
  r.m->on_raw_input(add);
  // the first pad belongs to P1: its press does not add a player; another pad's press joins P2
  RawInput press;
  press.kind = RawInput::Kind::PadButtonDown;
  press.button_name = "a";
  press.pad = first;
  r.m->on_raw_input(press);
  CHECK_EQ(r.m->snapshot().party.count, 1);
  PadInfo second;
  second.id = 11;
  second.name = "DualSense";
  second.path = "/dev/p11";
  press.pad = second;
  r.m->on_raw_input(press);
  r.m->on_raw_input(press);   // a second press of the same pad changes nothing
  r.m->post_command("party_add Test pad");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.count, 3);
  CHECK(in.party.slots[0].device == DeviceKind::KeyboardAndPad && in.party.slots[0].pad_number == 1);
  CHECK_EQ(in.party.slots[1].device_name, std::string("DualSense"));
  CHECK_EQ(in.party.slots[1].pad_number, 2);
  CHECK_EQ(in.party.slots[2].name, std::string("Oyuncu 3"));
  r.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Party);
  if (!q.start_session) return;
  CHECK_EQ(q.start_session->party_players, 3);
  CHECK(q.start_session->auto_battle_walk);
  json::Value doc;
  CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
  CHECK_EQ(doc["players"].size(), static_cast<size_t>(3));
  CHECK_EQ(doc["players"].items()[0]["pad"]["match"]["path"].as_string(), std::string("/dev/p10"));
  CHECK_EQ(doc["players"].items()[1]["pad"]["match"]["path"].as_string(), std::string("/dev/p11"));
  CHECK_EQ(doc["players"].items()[2]["pad"]["match"]["path"].as_string(), std::string(""));
  CHECK_EQ(doc["players"].items()[1]["name"].as_string(), std::string("Oyuncu 2"));
  // a pad unplugged leaves its slot
  RawInput gone;
  gone.kind = RawInput::Kind::PadRemoved;
  gone.pad = second;
  r.m->on_raw_input(gone);
  CHECK_EQ(r.m->snapshot().party.count, 2);
}

TEST(machine_room_launch_from_the_lobby) {
  Rig r("m-room");
  r.m->apply(nav_action(AppState::Lan));
  CHECK_EQ(r.lan.wakes, 1);
  r.tick();
  CHECK(r.lan.enabled);   // discovery runs while the LAN list is open
  r.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  r.tick();
  CHECK(r.m->state() == AppState::Room);
  CHECK(!r.lan.enabled);   // not inside a room
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.present && !in.room.i_am_host && in.room.members[1].is_me && in.room.members[0].is_host);
  CHECK(!in.room.start_enabled);   // a joiner never starts
  r.m->apply(make_action(UiActionKind::SetReady, {}, 1));
  r.m->apply(make_action(UiActionKind::SendChat, "  selam  "));
  CHECK(r.lobby.calls.size() >= 2 && r.lobby.calls[r.lobby.calls.size() - 2] == "ready on" && r.lobby.calls.back() == "chat selam");
  // the launch instruction: a child session with the relay of the lobby and the slot's ticket
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  LaunchInstruction li;
  li.assigned_slot = 1;
  li.player_name = "Veli";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "child";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:" DEFPORT;
  l.launch = li;
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::RoomClient);
  if (q.start_session) {
    CHECK_EQ(q.start_session->ticket, std::string("b2t1.aa.bb"));
    CHECK_EQ(q.start_session->relay_addr, std::string("127.0.0.1:" DEFPORT));
    CHECK_EQ(q.start_session->slot, 1);
    CHECK_EQ(q.start_session->role, std::string("child"));
    CHECK(q.start_session->save_path.find("blt2_slot1.sav") != std::string::npos);
  }
  CHECK(r.m->state() == AppState::Booting);
  CHECK(r.m->snapshot().room.phase == RoomPhase::InMatch);
  // K1: a member gone during the match -> a drop toast
  r.lobby.snap->room.players[0].net_state = "gone";
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  bool drop = false;
  for (const auto& t : r.m->snapshot().toasts) drop = drop || (t.kind == ToastKind::Drop && t.text.get(Lang::Tr).find("Ali koptu") == 0);
  CHECK(drop);
  CHECK(r.m->snapshot().match.roster[0].conn == MemberConn::Gone);
  // a legacy instruction (no ticket) cannot start a 2.0 session
  Rig r2("m-room2");
  r2.lobby.seat("127.0.0.1:" DEFPORT, 0, true, {{0, "Ali", true}});
  LobbyEvent legacy = l;
  legacy.launch->ticket.reset();
  r2.lobby.pending.push_back(legacy);
  r2.tick();
  CHECK(!r2.m->take_requests().start_session.has_value());
  CHECK(r2.m->snapshot().problem && r2.m->snapshot().problem->code == ProblemCode::LaunchFailed);
}

// [3.6 A-BAGLANAMAYAN, H-110] a seat the room dropped from the starting match because its relay session never came up
// (LobbyPlayer.gone_why "nobind"): the others read their own sentence (not "karakteri yerinde duruyor": it has no bomber), and the
// dropped station's own session ends with a card that says why
TEST(machine_nobind_is_worded_apart_and_ends_the_dropped_stations_session) {
  auto toast_with = [](Rig& r, const std::string& text, ToastKind k) {
    for (const auto& t : r.m->snapshot().toasts)
      if (t.kind == k && t.text.get(Lang::Tr) == text) return true;
    return false;
  };
  auto boot = [](Rig& r, int my_slot) {
    r.m->apply(nav_action(AppState::Lan));
    r.tick();
    r.lobby.seat("127.0.0.1:" DEFPORT, my_slot, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Can", false}});
    r.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
    r.tick();
    LobbyEvent l;
    l.kind = LobbyEvent::Kind::Launch;
    l.server_addr = "127.0.0.1:" DEFPORT;
    LaunchInstruction li;
    li.assigned_slot = my_slot;
    li.player_name = my_slot == 1 ? "Veli" : "Can";
    li.net_mode = "wm";
    li.ticket = "b2t1.aa.bb";
    li.role = "child";
    li.host_slot = 0;
    li.relay_addr = "127.0.0.1:" DEFPORT;
    l.launch = li;
    r.lobby.pending.push_back(l);
    r.lobby.snap->room.in_game = true;
    r.tick();
    CHECK(r.m->state() == AppState::Booting);
  };
  {   // somebody else never connected
    Rig r("m-nobind-other");
    boot(r, 1);
    r.lobby.snap->room.players[2].net_state = "gone";
    r.lobby.snap->room.players[2].gone_why = "nobind";
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(toast_with(r, "Can oyuna bağlanamadı; oyun onsuz sürüyor.", ToastKind::Drop));
    CHECK(!toast_with(r, "Can koptu, karakteri yerinde duruyor.", ToastKind::Drop));
    CHECK(r.m->state() == AppState::Booting);   // this station's own session is not touched
    const auto q = r.m->take_requests();
    CHECK(!q.stop_session);
    // the same state again: nothing new
    const size_t n = r.m->snapshot().toasts.size();
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK_EQ(r.m->snapshot().toasts.size(), n);
  }
  {   // this station's own seat
    Rig r("m-nobind-self");
    boot(r, 2);
    r.lobby.snap->room.players[2].net_state = "gone";
    r.lobby.snap->room.players[2].gone_why = "nobind";
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(r.m->take_requests().stop_session);
    CHECK(r.m->state() == AppState::Room);
    CHECK(toast_with(r, "Oyuna bağlanamadın, oyun sensiz sürüyor. Uygulamanın sürümünü ve ağını kontrol et.", ToastKind::Warn));
  }
  {   // the host never connected: the lobby undid the start (in_game false again): the session ends, the room is ready again
    Rig r("m-nobind-undone");
    boot(r, 2);
    r.lobby.event(LobbyEvent::Kind::RoomChanged);   // in_game seen while the session runs
    r.tick();
    CHECK(!r.m->take_requests().stop_session);
    r.lobby.snap->room.in_game = false;
    // [3.7 X-ODA H-214] both servers write this line when they undo the start (lobby.rs, lansrv lobby.cpp)
    r.lobby.snap->room.chat.push_back("[Sistem] Ali oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.");
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(r.m->take_requests().stop_session);
    CHECK(r.m->state() == AppState::Room);
    CHECK(toast_with(r, "Oyun başlatılamadı: oda sahibi oyuna bağlanamadı. Oda tekrar hazır.", ToastKind::Warn));
  }
  {   // [3.7 X-ODA H-214] nobody connected at all: the server's other undo line, its own sentence
    Rig r("m-nobind-nobody");
    boot(r, 2);
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    r.lobby.snap->room.in_game = false;
    r.lobby.snap->room.chat.push_back("[Sistem] Oyun baslatilamadi (kimse baglanmadi), oda tekrar hazir.");
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(r.m->take_requests().stop_session);
    CHECK(toast_with(r, "Oyun başlatılamadı: kimse oyuna bağlanamadı. Oda tekrar hazır.", ToastKind::Warn));
    CHECK(!toast_with(r, "Oyun başlatılamadı: oda sahibi oyuna bağlanamadı. Oda tekrar hazır.", ToastKind::Warn));
  }
  {   // [3.7 X-ODA H-214] any other end inside the first minutes (the owner left, an early end), an OLD undo line in the chat included:
      // nothing says the owner could not connect
    Rig r("m-nobind-early-end");
    boot(r, 2);
    r.lobby.snap->room.chat.push_back("[Sistem] Ali oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.");   // an earlier start
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    r.lobby.snap->room.in_game = false;
    r.lobby.snap->room.chat.push_back("[Sistem] Mac bitti, oda tekrar hazir.");
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(!toast_with(r, "Oyun başlatılamadı: oda sahibi oyuna bağlanamadı. Oda tekrar hazır.", ToastKind::Warn));
    CHECK(!toast_with(r, "Oyun başlatılamadı: kimse oyuna bağlanamadı. Oda tekrar hazır.", ToastKind::Warn));
  }
  {   // a plain drop of this station (no gone_why) does not end its session by itself (K1: the session ends on its own)
    Rig r("m-nobind-plain");
    boot(r, 2);
    r.lobby.snap->room.players[2].net_state = "gone";
    r.lobby.event(LobbyEvent::Kind::RoomChanged);
    r.tick();
    CHECK(!r.m->take_requests().stop_session);
    CHECK(r.m->state() == AppState::Booting);
  }
}

// [3.5 VI-1] a deliberate leave (LobbyPlayer.gone_why "left") has its own sentence, in a match and in the lobby
TEST(machine_vi1_left_is_worded_apart_from_dropped) {
  auto toast_with = [](Rig& r, const std::string& text, ToastKind k) {
    for (const auto& t : r.m->snapshot().toasts)
      if (t.kind == k && t.text.get(Lang::Tr) == text) return true;
    return false;
  };
  Rig r("m-vi1-match");
  r.m->apply(nav_action(AppState::Lan));
  r.tick();
  r.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Can", false}});
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  r.tick();
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  LaunchInstruction li;
  li.assigned_slot = 1;
  li.player_name = "Veli";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "child";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:" DEFPORT;
  l.launch = li;
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
  CHECK(r.m->state() == AppState::Booting);
  // Ali left on purpose, Can lost the connection
  r.lobby.snap->room.players[0].net_state = "gone";
  r.lobby.snap->room.players[0].gone_why = "left";
  r.lobby.snap->room.players[2].net_state = "gone";
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(toast_with(r, "Ali odadan çıktı, karakteri yerinde duruyor.", ToastKind::Drop));
  CHECK(!toast_with(r, "Ali koptu, karakteri yerinde duruyor.", ToastKind::Drop));
  CHECK(toast_with(r, "Can koptu, karakteri yerinde duruyor.", ToastKind::Drop));
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.room.members[0].conn == MemberConn::Gone && in.room.members[0].left);
  CHECK(in.room.members[2].conn == MemberConn::Gone && !in.room.members[2].left);
  CHECK(in.match.roster[0].left && !in.match.roster[2].left);
  CHECK(!in.room.members[1].left);
  // the same state again: nothing new; the player is back: the mark goes with the state
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  r.lobby.snap->room.players[0].net_state = "connected";
  r.lobby.snap->room.players[0].gone_why.reset();
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!r.m->snapshot().room.members[0].left && r.m->snapshot().room.members[0].conn == MemberConn::Connected);

  // the lobby: departures, first state = baseline (no toast for old ones), then each new n once
  Rig q("m-vi1-lobby");
  q.m->apply(nav_action(AppState::Lan));
  q.tick();
  q.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Can", false}});
  q.lobby.snap->room.departed = std::vector<Departed>{{1, "Eski", "left"}};
  q.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  q.tick();
  CHECK(q.m->state() == AppState::Room);
  q.lobby.event(LobbyEvent::Kind::RoomChanged);   // the first state the app reads sets the mark
  q.tick();
  CHECK(!toast_with(q, "Eski odadan çıktı.", ToastKind::Info));
  q.lobby.snap->room.departed = std::vector<Departed>{{1, "Eski", "left"}, {2, "Can", "left"}};
  q.lobby.event(LobbyEvent::Kind::RoomChanged);
  q.tick();
  CHECK(toast_with(q, "Can odadan çıktı.", ToastKind::Info));
  CHECK(!toast_with(q, "Eski odadan çıktı.", ToastKind::Info));
  q.lobby.snap->room.departed = std::vector<Departed>{{1, "Eski", "left"}, {2, "Can", "left"}, {3, "Ece", "lost"}};
  q.lobby.event(LobbyEvent::Kind::RoomChanged);
  q.tick();
  CHECK(toast_with(q, "Ece koptu.", ToastKind::Info));
  // the same list again: no second toast of Ece (count them)
  const size_t before = q.m->snapshot().toasts.size();
  q.lobby.event(LobbyEvent::Kind::RoomChanged);
  q.tick();
  CHECK(q.m->snapshot().toasts.size() <= before);
  // a server that sends no list (before VI-1): nothing changes
  Rig o("m-vi1-old");
  o.m->apply(nav_action(AppState::Lan));
  o.tick();
  o.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  o.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  o.tick();
  o.lobby.snap->room.players.pop_back();
  o.lobby.event(LobbyEvent::Kind::RoomChanged);
  o.tick();
  for (const auto& t : o.m->snapshot().toasts) CHECK(t.text.get(Lang::Tr).find("çıktı") == std::string::npos);
}

TEST(machine_lobby_failures_become_problem_cards) {
  Rig r("m-fail", Os::Windows, {{"BLT2_INTERNET_SERVER", "203.0.113.9"}});
  // a network failure of a join on the internet server -> InternetDown (Ctl::is_internet)
  r.lobby.event(LobbyEvent::Kind::Failed, "join", "203.0.113.9:" DEFPORT, ProblemCode::HostUnreachable, true);
  r.tick();
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::InternetDown);
  // a lost chat line is a toast, never a card
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  r.lobby.event(LobbyEvent::Kind::Failed, "chat", "203.0.113.9:" DEFPORT, ProblemCode::Other, true);
  r.tick();
  CHECK(!r.m->snapshot().problem.has_value());
  CHECK(!r.m->snapshot().toasts.empty());
  // a lobby message keeps its mapping; the Windows LocalNetwork card offers the firewall fix
  r.lobby.event(LobbyEvent::Kind::Failed, "join", "192.168.1.9:" DEFPORT, ProblemCode::RoomFull, false);
  r.tick();
  CHECK(r.m->snapshot().problem->code == ProblemCode::RoomFull);
  r.lobby.event(LobbyEvent::Kind::Failed, "host", "127.0.0.1:" DEFPORT, ProblemCode::LocalNetwork, true);
  r.tick();
  const UiProblem p = *r.m->snapshot().problem;
  CHECK(p.fix == FixKind::OpenFirewallSettings);
  r.m->apply(make_action(UiActionKind::ProblemFix));
  CHECK(r.plat.fixes.size() == 1 && r.plat.fixes[0] == FixKind::OpenFirewallSettings);
  // the session given up by the worker: card + back to the list
  r.lobby.seat("203.0.113.9:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "203.0.113.9:" DEFPORT);
  r.tick();
  CHECK(r.m->state() == AppState::Room && r.m->snapshot().room.mode == RoomMode::Internet);
  r.lobby.snap.reset();
  r.lobby.event(LobbyEvent::Kind::Ended, "session", "203.0.113.9:" DEFPORT, ProblemCode::ConnectionLost, true);
  r.tick();
  CHECK(r.m->snapshot().problem->code == ProblemCode::InternetDown);
  CHECK(r.m->state() == AppState::Internet);
}


// [v3 app polish, V3P-8] the v3 server's rate refusals: a create / join refusal is its own card (wait, then try again), a
// chat refusal a toast that says so; any other refusal of a chat line keeps the old "send failed" toast
TEST(machine_rate_limited_refusals) {
  Rig r("m-rate");
  r.lobby.event(LobbyEvent::Kind::Failed, "host", "127.0.0.1:" DEFPORT, ProblemCode::RateLimited);
  r.tick();
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::RateLimited);
  CHECK(r.m->snapshot().problem->title.get(Lang::Tr).find("beklemeni") != std::string::npos);
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  r.lobby.event(LobbyEvent::Kind::Failed, "chat", "127.0.0.1:" DEFPORT, ProblemCode::RateLimited);
  r.tick();
  CHECK(!r.m->snapshot().problem.has_value());
  bool fast = false;
  for (const auto& t : r.m->snapshot().toasts) fast = fast || t.text.get(Lang::Tr) == str::chat_too_fast().tr;
  CHECK(fast);
  Rig r2("m-rate2");
  r2.lobby.event(LobbyEvent::Kind::Failed, "chat", "127.0.0.1:" DEFPORT, ProblemCode::Other, true);
  r2.tick();
  bool plain = false;
  for (const auto& t : r2.m->snapshot().toasts) plain = plain || t.text.get(Lang::Tr) == str::send_failed().tr;
  CHECK(plain);
}
TEST(machine_internet_needs_an_address_and_never_has_one_built_in) {
  Rig r("m-inet");
  CHECK(r.m->settings().internet_server.empty());
  r.m->apply(nav_action(AppState::Internet));
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.internet.has_address);
  CHECK_EQ(in.internet.create_blocked_reason.get(Lang::Tr), std::string("Önce sunucu adresini gir."));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::InternetNotReady);
  CHECK(r.lobby.calls.empty());
  r.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  CHECK_EQ(r.m->snapshot().settings.server_address, std::string("oyun.example.net:" DEFPORT));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back().rfind("create oyun.example.net:" DEFPORT " ", 0) == 0);
  // clearing the address (empty Kaydet) is allowed
  r.m->apply(make_action(UiActionKind::SaveServerAddress, ""));
  CHECK(!r.m->snapshot().internet.has_address);
}

TEST(machine_controls_rebinding_through_raw_input) {
  Rig r("m-ctrl");
  r.m->apply(nav_action(AppState::Settings));
  r.m->apply(nav_action(AppState::Controls, 0));
  CHECK(r.m->state() == AppState::Controls);
  CHECK(r.m->snapshot().controls.back_to == AppState::Settings);
  // keyboard row: the next key press is the binding, Escape cancels
  r.m->apply(make_action(UiActionKind::ControlsBeginListen, "A", 0, 0));
  RawInput k;
  k.kind = RawInput::Kind::KeyDown;
  k.key_name = "J";
  r.m->on_raw_input(k);
  CHECK_EQ(r.m->settings().keybindings.a, std::string("J"));
  CHECK(!r.m->snapshot().controls.listening.active);
  r.m->apply(make_action(UiActionKind::ControlsBeginListen, "B", 0, 0));
  k.key_name = "Escape";
  r.m->on_raw_input(k);
  CHECK_EQ(r.m->settings().keybindings.b, std::string("X"));
  // pad row for P1: only the first pad counts
  PadInfo p1;
  p1.id = 1;
  RawInput add;
  add.kind = RawInput::Kind::PadAdded;
  add.pad = p1;
  r.m->on_raw_input(add);
  PadInfo other;
  other.id = 2;
  add.pad = other;
  r.m->on_raw_input(add);
  r.m->apply(make_action(UiActionKind::ControlsBeginListen, "R", 1, 0));
  RawInput b;
  b.kind = RawInput::Kind::PadButtonDown;
  b.button_name = "x";
  b.pad = other;
  r.m->on_raw_input(b);
  CHECK(r.m->snapshot().controls.listening.active);   // not P1's pad
  b.pad = p1;
  r.m->on_raw_input(b);
  CHECK_EQ(r.m->settings().pads.pads[0].r, std::string("x"));
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.controls.pad_rows[5].ds_button, std::string("R"));
  CHECK_EQ(in.controls.pad_rows[5].label.get(Lang::Tr), std::string("Sol tuş"));
  CHECK_EQ(in.controls.keyboard_rows[0].key_label, std::string("Yukarı ok"));
  r.m->apply(make_action(UiActionKind::ControlsSetMovement, {}, static_cast<int>(Movement::LStick), 0));
  CHECK_EQ(r.m->settings().pads.pads[0].movement, std::string("lstick"));
  r.m->apply(make_action(UiActionKind::ControlsResetDefaults, {}, 0, 0));
  CHECK_EQ(r.m->settings().pads.pads[0].r, std::string("rightshoulder"));
  CHECK_EQ(r.m->settings().keybindings.a, std::string("Z"));
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Settings);
  // settings were written to launcher_settings.json as they changed
  Settings stored;
  std::string err;
  CHECK(load_settings((r.dir.dir / "data" / "launcher_settings.json").u8string(), stored, &err));
  CHECK(valid_mac(stored.net_mac));
  CHECK_EQ(stored.pads.pads[0].movement, std::string("both"));
}

// [v3 T1] ruling 69 F3: the console_inet_host field lets a Switch create İnternet rooms; LAN stays off (no server object)
TEST(machine_switch_hosts_internet_when_enabled) {
  Rig r("m-switch-inet", Os::Switch, {}, true, [](AppConfig& c) { c.console_inet_host = true; });
  UiFrameInput in = r.m->snapshot();
  CHECK(in.platform.can_host_internet);
  CHECK(!in.platform.can_host_lan);
  r.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(r.lobby.calls.empty());
  r.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back().rfind("create oyun.example.net:" DEFPORT " ", 0) == 0);
  // the automation verb takes the same guard
  Rig v("m-switch-inet-verb", Os::Switch, {}, true, [](AppConfig& c) { c.console_inet_host = true; });
  v.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  v.m->post_command("inet_host");
  v.tick();
  CHECK(!v.lobby.calls.empty() && v.lobby.calls.back().rfind("create oyun.example.net:" DEFPORT " ", 0) == 0);
  // the field is ignored on a desktop (it always hosts) and the default Switch rig is unchanged (next test)
  Rig d("m-desk-inet-field", Os::Windows, {}, true, [](AppConfig& c) { c.console_inet_host = true; });
  CHECK(d.m->snapshot().platform.can_host_internet && d.m->snapshot().platform.can_host_lan);
}

// [v3 T1] ruling 69 F4 seams: the relay object's available() / connect_host() decide, per instance. Defaults: unchanged.
TEST(machine_relay_child_seams_keep_the_old_lan_host) {
  // desktop, a stock relay object (defaults): the server is ensured, the room goes to 127.0.0.1:<port> as before
  FakeRelay desk_relay;
  Rig d("m-seam-desk", Os::MacOs, {}, true, {}, &desk_relay);
  CHECK(d.m->snapshot().platform.can_host_lan);
  d.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(d));
  CHECK_EQ(desk_relay.ensured.load(), 1);
  CHECK(!d.lobby.calls.empty() && d.lobby.calls.back().rfind("create 127.0.0.1:", 0) == 0);
  // a Switch with the null-style object (available() false, as make_relay_child() there): never hosts LAN
  FakeRelay null_relay;
  null_relay.avail = false;
  Rig n("m-seam-sw-null", Os::Switch, {}, true, {}, &null_relay);
  CHECK(!n.m->snapshot().platform.can_host_lan);
  n.m->apply(make_action(UiActionKind::HostLanRoom));
  n.tick();
  CHECK(n.lobby.calls.empty());
  CHECK_EQ(null_relay.ensured.load(), 0);
  // a console with an in-process server object (F4 later, host/switch only): it hosts, through its own connect host
  FakeRelay inproc;
  inproc.avail = true;
  inproc.host = "192.168.1.9";
  Rig s("m-seam-sw-inproc", Os::Switch, {}, true, {}, &inproc);
  CHECK(s.m->snapshot().platform.can_host_lan);
  CHECK(!s.m->snapshot().platform.can_host_internet);   // independent of console_inet_host
  s.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(s));
  CHECK_EQ(inproc.ensured.load(), 1);
  CHECK(!s.lobby.calls.empty() && s.lobby.calls.back().rfind("create 192.168.1.9:", 0) == 0);
  // the real factory's object on this platform says what the static check says
  std::unique_ptr<RelayChild> real = make_relay_child();
  CHECK_EQ(real->available(), RelayChild::supported());
  CHECK_EQ(real->connect_host(), std::string("127.0.0.1"));
}

TEST(machine_switch_never_hosts_lan_and_joins) {
  Rig r("m-switch", Os::Switch);
  CHECK(!r.m->snapshot().platform.can_host_lan);
  r.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(r.lobby.calls.empty());
  // B2-F1 (polish 2): no internet room either, even with an address (the UI greys the button; this is the app's guard)
  CHECK(!r.m->snapshot().platform.can_host_internet);
  r.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(r.lobby.calls.empty());
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-001", 0, -1, "192.168.1.5:" DEFPORT));
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back() == "join 192.168.1.5:" DEFPORT " ODA-001 Bomber1");
  // a desktop Bomber1 joining a room of 2 becomes Bomber3 (main.rs join_room)
  r.lan.snap.servers.push_back(FoundServer{});
  r.lan.snap.servers[0].addr = "192.168.1.6:" DEFPORT;
  RoomSummary rs;
  rs.room_id = "ODA-002";
  rs.player_count = 2;
  r.lan.snap.servers[0].rooms.push_back(rs);
  Rig d("m-desk");
  d.lan.snap = r.lan.snap;
  d.m->apply(make_action(UiActionKind::JoinRoom, "ODA-002", 0, -1, "192.168.1.6:" DEFPORT));
  CHECK(!d.lobby.calls.empty() && d.lobby.calls.back() == "join 192.168.1.6:" DEFPORT " ODA-002 Bomber3");
}

TEST(machine_local_network_hint_blocks_hosting_on_the_lan_screen) {
  Rig r("m-hint");
  r.m->apply(nav_action(AppState::Lan));
  r.lan.snap.hint = NetHint::LocalNetwork;
  r.lan.snap.hint_message = "255.255.255.255:" DEFPORT " -> No route to host (os error 65)";
  r.lan.snap.hint_at_s = r.plat.t;
  UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::LocalNetwork && in.problem->fix == FixKind::OpenLocalNetworkSettings);
  CHECK_EQ(in.lan.create_blocked_reason.get(Lang::Tr), std::string("Önce izni ver"));
  // [3.7 AYAR-AC] the yellow button of this card (no app problem behind it) must open the settings
  r.m->apply(make_action(UiActionKind::ProblemFix, {}, int(FixKind::OpenLocalNetworkSettings)));
  CHECK(r.plat.fixes.size() == 1 && r.plat.fixes[0] == FixKind::OpenLocalNetworkSettings);
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  CHECK(!r.m->snapshot().problem.has_value());
  // [3.7 Q-IOS3] the next refused probe (every 2.5 s) does not bring a closed card back; opening the LAN screen again does
  r.plat.t += 3;
  r.lan.snap.hint_at_s = r.plat.t;
  r.tick();
  CHECK(!r.m->snapshot().problem.has_value());
  CHECK(r.m->snapshot().lan.create_blocked_reason.get(Lang::Tr).empty());
  r.m->apply(nav_action(AppState::Home));
  r.tick();
  r.m->apply(nav_action(AppState::Lan));
  r.tick();
  CHECK(r.m->snapshot().problem.has_value());
  r.m->apply(make_action(UiActionKind::ProblemDismiss));
  r.plat.t += 31;                                  // and old hints expire after 30 s anyway
  r.lan.snap.hint_at_s = r.plat.t - 31;
  CHECK(!r.m->snapshot().problem.has_value());
}

// [3.7 AYAR-AC] Windows: the same hint card carries the firewall fix (make_problem), and its button must work too
TEST(machine_local_network_hint_fix_button_works_on_windows) {
  Rig r("m-hint-win", Os::Windows);
  r.m->apply(nav_action(AppState::Lan));
  r.lan.snap.hint = NetHint::LocalNetwork;
  r.lan.snap.hint_message = "255.255.255.255:" DEFPORT " -> blocked";
  r.lan.snap.hint_at_s = r.plat.t;
  UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::LocalNetwork && in.problem->fix != FixKind::None);
  const FixKind fix = in.problem ? in.problem->fix : FixKind::None;
  r.m->apply(make_action(UiActionKind::ProblemFix, {}, int(fix)));
  CHECK(r.plat.fixes.size() == 1 && r.plat.fixes[0] == fix);
  r.m->apply(make_action(UiActionKind::ProblemFix, {}, int(FixKind::OpenBiosFolder)));   // a value that is not this card's fix: nothing
  CHECK(r.plat.fixes.size() == 1);
}

TEST(machine_crash_marker_shows_the_card_on_the_next_start) {
  test::Scratch s("m-crash");
  const fs::path data = s.dir / "data";
  {
    FakePlatform plat;
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
    cfg.env = test::env_of({{"BLT2_CONFIG_DIR", data.u8string()}});
    AppServices svc;
    svc.platform = &plat;
    AppMachine m(cfg, svc);
    m.apply(make_action(UiActionKind::StartSingle));
    CHECK(fs::exists(data / "blt2-session.marker"));
    // the process "crashes" here: the marker stays
  }
  FakePlatform plat;
  AppConfig cfg;
  cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
  cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", data.u8string()}});
  AppServices svc;
  svc.platform = &plat;
  AppMachine m(cfg, svc);
  CHECK(m.snapshot().problem && m.snapshot().problem->code == ProblemCode::Crashed);
  CHECK(!fs::exists(data / "blt2-session.marker"));
  CHECK_EQ(m.snapshot().problem->title.get(Lang::Tr), std::string("Oyun beklenmedik şekilde kapandı"));
}

TEST(machine_automation_verbs_and_state_json) {
  Rig r("m-auto", Os::MacOs, {});
  r.m->post_command("ui controls p3");
  r.m->post_command("ui_listen r");
  r.m->post_command("ui_inet oyun.example.net:1");
  r.m->post_command("ui_notice room_full Bu oda dolu");
  r.m->post_command("ui_size 1920x1080");
  r.m->post_command("ui chat off");
  r.m->post_command("bogus verb");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(r.m->state() == AppState::Controls);
  CHECK_EQ(in.controls.player, 2);
  CHECK(in.controls.listening.active && in.controls.listening.target == "R");
  CHECK(in.problem && in.problem->code == ProblemCode::RoomFull && in.problem->detail == "Bu oda dolu");
  bool server_override = false, chat_dbg = false;
  for (const auto& o : in.text_overrides) server_override = server_override || (o.field == "server" && o.text == "oyun.example.net:1");
  for (const auto& d : in.debug_cmds) chat_dbg = chat_dbg || (d.verb == "ui chat" && d.arg == "off");
  CHECK(server_override && chat_dbg);
  const AppRequests q = r.m->take_requests();
  CHECK((q.window_size == std::optional<std::pair<int, int>>(std::make_pair(1920, 1080))));
  r.m->post_command("inet_save");
  r.tick();
  CHECK_EQ(r.m->settings().internet_server, std::string("oyun.example.net:1"));
  json::Value st;
  CHECK(json::parse(r.m->state_json(), st));
  CHECK_EQ(st["state"].as_string(), std::string("controls"));
  CHECK_EQ(st["problem"].as_string(), std::string("room_full"));
  bool unknown = false;
  for (const auto& e : r.m->take_events()) unknown = unknown || e.event == "unknown_command";
  CHECK(unknown);
  // quit outside a match leaves the room synchronously
  r.lobby.seat("127.0.0.1:" DEFPORT, 0, false, {{0, "Ali", true}});
  r.m->apply(make_action(UiActionKind::Quit));
  CHECK(r.m->take_requests().quit);
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back() == "leave sync");
}

// ───────────────────────── [E-FREEBIOS] ruling 283: FreeBIOS only, no BIOS policy left ─────────────────────────

namespace {

class CountingClient final : public LobbyClient {
 public:
  int requests = 0;
  LobbyResult request(const std::string&, int, const ClientRequest&, int) override {
    ++requests;
    LobbyResult r;
    r.error.message = "offline test client";
    return r;
  }
};

bool any_bios_toast(const UiFrameInput& in) {
  for (const auto& t : in.toasts) {
    if (t.text.get(Lang::Tr).find("BIOS") != std::string::npos) return true;
  }
  return false;
}

}  // namespace

// no BIOS folder anywhere: no card, no blocked reason, rooms and joining go to the lobby, single and party start
// with no BIOS toast and no BIOS event; the state JSON has no "bios" key
TEST(freebios_no_bios_folder_blocks_nothing) {
  Rig r("m-freebios", Os::MacOs, {}, false);
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.problem.has_value());
  r.m->apply(nav_action(AppState::Lan));
  in = r.m->snapshot();
  CHECK(r.m->state() == AppState::Lan);
  CHECK(!in.problem.has_value());
  CHECK(in.lan.create_blocked_reason.get(Lang::Tr).find("BIOS") == std::string::npos);
  r.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  r.m->apply(nav_action(AppState::Internet));
  in = r.m->snapshot();
  CHECK(in.internet.create_blocked_reason.get(Lang::Tr).find("BIOS") == std::string::npos);
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(make_action(UiActionKind::StartSingle));
  AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
  CHECK(!any_bios_toast(r.m->snapshot()));
  session::SessionEvent quit;
  quit.kind = session::SessionEventKind::GameQuit;
  r.m->on_session_event(quit, {});
  r.m->take_requests();
  r.m->post_command("party_add Test pad");
  r.tick();
  r.m->apply(make_action(UiActionKind::PartyStart));
  q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Party);
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);   // [3.6 TURBO-BOMBA] a local Party: no turbo
  r.m->apply(make_action(UiActionKind::SetBombTurbo, std::string(), 1, 0));
  CHECK_EQ(r.m->bomb_turbo_in_force(), 0);   // [3.6 TURBO-AYAR] not even with the player's setting on
  r.m->apply(make_action(UiActionKind::SetBombTurbo, std::string(), 0, 0));
  CHECK(!any_bios_toast(r.m->snapshot()));
  for (const auto& e : r.m->take_events()) CHECK(e.event != "bios");
  json::Value st;
  CHECK(json::parse(r.m->state_json(), st));
  CHECK(st["bios"].is_null());
  // a LAN join reaches the lobby (it was refused without BIOS files before)
  Rig j("m-freebios-join", Os::MacOs, {}, false);
  j.m->apply(nav_action(AppState::Lan));
  j.m->apply(make_action(UiActionKind::JoinRoom, "ODA-001", 0, -1, "192.168.1.5:" DEFPORT));
  j.tick();
  CHECK(!j.lobby.calls.empty());
}

// join by IP reaches the lobby client; a Switch joins a computer's room; neither shows a BIOS card
TEST(freebios_join_by_ip_and_switch_join_are_not_blocked) {
  test::Scratch s("m-freebios-ip");
  FakePlatform plat;
  FakeLobby lobby;
  CountingClient client;
  AppConfig cfg;
  cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
  cfg.v3_setup = false;
  cfg.env = test::env_of({{"BLT2_CONFIG_DIR", (s.dir / "data").u8string()}});
  AppServices svc;
  svc.platform = &plat;
  svc.lobby = &lobby;
  svc.lobby_client = &client;
  AppMachine m(cfg, svc);
  m.apply(nav_action(AppState::Settings));
  m.apply(nav_action(AppState::Advanced));
  m.apply(make_action(UiActionKind::ConnectByIp, "192.168.1.20"));
  for (int i = 0; i < 200 && client.requests == 0; ++i) {
    m.tick(0.1 * (i + 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(client.requests > 0);
  CHECK(!m.snapshot().problem.has_value() || m.snapshot().problem->code != ProblemCode::BiosMissing);
  Rig r("m-freebios-switch", Os::Switch, {}, false);
  CHECK(!r.m->snapshot().problem.has_value());
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-001", 0, -1, "192.168.1.5:" DEFPORT));
  r.tick();
  CHECK(!r.lobby.calls.empty());
}

// [v22-s1] V22-BGUARD: the card's answer reaches the host as AppRequests::leave_guard_answer (-> the session), by the
// UI action and by the automation verb `guard yes|no`; without a running session nothing is asked of anybody
TEST(machine_leave_guard_answer_goes_to_the_session) {
  Rig r("m-guard");
  r.m->apply(make_action(UiActionKind::LeaveGuardAnswer, {}, 1));
  CHECK(!r.m->take_requests().leave_guard_answer.has_value());   // no session
  r.m->apply(make_action(UiActionKind::StartSingle));
  CHECK(r.m->take_requests().start_session.has_value());
  session::SessionEvent ev;
  ev.kind = session::SessionEventKind::PhaseChanged;
  ev.phase = session::SessionPhase::InGame;
  r.m->on_session_event(ev, {});
  r.m->apply(make_action(UiActionKind::LeaveGuardAnswer, {}, 0));
  AppRequests q = r.m->take_requests();
  CHECK(q.leave_guard_answer == std::optional<bool>(false));
  r.m->apply(make_action(UiActionKind::LeaveGuardAnswer, {}, 1));
  CHECK(r.m->take_requests().leave_guard_answer == std::optional<bool>(true));
  CHECK(r.m->state() == AppState::Match);   // the answer changes no screen of the app
  r.m->post_command("guard yes");
  r.tick();
  CHECK(r.m->take_requests().leave_guard_answer == std::optional<bool>(true));
  r.m->post_command("guard no");
  r.tick();
  CHECK(r.m->take_requests().leave_guard_answer == std::optional<bool>(false));
  CHECK_EQ(std::string(to_string(UiActionKind::LeaveGuardAnswer)), std::string("leave_guard_answer"));
}

// ───────────────────────── [v3 T2] ruling 69 F2: host migration, app side (stage 3 commit 2) ─────────────────────────
namespace {

// a seat with caps (a host-migration room lists them; a T1 room does not)
void give_caps(FakeLobby& l) {
  for (auto& p : l.snap->room.players) {
    SeatCaps c;
    c.parent = true;
    c.lan_server = true;
    c.lan_port = 26790 + p.slot;
    c.hostmig = true;
    p.caps = c;
  }
}

bool has_toast(Rig& r, const std::string& prefix, ToastKind k) {
  for (const auto& t : r.m->snapshot().toasts) {
    if (t.kind == k && t.text.get(Lang::Tr).rfind(prefix, 0) == 0) return true;
  }
  return false;
}

bool has_event(const std::vector<AutoEvent>& ev, const std::string& name) {
  for (const auto& e : ev) {
    if (e.event == name) return true;
  }
  return false;
}

}  // namespace

TEST(machine_t2_caps_follow_hostmig) {
  Rig d("t2-caps-desk");
  CHECK(!d.lobby.caps_set.empty() && d.lobby.caps_set.back().has_value());
  if (!d.lobby.caps_set.empty() && d.lobby.caps_set.back()) {
    const SeatCaps& c = *d.lobby.caps_set.back();
    CHECK(c.parent && c.hostmig);
    CHECK_EQ(c.lan_server, RelayChild::supported());
    CHECK(!c.lan_server || c.lan_port == std::optional<int>(std::atoi(DEFPORT)));
  }
  for (const char* off : {"0", "off", "false", "no"}) {   // BLT2_HOSTMIG=off: no caps at all (the T1 requests)
    Rig o(std::string("t2-caps-off-") + off, Os::MacOs, {{"BLT2_HOSTMIG", off}});
    CHECK(!o.lobby.caps_set.empty() && !o.lobby.caps_set.back().has_value());
  }
  Rig cfg_off("t2-caps-cfg-off", Os::MacOs, {}, true, [](AppConfig& c) { c.hostmig = false; });
  CHECK(!cfg_off.lobby.caps_set.empty() && !cfg_off.lobby.caps_set.back().has_value());
  Rig cfg_on("t2-caps-env-on", Os::MacOs, {{"BLT2_HOSTMIG", "on"}}, true, [](AppConfig& c) { c.hostmig = false; });
  CHECK(!cfg_on.lobby.caps_set.empty() && cfg_on.lobby.caps_set.back().has_value());
  // a Switch joins only: neither parent nor LAN server, but it takes host migration (its session side runs)
  Rig sw("t2-caps-sw", Os::Switch);
  CHECK(!sw.lobby.caps_set.empty() && sw.lobby.caps_set.back() && !sw.lobby.caps_set.back()->parent &&
        !sw.lobby.caps_set.back()->lan_server && !sw.lobby.caps_set.back()->lan_port && sw.lobby.caps_set.back()->hostmig);
  // F3: a Switch with inethost may be elected parent
  Rig swi("t2-caps-swi", Os::Switch, {}, true, [](AppConfig& c) { c.console_inet_host = true; });
  CHECK(!swi.lobby.caps_set.empty() && swi.lobby.caps_set.back() && swi.lobby.caps_set.back()->parent &&
        !swi.lobby.caps_set.back()->lan_server);
}

TEST(machine_t2_lan_child_gets_k1_and_the_apps_hostmig) {
  FakeRelay on_relay;
  Rig on("t2-relay-on", Os::MacOs, {}, true, {}, &on_relay);
  on.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(on));
  CHECK_EQ(on_relay.last_opt.hostmig, std::string("on"));
  FakeRelay off_relay;
  Rig off("t2-relay-off", Os::MacOs, {{"BLT2_HOSTMIG", "0"}}, true, {}, &off_relay);
  off.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(off));
  CHECK_EQ(off_relay.last_opt.hostmig, std::string("off"));
  CHECK(RelayChildOptions{}.hostmig.empty());   // a default option set passes neither (the T1 command line)
}

TEST(machine_t2_owner_change_and_host_statue_toasts) {
  Rig r("t2-owner");
  r.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  give_caps(r.lobby);
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  r.tick();
  CHECK(r.m->snapshot().room.hostmig);
  r.m->take_events();
  // the owner leaves before a match: the lobby elects slot 1 (me)
  r.lobby.snap->room.players.erase(r.lobby.snap->room.players.begin());
  r.lobby.snap->room.players[0].is_host = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(has_toast(r, "Oda sahibi artık sensin", ToastKind::Info));
  CHECK(has_event(r.m->take_events(), "owner_changed"));
  CHECK(r.m->snapshot().room.i_am_host);
  // a match whose parent is slot 2: it drops, the relay makes it a host statue, the lobby elects nobody new (I own it)
  r.lobby.snap->room.players[0].is_host = false;
  r.lobby.snap->room.players[1].is_host = true;   // Ayşe owns the room now
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(has_toast(r, "Oda sahibi artık Ayşe.", ToastKind::Info));
  r.lobby.snap->room.in_game = true;
  r.lobby.snap->room.match = MatchInfo{2, false, false};
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(r.m->snapshot().room.host_leave_keeps_match);   // a child of the match
  r.lobby.snap->room.players[1].net_state = "gone";
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!has_toast(r, "Ayşe koptu", ToastKind::Drop));   // the parent's K1 toast is not shown in a host-migration room
  r.lobby.snap->room.match->host_statue = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(has_toast(r, "Ayşe (host) koptu; oyun sürüyor", ToastKind::Drop));
  CHECK(has_event(r.m->take_events(), "host_statue"));
  // the same drop in a T1 room (no caps): the old K1 toast, no owner toast
  Rig t("t2-owner-t1");
  t.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  t.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  t.tick();
  CHECK(!t.m->snapshot().room.hostmig && !t.m->snapshot().room.host_leave_keeps_match);
  t.lobby.snap->room.players[0].is_host = false;
  t.lobby.snap->room.players[2].is_host = true;
  t.lobby.event(LobbyEvent::Kind::RoomChanged);
  t.tick();
  CHECK(!has_toast(t, "Oda sahibi", ToastKind::Info));
  t.lobby.snap->room.in_game = true;
  t.lobby.snap->room.players[2].net_state = "gone";
  t.lobby.event(LobbyEvent::Kind::RoomChanged);
  t.tick();
  CHECK(has_toast(t, "Ayşe koptu, karakteri yerinde duruyor.", ToastKind::Drop));
  // a host-migration room on an app with BLT2_HOSTMIG=off: treated as a T1 room
  Rig o("t2-owner-off", Os::MacOs, {{"BLT2_HOSTMIG", "off"}});
  o.lobby.seat("127.0.0.1:" DEFPORT, 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  give_caps(o.lobby);
  o.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  o.tick();
  CHECK(!o.m->snapshot().room.hostmig);
}

TEST(machine_t2_host_quit_line_depends_on_the_room) {
  // the parent of a host-migration match with 3 real seats: its quit leaves the match running (quit card line)
  Rig r("t2-quit3");
  r.lobby.seat("127.0.0.1:" DEFPORT, 0, true, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  give_caps(r.lobby);
  r.lobby.snap->room.match = MatchInfo{0, false, false};
  r.tick();
  CHECK(r.m->snapshot().room.i_am_host && r.m->snapshot().room.host_leave_keeps_match);
  // 2 real seats (+ a virtual player): the relay refuses the statue (min live 2), the match ends for everyone
  Rig r2("t2-quit2");
  r2.lobby.seat("127.0.0.1:" DEFPORT, 0, true, {{0, "Ali", true}, {1, "Veli", false}, {2, "Can", false}});
  give_caps(r2.lobby);
  r2.lobby.snap->room.players[2].caps.reset();
  r2.lobby.snap->room.players[2].owner_slot = 1;
  r2.lobby.snap->room.match = MatchInfo{0, false, false};
  r2.tick();
  CHECK(r2.m->snapshot().room.hostmig && !r2.m->snapshot().room.host_leave_keeps_match);
  // a T1 room: the host's quit ends the match (unchanged)
  Rig t("t2-quit-t1");
  t.lobby.seat("127.0.0.1:" DEFPORT, 0, true, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  t.tick();
  CHECK(!t.m->snapshot().room.host_leave_keeps_match);
}

// ───────────────────────── [v3 T2] stage 3 commit 3: the session side, seen from the app ─────────────────────────
namespace {

// a hostmig room (caps) of 3 where this device is `me`, a launch of slot `me` (role parent when me == 0)
void launch_in_room(Rig& r, int me, bool caps = true) {
  r.lobby.seat("127.0.0.1:" DEFPORT, me, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  if (caps) give_caps(r.lobby);
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "127.0.0.1:" DEFPORT);
  r.tick();
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  LaunchInstruction li;
  li.assigned_slot = me;
  li.player_name = me == 0 ? "Ali" : "Veli";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = me == 0 ? "parent" : "child";
  li.host_slot = 0;
  l.launch = li;
  r.lobby.snap->room.in_game = true;
  r.lobby.snap->room.match = MatchInfo{0, false, false};
  r.lobby.pending.push_back(l);
  r.tick();
}

session::SessionEvent sev(session::SessionEventKind k, const std::string& text = "", int reason = -1) {
  session::SessionEvent e;
  e.kind = k;
  e.phase = session::SessionPhase::InGame;
  e.text = text;
  e.reason = reason;
  return e;
}

}  // namespace

TEST(machine_t2_session_config_and_host_gone_request) {
  Rig r("t2-sess");
  launch_in_room(r, 1);
  AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->hostmig && q.start_session->kind == session::SessionKind::RoomClient);
  r.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  // the parent (slot 0) drops; the relay makes it a host statue; the lobby elects Veli (me) owner
  r.lobby.snap->room.match->host_statue = true;
  r.lobby.snap->room.players[0].is_host = false;
  r.lobby.snap->room.players[1].is_host = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  q = r.m->take_requests();
  CHECK(q.match_host_gone == std::optional<bool>(true));
  CHECK(!q.stop_session);
  r.lobby.event(LobbyEvent::Kind::RoomChanged);   // asked once per session
  r.lobby.snap->room.chat.push_back("x");
  r.tick();
  CHECK(!r.m->take_requests().match_host_gone.has_value());
  CHECK(r.m->state() == AppState::Match);
  // the game reached The Result: the session ends, the seat stays, the card names the new owner (me)
  r.m->on_session_event(sev(session::SessionEventKind::MatchOverHostGone, "scene 0x14"), {});
  q = r.m->take_requests();
  CHECK(q.stop_session);
  CHECK(r.m->state() == AppState::Room);
  CHECK(has_toast(r, "Oyun bitti: host ayrıldı. Yeni oyunu sen başlatırsın.", ToastKind::Warn));
  CHECK(!r.m->snapshot().problem.has_value());
  bool left = false;
  for (const auto& c : r.lobby.calls) left = left || c.rfind("leave", 0) == 0;
  CHECK(!left);
  // a T1 room / an app with BLT2_HOSTMIG=off: the session gets no host migration
  Rig t("t2-sess-t1");
  launch_in_room(t, 1, false);
  q = t.m->take_requests();
  CHECK(q.start_session && !q.start_session->hostmig);
  Rig o("t2-sess-off", Os::MacOs, {{"BLT2_HOSTMIG", "off"}});
  launch_in_room(o, 1);
  q = o.m->take_requests();
  CHECK(q.start_session && !q.start_session->hostmig);
  o.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  o.lobby.snap->room.match->host_statue = true;
  o.lobby.event(LobbyEvent::Kind::RoomChanged);
  o.tick();
  CHECK(!o.m->take_requests().match_host_gone.has_value());
}

// [LDN-KART] the return-to-room cards when the match ends by a drop while the room (and any LDN link under it) stays up:
// console 31e D18 (owner's console paused: members back in the room) and D19 (a member's HOME/sleep: the relay dropped it)
TEST(ldn_kart_drop_cards_on_return_to_the_room) {
  session::SessionEvent ended = sev(session::SessionEventKind::PhaseChanged);
  ended.phase = session::SessionPhase::Ended;
  // D19: this station's own seat turned "gone" (K1), the game ends by itself: "this device dropped"
  Rig a("lk-self");
  launch_in_room(a, 1);
  a.m->take_requests();
  a.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  a.lobby.snap->room.players[1].net_state = "gone";
  a.lobby.event(LobbyEvent::Kind::RoomChanged);
  a.tick();
  a.m->on_session_event(ended, {});
  a.lobby.snap->room.in_game = false;
  a.lobby.snap->room.players[1].net_state = "connected";
  a.lobby.event(LobbyEvent::Kind::RoomChanged);
  a.tick();
  CHECK(a.m->state() == AppState::Room);
  CHECK(a.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchDropped);
  CHECK(has_toast(a, "Oyundan düştün.", ToastKind::Warn));
  CHECK(!a.m->snapshot().problem.has_value());
  // D18: the owner's seat is "gone" (its console paused) and the game ends: "the host left", naming nobody new
  Rig h("lk-host");
  launch_in_room(h, 1);
  h.m->take_requests();
  h.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  h.lobby.snap->room.players[0].net_state = "gone";
  h.lobby.event(LobbyEvent::Kind::RoomChanged);
  h.tick();
  h.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  h.lobby.snap->room.in_game = false;
  h.lobby.event(LobbyEvent::Kind::RoomChanged);
  h.tick();
  CHECK(h.m->state() == AppState::Room);
  CHECK(h.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchOverHostLeft);
  CHECK(h.m->snapshot().room.notice.name.empty());   // [T-CILA2 RV-LK-1] never the departed host as the next starter
  CHECK(has_toast(h, "Oyun bitti: host ayrıldı.", ToastKind::Warn));
  // a clean end (nobody gone): no card
  Rig c("lk-clean");
  launch_in_room(c, 1);
  c.m->take_requests();
  c.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  c.m->on_session_event(ended, {});
  c.lobby.snap->room.in_game = false;
  c.lobby.event(LobbyEvent::Kind::RoomChanged);
  c.tick();
  CHECK(c.m->state() == AppState::Room);
  CHECK(c.m->snapshot().room.notice.kind == UiRoom::NoticeKind::None);
}

// [T-CILA3 RV-LK-2] the drop card's event (and app log line) carries the host's reason and how long before the end it was seen gone:
// the data a guard for "the host's session closed first at an ordinary end" needs (the card itself is unchanged)
TEST(ldn_kart_host_gone_event_carries_why_and_age) {
  Rig h("lk-why");
  launch_in_room(h, 1);
  h.m->take_requests();
  h.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  h.m->take_events();
  h.lobby.snap->room.players[0].net_state = "gone";
  h.lobby.snap->room.players[0].gone_why = "left";
  h.lobby.event(LobbyEvent::Kind::RoomChanged);
  h.tick();
  bool seen = false;
  for (const auto& e : h.m->take_events())
    seen = seen || (e.event == "sess_host_gone" && e.detail_json.find("\"why\":\"left\"") != std::string::npos);
  CHECK(seen);
  h.tick();
  h.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  std::string drop;
  for (const auto& e : h.m->take_events())
    if (e.event == "match_ended_by_drop") drop = e.detail_json;
  CHECK(drop.find("\"host_left\":true") != std::string::npos);
  CHECK(drop.find("\"host_why\":\"left\"") != std::string::npos);
  CHECK(drop.find("\"host_gone_ago_ms\":") != std::string::npos);
  CHECK(h.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchOverHostLeft);   // unchanged behaviour
}

// [T-CILA7 RV-LK-2] an ordinary end: the host pressed Quit on The Result and its session closed (BYE, gone_why "left") a moment
// before this member's own game quit. The member's game showed The Result (UiKarne::show) when the host was seen gone: no
// "host ayrıldı" card, no toast; the event host_gone_at_result says why. A host gone in the battle (before any The Result) or
// long after The Result (the rematch's next battle) still gives the card; so does the session's Ended path.
namespace {
UiKarne result_on() {
  UiKarne k;
  k.show = true;
  k.live = true;
  k.game = 1;
  k.rounds = 3;
  return k;
}
void host_gone(Rig& r, const char* why) {
  r.lobby.snap->room.players[0].net_state = "gone";
  if (why) r.lobby.snap->room.players[0].gone_why = why;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
}
bool has_ev(const std::vector<AutoEvent>& ev, const std::string& name, const std::string& part = "") {
  for (const auto& e : ev)
    if (e.event == name && e.detail_json.find(part) != std::string::npos) return true;
  return false;
}
}  // namespace

TEST(t_cila7_rvlk2_host_gone_at_the_result_is_an_ordinary_end) {
  // the race of INT-OLCUM KI-INT-3: The Result up, the host's Quit, its BYE reaches this member first, then the member's GameQuit
  Rig a("rvlk2-race");
  launch_in_room(a, 1);
  a.m->take_requests();
  a.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  for (int i = 0; i < 30; ++i) {   // The Result for 3 s
    a.m->match_karne(result_on());
    a.tick();
  }
  a.m->match_karne(UiKarne{});   // the Quit's fade-out: The Result is gone on this screen
  a.tick();
  a.m->take_events();
  host_gone(a, "left");
  a.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  const auto ev = a.m->take_events();
  CHECK(has_ev(ev, "host_gone_at_result", "\"host_why\":\"left\""));
  CHECK(!has_ev(ev, "match_ended_by_drop"));
  a.lobby.snap->room.in_game = false;
  a.lobby.event(LobbyEvent::Kind::RoomChanged);
  a.tick();
  CHECK(a.m->state() == AppState::Room);
  CHECK(a.m->snapshot().room.notice.kind == UiRoom::NoticeKind::None);
  CHECK(!has_toast(a, "Oyun bitti: host ayrıldı.", ToastKind::Warn));
  CHECK(!a.m->snapshot().problem.has_value());
  // the same while The Result is still on this screen (the BYE overtook the member's own Quit press), reason not yet known
  Rig b("rvlk2-race-up");
  launch_in_room(b, 1);
  b.m->take_requests();
  b.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  b.m->match_karne(result_on());
  b.tick();
  host_gone(b, nullptr);
  b.m->match_karne(result_on());
  b.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  CHECK(has_ev(b.m->take_events(), "host_gone_at_result"));
  CHECK(b.m->snapshot().room.notice.kind == UiRoom::NoticeKind::None);
}

TEST(t_cila7_rvlk2_a_real_host_drop_still_gives_the_card) {
  // the host drops in the battle (no The Result yet); the game ends by itself: the card as before
  Rig a("rvlk2-battle");
  launch_in_room(a, 1);
  a.m->take_requests();
  a.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  host_gone(a, "left");
  for (int i = 0; i < 10; ++i) {   // a hostmig room's statue path may still reach The Result after the drop: it never counts
    a.m->match_karne(result_on());
    a.tick();
  }
  a.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  auto ev = a.m->take_events();
  CHECK(has_ev(ev, "match_ended_by_drop", "\"host_left\":true"));
  CHECK(!has_ev(ev, "host_gone_at_result"));
  CHECK(a.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchOverHostLeft);
  CHECK(has_toast(a, "Oyun bitti: host ayrıldı.", ToastKind::Warn));
  // The Result of an earlier game, then the rematch's battle: the host drops 60 s later; the card as before
  Rig b("rvlk2-rematch");
  launch_in_room(b, 1);
  b.m->take_requests();
  b.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  b.m->match_karne(result_on());
  b.tick();
  for (int i = 0; i < 600; ++i) {
    b.m->match_karne(UiKarne{});
    b.tick();
  }
  host_gone(b, "");
  b.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  ev = b.m->take_events();
  CHECK(has_ev(ev, "match_ended_by_drop", "\"host_left\":true"));
  CHECK(b.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchOverHostLeft);
  // this station's own seat gone at The Result: "Oyundan düştün" stays (the guard is for the host's seat only)
  Rig c("rvlk2-self");
  launch_in_room(c, 1);
  c.m->take_requests();
  c.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  c.m->match_karne(result_on());
  c.tick();
  c.lobby.snap->room.players[1].net_state = "gone";
  c.lobby.event(LobbyEvent::Kind::RoomChanged);
  c.tick();
  c.m->on_session_event(sev(session::SessionEventKind::GameQuit), {});
  CHECK(c.m->snapshot().room.notice.kind == UiRoom::NoticeKind::MatchDropped);
}

TEST(machine_t2_parent_lost_and_the_stale_old_host) {
  // the parent lost with no statue (before DataSharing, a 2-station room): torn down at once, a card-free toast
  Rig r("t2-lost");
  launch_in_room(r, 2);
  r.m->take_requests();
  r.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  r.lobby.snap->room.match->parent_lost = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(r.m->take_requests().stop_session);
  CHECK(r.m->state() == AppState::Room);
  CHECK(has_toast(r, "Oyun bitti: host ayrıldı. Yeni oyunu Ali başlatır.", ToastKind::Warn));
  // the old host's app comes back after its statue: its session is stale and ends quietly (lobby match info)
  Rig h("t2-stale");
  launch_in_room(h, 0);
  h.m->take_requests();
  h.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  h.lobby.snap->room.match->host_statue = true;
  h.lobby.event(LobbyEvent::Kind::RoomChanged);
  h.tick();
  AppRequests q = h.m->take_requests();
  CHECK(q.stop_session && !q.match_host_gone.has_value());
  CHECK(h.m->state() == AppState::Room);
  CHECK(has_toast(h, "Oyun senin için bitti", ToastKind::Warn));
  CHECK(!h.m->snapshot().problem.has_value());
  // ... or by the relay's REJECT ROOM_CLOSED (6) after a WELCOME
  Rig j("t2-stale-reject");
  launch_in_room(j, 0);
  j.m->take_requests();
  j.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  j.m->on_session_event(sev(session::SessionEventKind::Rejected, "", 6), {});
  CHECK(j.m->take_requests().stop_session);
  CHECK(!j.m->snapshot().problem.has_value() && j.m->state() == AppState::Room);
  // REJECT 4 stays the build card (and so does 6 in a T1 room)
  Rig k("t2-reject4");
  launch_in_room(k, 0);
  k.m->take_requests();
  k.m->on_session_event(sev(session::SessionEventKind::Rejected, "", 4), {});
  CHECK(k.m->snapshot().problem && k.m->snapshot().problem->code == ProblemCode::BuildMismatch);
  Rig t1("t2-reject6-t1");
  launch_in_room(t1, 0, false);
  t1.m->take_requests();
  t1.m->on_session_event(sev(session::SessionEventKind::Rejected, "", 6), {});
  CHECK(t1.m->snapshot().problem && t1.m->snapshot().problem->code == ProblemCode::ConnectionLost);
  // [FROZEN-NET A1-2] the session now reports the relay's own reason: an expired ticket (3) or a stale HELLO (5) is the
  // connection card, never "farklı sürüm"
  for (int why : {3, 5}) {
    Rig x(why == 3 ? "a12-reject3" : "a12-reject5");
    launch_in_room(x, 0);
    x.m->take_requests();
    x.m->on_session_event(sev(session::SessionEventKind::Rejected, "", why), {});
    CHECK(x.m->snapshot().problem && x.m->snapshot().problem->code == ProblemCode::ConnectionLost);
  }
}

// ───────────────────────── [v3 T2] stage 3 commit 4: the LAN re-home (S6), seen from the app ─────────────────────────
namespace {

// a lobby that lists one room at one address (the successor's server), with a rehome tag
class RehomeClient final : public LobbyClient {
 public:
  std::mutex mu;
  std::string addr;            // the server that answers ListRooms
  std::string room_id = "ODA-001";
  std::string tag;             // its rehome_of ("" = an untagged room)
  std::vector<std::string> asked;
  LobbyResult request(const std::string& a, int, const ClientRequest& req, int) override {
    std::lock_guard<std::mutex> lock(mu);
    asked.push_back(a);
    LobbyResult r;
    if (req.kind != ClientRequest::Kind::ListRooms || a != addr) {
      r.error.message = "refused";
      r.error.not_sent = true;
      return r;
    }
    r.ok = true;
    r.response.kind = ServerResponse::Kind::RoomList;
    RoomSummary s;
    s.room_id = room_id;
    s.room_name = "Oda";
    s.player_count = 1;
    if (!tag.empty()) s.rehome_of = tag;
    s.features = std::vector<std::string>{"party", "hostmig"};
    r.response.rooms.push_back(s);
    return r;
  }
  size_t asks() {
    std::lock_guard<std::mutex> lock(mu);
    return asked.size();
  }
};

// a LAN room of three on one machine (10.0.0.83, FakePlatform's IP): Ali hosts on 28720, Veli would serve on 28721,
// Ayşe on 28722; `me` is this device's seat
void lan_room_of_three(Rig& r, int me) {
  r.lobby.seat("10.0.0.83:28720", me, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  for (auto& p : r.lobby.snap->room.players) {
    p.ip = "10.0.0.83";
    SeatCaps c;
    c.parent = c.lan_server = c.hostmig = true;
    c.lan_port = 28720 + p.slot;
    p.caps = c;
  }
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "10.0.0.83:28720");
  r.tick();
}

void lose_server(Rig& r, bool moved = false) {
  LobbyEvent e;
  e.kind = LobbyEvent::Kind::ServerLost;
  e.server_addr = r.lobby.snap->server_addr;
  e.room = r.lobby.snap->room;
  e.slot = r.lobby.snap->slot;
  e.room_moved = moved;
  e.detail = "server lost";
  r.lobby.snap.reset();
  r.lobby.pending.push_back(e);
  r.tick();
}

}  // namespace

// [3.7 T-CILA2 RV-LK-1] a member whose match ends because the room's server (the owner's) is lost: the strip says the host left and
// names nobody (the owner in the lost room's list is the departed host, not the next starter)
TEST(machine_rv_lk_1_server_lost_in_a_match_names_no_next_starter) {
  Rig r("rv-lk-1");
  launch_in_room(r, 1);
  r.m->take_requests();
  r.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  lose_server(r);
  CHECK(!has_toast(r, "Oyun bitti: host ayrıldı. Yeni oyunu Ali başlatır.", ToastKind::Warn));
  CHECK(has_toast(r, "Oyun bitti: host ayrıldı.", ToastKind::Warn));
}

TEST(machine_t2_rehome_order_is_the_same_everywhere) {
  RoomDetail room;
  room.room_id = "ODA-007";
  auto add = [&](int slot, const std::string& ip, std::optional<int> port, bool lan, bool hm, std::optional<int> owner = std::nullopt) {
    LobbyPlayer p;
    p.slot = slot;
    p.name = "P" + std::to_string(slot);
    p.ip = ip;
    p.owner_slot = owner;
    if (port || lan || hm) {
      SeatCaps c;
      c.parent = true;
      c.lan_server = lan;
      c.lan_port = port;
      c.hostmig = hm;
      p.caps = c;
    }
    room.players.push_back(p);
  };
  // real LAN: the host 192.168.1.5 served on 26790; a Switch (no LAN server), a T1 desktop (no caps), a party guest
  add(0, "192.168.1.5", 26790, true, true);
  add(1, "192.168.1.9", std::nullopt, false, true);
  add(2, "192.168.1.7", 26790, true, true);
  add(3, "192.168.1.8", std::nullopt, false, false);
  room.players[3].caps.reset();
  add(4, "192.168.1.7", std::nullopt, false, false, 2);
  add(5, "192.168.1.6", 26790, true, true);
  // seen from 192.168.1.7 (it reached the server at its LAN address) and from 192.168.1.6
  const auto a = rehome_candidates(room, "192.168.1.5:26790", "192.168.1.7", 26790);
  const auto b = rehome_candidates(room, "192.168.1.5:26790", "192.168.1.6", 26790);
  CHECK(a.size() == 2 && b.size() == 2 && a[0].slot == 2 && a[1].slot == 5 && b[0].slot == 2 && b[1].slot == 5);
  if (a.size() == 2 && b.size() == 2) {
    CHECK_EQ(a[0].addr, std::string("127.0.0.1:26790"));   // its own server: loopback
    CHECK_EQ(b[0].addr, std::string("192.168.1.7:26790"));
    CHECK_EQ(a[0].endpoint, b[0].endpoint);
  }
  CHECK_EQ(rehome_tag("ODA-007", "192.168.1.5:26790", "192.168.1.7"), std::string("ODA-007@192.168.1.5:26790"));
  // one machine: every seat 10.0.0.83, the ports tell them apart; the lost server reached over loopback
  RoomDetail one;
  one.room_id = "ODA-001";
  for (int i = 0; i < 3; ++i) {
    LobbyPlayer p;
    p.slot = i;
    p.ip = "10.0.0.83";
    SeatCaps c;
    c.parent = c.lan_server = c.hostmig = true;
    c.lan_port = 28720 + i;
    p.caps = c;
    one.players.push_back(p);
  }
  const auto o = rehome_candidates(one, "127.0.0.1:28720", "10.0.0.83", 28720);
  CHECK(o.size() == 2 && o[0].slot == 1 && o[0].addr == "127.0.0.1:28721" && o[1].slot == 2);
  CHECK_EQ(rehome_tag("ODA-001", "127.0.0.1:28720", "10.0.0.83"), rehome_tag("ODA-001", "10.0.0.83:28720", "10.0.0.83"));
}

TEST(machine_t2_rehome_rule_follows_the_room) {
  Rig r("t2-rule");
  lan_room_of_three(r, 2);
  CHECK(!r.lobby.rules.empty() && r.lobby.rules.back() == std::make_pair(4, kRehomePollTimeoutMs));   // the room screen
  // a match: 8 while the relay link lives, 2 once it is gone
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "10.0.0.83:28720";
  LaunchInstruction li;
  li.assigned_slot = 2;
  li.player_name = "Ayşe";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "child";
  l.launch = li;
  r.lobby.snap->room.in_game = true;
  r.lobby.pending.push_back(l);
  r.tick();
  CHECK(r.lobby.rules.back() == std::make_pair(8, kRehomePollTimeoutMs));
  session::SessionEvent link;
  link.kind = session::SessionEventKind::RelayLink;
  link.text = "gone";
  r.m->on_session_event(link, {});
  r.tick();
  CHECK(r.lobby.rules.back() == std::make_pair(2, kRehomePollTimeoutMs));
  // T1 rooms, internet rooms, BLT2_HOSTMIG=off: never set (the old rule)
  Rig t("t2-rule-t1");
  t.lobby.seat("10.0.0.83:28720", 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  t.lobby.event(LobbyEvent::Kind::Joined, "join", "10.0.0.83:28720");
  t.tick();
  CHECK(t.lobby.rules.empty());
  Rig o("t2-rule-off", Os::MacOs, {{"BLT2_HOSTMIG", "0"}});
  lan_room_of_three(o, 1);
  CHECK(o.lobby.rules.empty());
}

TEST(machine_t2_rehome_successor_hosts_the_tagged_room) {
  FakeRelay relay;
  Rig r("t2-rh-host", Os::MacOs, {{"BLT2_LAN_SERVER_PORT", "28721"}}, true, {}, &relay);
  CHECK(!r.lobby.caps_set.empty() && r.lobby.caps_set.back() && r.lobby.caps_set.back()->lan_port == std::optional<int>(28721));
  lan_room_of_three(r, 1);   // Veli: the first candidate once Ali's server is gone
  lose_server(r);
  CHECK(r.m->state() == AppState::Room);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.present && in.room.rehome.active && in.room.rehome.me && in.room.rehome.successor == "Veli");
  CHECK(!in.room.start_enabled);
  CHECK(wait_lobby_call(r));
  CHECK_EQ(relay.ensured.load(), 1);
  CHECK_EQ(relay.last_opt.port, 28721);
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back() == "create_rehome 127.0.0.1:28721 Oda Veli ODA-001@10.0.0.83:28720");
  // the server took the room: Joined -> the room as usual, the re-home is over
  r.lobby.seat("127.0.0.1:28721", 0, false, {{0, "Veli", true}});
  r.lobby.event(LobbyEvent::Kind::Joined, "host", "127.0.0.1:28721");
  r.tick();
  in = r.m->snapshot();
  CHECK(r.m->state() == AppState::Room && !in.room.rehome.active && in.room.i_am_host);
  CHECK(has_toast(r, "Oda taşındı", ToastKind::Good));
  CHECK(!in.problem.has_value());
}

TEST(machine_t2_rehome_others_find_and_join_or_move_on) {
  RehomeClient client;
  client.addr = "127.0.0.1:28721";
  client.tag = "ODA-001@10.0.0.83:28720";
  Rig r("t2-rh-join", Os::MacOs, {}, true, {}, nullptr, &client);
  lan_room_of_three(r, 2);   // Ayşe waits for Veli's server
  lose_server(r);
  CHECK(r.m->snapshot().room.rehome.active && !r.m->snapshot().room.rehome.me);
  bool joined = false;
  for (int i = 0; i < 300 && !joined; ++i) {
    r.tick();
    for (const auto& c : r.lobby.calls) joined = joined || c == "join 127.0.0.1:28721 ODA-001 Ayşe";
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(joined);
  // no tagged room on the first candidate for 20 s: the next one (Ayşe herself) hosts
  FakeRelay relay;
  RehomeClient none;
  none.addr = "127.0.0.1:28721";   // answers, but its room is not the moved one
  Rig n("t2-rh-next", Os::MacOs, {{"BLT2_LAN_SERVER_PORT", "28722"}}, true, {}, &relay, &none);
  lan_room_of_three(n, 2);
  lose_server(n);
  for (int i = 0; i < 30; ++i) {
    n.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(none.asks() >= 1);
  n.plat.t += kRehomeCandidateS + 1;
  CHECK(wait_lobby_call(n) || !n.lobby.calls.empty());
  bool hosted = false;
  for (int i = 0; i < 200 && !hosted; ++i) {
    n.tick();
    for (const auto& c : n.lobby.calls) hosted = hosted || c.rfind("create_rehome 127.0.0.1:28722 Oda Ayşe ODA-001@", 0) == 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(hosted);
  CHECK(n.m->snapshot().room.rehome.me && n.m->snapshot().room.rehome.attempt == 2);
  // Odadan çık while it moves: back to the LAN list, no card
  n.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(n.m->state() == AppState::Lan && !n.m->snapshot().room.present && !n.m->snapshot().problem.has_value());
}

TEST(machine_t2_rehome_gives_up_without_a_successor) {
  Rig r("t2-rh-none");
  r.lobby.seat("10.0.0.83:28720", 1, false, {{0, "Ali", true}, {1, "Veli", false}});
  r.lobby.snap->room.players[0].ip = r.lobby.snap->room.players[1].ip = "10.0.0.83";
  SeatCaps host;
  host.parent = host.lan_server = host.hostmig = true;
  host.lan_port = 28720;
  r.lobby.snap->room.players[0].caps = host;
  SeatCaps sw;   // a Switch: no LAN server
  sw.hostmig = true;
  r.lobby.snap->room.players[1].caps = sw;
  r.lobby.event(LobbyEvent::Kind::Joined, "join", "10.0.0.83:28720");
  r.tick();
  lose_server(r);
  CHECK(r.m->state() == AppState::Lan);
  CHECK(r.m->snapshot().problem && r.m->snapshot().problem->code == ProblemCode::RoomClosed);
}

// ───────────────────────── [3.5 ODA-KAPAT] ruling 210: the room's own device leaving closes its LAN room ─────────────────────────
namespace {

// a room of 3 on `addr` where this device is `me`, a launched match (the session reached the game)
void oda_match(Rig& r, const std::string& addr, int me, bool hostmig = true) {
  r.lobby.seat(addr, me, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  if (hostmig) give_caps(r.lobby);
  r.lobby.event(LobbyEvent::Kind::Joined, "join", addr);
  r.tick();
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = addr;
  LaunchInstruction li;
  li.assigned_slot = me;
  li.player_name = me == 0 ? "Ali" : "Veli";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = me == 0 ? "parent" : "child";
  li.host_slot = 0;
  l.launch = li;
  r.lobby.snap->room.in_game = true;
  r.lobby.snap->room.match = MatchInfo{0, false, false};
  r.lobby.pending.push_back(l);
  r.tick();
  r.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
}

int oda_leaves(const Rig& r) {
  int n = 0;
  for (const auto& c : r.lobby.calls) n += c.rfind("leave", 0) == 0 ? 1 : 0;
  return n;
}

}  // namespace

TEST(machine_oda_kapat_the_room_device_leaving_the_match_closes_the_room) {
  for (const char* addr : {"127.0.0.1:" DEFPORT, "[::1]:" DEFPORT}) {
    for (bool hostmig : {true, false}) {
      Rig r("oda-tab-host");
      oda_match(r, addr, 0, hostmig);
      CHECK(r.m->state() == AppState::Match);
      (void)r.m->take_requests();
      r.m->apply(make_action(UiActionKind::LeaveRoom));   // the Tab menu's "Odadan çık"
      CHECK(r.m->take_requests().stop_session);
      CHECK_EQ(oda_leaves(r), 1);   // the lobby is told: the room closes for everyone
      CHECK(!r.m->snapshot().room.present);
      CHECK(r.m->state() == AppState::Lan);   // as from the Room screen
      CHECK(!r.m->snapshot().problem.has_value());
    }
  }
  // the app's own LAN address (the rig's platform says 10.0.0.83), or the host its relay child says it reaches its server on
  Rig a("oda-tab-own-addr");
  oda_match(a, "10.0.0.83:" DEFPORT, 0);
  a.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(oda_leaves(a), 1);
  Rig n("oda-tab-other-addr");
  oda_match(n, "192.168.1.20:" DEFPORT, 0);   // a room on another device's server: only the match ends
  n.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(oda_leaves(n), 0);
  FakeRelay relay;
  relay.host = "192.168.1.20";
  Rig b("oda-tab-connect-host", Os::MacOs, {}, true, {}, &relay);
  oda_match(b, "192.168.1.20:" DEFPORT, 0);
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(oda_leaves(b), 1);
}

TEST(machine_oda_kapat_a_member_leaving_the_match_changes_nothing) {
  Rig r("oda-tab-member");
  oda_match(r, "192.168.1.20:" DEFPORT, 1);   // another device's server
  (void)r.m->take_requests();
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(r.m->take_requests().stop_session);
  CHECK_EQ(oda_leaves(r), 0);   // the seat stays, the match goes on for the others (K1)
  CHECK(r.m->state() == AppState::Room);
  CHECK(r.m->snapshot().room.present);
  // the same seat on this device's server but not a room's creator's device elsewhere: unchanged
  Rig s("oda-tab-single");
  s.m->apply(make_action(UiActionKind::StartSingle));
  (void)s.m->take_requests();
  s.m->on_session_event(sev(session::SessionEventKind::PhaseChanged), {});
  s.m->apply(make_action(UiActionKind::LeaveRoom));   // single player: "Oyundan çık"
  CHECK_EQ(oda_leaves(s), 0);
  CHECK(s.m->state() == AppState::Home);
}

TEST(machine_oda_kapat_an_internet_room_is_unchanged) {
  const std::string inet = "46.0.0.1:" DEFPORT;
  for (bool hostmig : {true, false}) {
    Rig r("oda-tab-inet", Os::MacOs, {{"BLT2_INTERNET_SERVER", inet}});
    oda_match(r, inet, 0, hostmig);   // the owner of an internet room: host migration stays, nothing closes
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    CHECK_EQ(oda_leaves(r), 0);
    CHECK(r.m->state() == AppState::Room);
    CHECK(r.m->snapshot().room.present);
    // loopback in an internet-labelled room (an SSH tunnel to a relay): still the relay's rules
    Rig t("oda-tab-inet-lo", Os::MacOs, {{"BLT2_INTERNET_SERVER", "127.0.0.1:" DEFPORT}});
    oda_match(t, "127.0.0.1:" DEFPORT, 0, hostmig);
    t.m->apply(make_action(UiActionKind::LeaveRoom));
    CHECK_EQ(oda_leaves(t), 0);
  }
}

TEST(machine_oda_kapat_the_flag_off_keeps_the_old_behaviour) {
  Rig r("oda-tab-off", Os::MacOs, {{"BLT2_HOST_LEAVE_CLOSES", "off"}});
  oda_match(r, "127.0.0.1:" DEFPORT, 0);
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(oda_leaves(r), 0);
  CHECK(r.m->state() == AppState::Room);
  // and the child line: only the flag-on app asks for the rule
  FakeRelay relay;
  Rig h("oda-child-line", Os::MacOs, {}, true, {}, &relay);
  h.m->apply(nav_action(AppState::Lan));
  h.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(h));
  CHECK(relay.last_opt.host_leave_closes);
  FakeRelay relay_off;
  Rig o("oda-child-line-off", Os::MacOs, {{"BLT2_HOST_LEAVE_CLOSES", "0"}}, true, {}, &relay_off);
  o.m->apply(nav_action(AppState::Lan));
  o.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(o));
  CHECK(!relay_off.last_opt.host_leave_closes);
  // [3.7 P-YEREL] the LAN child records the match's server recording into <data>/lan_replays with the set store (rejoin) on
  if (relay.last_opt.rejoin) CHECK(fs::u8path(relay.last_opt.replay_dir).filename().u8string() == "lan_replays");
  else CHECK(relay.last_opt.replay_dir.empty());
  FakeRelay relay_ns;
  Rig ns("oda-child-line-nospect", Os::MacOs, {{"BLT2_SPECTATE", "0"}}, true, {}, &relay_ns);
  ns.m->apply(nav_action(AppState::Lan));
  ns.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(wait_lobby_call(ns));
  CHECK(!relay_ns.last_opt.rejoin && relay_ns.last_opt.replay_dir.empty());
}

TEST(machine_oda_kapat_the_app_closing_leaves_the_room_in_a_match_only_on_its_own_device) {
  Rig r("oda-quit-host");
  oda_match(r, "127.0.0.1:" DEFPORT, 0);
  r.m->apply(make_action(UiActionKind::Quit));
  bool sync = false;
  for (const auto& c : r.lobby.calls) sync = sync || c == "leave sync";
  CHECK(sync);   // the room's device closing the app: the room closes, in a match too
  Rig m("oda-quit-member");
  oda_match(m, "192.168.1.20:" DEFPORT, 1);
  m.m->apply(make_action(UiActionKind::Quit));
  CHECK_EQ(oda_leaves(m), 0);   // a member's app closing in a match: it just stops polling (the relay keeps the seat), as before
  Rig q("oda-quit-room");
  q.lobby.seat("127.0.0.1:" DEFPORT, 0, false, {{0, "Ali", true}, {1, "Veli", false}});
  q.lobby.event(LobbyEvent::Kind::Joined, "host", "127.0.0.1:" DEFPORT);
  q.tick();
  q.m->apply(make_action(UiActionKind::Quit));
  CHECK_EQ(oda_leaves(q), 1);   // the Room screen: as before
}

// ───────────────────────── [3.5 UI-KUCUK] ruling 222: the UI asks before the room's own device closes its LAN room ──────────
// The question itself is the UI's (tests/ui_host/check_leave_question.sh); the app only says when leaving closes the room (UiRoom::leave_closes,
// the same room_on_own_lan_server() rule that ODA-KAPAT's leave and quit paths use) and keeps those paths as they are.
TEST(machine_ui_kucuk_leave_closes_flag_follows_the_room_device_rule) {
  for (const char* addr : {"127.0.0.1:" DEFPORT, "10.0.0.83:" DEFPORT}) {   // loopback, the app's own LAN address
    Rig r("kucuk-host");
    oda_match(r, addr, 0);
    CHECK(r.m->snapshot().room.leave_closes);   // in the game (the Tab menu's "Odadan çık")
    Rig q("kucuk-host-room");
    q.lobby.seat(addr, 0, false, {{0, "Ali", true}, {1, "Veli", false}});
    q.lobby.event(LobbyEvent::Kind::Joined, "host", addr);
    q.tick();
    CHECK(q.m->snapshot().room.leave_closes);   // in the room (the Room screen's "Odadan çık")
  }
  Rig m("kucuk-member");
  oda_match(m, "192.168.1.20:" DEFPORT, 1);   // another device's server: a member's leave closes nothing
  CHECK(!m.m->snapshot().room.leave_closes);
  const std::string inet = "46.0.0.1:" DEFPORT;
  Rig i("kucuk-inet", Os::MacOs, {{"BLT2_INTERNET_SERVER", inet}});
  oda_match(i, inet, 0);   // an internet room: host migration, no closing by leaving
  CHECK(!i.m->snapshot().room.leave_closes);
  Rig o("kucuk-off", Os::MacOs, {{"BLT2_HOST_LEAVE_CLOSES", "off"}});
  oda_match(o, "127.0.0.1:" DEFPORT, 0);   // the old behaviour (one-Mac harnesses): no question
  CHECK(!o.m->snapshot().room.leave_closes);
  // "Kapat" of the question is the same LeaveRoom action as before: the Tab menu path closes the room exactly as in ODA-KAPAT
  Rig c("kucuk-confirm");
  oda_match(c, "127.0.0.1:" DEFPORT, 0);
  (void)c.m->take_requests();
  c.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(c.m->take_requests().stop_session);
  CHECK_EQ(oda_leaves(c), 1);
}

// ───────────────────────── [3.5 ODA-YETKI] rulings 213, 214: the owner of an internet room closes it or hands it on ─────────────────────────
namespace {

int yetki_calls(const Rig& r, const std::string& prefix) {
  int n = 0;
  for (const auto& c : r.lobby.calls) n += c.rfind(prefix, 0) == 0 ? 1 : 0;
  return n;
}

// a lobby room of 3 on `addr` where this device is `me` (slot 0 owns it); `ops` = the server takes the owner's powers
void yetki_room(Rig& r, const std::string& addr, int me, bool ops, bool hostmig = true) {
  r.lobby.seat(addr, me, false, {{0, "Ali", true}, {1, "Veli", false}, {2, "Ayşe", false}});
  if (hostmig) give_caps(r.lobby);
  r.lobby.snap->room.owner_ops = ops;
  r.lobby.event(LobbyEvent::Kind::Joined, "join", addr);
  r.tick();
}

const char* const kYetkiInet = "46.0.0.1:" DEFPORT;

}  // namespace

TEST(machine_oda_yetki_the_owner_closes_the_room_from_the_room_screen) {
  Rig r("yetki-close-room", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  yetki_room(r, kYetkiInet, 0, true);
  const auto in = r.m->snapshot();
  CHECK(in.state == AppState::Room && in.room.mode == RoomMode::Internet);
  CHECK(in.room.can_close && in.room.can_transfer);
  CHECK(!in.room.members[0].can_own && in.room.members[1].can_own && in.room.members[2].can_own);
  r.m->apply(make_action(UiActionKind::CloseRoom));
  CHECK_EQ(yetki_calls(r, "close"), 1);
  CHECK_EQ(yetki_calls(r, "leave"), 0);   // CloseRoom instead of LeaveRoom
  CHECK(!r.m->snapshot().room.present);
  CHECK(r.m->state() == AppState::Internet);   // where the room was joined from, as after "Odadan çık"
  CHECK(!r.m->snapshot().problem.has_value());
  // the automation verb does the same
  Rig v("yetki-close-verb", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  yetki_room(v, kYetkiInet, 0, true);
  v.m->post_command("close_room");
  v.tick();
  CHECK_EQ(yetki_calls(v, "close"), 1);
}

TEST(machine_oda_yetki_the_owner_closes_the_room_from_the_tab_menu_during_a_game) {
  for (bool hostmig : {true, false}) {
    Rig r("yetki-close-match", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
    oda_match(r, kYetkiInet, 0, hostmig);
    r.lobby.snap->room.owner_ops = true;
    r.tick();
    CHECK(r.m->state() == AppState::Match);
    const auto in = r.m->snapshot();
    CHECK(in.room.can_close);
    CHECK(!in.room.can_transfer);   // lobby only
    CHECK(!in.room.members[1].can_own);
    (void)r.m->take_requests();
    r.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));   // refused in a game: nothing is sent
    CHECK_EQ(yetki_calls(r, "transfer"), 0);
    r.m->apply(make_action(UiActionKind::CloseRoom));
    CHECK(r.m->take_requests().stop_session);   // the game ends here
    CHECK_EQ(yetki_calls(r, "close"), 1);
    CHECK_EQ(yetki_calls(r, "leave"), 0);
    CHECK(!r.m->snapshot().room.present);
    CHECK(r.m->state() == AppState::Internet);
  }
}

TEST(machine_oda_yetki_the_owner_hands_the_room_over_in_the_lobby_only_to_a_seat_that_can_own_it) {
  Rig r("yetki-transfer", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  yetki_room(r, kYetkiInet, 0, true);
  // a local guest of Veli's device, a seat whose device cannot lead a game, a seat that is gone
  LobbyPlayer g;
  g.slot = 3;
  g.name = "Misafir";
  g.owner_slot = 1;
  r.lobby.snap->room.players.push_back(g);
  r.lobby.snap->room.players[2].caps->parent = false;
  LobbyPlayer x;
  x.slot = 4;
  x.name = "Can";
  x.net_state = "gone";
  r.lobby.snap->room.players.push_back(x);
  r.tick();
  const auto in = r.m->snapshot();
  CHECK(in.room.members[1].can_own);
  CHECK(!in.room.members[2].can_own && !in.room.members[3].can_own && !in.room.members[4].can_own && !in.room.members[0].can_own);
  for (int bad : {0, 2, 3, 4, 5, 9, -1}) r.m->apply(make_action(UiActionKind::TransferHost, {}, 0, bad));
  CHECK_EQ(yetki_calls(r, "transfer"), 0);
  r.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));
  CHECK_EQ(yetki_calls(r, "transfer 1"), 1);
  r.m->post_command("transfer 1");
  r.tick();
  CHECK_EQ(yetki_calls(r, "transfer 1"), 2);
  // the server's answer: Veli owns the room now; this device has no owner power left (the next state)
  r.lobby.snap->room.players[0].is_host = false;
  r.lobby.snap->room.players[1].is_host = true;
  r.tick();
  const auto after = r.m->snapshot();
  CHECK(!after.room.i_am_host && !after.room.can_close && !after.room.can_transfer && !after.room.can_kick);
  r.m->apply(make_action(UiActionKind::CloseRoom));
  r.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));
  CHECK_EQ(yetki_calls(r, "close"), 0);
  CHECK_EQ(yetki_calls(r, "transfer"), 2);
  CHECK(r.m->state() == AppState::Room);
  // the hand-over refused by the server: a toast, the room as it was
  r.lobby.event(LobbyEvent::Kind::Failed, "transfer", kYetkiInet);
  r.tick();
  CHECK(r.m->state() == AppState::Room);
  CHECK(!r.m->snapshot().problem.has_value());
}

TEST(machine_oda_yetki_a_member_lan_rooms_and_older_servers_get_nothing_new) {
  // a member of an internet room whose server takes the powers
  Rig m("yetki-member", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  yetki_room(m, kYetkiInet, 1, true);
  CHECK(!m.m->snapshot().room.can_close && !m.m->snapshot().room.can_transfer);
  m.m->apply(make_action(UiActionKind::CloseRoom));
  m.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 2));
  m.m->post_command("close_room");
  m.tick();
  CHECK_EQ(yetki_calls(m, "close") + yetki_calls(m, "transfer"), 0);
  CHECK(m.m->state() == AppState::Room);
  // the owner on a server without the feature (a relay before ODA-YETKI or --owner-ops off): no "Yönet", no Tab-menu row, nothing sent
  Rig o("yetki-old-server", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  yetki_room(o, kYetkiInet, 0, false);
  CHECK(o.m->snapshot().room.i_am_host && o.m->snapshot().room.can_kick);
  CHECK(!o.m->snapshot().room.can_close && !o.m->snapshot().room.can_transfer);
  o.m->apply(make_action(UiActionKind::CloseRoom));
  o.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));
  CHECK_EQ(yetki_calls(o, "close") + yetki_calls(o, "transfer"), 0);
  o.m->apply(make_action(UiActionKind::LeaveRoom));   // "Odadan çık" as before
  CHECK_EQ(yetki_calls(o, "leave"), 1);
  // a LAN room, even with a server that says owner_ops (ruling 210: never offered there)
  for (const char* addr : {"127.0.0.1:" DEFPORT, "192.168.1.20:" DEFPORT}) {
    Rig l("yetki-lan");
    yetki_room(l, addr, 0, true);
    CHECK(l.m->snapshot().room.mode == RoomMode::Lan);
    CHECK(!l.m->snapshot().room.can_close && !l.m->snapshot().room.can_transfer);
    l.m->apply(make_action(UiActionKind::CloseRoom));
    l.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));
    CHECK_EQ(yetki_calls(l, "close") + yetki_calls(l, "transfer"), 0);
  }
  // the owner leaving an internet room with the feature: still "Odadan çık" (host migration hands the room on, as today)
  Rig h("yetki-owner-leaves", Os::MacOs, {{"BLT2_INTERNET_SERVER", kYetkiInet}});
  oda_match(h, kYetkiInet, 0);
  h.lobby.snap->room.owner_ops = true;
  h.tick();
  h.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(yetki_calls(h, "leave") + yetki_calls(h, "close"), 0);   // the Tab menu's leave in an internet game: the seat stays (K1)
  CHECK(h.m->state() == AppState::Room);
}

// ───────────────────────── [3.7 Y-ANDKUR] Açık İşler O-024: the phone creates internet rooms like the Switch and the PS4 ─────────────────────────
// The Android host sets AppConfig::console_inet_host from the build option BLT2_ANDROID_INET_HOST (ON; android/src/android_inet_host.cpp,
// called by host/desktop/main_desktop.cpp). These rigs are that phone: Os::Android with the field set.
namespace {

void andkur_inet(AppConfig& c) { c.console_inet_host = true; }

}  // namespace

TEST(machine_andkur_the_phone_creates_internet_rooms_with_console_inet_host) {
  FakeRelay lan;   // AND-9's in-process LAN server (android_lan_host.cpp): unchanged next to the new internet rooms
  lan.avail = true;
  lan.host = "192.168.1.9";
  Rig r("andkur-host", Os::Android, {}, true, andkur_inet, &lan);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.platform.kind == PlatformKind::Android);
  CHECK(in.platform.can_host_internet);   // the internet screen's "Oda Kur" is enabled (room_list.cpp: no greyed note)
  CHECK(in.platform.can_host_lan);
  // the seat may be elected the match's parent (the server's host-migration successor rule and can_own_seat read caps.parent)
  CHECK(!r.lobby.caps_set.empty() && r.lobby.caps_set.back() && r.lobby.caps_set.back()->parent && r.lobby.caps_set.back()->hostmig);
  r.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  r.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(!r.lobby.calls.empty() && r.lobby.calls.back().rfind("create oyun.example.net:" DEFPORT " ", 0) == 0);
  // the automation verb takes the same guard
  Rig v("andkur-host-verb", Os::Android, {}, true, andkur_inet);
  v.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  v.m->post_command("inet_host");
  v.tick();
  CHECK(!v.lobby.calls.empty() && v.lobby.calls.back().rfind("create oyun.example.net:" DEFPORT " ", 0) == 0);
  // the join-only control (BLT2_ANDROID_INET_HOST OFF, or the TEST knob "off"): the old phone, nothing sent, no parent cap
  Rig o("andkur-off", Os::Android);
  CHECK(!o.m->snapshot().platform.can_host_internet);
  CHECK(!o.lobby.caps_set.empty() && o.lobby.caps_set.back() && !o.lobby.caps_set.back()->parent);
  o.m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  o.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(o.lobby.calls.empty());
  // iOS keeps its own switch (sprint Q): the field is what decides there too
  Rig i("andkur-ios", Os::IOS, {}, true, andkur_inet);
  CHECK(i.m->snapshot().platform.can_host_internet);
  Rig io("andkur-ios-off", Os::IOS);
  CHECK(!io.m->snapshot().platform.can_host_internet);
}

TEST(machine_andkur_the_phone_owner_closes_and_hands_over_its_internet_room) {
  // "Odayı kapat" from the room screen
  Rig r("andkur-close", Os::Android, {{"BLT2_INTERNET_SERVER", kYetkiInet}}, true, andkur_inet);
  yetki_room(r, kYetkiInet, 0, true);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Room && in.room.mode == RoomMode::Internet && in.room.i_am_host);
  CHECK(in.room.can_close && in.room.can_transfer && in.room.can_kick);
  CHECK(in.room.members[1].can_own && in.room.members[2].can_own);
  r.m->apply(make_action(UiActionKind::CloseRoom));
  CHECK_EQ(yetki_calls(r, "close"), 1);
  CHECK_EQ(yetki_calls(r, "leave"), 0);
  CHECK(!r.m->snapshot().room.present);
  CHECK(r.m->state() == AppState::Internet);
  // "Sahipliği devret" in the lobby
  Rig t("andkur-transfer", Os::Android, {{"BLT2_INTERNET_SERVER", kYetkiInet}}, true, andkur_inet);
  yetki_room(t, kYetkiInet, 0, true);
  t.m->apply(make_action(UiActionKind::TransferHost, {}, 0, 1));
  CHECK_EQ(yetki_calls(t, "transfer 1"), 1);
  t.lobby.snap->room.players[0].is_host = false;
  t.lobby.snap->room.players[1].is_host = true;
  t.tick();
  CHECK(!t.m->snapshot().room.i_am_host && !t.m->snapshot().room.can_close && !t.m->snapshot().room.can_transfer);
  // "Odayı kapat" from the Tab menu in a game: the game ends here, CloseRoom ends it for the others
  Rig g("andkur-close-match", Os::Android, {{"BLT2_INTERNET_SERVER", kYetkiInet}}, true, andkur_inet);
  oda_match(g, kYetkiInet, 0);
  g.lobby.snap->room.owner_ops = true;
  g.tick();
  CHECK(g.m->state() == AppState::Match);
  CHECK(g.m->snapshot().room.can_close && !g.m->snapshot().room.can_transfer);
  (void)g.m->take_requests();
  g.m->apply(make_action(UiActionKind::CloseRoom));
  CHECK(g.m->take_requests().stop_session);
  CHECK_EQ(yetki_calls(g, "close"), 1);
  CHECK(g.m->state() == AppState::Internet);
}

TEST(machine_andkur_the_phone_owner_leaving_hands_the_room_on_k1) {
  // in a game: the Tab menu's "Odadan çık" ends this device's game only; the seat stays and the relay's host migration carries the
  // match on (K1), as for a desktop or Switch owner (machine_oda_yetki_a_member_lan_rooms_and_older_servers_get_nothing_new)
  Rig h("andkur-owner-leaves-match", Os::Android, {{"BLT2_INTERNET_SERVER", kYetkiInet}}, true, andkur_inet);
  oda_match(h, kYetkiInet, 0);
  h.lobby.snap->room.owner_ops = true;
  h.tick();
  CHECK(h.m->state() == AppState::Match);
  (void)h.m->take_requests();
  h.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(h.m->take_requests().stop_session);
  CHECK_EQ(yetki_calls(h, "leave") + yetki_calls(h, "close"), 0);
  CHECK(h.m->state() == AppState::Room);
  // on the room screen: "Odadan çık" is a LeaveRoom (never a CloseRoom); the lobby elects the next owner (caps.parent first)
  h.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(yetki_calls(h, "leave"), 1);
  CHECK_EQ(yetki_calls(h, "close"), 0);
}
