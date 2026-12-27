// app20/tests/app_tests/test_slow_mark.cpp -- [v3.1 B9] the relay's "this player slows the room" mark on the client
// (docs/v31/w1_B9.md): the lobby field LobbyPlayer.slow (additive, after aid) read leniently and written back, the
// mark following its player onto the right bomber through the seat map (NAME-SEAT), and an old server's response
// (no field) showing no mark.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define SLOW_DEFPORT "26700"
#else
#define SLOW_DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;

namespace {
const std::string kHead = R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true)J";
const std::string kTail = R"J(}],"chat":[]},"launch":null}})J";
}  // namespace

TEST(slow_mark_wire_is_lenient_and_written_after_aid) {
  ServerResponse r;
  std::string err;
  // the shape net/blt2-net/tests/slow_mark.rs the_field_is_additive pins on the server side
  const std::string line = kHead + R"J(,"net_state":"connected","rtt_ms":12,"aid":1,"slow":2)J" + kTail;
  CHECK(parse_response(line, r, &err));
  CHECK(r.room.players[0].aid == std::optional<int>(1) && r.room.players[0].slow == std::optional<int>(2));
  CHECK_EQ(to_json_line(r), line);
  // absent (a server before B9, or no mark): absent, and not written
  const std::string old = kHead + R"J(,"net_state":"connected","rtt_ms":12,"aid":1)J" + kTail;
  CHECK(parse_response(old, r, &err));
  CHECK(!r.room.players[0].slow);
  CHECK_EQ(to_json_line(r), old);
  // strange values never fail the response
  for (const char* bad : {R"J(,"slow":300)J", R"J(,"slow":-1)J", R"J(,"slow":"1")J", R"J(,"slow":null)J", R"J(,"slow":1.5)J", R"J(,"slow":[1])J"}) {
    const bool ok = parse_response(kHead + bad + kTail, r, &err);
    if (!ok) std::fprintf(stderr, "  %s: %s\n", bad, err.c_str());
    CHECK(ok);
    CHECK(ok && !r.room.players[0].slow);
  }
}

// ---- AppMachine: the room match roster by seat (a slim copy of test_machine.cpp's rig: no BIOS policy, no relay)
namespace {

class SlowPlatform final : public PlatformServices {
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

class SlowLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_caps(const std::optional<SeatCaps>&) override {}
  void set_server_lost_rule(int, int) override {}
  void create_room_rehome(const std::string&, const std::string&, const std::string&, const std::string&) override {}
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
    e.job = "join";
    e.server_addr = "127.0.0.1:" SLOW_DEFPORT;
    pending.push_back(e);
  }
};

class SlowLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct SlowRig {
  test::Scratch dir;
  SlowPlatform plat;
  SlowLobby lobby;
  SlowLan lan;
  std::unique_ptr<AppMachine> m;
  explicit SlowRig(const std::string& name) : dir(name) {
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
  // this device in slot 1 of a 4-player room (Ali hosts), the match launched as a child
  void seat_and_launch() {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" SLOW_DEFPORT;
    s.room_id = "ODA-001";
    s.slot = 1;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    const char* names[4] = {"Ali", "Veli", "Ayşe", "Can"};
    for (int i = 0; i < 4; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = names[i];
      p.is_host = i == 0;
      p.net_state = "connected";
      p.rtt_ms = 10 + i;
      s.room.players.push_back(p);
    }
    lobby.snap = s;
    lobby.event(LobbyEvent::Kind::Joined);
    tick();
    LobbyEvent l;
    l.kind = LobbyEvent::Kind::Launch;
    l.server_addr = "127.0.0.1:" SLOW_DEFPORT;
    LaunchInstruction li;
    li.assigned_slot = 1;
    li.player_name = "Veli";
    li.net_mode = "wm";
    li.ticket = "b2t1.aa.bb";
    li.role = "child";
    li.host_slot = 0;
    li.relay_addr = "127.0.0.1:" SLOW_DEFPORT;
    l.launch = li;
    lobby.pending.push_back(l);
    lobby.snap->room.in_game = true;
    tick();
  }
  void set(std::vector<int> aids, std::vector<int> slow) {
    for (size_t i = 0; i < aids.size(); ++i) {
      lobby.snap->room.players[i].aid = aids[i];
      if (slow[i] > 0) lobby.snap->room.players[i].slow = slow[i];
      else lobby.snap->room.players[i].slow.reset();
    }
    lobby.event(LobbyEvent::Kind::RoomChanged);
    tick();
  }
};

std::string roster_names(const UiMatch& m) {
  std::string out;
  for (const auto& mem : m.roster) out += (out.empty() ? "" : ",") + (mem.present ? mem.name : std::string("-"));
  return out;
}

}  // namespace


TEST(slow_mark_follows_its_player_onto_the_right_bomber) {
  SlowRig r("slow-machine");
  r.seat_and_launch();
  UiFrameInput in = r.m->snapshot();
  for (const auto& mem : in.match.roster) CHECK_EQ(mem.slow, 0);
  // the relay seated Can first, then Veli (this device), then Ayşe: aids 0 (host), 2, 3, 1; Can (slot 3) and Veli are marked
  r.set({0, 2, 3, 1}, {0, 2, 0, 1});
  in = r.m->snapshot();
  CHECK_EQ(roster_names(in.match), std::string("Ali,Can,Veli,Ayşe,-,-,-,-"));
  CHECK_EQ(in.match.roster[1].slow, 1);   // Can sits on bomber 1
  CHECK(in.match.roster[2].is_me && in.match.roster[2].slow == 2);   // this device (Veli) on bomber 2: the notice is due
  CHECK_EQ(in.match.roster[0].slow, 0);
  CHECK_EQ(in.match.roster[3].slow, 0);
  CHECK_EQ(in.room.members[3].slow, 1);   // the room cards stay by lobby slot
  // out-of-range values are clamped, a cleared mark goes
  r.set({0, 2, 3, 1}, {0, 0, 0, 7});
  in = r.m->snapshot();
  CHECK_EQ(in.match.roster[1].slow, 2);
  CHECK_EQ(in.match.roster[2].slow, 0);
}
