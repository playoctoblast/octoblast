// app20/tests/app_tests/test_conformance.cpp -- the C++ lobby client against the real blt2-server (the oracle).
//
// Opt-in (main.cpp): `app_tests conformance` or BLT2_CONFORMANCE=1. The two LAN tests also run in the Windows
// build (mingw-w64, e.g. under wine with BLT2_SERVER_BIN=<blt2-server.exe>): relay_child's CreateProcessW path. Needs net/blt2-net's release blt2-server
// (`cargo build --release --bin blt2-server`) or BLT2_SERVER_BIN. Everything runs on 127.0.0.1 only:
//   LAN mode       port 26791, started and stopped through app/relay_child (the desktop LAN child path)
//   dedicated mode port 26792, started by this test
// ([v3 T1] env BLT2_CONF_LAN_PORT / BLT2_CONF_DED_PORT pick other ports)
// Flows: list / create / join / leave / ready / chat / start -> ticket + relay address, two clients in one room,
// discovery V2 against the LAN server, the internet poller against the dedicated server, and AppMachine driving
// the same flows through UiActions and automation verbs (host, ip_connect, start, leave, hand-entered address).
#include <chrono>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "test_main.h"
#include "test_util.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

// [v3 T1] BLT2_CONF_LAN_PORT / BLT2_CONF_DED_PORT move the tests to other 127.0.0.1 ports (parallel test tracks)
int conf_port(const char* env, int dflt) {
  if (const char* e = std::getenv(env)) {
    const int p = std::atoi(e);
    if (p > 0 && p < 65536) return p;
  }
  return dflt;
}
const int kLanPort = conf_port("BLT2_CONF_LAN_PORT", 26791);
const int kDedPort = conf_port("BLT2_CONF_DED_PORT", 26792);

std::string server_bin() {
  if (const char* e = std::getenv("BLT2_SERVER_BIN")) return e;
#if defined(_WIN32)
  return (test::repo_root() / "net" / "blt2-net" / "target" / "release" / "blt2-server.exe").u8string();
#else
  return (test::repo_root() / "net" / "blt2-net" / "target" / "release" / "blt2-server").u8string();
#endif
}

// Local IP 127.0.0.2: every probe stays on the loopback interface (the sweep of 127.0.0.x and the 127.0.0.255
// "subnet broadcast" never leave the machine) while the prober's loopback de-duplication still keeps the
// server. With exactly 127.0.0.1 it would drop it -- inherited from net.rs, see docs/U3_C_APP.md known issues.
class LoopbackPlatform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return mono_s(); }
  std::string local_ip() const override { return "127.0.0.2"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

template <class Pred>
bool wait_for(Pred pred, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return pred();
}

// collects every event of a service while waiting
struct Events {
  LobbyService& svc;
  std::vector<LobbyEvent> all;
  void pump() {
    for (auto& e : svc.take_events()) all.push_back(std::move(e));
  }
  const LobbyEvent* find(LobbyEvent::Kind k, size_t from = 0) {
    pump();
    for (size_t i = from; i < all.size(); ++i) {
      if (all[i].kind == k) return &all[i];
    }
    return nullptr;
  }
  const LobbyEvent* wait(LobbyEvent::Kind k, int timeout_ms, size_t from = 0) {
    const LobbyEvent* out = nullptr;
    wait_for([&] { return (out = find(k, from)) != nullptr; }, timeout_ms);
    return out;
  }
};

std::vector<RoomSummary> list_rooms(LobbyClient& c, int port) {
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  const LobbyResult r = c.request("127.0.0.1:" + std::to_string(port), port, req, 1);
  if (!r.ok || r.response.kind != ServerResponse::Kind::RoomList) return {};
  return r.response.rooms;
}

[[maybe_unused]] bool server_answers(int port) {
  auto c = make_tcp_lobby_client();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  return c->request("127.0.0.1:" + std::to_string(port), port, req, 0).ok;
}

#if !defined(_WIN32)
struct ServerProcess {
  pid_t pid = 0;
  ServerProcess(const std::vector<std::string>& args, const std::string& log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    if (posix_spawn(&pid, args[0].c_str(), &fa, nullptr, argv.data(), environ) != 0) pid = 0;
    posix_spawn_file_actions_destroy(&fa);
  }
  ~ServerProcess() {
    if (pid > 0) {
      kill(pid, SIGTERM);
      int st = 0;
      waitpid(pid, &st, 0);
    }
  }
};
#endif

[[maybe_unused]] bool have_server() {
  std::error_code ec;
  if (fs::exists(fs::u8path(server_bin()), ec)) return true;
  std::fprintf(stderr, "  blt2-server not found at %s (cargo build --release --bin blt2-server, or BLT2_SERVER_BIN)\n",
               server_bin().c_str());
  return false;
}

// The two-client flow on one server (LAN or dedicated): create, list, join, ready, chat, start -> launch with a
// ticket and the relay address, leave.
[[maybe_unused]] void two_client_flow(int port, const char* mode) {
  LoopbackPlatform plat;
  auto client = make_tcp_lobby_client();
  auto host = make_lobby_service(*client, plat);
  auto guest = make_lobby_service(*client, plat);
  Events he{*host, {}}, ge{*guest, {}};
  const std::string addr = "127.0.0.1:" + std::to_string(port);

  host->create_room(addr, "Konformans Odası", "Ali");
  const LobbyEvent* joined = he.wait(LobbyEvent::Kind::Joined, 5000);
  CHECK(joined != nullptr);
  if (!joined) return;
  CHECK_EQ(joined->job, std::string("host"));
  auto hs = host->snapshot();
  CHECK(hs.has_value() && hs->slot == 0 && hs->token.has_value());
  if (!hs) return;
  const std::string room_id = hs->room_id;

  // list: the room is there, net_proto 2, the server's mode
  const auto rooms = list_rooms(*client, port);
  CHECK_EQ(rooms.size(), static_cast<size_t>(1));
  if (rooms.size() == 1) {
    CHECK_EQ(rooms[0].room_id, room_id);
    CHECK_EQ(rooms[0].room_name, std::string("Konformans Odası"));
    CHECK_EQ(rooms[0].host_name, std::string("Ali"));
    CHECK(rooms[0].net_proto == std::optional<int>(kNetProto));
    CHECK(rooms[0].mode == std::optional<std::string>(mode));
    CHECK_EQ(rooms[0].player_count, 1);
  }

  // a second client joins
  guest->join_room(addr, room_id, "Veli");
  CHECK(ge.wait(LobbyEvent::Kind::Joined, 5000) != nullptr);
  auto gs = guest->snapshot();
  CHECK(gs.has_value() && gs->slot == 1);
  host->poke();
  CHECK(wait_for([&] { auto s = host->snapshot(); return s && s->room.players.size() == 2; }, 4000));
  // dedicated mode hides player IPs
  if (std::string(mode) == "dedicated") {
    auto s = host->snapshot();
    for (const auto& p : s->room.players) CHECK(p.ip.empty());
  }

  // ready + chat reach the host's view
  guest->set_ready(true);
  CHECK(wait_for([&] {
    host->poke();
    auto s = host->snapshot();
    return s && s->room.players.size() == 2 && s->room.players[1].ready;
  }, 4000));
  const size_t chat_from = he.all.size();
  guest->send_chat("selam ğüş");
  CHECK(wait_for([&] {
    host->poke();
    auto s = host->snapshot();
    return s && !s->room.chat.empty() && s->room.chat.back() == "Veli: selam ğüş";
  }, 4000));
  const LobbyEvent* chat = he.wait(LobbyEvent::Kind::ChatLine, 2000, chat_from);
  CHECK(chat != nullptr);

  // a guest cannot start; the host can: both get one launch with a ticket and the relay address
  host->start_game();
  const LobbyEvent* hl = he.wait(LobbyEvent::Kind::Launch, 5000);
  guest->poke();
  const LobbyEvent* gl = ge.wait(LobbyEvent::Kind::Launch, 5000);
  CHECK(hl != nullptr && gl != nullptr);
  if (hl && gl && hl->launch && gl->launch) {
    const LaunchInstruction& a = *hl->launch;
    const LaunchInstruction& b = *gl->launch;
    CHECK(a.ticket && a.ticket->rfind("b2t1.", 0) == 0 && a.ticket->size() == 5 + 32 + 1 + 64);
    CHECK(b.ticket && b.ticket->rfind("b2t1.", 0) == 0);
    CHECK(a.ticket != b.ticket);                       // one ticket per player
    CHECK(a.role == std::optional<std::string>("parent"));
    CHECK(b.role == std::optional<std::string>("child"));
    CHECK(a.net_mode == std::optional<std::string>("wm"));
    CHECK(a.host_slot == std::optional<int>(0) && b.host_slot == std::optional<int>(0));
    CHECK_EQ(a.assigned_slot, 0);
    CHECK_EQ(b.assigned_slot, 1);
    CHECK_EQ(a.relay_addr.value_or(""), addr);         // no relay_addr from the server: same host and port
    CHECK_EQ(b.relay_addr.value_or(""), addr);
    std::printf("  [%s] launch host: slot %d role %s relay %s ticket %.12s...\n", mode, a.assigned_slot, a.role->c_str(),
                a.relay_addr->c_str(), a.ticket->c_str());
    std::printf("  [%s] launch guest: slot %d role %s relay %s ticket %.12s...\n", mode, b.assigned_slot, b.role->c_str(),
                b.relay_addr->c_str(), b.ticket->c_str());
  }
  CHECK(wait_for([&] { auto s = host->snapshot(); return s && s->launched && s->room.in_game; }, 3000));
  // the launch is handed out once per start, not on every poll
  const size_t launches_before = he.all.size();
  host->poke();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  he.pump();
  for (size_t i = launches_before; i < he.all.size(); ++i) CHECK(he.all[i].kind != LobbyEvent::Kind::Launch);
  // a join into a running match is refused with the lobby's message -> RoomInGame
  auto third = make_lobby_service(*client, plat);
  Events te{*third, {}};
  third->join_room(addr, room_id, "Can");
  const LobbyEvent* refused = te.wait(LobbyEvent::Kind::Failed, 5000);
  CHECK(refused != nullptr && refused->problem == ProblemCode::RoomInGame && !refused->net_error);

  // leave: the guest goes, the host sees it; the host goes, the room closes
  guest->leave(true);
  CHECK(!guest->snapshot().has_value());
  CHECK(wait_for([&] {
    host->poke();
    auto s = host->snapshot();
    return s && s->room.players.size() == 1;
  }, 4000));
  host->leave(true);
  CHECK(wait_for([&] { return list_rooms(*client, port).empty(); }, 3000));
}

}  // namespace

TEST(conformance_lan_relay_child_and_two_clients) {
  if (!have_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("conf-lan");
  RelayChildOptions opt;
  opt.server_bin = server_bin();
  opt.port = kLanPort;
  opt.advertise_ip = "127.0.0.1";
  opt.log_dir = (s.dir / "logs").u8string();
  opt.pidfile = (s.dir / "blt2-server-26791.pid").u8string();
  opt.event_log = true;   // [3.7 X-ARAC, O-025]
  std::vector<std::string> log;
  auto relay = make_relay_child();
  std::string err;
  CHECK(!server_answers(kLanPort));   // the port is ours for this test
  const bool ok = relay->ensure_local_server(opt, [&](const std::string& l) { log.push_back(l); }, &err);
  if (!ok) std::fprintf(stderr, "  ensure_local_server: %s\n", err.c_str());
  CHECK(ok);
  CHECK(relay->running());
  for (const auto& l : log) std::printf("  %s\n", l.c_str());
  CHECK(fs::exists(fs::u8path(opt.pidfile)));
  // [v3.1 DEFAULTS153] PLAN 8.1 ruling 153: the LAN child lets 7 talk at once, with the room cap that goes with it (its
  // startup line in <log_dir>/blt2-server.log; blt2-server and blt2-lansrv print the same voice= field)
  {
    const std::string slog = test::read_file(fs::u8path(opt.log_dir) / "blt2-server.log");
    CHECK(slog.find(" 7 speakers, room 3584 kbps") != std::string::npos);
    if (slog.find(" 7 speakers, room 3584 kbps") == std::string::npos) std::fprintf(stderr, "  LAN child log:\n%s\n", slog.c_str());
  }
  // a second app reuses the running server instead of failing on the port
  auto relay2 = make_relay_child();
  std::vector<std::string> log2;
  CHECK(relay2->ensure_local_server(opt, [&](const std::string& l) { log2.push_back(l); }, &err));
  CHECK(!relay2->running());
  CHECK(!log2.empty() && log2[0].find("yeniden kullaniliyor") != std::string::npos);

  // discovery V2 against the LAN server (loopback), unicast and through the prober
  const auto d = discover_at("127.0.0.1:" + std::to_string(kLanPort), 500);
  CHECK(d.has_value() && d->first == kLanPort && d->second == kNetProto);

  two_client_flow(kLanPort, "lan");
  // [3.7 X-ARAC, O-025] the room's event log: written into the log folder, records of the room, no address in it
  {
    const fs::path ev = fs::u8path(opt.log_dir) / "lan-events.log";
    CHECK(wait_for([&] { return fs::exists(ev) && test::read_file(ev).find("\"room\":\"ODA-") != std::string::npos; }, 4000));
    const std::string text = fs::exists(ev) ? test::read_file(ev) : std::string();
    CHECK(text.find("\"ev\":\"boot\"") != std::string::npos);
    CHECK(text.find("127.0.0.1") == std::string::npos);
    std::printf("  lan-events.log: %zu bytes\n", text.size());
  }

  // the prober lists a room created now
  LoopbackPlatform plat;
  auto client = make_tcp_lobby_client();
  auto host = make_lobby_service(*client, plat);
  Events he{*host, {}};
  host->create_room("127.0.0.1:" + std::to_string(kLanPort), "Liste", "Ali");
  CHECK(he.wait(LobbyEvent::Kind::Joined, 5000) != nullptr);
  auto lan = make_lan_discovery(*client, plat);
  lan->start(plat.local_ip(), kLanPort);
  lan->set_enabled(true);
  lan->wake();
  CHECK(wait_for([&] {
    const ProbeSnapshot p = lan->snapshot();
    // W3-9: the server is looked up by its address, not taken as the first row: the prober sorts rows by address and a machine
    // whose own LAN address sorts before "127." (a VM's 10.x NAT address) keeps its entry for the same server
    const std::string want = "127.0.0.1:" + std::to_string(kLanPort);
    for (const auto& sv : p.servers) {
      if (sv.addr == want) return sv.rooms.size() == 1 && sv.rtt_ms.has_value() && sv.proto == kNetProto;
    }
    return false;
  }, 5000));
  lan->stop();
  host->leave(true);

  // "LAN sunucusunu kapat": the child goes away
  relay->stop();
  CHECK(!relay->running());
  CHECK(wait_for([] { return !server_answers(kLanPort); }, 3000));
}

TEST(conformance_dedicated_two_clients_and_internet_poller) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the dedicated server with posix_spawn)\n");
  return;
#else
  if (!have_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("conf-ded");
  CHECK(!server_answers(kDedPort));
  ServerProcess server({server_bin(), "--mode", "dedicated", "--port", std::to_string(kDedPort)}, (s.dir / "ded.log").u8string());
  CHECK(server.pid > 0);
  CHECK(wait_for([] { return server_answers(kDedPort); }, 4000));
  // discovery is LAN-only: a dedicated server does not answer it
  CHECK(!discover_at("127.0.0.1:" + std::to_string(kDedPort), 300).has_value());

  two_client_flow(kDedPort, "dedicated");

  // the internet poller with a hand-entered address
  auto client = make_tcp_lobby_client();
  InternetPoller poller(*client);
  poller.set_address("127.0.0.1:" + std::to_string(kDedPort));
  poller.set_enabled(true);
  poller.wake();
  CHECK(wait_for([&] { return poller.state().reachable == std::optional<bool>(true); }, 4000));
  CHECK(poller.state().rtt_ms.has_value());
  poller.set_address("127.0.0.1:9");   // nothing there: unreachable with a reason
  poller.wake();
  CHECK(wait_for([&] { return poller.state().reachable == std::optional<bool>(false); }, 6000));
  CHECK(!poller.state().detail.empty());
#endif
}

namespace {

struct Machine {
  LoopbackPlatform plat;
  std::unique_ptr<LobbyClient> client = make_tcp_lobby_client();
  std::unique_ptr<LobbyService> lobby = make_lobby_service(*client, plat);
  std::unique_ptr<LanDiscovery> lan = make_lan_discovery(*client, plat);
  std::unique_ptr<RelayChild> relay = make_relay_child();
  std::unique_ptr<AppMachine> m;
  // [v3 T1] `tweak` edits the config last (os, console_inet_host); `relay_service` false = no relay-child service (the
  // Switch's make_relay_child() is a null object that is never available)
  Machine(const fs::path& dir, std::map<std::string, std::string> env_extra, const std::function<void(AppConfig&)>& tweak = {},
          bool relay_service = true) {
    std::map<std::string, std::string> env = {{"BLT2_CONFIG_DIR", dir.u8string()}, {"BLT2_LOBBY_PORT", std::to_string(kLanPort)}};
    for (auto& kv : env_extra) env[kv.first] = kv.second;
    AppConfig cfg;
    cfg.v3_setup = false;   // [v3-pub] the 2.x flow (a v3 build defaults to the Kurulum)
    cfg.os = Os::Linux;
    cfg.server_bin = server_bin();
    cfg.rom_path = "/rom/not/here.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    if (tweak) tweak(cfg);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby_client = client.get();
    svc.lobby = lobby.get();
    svc.lan = lan.get();
    svc.relay = relay_service ? relay.get() : nullptr;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  ~Machine() {
    m.reset();
    lan->stop();
  }
  // ticks the machine until pred holds; requests are collected
  std::vector<AppRequests> reqs;
  template <class Pred>
  bool until(Pred pred, int timeout_ms) {
    return wait_for([&] {
      m->tick(mono_s());
      reqs.push_back(m->take_requests());
      return pred();
    }, timeout_ms);
  }
  std::optional<session::SessionConfig> started() const {
    for (const auto& r : reqs) {
      if (r.start_session) return r.start_session;
    }
    return std::nullopt;
  }
};

}  // namespace

TEST(conformance_app_machine_lan_host_join_start_leave) {
  if (!have_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("conf-app");
  Machine a(s.dir / "a", {{"BLT2_AUTO_STATUS", (s.dir / "a_status.jsonl").u8string()}});
  Machine b(s.dir / "b", {});
  a.m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  b.m->apply(make_action(UiActionKind::SetPlayerName, "Veli"));
  // A: LAN'da Oyna -> Oda Kur (spawns the LAN child on 26791)
  a.m->apply(nav_action(AppState::Lan));
  a.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  UiFrameInput ia = a.m->snapshot();
  CHECK(ia.room.present && ia.room.i_am_host && ia.room.mode == RoomMode::Lan);
  CHECK_EQ(ia.room.name, std::string("Ayşe'nin odası"));
  CHECK(!ia.room.start_enabled);   // alone: MAÇA BAŞLA needs two
  CHECK(ia.advanced.lan_server_running);
  // B: LAN list shows the room (discovery), Katıl
  b.m->apply(nav_action(AppState::Lan));
  CHECK(b.until([&] { return !b.m->snapshot().lan.rooms.empty(); }, 8000));
  if (b.m->snapshot().lan.rooms.empty()) return;
  // W3-9: the row of the server on 127.0.0.1 (a VM's own LAN address can add a row for the same server that sorts first)
  UiRoomRow row = b.m->snapshot().lan.rooms[0];
  for (const UiRoomRow& r : b.m->snapshot().lan.rooms) {
    if (r.server_addr == "127.0.0.1:" + std::to_string(kLanPort)) { row = r; break; }
  }
  CHECK(row.compatible && row.players == 1 && row.server_addr == "127.0.0.1:" + std::to_string(kLanPort) && row.rtt_ms >= 0);
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 6000));
  CHECK(a.until([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  // chat both ways through the lobby; the system line is rewritten into plain Turkish
  b.m->apply(make_action(UiActionKind::SendChat, "merhaba"));
  CHECK(a.until([&] {
    const auto& chat = a.m->snapshot().room.chat;
    return !chat.empty() && chat.back().author == "Veli" && chat.back().text.get(Lang::Tr) == "merhaba";
  }, 6000));
  bool saw_join_line = false;
  for (const auto& l : a.m->snapshot().room.chat) saw_join_line = saw_join_line || (l.system && l.text.get(Lang::Tr) == "Veli odaya katıldı.");
  CHECK(saw_join_line);
  // MAÇA BAŞLA: both machines ask the host for a room session with ticket + relay
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  const auto ca = a.started();
  const auto cb = b.started();
  if (ca && cb) {
    CHECK(ca->kind == session::SessionKind::RoomHost && cb->kind == session::SessionKind::RoomClient);
    CHECK_EQ(ca->relay_addr, "127.0.0.1:" + std::to_string(kLanPort));
    CHECK_EQ(cb->relay_addr, "127.0.0.1:" + std::to_string(kLanPort));
    CHECK(ca->ticket.rfind("b2t1.", 0) == 0 && cb->ticket.rfind("b2t1.", 0) == 0 && ca->ticket != cb->ticket);
    CHECK_EQ(ca->role, std::string("parent"));
    CHECK_EQ(cb->role, std::string("child"));
    CHECK_EQ(ca->player_name, std::string("Ayse"));   // the ASCII game name
    CHECK_EQ(cb->slot, 1);
    CHECK(valid_mac(ca->identity_mac));
    CHECK(ca->save_path.find("blt2_slot0.sav") != std::string::npos);
    CHECK(cb->save_path.find("blt2_slot1.sav") != std::string::npos);
    std::printf("  app A session: kind host relay %s ticket %.12s... save %s\n", ca->relay_addr.c_str(), ca->ticket.c_str(),
                ca->save_path.c_str());
  }
  CHECK(a.m->state() == AppState::Booting);
  // the session reaches the game, then Odadan çık (Tab menu) -> back in the room, the room stays
  session::SessionEvent in_game;
  in_game.kind = session::SessionEventKind::PhaseChanged;
  in_game.phase = session::SessionPhase::InGame;
  a.m->on_session_event(in_game, session::SessionStats{});
  CHECK(a.m->state() == AppState::Match);
  a.m->apply(make_action(UiActionKind::MenuOpen));
  CHECK(a.m->state() == AppState::MatchMenu);
  a.m->apply(make_action(UiActionKind::LeaveRoom));
  const AppRequests stop = a.m->take_requests();
  CHECK(stop.stop_session);
  CHECK(a.m->state() == AppState::Room);
  // REJECT 4 on B: the build-mismatch card with the short identity
  session::SessionEvent rej;
  rej.kind = session::SessionEventKind::Rejected;
  rej.reason = 4;
  b.m->on_session_event(rej, session::SessionStats{});
  const UiFrameInput ib = b.m->snapshot();
  CHECK(ib.problem && ib.problem->code == ProblemCode::BuildMismatch && ib.problem->own_identity == "73ee1ba6");
  CHECK(ib.problem && ib.problem->detail.find("REJECT 4") != std::string::npos);
  // B leaves (automation verb), A leaves: back to the LAN screen
  b.m->post_command("leave");
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 4000));
  a.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(a.m->state() == AppState::Lan);
  // events reached the BLT2_AUTO_STATUS file
  const std::string status = test::read_file(s.dir / "a_status.jsonl");
  for (const char* ev : {"\"launcher_start\"", "\"room_created\"", "\"launched\"", "\"room_state\"", "\"left_room\""}) {
    if (status.find(ev) == std::string::npos) std::fprintf(stderr, "  event %s missing from the status file\n", ev);
    CHECK(status.find(ev) != std::string::npos);
  }
  // LAN sunucusunu kapat
  a.m->apply(make_action(UiActionKind::StopLanServer));
  CHECK(wait_for([] { return !server_answers(kLanPort); }, 3000));
}

TEST(conformance_app_machine_internet_hand_entered_address) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the dedicated server with posix_spawn)\n");
  return;
#else
  if (!have_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("conf-inet");
  ServerProcess server({server_bin(), "--mode", "dedicated", "--port", std::to_string(kDedPort)}, (s.dir / "ded.log").u8string());
  CHECK(wait_for([] { return server_answers(kDedPort); }, 4000));
  Machine a(s.dir / "a", {});
  Machine b(s.dir / "b", {});
  const std::string addr = "127.0.0.1:" + std::to_string(kDedPort);
  // no address in the source: the first run shows the form, Oda Kur is blocked
  a.m->apply(nav_action(AppState::Internet));
  UiFrameInput ia = a.m->snapshot();
  CHECK(!ia.internet.has_address && !ia.internet.create_blocked_reason.empty());
  a.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(a.m->snapshot().problem && a.m->snapshot().problem->code == ProblemCode::InternetNotReady);
  // a malformed address is refused, a good one saved (Kaydet) and polled
  a.m->apply(make_action(UiActionKind::SaveServerAddress, "http://x"));
  CHECK(a.m->snapshot().internet.address_rejected);
  a.m->apply(make_action(UiActionKind::SaveServerAddress, addr));
  CHECK(a.until([&] { return a.m->snapshot().internet.reach == Reach::Reachable; }, 6000));
  CHECK_EQ(a.m->settings().internet_server, addr);
  // the saved address survives a restart (launcher_settings.json)
  Settings stored;
  std::string err;
  CHECK(load_settings((s.dir / "a" / "launcher_settings.json").u8string(), stored, &err));
  CHECK_EQ(stored.internet_server, addr);
  a.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 6000));
  CHECK(a.m->snapshot().room.mode == RoomMode::Internet);
  // B: same address by automation (ui_inet + inet_save), then the row's Katıl
  b.m->post_command("ui internet");
  b.m->post_command("ui_inet " + addr);
  b.m->post_command("inet_save");
  CHECK(b.until([&] { return !b.m->snapshot().internet.rooms.empty(); }, 6000));
  if (b.m->snapshot().internet.rooms.empty()) return;
  const UiRoomRow row = b.m->snapshot().internet.rooms[0];
  CHECK(row.mode == RoomMode::Internet && row.compatible);
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 6000));
  CHECK(b.m->snapshot().room.mode == RoomMode::Internet);
  b.m->apply(make_action(UiActionKind::SetReady, {}, 1));
  CHECK(a.until([&] { return a.m->snapshot().room.members[1].ready; }, 6000));
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  if (auto c = b.started()) {
    CHECK_EQ(c->relay_addr, addr);
    CHECK(c->ticket.rfind("b2t1.", 0) == 0);
  }
  // Odadan çık from the booting session: back in the room
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(b.m->state() == AppState::Room);
#endif
}

// [v3 T1] ruling 69 F3 (plan: conf_switch_inet_host): a Switch AppMachine with console_inet_host creates an İnternet room on a
// real dedicated server, a desktop joins, the Switch starts: the Switch gets the parent session, the desktop the child one.
// The default Switch never gets here (machine_switch_never_hosts_lan_and_joins).
TEST(conformance_switch_inet_host) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the dedicated server with posix_spawn)\n");
  return;
#else
  if (!have_server()) {
    CHECK(false);
    return;
  }
  const int port = kDedPort;
  test::Scratch s("conf-sw-inet");
  CHECK(!server_answers(port));
  ServerProcess server({server_bin(), "--mode", "dedicated", "--port", std::to_string(port)}, (s.dir / "ded.log").u8string());
  CHECK(wait_for([&] { return server_answers(port); }, 4000));
  Machine a(s.dir / "a", {}, [](AppConfig& c) {
    c.os = Os::Switch;
    c.console_inet_host = true;
  }, false);
  Machine b(s.dir / "b", {});
  const std::string addr = "127.0.0.1:" + std::to_string(port);
  a.m->apply(make_action(UiActionKind::SetPlayerName, "Konsol"));
  b.m->apply(make_action(UiActionKind::SetPlayerName, "Masa"));
  a.m->apply(nav_action(AppState::Internet));
  CHECK(a.m->snapshot().platform.can_host_internet && a.m->snapshot().platform.is_switch);
  CHECK(!a.m->snapshot().platform.can_host_lan);
  a.m->apply(make_action(UiActionKind::SaveServerAddress, addr));
  CHECK(a.until([&] { return a.m->snapshot().internet.reach == Reach::Reachable; }, 6000));
  a.m->apply(make_action(UiActionKind::HostInternetRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 6000));
  UiFrameInput ia = a.m->snapshot();
  CHECK(ia.room.present && ia.room.i_am_host && ia.room.mode == RoomMode::Internet);
  // the desktop finds the room by the address and joins
  b.m->post_command("ui internet");
  b.m->post_command("ui_inet " + addr);
  b.m->post_command("inet_save");
  CHECK(b.until([&] { return !b.m->snapshot().internet.rooms.empty(); }, 6000));
  if (b.m->snapshot().internet.rooms.empty()) return;
  const UiRoomRow row = b.m->snapshot().internet.rooms[0];
  CHECK(row.mode == RoomMode::Internet && row.compatible && row.players == 1);
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 6000));
  CHECK(!b.m->snapshot().room.i_am_host);
  CHECK(a.until([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  // the Switch starts: it is the match's parent, the desktop a child, both on the dedicated relay
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  const auto ca = a.started();
  const auto cb = b.started();
  if (ca && cb) {
    CHECK(ca->kind == session::SessionKind::RoomHost && cb->kind == session::SessionKind::RoomClient);
    CHECK_EQ(ca->role, std::string("parent"));
    CHECK_EQ(cb->role, std::string("child"));
    CHECK_EQ(ca->relay_addr, addr);
    CHECK_EQ(cb->relay_addr, addr);
    CHECK(ca->ticket.rfind("b2t1.", 0) == 0 && cb->ticket.rfind("b2t1.", 0) == 0 && ca->ticket != cb->ticket);
    CHECK_EQ(ca->slot, 0);
    CHECK_EQ(cb->slot, 1);
    std::printf("  switch host: kind host role %s relay %s; desktop: role %s slot %d\n", ca->role.c_str(), ca->relay_addr.c_str(),
                cb->role.c_str(), cb->slot);
  }
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  a.m->apply(make_action(UiActionKind::LeaveRoom));
#endif
}

// [v3 T2] ruling 69 F2, stage 3 commit 4: a LAN room with host migration against the real blt2-server (--hostmig on):
// caps listed back, features "hostmig"; the server dies -> both clients get ServerLost (4 failed polls, the 1.5 s timeout)
// with the room as last seen; the re-home order names the guest; the guest's server takes the room tagged rehome_of and
// the old host finds and joins it there; a server suspended for >= 5 s (SIGSTOP) answers ROOM_MOVED -> ServerLost at once.
// Ports: BLT2_CONF_HM_PORT (default 26793) and the next one.
TEST(conformance_hostmig_lan_server_lost_and_rehome) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the servers with posix_spawn)\n");
  return;
#else
  if (!have_server()) {
    CHECK(false);
    return;
  }
  const int p1 = conf_port("BLT2_CONF_HM_PORT", 26793), p2 = p1 + 1;
  test::Scratch s("conf-hm");
  LoopbackPlatform plat;
  auto client = make_tcp_lobby_client();
  auto caps = [](int port) {
    SeatCaps c;
    c.parent = true;
    c.lan_server = true;
    c.lan_port = port;
    c.hostmig = true;
    return c;
  };
  auto srv1 = std::make_unique<ServerProcess>(std::vector<std::string>{server_bin(), "--mode", "lan", "--bind", "127.0.0.1", "--port",
                                                                       std::to_string(p1), "--hostmig", "on", "--voice", "off"},
                                              (s.dir / "server1.log").u8string());
  CHECK(wait_for([&] { return server_answers(p1); }, 5000));
  auto host = make_lobby_service(*client, plat);
  auto guest = make_lobby_service(*client, plat);
  Events he{*host, {}}, ge{*guest, {}};
  host->set_caps(caps(p1));
  guest->set_caps(caps(p2));
  host->set_server_lost_rule(4, kRehomePollTimeoutMs);
  guest->set_server_lost_rule(4, kRehomePollTimeoutMs);
  const std::string a1 = "127.0.0.1:" + std::to_string(p1);
  host->create_room(a1, "Hm", "Ali");
  CHECK(he.wait(LobbyEvent::Kind::Joined, 5000) != nullptr);
  auto rooms = list_rooms(*client, p1);
  CHECK(rooms.size() == 1 && rooms[0].supports_hostmig() && !rooms[0].rehome_of);
  if (rooms.empty()) return;
  guest->join_room(a1, rooms[0].room_id, "Veli");
  CHECK(ge.wait(LobbyEvent::Kind::Joined, 5000) != nullptr);
  CHECK(wait_for([&] {
    auto g = guest->snapshot();
    return g && g->room.players.size() == 2 && g->room.players[0].caps && g->room.players[1].caps &&
           g->room.players[1].caps->lan_port == std::optional<int>(p2);
  }, 5000));
  CHECK(wait_for([&] {   // the host's own poll has seen the guest too (every app re-homes from its last snapshot)
    auto h = host->snapshot();
    return h && h->room.players.size() == 2;
  }, 5000));
  // the server dies with the host's machine: both clients see ServerLost, never Ended
  srv1.reset();
  const LobbyEvent* hl = he.wait(LobbyEvent::Kind::ServerLost, 15000);
  const LobbyEvent* gl = ge.wait(LobbyEvent::Kind::ServerLost, 15000);
  CHECK(hl != nullptr && gl != nullptr);
  CHECK(he.find(LobbyEvent::Kind::Ended) == nullptr && ge.find(LobbyEvent::Kind::Ended) == nullptr);
  CHECK(!host->snapshot() && !guest->snapshot());
  if (!hl || !gl || !gl->room) return;
  CHECK(!gl->room_moved && gl->slot == 1 && gl->room->players.size() == 2 && gl->server_addr == a1);
  // the same order on both sides: the guest (the old host's endpoint is the lost server)
  const auto cg = rehome_candidates(*gl->room, gl->server_addr, plat.local_ip(), p1);
  const auto ch = rehome_candidates(*hl->room, hl->server_addr, plat.local_ip(), p1);
  CHECK(cg.size() == 1 && ch.size() == 1 && cg[0].slot == 1 && ch[0].slot == 1);
  if (cg.empty()) return;
  CHECK_EQ(cg[0].addr, "127.0.0.1:" + std::to_string(p2));
  const std::string tag = rehome_tag(gl->room->room_id, gl->server_addr, plat.local_ip());
  CHECK_EQ(tag, rehome_tag(hl->room->room_id, hl->server_addr, plat.local_ip()));
  // the successor's server takes the room, tagged; the old host finds it by the tag's room id and joins
  ServerProcess srv2({server_bin(), "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(p2), "--hostmig", "on", "--voice", "off"},
                     (s.dir / "server2.log").u8string());
  CHECK(wait_for([&] { return server_answers(p2); }, 5000));
  const size_t gfrom = ge.all.size(), hfrom = he.all.size();
  guest->create_room_rehome(cg[0].addr, gl->room->room_name, "Veli", tag);
  CHECK(ge.wait(LobbyEvent::Kind::Joined, 5000, gfrom) != nullptr);
  rooms = list_rooms(*client, p2);
  CHECK(rooms.size() == 1 && rooms[0].rehome_of == std::optional<std::string>(tag) && rooms[0].supports_hostmig() &&
        rooms[0].host_name == "Veli");
  if (rooms.empty()) return;
  host->join_room(cg[0].addr, rooms[0].room_id, "Ali");
  CHECK(he.wait(LobbyEvent::Kind::Joined, 5000, hfrom) != nullptr);
  CHECK(wait_for([&] {
    auto h = host->snapshot();
    return h && h->room.players.size() == 2 && h->room.players[0].is_host && h->room.players[0].name == "Veli";
  }, 5000));
  // ROOM_MOVED: the server is suspended for 6 s (>= t_drop); the next poll answers ROOM_MOVED -> ServerLost at once
  const size_t gfrom2 = ge.all.size();
  kill(srv2.pid, SIGSTOP);
  std::this_thread::sleep_for(std::chrono::milliseconds(6000));
  kill(srv2.pid, SIGCONT);
  const LobbyEvent* moved = ge.wait(LobbyEvent::Kind::ServerLost, 10000, gfrom2);
  CHECK(moved != nullptr && moved->room_moved);
  // the old rule (0): a lost server ends the room as before (8 failed polls -> Ended), never ServerLost
  ServerProcess srv3({server_bin(), "--mode", "lan", "--bind", "127.0.0.1", "--port", std::to_string(p1), "--hostmig", "on", "--voice", "off"},
                     (s.dir / "server3.log").u8string());
  CHECK(wait_for([&] { return server_answers(p1); }, 5000));
  auto old = make_lobby_service(*client, plat);
  Events oe{*old, {}};
  old->create_room(a1, "Eski", "Can");
  CHECK(oe.wait(LobbyEvent::Kind::Joined, 5000) != nullptr);
  host->leave(true);
  guest->leave(true);
  kill(srv3.pid, SIGKILL);
  CHECK(oe.wait(LobbyEvent::Kind::Ended, 25000) != nullptr);
  CHECK(oe.find(LobbyEvent::Kind::ServerLost) == nullptr);
#endif
}

// [3.7 Y-ANDKUR] Açık İşler O-024: an ANDROID AppMachine with console_inet_host (what android/src/android_inet_host.cpp gives the shipped
// phone) creates an İnternet room on a real dedicated server (owner powers on, the dedicated default), two desktops join. Room 1: the
// phone hands the room to a desktop and gets it back (its seat can own: caps.parent), then starts: the phone is the match's parent.
// Room 2: the phone leaves from the room screen: the room stays and a desktop owns it (the lobby's election). Room 3: the phone closes
// the room ("Odayı kapat"): the desktop's room goes too. Ports: BLT2_CONF_DED_PORT (portblock.py --env).
TEST(conformance_android_inet_host_owner_powers_and_hand_on) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the dedicated server with posix_spawn)\n");
  return;
#else
  if (!have_server()) {
    CHECK(false);
    return;
  }
  const int port = kDedPort;
  test::Scratch s("conf-and-inet");
  CHECK(!server_answers(port));
  ServerProcess server({server_bin(), "--mode", "dedicated", "--port", std::to_string(port), "--hostmig", "on"}, (s.dir / "ded.log").u8string());
  CHECK(wait_for([&] { return server_answers(port); }, 4000));
  Machine a(s.dir / "a", {}, [](AppConfig& c) {
    c.os = Os::Android;
    c.console_inet_host = true;
  }, false);
  Machine b(s.dir / "b", {});
  Machine c(s.dir / "c", {});
  const std::string addr = "127.0.0.1:" + std::to_string(port);
  a.m->apply(make_action(UiActionKind::SetPlayerName, "Telefon"));
  b.m->apply(make_action(UiActionKind::SetPlayerName, "Masa"));
  c.m->apply(make_action(UiActionKind::SetPlayerName, "Diz"));
  a.m->apply(nav_action(AppState::Internet));
  CHECK(a.m->snapshot().platform.kind == PlatformKind::Android && a.m->snapshot().platform.can_host_internet);
  a.m->apply(make_action(UiActionKind::SaveServerAddress, addr));
  CHECK(a.until([&] { return a.m->snapshot().internet.reach == Reach::Reachable; }, 6000));
  for (Machine* x : {&b, &c}) {
    x->m->post_command("ui internet");
    x->m->post_command("ui_inet " + addr);
    x->m->post_command("inet_save");
  }
  // the phone creates a room; the given desktops join it from their İnternet list
  auto host_room = [&]() {
    a.m->apply(make_action(UiActionKind::HostInternetRoom));
    if (!a.until([&] { return a.m->state() == AppState::Room; }, 6000)) return false;
    const UiFrameInput ia = a.m->snapshot();
    return ia.room.present && ia.room.i_am_host && ia.room.mode == RoomMode::Internet;
  };
  auto join_room = [&](Machine& x) {
    const std::string mine = a.m->snapshot().room.room_id;
    if (!x.until([&] {
          for (const auto& r : x.m->snapshot().internet.rooms)
            if (r.room_id == mine) return true;
          return false;
        }, 8000))
      return false;
    for (const auto& r : x.m->snapshot().internet.rooms) {
      if (r.room_id != mine) continue;
      if (!r.compatible) return false;
      x.m->apply(make_action(UiActionKind::JoinRoom, r.room_id, 0, -1, r.server_addr));
      return x.until([&] { return x.m->state() == AppState::Room; }, 6000);
    }
    return false;
  };
  auto tick_all = [&](const std::function<bool()>& pred, int ms) {
    return wait_for([&] {
      for (Machine* x : {&a, &b, &c}) {
        x->m->tick(mono_s());
        x->reqs.push_back(x->m->take_requests());
      }
      return pred();
    }, ms);
  };
  auto slot_of = [](Machine& x) {
    const UiFrameInput in = x.m->snapshot();
    for (int i = 0; i < int(in.room.members.size()); ++i)
      if (in.room.members[size_t(i)].present && in.room.members[size_t(i)].is_me) return i;
    return -1;
  };

  // ── room 1: hand over and back, then the phone leads the match ──
  CHECK(host_room());
  CHECK(join_room(b));
  CHECK(join_room(c));
  CHECK(tick_all([&] { return a.m->snapshot().room.can_transfer && a.m->snapshot().room.start_enabled; }, 8000));
  const UiFrameInput r1 = a.m->snapshot();
  CHECK(r1.room.can_close && r1.room.can_transfer);
  const int sb = slot_of(b), sa = slot_of(a);
  CHECK(sb > 0 && sa == 0);
  if (sb > 0) CHECK(r1.room.members[size_t(sb)].can_own);
  a.m->apply(make_action(UiActionKind::TransferHost, {}, 0, sb));
  CHECK(tick_all([&] { return b.m->snapshot().room.i_am_host && !a.m->snapshot().room.i_am_host; }, 8000));
  // the desktop owner sees the phone's seat as one that can own the room (before Y-ANDKUR: caps.parent false, no hand-back)
  CHECK(sa >= 0 && b.m->snapshot().room.members[size_t(std::max(sa, 0))].can_own);
  b.m->apply(make_action(UiActionKind::TransferHost, {}, 0, sa));
  CHECK(tick_all([&] { return a.m->snapshot().room.i_am_host && !b.m->snapshot().room.i_am_host; }, 8000));
  CHECK(tick_all([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(tick_all([&] { return a.started().has_value() && b.started().has_value() && c.started().has_value(); }, 8000));
  const auto ca = a.started(), cb = b.started(), cc = c.started();
  if (ca && cb && cc) {
    CHECK(ca->kind == session::SessionKind::RoomHost);
    CHECK_EQ(ca->role, std::string("parent"));
    CHECK_EQ(cb->role, std::string("child"));
    CHECK_EQ(cc->role, std::string("child"));
    CHECK_EQ(ca->relay_addr, addr);
    std::printf("  android host: role %s slot %d; desktops: %s / %s\n", ca->role.c_str(), ca->slot, cb->role.c_str(), cc->role.c_str());
  }
  for (Machine* x : {&c, &b, &a}) x->m->apply(make_action(UiActionKind::LeaveRoom));
  for (Machine* x : {&c, &b, &a}) x->m->apply(make_action(UiActionKind::LeaveRoom));   // a game first, then the room
  CHECK(tick_all([&] { return !a.m->snapshot().room.present && !b.m->snapshot().room.present && !c.m->snapshot().room.present; }, 8000));
  for (Machine* x : {&a, &b, &c}) x->reqs.clear();

  // ── room 2: the phone leaves from the room screen: the room stays, a desktop owns it ──
  CHECK(host_room());
  CHECK(join_room(b));
  CHECK(tick_all([&] { return b.m->snapshot().room.present && a.m->snapshot().room.start_enabled; }, 8000));
  a.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(tick_all([&] { return !a.m->snapshot().room.present && b.m->snapshot().room.present && b.m->snapshot().room.i_am_host; }, 10000));
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(tick_all([&] { return !b.m->snapshot().room.present; }, 6000));

  // ── room 3: "Odayı kapat": the desktop's room goes too ──
  CHECK(host_room());
  CHECK(join_room(b));
  CHECK(tick_all([&] { return a.m->snapshot().room.can_close && a.m->snapshot().room.start_enabled; }, 8000));
  a.m->apply(make_action(UiActionKind::CloseRoom));
  CHECK(tick_all([&] { return !a.m->snapshot().room.present && !b.m->snapshot().room.present; }, 10000));
  CHECK(b.m->state() != AppState::Room);
#endif
}
