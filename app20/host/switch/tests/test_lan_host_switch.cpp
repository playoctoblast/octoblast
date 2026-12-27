// app20/host/switch/tests/test_lan_host_switch.cpp -- [v3 lanhost] ruling 69 F4, stage 5 commit 7 (docs/V3_LANHOST.md):
// the Switch's in-process LAN server (lan_host_switch.cpp + app20/lansrv) on the desk, over 127.0.0.1.
//   1. the relay-child object alone: available, loopback, start, reuse, a second server on the same port refused with the
//      relay child's words (PortInUse), stop frees the port, a restart works;
//   2. the real AppMachine as a SWITCH (Os::Switch, no console_inet_host) hosting a LAN room through it: Oda Kur is
//      enabled, the room is created on the in-process server, a desktop AppMachine finds it by discovery V2 and joins,
//      chat both ways, MAÇA BAŞLA gives both a ticket and the relay address (the Switch is the parent), the Switch's
//      Tab-menu leave, both leave, "LAN sunucusunu kapat" stops the server;
//   3. the same with BLT2_HOSTMIG off: the room lists no caps (T1 behaviour), the match still starts.
// Ports: LANHOST_TEST_PORT (default 29700) and the next two. The app's test runner (app_tests' main.cpp, test_main.h,
// test_util.h) is reused read-only; `test_lan_host_switch [filter]`.
#include <chrono>
#include <map>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"   // mono_s
#include "inproc.h"
#include "lan_host_switch.h"
#include "voice_talkers.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace lan_host = blt2::switch_host::lan_host;

namespace {

int port_base() {
  if (const char* e = std::getenv("LANHOST_TEST_PORT")) {
    const int p = std::atoi(e);
    if (p > 0 && p < 65500) return p;
  }
  return 29700;
}

template <class Pred>
bool wait_for(Pred pred, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return pred();
}

bool server_answers(int port) {
  auto c = make_tcp_lobby_client();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  return c->request("127.0.0.1:" + std::to_string(port), port, req, 0).ok;
}

// as test_conformance.cpp: local IP 127.0.0.2 keeps every probe on loopback and the prober keeps the server
class LoopbackPlatform final : public PlatformServices {
 public:
  explicit LoopbackPlatform(Os os) : os_(os) {}
  Os os() const override { return os_; }
  double now_s() const override { return mono_s(); }
  std::string local_ip() const override { return "127.0.0.2"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }

 private:
  Os os_;
};

lan_host::Options desk_options() {
  lan_host::Options o;
  o.bind_ip = "127.0.0.1";
  o.build_note = "desk test";
  return o;
}

struct Machine {
  LoopbackPlatform plat;
  std::unique_ptr<LobbyClient> client = make_tcp_lobby_client();
  std::unique_ptr<LobbyService> lobby = make_lobby_service(*client, plat);
  std::unique_ptr<LanDiscovery> lan = make_lan_discovery(*client, plat);
  std::unique_ptr<RelayChild> relay;
  std::unique_ptr<AppMachine> m;
  std::vector<AppRequests> reqs;
  // switch_host = true: Os::Switch with the in-process server (main_switch.cpp with "lanhost"); false: a desktop that only
  // joins (no relay service)
  Machine(const fs::path& dir, int lan_port, bool switch_host, std::map<std::string, std::string> env_extra = {})
      : plat(switch_host ? Os::Switch : Os::Linux) {
    std::map<std::string, std::string> env = {{"BLT2_CONFIG_DIR", dir.u8string()}, {"BLT2_LOBBY_PORT", std::to_string(lan_port)}};
    for (auto& kv : env_extra) env[kv.first] = kv.second;
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = switch_host ? Os::Switch : Os::Linux;
    cfg.rom_path = "/rom/not/here.nds";
    cfg.short_identity = "73ee1ba6";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby_client = client.get();
    svc.lobby = lobby.get();
    svc.lan = lan.get();
    if (switch_host) relay = lan_host::make_relay_child(desk_options());
    svc.relay = relay.get();
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  ~Machine() {
    m.reset();
    lan->stop();
    relay.reset();
  }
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

// [3.6 H-095] the ONE default of the voice talker cap: a host that passes nothing (the PS4 and Android in-process rooms, desk
// tests) gets lansrv::kDefaultVoiceTalkers = 7 with the room cap that goes with it, on the console sizes and on the desk's
TEST(lanhost_voice_talkers_default_is_seven_for_every_device_host) {
  CHECK(lansrv::kDefaultVoiceTalkers == 7);
  lan_host::Options o;
  CHECK(o.voice_talkers == 0);   // "no pick": the lansrv default
  lansrv::InProcSpec sp;
  sp.voice_talkers = o.voice_talkers;
  sp.console_caps = true;        // what lan_host_switch.cpp sets for every device host
  const lansrv::InProcConfig c = lansrv::inproc_config(sp);
  CHECK(c.so.voice && c.so.voice->hub.max_speakers == 7 && c.so.voice->hub.room_kbps == 3584);
  sp.console_caps = false;
  const lansrv::InProcConfig d = lansrv::inproc_config(sp);
  CHECK(d.so.voice && d.so.voice->hub.max_speakers == 7 && d.so.voice->hub.room_kbps == 3584);
  sp.voice_talkers = 4;          // the explicit pick (voice4) still works
  CHECK(lansrv::inproc_config(sp).so.voice->hub.max_speakers == 4);
}

TEST(lanhost_relay_child_start_reuse_refuse_stop) {
  const int port = port_base();
  CHECK(!server_answers(port));
  auto r = lan_host::make_relay_child(desk_options());
  CHECK(r->available());
  CHECK(lan_host::loopback_works());
  CHECK_EQ(r->connect_host(), std::string("127.0.0.1"));
  CHECK(!r->running());
  RelayChildOptions o;
  o.port = port;
  o.advertise_ip = "127.0.0.1";
  o.idle_exit_secs = 60;
  o.hostmig = "on";
  std::vector<std::string> lines;
  std::string err;
  CHECK(r->ensure_local_server(o, [&](const std::string& l) { lines.push_back(l); }, &err));
  CHECK(r->running());
  CHECK(server_answers(port));
  CHECK(discover_at("127.0.0.1:" + std::to_string(port), 500).has_value());
  CHECK(!lines.empty() && lines.back().find("baslatildi") != std::string::npos);
  for (const auto& l : lines) std::printf("  %s\n", l.c_str());
  lines.clear();
  CHECK(r->ensure_local_server(o, [&](const std::string& l) { lines.push_back(l); }, &err));   // reused
  CHECK(!lines.empty() && lines.back().find("yeniden kullaniliyor") != std::string::npos);
  // a second in-process server on the same port: refused with the relay child's words (the app shows PortInUse)
  auto r2 = lan_host::make_relay_child(desk_options());
  std::string err2;
  CHECK(!r2->ensure_local_server(o, {}, &err2));
  CHECK(err2.find("kullan") != std::string::npos);
  CHECK(!r2->running());
  r->stop();
  CHECK(!r->running());
  CHECK(!server_answers(port));
  CHECK(r->ensure_local_server(o, {}, &err));   // the next Oda Kur
  CHECK(server_answers(port));
  r.reset();   // the app closing ends the in-process server (no orphan, unlike a desktop child)
  CHECK(!server_answers(port));
}

TEST(lanhost_app_machine_switch_hosts_desktop_joins) {
  const int port = port_base() + 1;
  test::Scratch s("lanhost-app");
  Machine a(s.dir / "a", port, true);    // the Switch with "lanhost"
  Machine b(s.dir / "b", port, false);   // a desktop that joins
  a.m->apply(make_action(UiActionKind::SetPlayerName, "Konsol"));
  b.m->apply(make_action(UiActionKind::SetPlayerName, "Masa"));
  a.m->apply(nav_action(AppState::Lan));
  UiFrameInput ia = a.m->snapshot();
  CHECK(ia.platform.is_switch && ia.platform.can_host_lan);   // Oda Kur enabled (greyed out without the server object)
  a.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  ia = a.m->snapshot();
  CHECK(ia.room.present && ia.room.i_am_host && ia.room.mode == RoomMode::Lan);
  CHECK(ia.advanced.lan_server_running);
  CHECK(server_answers(port));
  // the desktop finds the room on its LAN list (discovery V2) and joins
  b.m->apply(nav_action(AppState::Lan));
  CHECK(b.until([&] { return !b.m->snapshot().lan.rooms.empty(); }, 8000));
  if (b.m->snapshot().lan.rooms.empty()) return;
  const UiRoomRow row = b.m->snapshot().lan.rooms[0];
  CHECK(row.compatible && row.players == 1 && row.server_addr == "127.0.0.1:" + std::to_string(port));
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 6000));
  CHECK(a.until([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  b.m->apply(make_action(UiActionKind::SendChat, "merhaba konsol"));
  CHECK(a.until([&] {
    const auto& chat = a.m->snapshot().room.chat;
    return !chat.empty() && chat.back().author == "Masa" && chat.back().text.get(Lang::Tr) == "merhaba konsol";
  }, 6000));
  // the Switch starts the match: it is the parent on its own server, the desktop a child
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  const auto ca = a.started();
  const auto cb = b.started();
  if (ca && cb) {
    CHECK(ca->kind == session::SessionKind::RoomHost && cb->kind == session::SessionKind::RoomClient);
    CHECK_EQ(ca->role, std::string("parent"));
    CHECK_EQ(cb->role, std::string("child"));
    CHECK_EQ(ca->relay_addr, "127.0.0.1:" + std::to_string(port));
    CHECK_EQ(cb->relay_addr, "127.0.0.1:" + std::to_string(port));
    CHECK(ca->ticket.rfind("b2t1.", 0) == 0 && cb->ticket.rfind("b2t1.", 0) == 0 && ca->ticket != cb->ticket);
    CHECK_EQ(ca->slot, 0);
    CHECK_EQ(cb->slot, 1);
    std::printf("  switch host: role %s relay %s; desktop: role %s slot %d\n", ca->role.c_str(), ca->relay_addr.c_str(),
                cb->role.c_str(), cb->slot);
  }
  // the session reaches the game; the Switch leaves the match by the Tab menu. [3.5 ODA-KAPAT, ruling 210] the room's own device
  // leaving during a match closes the room for everyone: the Switch is on its LAN list, the desktop leaves the closed room
  // ([3.6 F-YERINE-KENAR] RS-6 / VERS35-1: this test still expected the pre-ruling-210 "back in the room, the room stays")
  session::SessionEvent in_game;
  in_game.kind = session::SessionEventKind::PhaseChanged;
  in_game.phase = session::SessionPhase::InGame;
  a.m->on_session_event(in_game, session::SessionStats{});
  CHECK(a.m->state() == AppState::Match);
  a.m->apply(make_action(UiActionKind::MenuOpen));
  a.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(a.m->take_requests().stop_session);
  CHECK(a.m->state() == AppState::Lan);
  CHECK(!a.m->snapshot().room.present);
  b.m->post_command("leave");
  CHECK(b.until([&] { return b.m->state() == AppState::Lan; }, 4000));
  // "LAN sunucusunu kapat"
  a.m->apply(make_action(UiActionKind::StopLanServer));
  CHECK(wait_for([&] { return !server_answers(port); }, 3000));
  CHECK(!a.m->snapshot().advanced.lan_server_running);
}

TEST(lanhost_app_machine_hostmig_off) {
  const int port = port_base() + 2;
  test::Scratch s("lanhost-off");
  Machine a(s.dir / "a", port, true, {{"BLT2_HOSTMIG", "0"}});
  Machine b(s.dir / "b", port, false, {{"BLT2_HOSTMIG", "0"}});
  a.m->apply(nav_action(AppState::Lan));
  a.m->apply(make_action(UiActionKind::HostLanRoom));
  CHECK(a.until([&] { return a.m->state() == AppState::Room; }, 8000));
  b.m->apply(nav_action(AppState::Lan));
  CHECK(b.until([&] { return !b.m->snapshot().lan.rooms.empty(); }, 8000));
  if (b.m->snapshot().lan.rooms.empty()) return;
  const UiRoomRow row = b.m->snapshot().lan.rooms[0];
  b.m->apply(make_action(UiActionKind::JoinRoom, row.room_id, 0, -1, row.server_addr));
  CHECK(b.until([&] { return b.m->state() == AppState::Room; }, 6000));
  CHECK(a.until([&] { return a.m->snapshot().room.start_enabled; }, 6000));
  a.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(a.until([&] { return a.started().has_value(); }, 6000));
  CHECK(b.until([&] { return b.started().has_value(); }, 6000));
  if (auto ca = a.started()) CHECK_EQ(ca->role, std::string("parent"));
  b.m->apply(make_action(UiActionKind::LeaveRoom));
  a.m->apply(make_action(UiActionKind::LeaveRoom));
}
