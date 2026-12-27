// app20/tests/app_tests/test_seat_map.cpp -- [v3.1 NAME-SEAT] the match seat map (docs/v31/w1_NAME-SEAT.md).
//
// The game draws bomber aid n in colour n; a room's aids follow the order in which the stations associated, not the
// lobby slots (live 3.0, 6 Nov: "slot 6 = aid 1"). Since 3.1 the server lists each player's aid (LobbyPlayer.aid) and
// the app indexes the match roster by seat (ui_input.h seat_map_of / roster_by_seat). Covered here:
//   * the wire: net/blt2-net/tests/golden/lobby_seats.txt (serde's lines) parsed and re-emitted byte for byte, a
//     lenient read of strange values, the line of a server before 3.1 unchanged;
//   * seat_map_of: no aids (seat = slot, the behaviour before 3.1), the server's full map, a partial map, duplicates
//     and out-of-range aids, a V22 virtual player;
//   * AppMachine: a room match's roster by seat (names, is_me, rtt on the right bomber), the old server's identity.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define SEAT_DEFPORT "26700"
#else
#define SEAT_DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;

namespace {

// net/blt2-net/tests/golden/lobby_seats.txt (tests/seat_map.rs seat_lines_for_the_cpp_app); compared with the file
// when the source tree is next to the build
const char* kGoldenSeats = R"GOLDEN(RESP {"RoomState":{"room":{"room_id":"ODA-005","room_name":"deniz Arenasi","max_players":8,"in_game":true,"players":[{"slot":0,"name":"deniz","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ece","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":21,"aid":4},{"slot":2,"name":"Şule","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":22,"aid":5},{"slot":3,"name":"Umut","ip":"","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":23,"aid":3},{"slot":4,"name":"Nil","ip":"","game_udp_port":26714,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":24,"aid":2},{"slot":6,"name":"Bora","ip":"","game_udp_port":26716,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":26,"aid":1}],"chat":["[Sistem] HOST OYUNU BASLATTI! Tum oyuncularda Bomberman aciliyor..."]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-005","room_name":"deniz Arenasi","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Veli","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":21},{"slot":2,"name":"Oyuncu 3","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":22,"owner_slot":0,"aid":1}],"chat":["[Sistem] HOST OYUNU BASLATTI! Tum oyuncularda Bomberman aciliyor..."]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-005","room_name":"deniz Arenasi","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20},{"slot":1,"name":"Veli","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":21}],"chat":["[Sistem] HOST OYUNU BASLATTI! Tum oyuncularda Bomberman aciliyor..."]},"launch":null}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::array<UiMember, kMaxPlayers> members(std::vector<std::pair<int, int>> slot_aid) {
  std::array<UiMember, kMaxPlayers> m{};
  for (auto [s, a] : slot_aid) {
    m[size_t(s)].present = true;
    m[size_t(s)].slot = s;
    m[size_t(s)].name = "P" + std::to_string(s);
    m[size_t(s)].aid = a;
  }
  return m;
}

// the seat of every slot 0..7 as a string ("-" = none), e.g. "02-1----"
std::string seats_of(const UiSeatMap& m) {
  std::string out;
  for (int s = 0; s < kMaxPlayers; ++s) out += m.aid_for_slot(s) < 0 ? '-' : char('0' + m.aid_for_slot(s));
  return out;
}

bool consistent(const UiSeatMap& m) {
  for (int s = 0; s < kMaxPlayers; ++s) {
    const int a = m.aid_for_slot(s);
    if (a >= 0 && m.slot_for_aid(a) != s) return false;
  }
  for (int a = 0; a < kMaxPlayers; ++a) {
    const int s = m.slot_for_aid(a);
    if (s >= 0 && m.aid_for_slot(s) != a) return false;
  }
  return true;
}

}  // namespace

TEST(seat_map_lobby_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenSeats);
  std::string line;
  std::vector<std::string> lines;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    lines.push_back(line);
    ServerResponse r;
    std::string err;
    const bool ok = line.rfind("RESP ", 0) == 0 && parse_response(line.substr(5), r, &err);
    if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
    CHECK(ok);
    CHECK_EQ(to_json_line(r), line.substr(5));
  }
  CHECK_EQ(lines.size(), size_t(3));
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string path = here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_seats.txt";
    const std::string file = read_file(path);
    if (!file.empty()) {
      CHECK_EQ(file, std::string(kGoldenSeats));
    } else {
      std::fprintf(stderr, "  (note) %s not found: the inline copy is not compared\n", path.c_str());
    }
  }
  ServerResponse r;
  std::string err;
  CHECK(parse_response(lines[0].substr(5), r, &err));
  std::vector<std::pair<int, int>> got;
  for (const auto& p : r.room.players) got.emplace_back(p.slot, p.aid.value_or(-1));
  CHECK(got == (std::vector<std::pair<int, int>>{{0, 0}, {1, 4}, {2, 5}, {3, 3}, {4, 2}, {6, 1}}));
  CHECK(parse_response(lines[1].substr(5), r, &err));
  CHECK(r.room.players[0].aid == std::optional<int>(0) && !r.room.players[1].aid && r.room.players[2].aid == std::optional<int>(1) &&
        r.room.players[2].owner_slot == std::optional<int>(0));
  CHECK(parse_response(lines[2].substr(5), r, &err));
  for (const auto& p : r.room.players) CHECK(!p.aid);
}

TEST(seat_map_lobby_aid_read_leniently) {
  const std::string head = R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true)J";
  const std::string tail = R"J(}],"chat":[]},"launch":null}})J";
  for (const char* bad : {R"J(,"aid":300)J", R"J(,"aid":-1)J", R"J(,"aid":"1")J", R"J(,"aid":null)J", R"J(,"aid":1.5)J", R"J(,"aid":[1])J"}) {
    ServerResponse r;
    std::string err;
    const bool ok = parse_response(head + bad + tail, r, &err);
    if (!ok) std::fprintf(stderr, "  %s: %s\n", bad, err.c_str());
    CHECK(ok);
    CHECK(ok && !r.room.players[0].aid);
  }
  ServerResponse r;
  std::string err;
  CHECK(parse_response(head + R"J(,"aid":7)J" + tail, r, &err));
  CHECK(r.room.players[0].aid == std::optional<int>(7));
  // a value the seat map ignores (8..255) is still read as the server wrote it
  CHECK(parse_response(head + R"J(,"aid":200)J" + tail, r, &err));
  CHECK(r.room.players[0].aid == std::optional<int>(200));
  // written after caps
  r.room.players[0].aid = 3;
  r.room.players[0].caps = SeatCaps{};
  const std::string line = to_json_line(r);
  CHECK(line.find(R"J("hostmig":false},"aid":3})J") != std::string::npos);
}

TEST(seat_map_without_aids_is_seat_equals_slot) {
  const UiSeatMap m = seat_map_of(members({{0, -1}, {1, -1}, {3, -1}}));
  CHECK(!m.from_server);
  CHECK_EQ(seats_of(m), std::string("01-3----"));
  CHECK(consistent(m));
  CHECK_EQ(m.slot_for_aid(2), -1);
  CHECK_EQ(m.aid_for_slot(-1), -1);
  CHECK_EQ(m.aid_for_slot(8), -1);
  CHECK_EQ(m.slot_for_aid(8), -1);
  const UiSeatMap e = seat_map_of(std::array<UiMember, kMaxPlayers>{});
  CHECK_EQ(seats_of(e), std::string("--------"));
}

TEST(seat_map_follows_the_server_aids) {
  // live 3.0, 6 Nov, match 2: slot 6 = aid 1, slot 4 = aid 2, slot 3 = aid 3 (Ece and Şule got 4 and 5)
  const auto by_slot = members({{0, 0}, {1, 4}, {2, 5}, {3, 3}, {4, 2}, {6, 1}});
  const UiSeatMap m = seat_map_of(by_slot);
  CHECK(m.from_server);
  CHECK_EQ(seats_of(m), std::string("04532-1-"));
  CHECK(consistent(m));
  CHECK_EQ(m.slot_for_aid(1), 6);
  CHECK_EQ(m.slot_for_aid(2), 4);
  CHECK_EQ(m.slot_for_aid(6), -1);
  const auto roster = roster_by_seat(by_slot, m);
  CHECK_EQ(roster[1].name, std::string("P6"));
  CHECK_EQ(roster[1].slot, 6);
  CHECK_EQ(roster[2].name, std::string("P4"));
  CHECK_EQ(roster[4].name, std::string("P1"));
  CHECK(!roster[6].present && !roster[7].present);
}

TEST(seat_map_partial_duplicate_and_out_of_range) {
  // slots 1 and 2 not seated yet: slot 2's own seat is free, slot 1's (aid 1 = slot 3's) is not -> the lowest free
  UiSeatMap m = seat_map_of(members({{0, 0}, {1, -1}, {2, -1}, {3, 1}}));
  CHECK(m.from_server);
  CHECK_EQ(seats_of(m), std::string("0321----"));
  CHECK(consistent(m));
  // two members naming one aid: the first keeps it; an aid above 7 counts as none
  m = seat_map_of(members({{0, 0}, {1, 2}, {2, 2}, {3, 9}}));
  CHECK_EQ(seats_of(m), std::string("0213----"));
  CHECK(consistent(m));
  // a V22 virtual player has its own aid (the relay plays it as a station); its owner its own
  auto vs = members({{0, 0}, {1, 1}, {2, 3}, {3, 2}});
  vs[3].owner_slot = 1;
  m = seat_map_of(vs);
  const auto roster = roster_by_seat(vs, m);
  CHECK_EQ(roster[2].slot, 3);
  CHECK_EQ(roster[2].owner_slot, 1);
  CHECK(voice_slot_of(roster[2], roster[2].slot) == 1);
  UiMatch mm;
  mm.seats = m;
  mm.roster = roster;
  const UiMember* owner = roster_member_of_slot(mm, voice_slot_of(roster[2], roster[2].slot));
  CHECK(owner && owner->slot == 1 && owner == &mm.roster[1]);
  CHECK(roster_member_of_slot(mm, 5) == nullptr);
}

// ---- AppMachine: the room match roster by seat (a slim copy of test_machine.cpp's rig: no BIOS policy, no relay)
namespace {

class SeatPlatform final : public PlatformServices {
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

class SeatLobby final : public LobbyService {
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
    e.server_addr = "127.0.0.1:" SEAT_DEFPORT;
    pending.push_back(e);
  }
};

class SeatLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct SeatRig {
  test::Scratch dir;
  SeatPlatform plat;
  SeatLobby lobby;
  SeatLan lan;
  std::unique_ptr<AppMachine> m;
  explicit SeatRig(const std::string& name) : dir(name) {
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
    s.server_addr = "127.0.0.1:" SEAT_DEFPORT;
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
    l.server_addr = "127.0.0.1:" SEAT_DEFPORT;
    LaunchInstruction li;
    li.assigned_slot = 1;
    li.player_name = "Veli";
    li.net_mode = "wm";
    li.ticket = "b2t1.aa.bb";
    li.role = "child";
    li.host_slot = 0;
    li.relay_addr = "127.0.0.1:" SEAT_DEFPORT;
    l.launch = li;
    lobby.pending.push_back(l);
    lobby.snap->room.in_game = true;
    tick();
  }
  void set_aids(std::vector<int> aids) {
    for (size_t i = 0; i < aids.size(); ++i) {
      if (aids[i] >= 0) lobby.snap->room.players[i].aid = aids[i];
      else lobby.snap->room.players[i].aid.reset();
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

TEST(seat_map_machine_room_roster_by_seat) {
  SeatRig r("seat-machine");
  r.seat_and_launch();
  CHECK(r.m->state() == AppState::Booting);
  // a server before 3.1 (no aid): seat = slot, as before
  UiFrameInput in = r.m->snapshot();
  CHECK(in.match.kind == MatchKind::Room);
  CHECK_EQ(roster_names(in.match), std::string("Ali,Veli,Ayşe,Can,-,-,-,-"));
  CHECK(!in.match.seats.from_server && in.match.roster[1].is_me);
  // the relay seated Can first, then Veli, then Ayşe: aids 0 (host), 2, 3, 1
  r.set_aids({0, 2, 3, 1});
  in = r.m->snapshot();
  CHECK(in.match.seats.from_server);
  CHECK_EQ(roster_names(in.match), std::string("Ali,Can,Veli,Ayşe,-,-,-,-"));
  CHECK(in.match.roster[2].is_me && in.match.roster[2].slot == 1 && in.match.roster[2].aid == 2);
  CHECK_EQ(in.match.roster[1].rtt_ms, 13);   // Can's ping on Can's bomber
  CHECK_EQ(in.match.seats.slot_for_aid(1), 3);
  CHECK_EQ(in.match.seats.aid_for_slot(1), 2);
  // the room cards stay by lobby slot
  CHECK_EQ(in.room.members[1].name, std::string("Veli"));
  CHECK_EQ(in.room.members[3].aid, 1);
  // part of the map (a re-association in progress): the known seats stay, the others are guessed
  r.set_aids({0, 2, -1, 1});
  in = r.m->snapshot();
  CHECK_EQ(roster_names(in.match), std::string("Ali,Can,Veli,Ayşe,-,-,-,-"));
}
