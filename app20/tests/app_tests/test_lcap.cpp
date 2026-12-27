// app20/tests/app_tests/test_lcap.cpp -- v3.1 LCAP + B10 (PLAN 8.1 rulings 92, 93, 101; net/blt2-net src/lcap.rs):
//   * the wire: net/blt2-net/tests/golden/lobby_lcap.txt (serde's / request_line's lines) parsed and re-emitted byte for
//     byte; a malformed lcap or l_max reads as absent, never fails the response;
//   * the boards' lines (lcap_advice_text, lcap_live_text) for every cause, the genitive on the named players;
//   * the settings file: room_lcap and lcap_last written only when set, read leniently;
//   * AppMachine: the stepper (SetRoomLcap index 0 = the next room, 1 = the room's owner -> SetRoomOptions), the room's
//     lcap on the board for everybody, the hosted room's last summary kept for the next "Oda kur", an older server.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/lcap_hint.h"
#include "ui/ui_input.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define LCAP_DEFPORT "26700"
#else
#define LCAP_DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;

namespace {

// net/blt2-net/tests/golden/lobby_lcap.txt (tests/lcap.rs lcap_lines_for_the_cpp_app); compared with the file when the
// source tree is next to the build
const char* kGoldenLcap = R"GOLDEN(REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Ali","client_ip_override":"192.168.1.9","client_build":"u3-app-3.1","net_proto":2,"l_max":5}}
REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Ali","client_ip_override":"192.168.1.9","client_build":"u3-app-3.1","net_proto":2,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true},"rehome_of":"ODA-007@192.168.1.5:26790","l_max":9,"cush":4,"turbo":2}}
REQ {"PollRoom":{"room_id":"ODA-001","slot":1,"player_token":"t","ping_ms":42}}
REQ {"PollRoom":{"room_id":"ODA-001","slot":1,"player_token":"t"}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","l_max":6}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","cush":0}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","l_max":3,"cush":255}}
REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Ali","client_ip_override":"192.168.1.9","client_build":"u3-app-3.1","net_proto":2,"l_max":5,"speed":true,"cush":255}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","turbo":0}}
REQ {"SetRoomOptions":{"room_id":"ODA-001","slot":0,"player_token":"t","cush":1,"turbo":2}}
REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Ali","client_ip_override":"192.168.1.9","client_build":"u3-app-3.1","net_proto":2,"l_max":5,"turbo":2}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-001","room_name":"Ali'nin odası","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated","features":["party"],"l_max":5},{"room_id":"ODA-002","room_name":"Ali'nin odası","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated","features":["party"]},{"room_id":"ODA-003","room_name":"Ali'nin odası","host_name":"Ali","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"dedicated","features":["party"],"rehome_of":"ODA-007@192.168.1.5:26790","l_max":9}]}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false}],"chat":["[Sistem] Mac bitti, oda tekrar hazir."],"lcap":{"l_max":5,"bound":9,"live_l":10,"live_slot":1,"last":{"secs":300,"slow_pct":23,"l_used":5,"l_max":5,"wanted_l":11,"cause":"link","slots":[1],"names":["Ekin"],"rec_l":4}}},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false}],"chat":["[Sistem] Mac bitti, oda tekrar hazir."],"lcap":{"l_max":4,"bound":5,"last":{"secs":300,"slow_pct":0,"l_used":5,"l_max":5,"wanted_l":11,"cause":"none","rec_l":4,"late_fill":true},"cush":4,"turbo":2}},"launch":null}}
RESP {"JoinedRoom":{"assigned_slot":1,"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false}],"chat":["[Sistem] Mac bitti, oda tekrar hazir."],"lcap":{"l_max":5,"bound":5,"live_l":3,"live_slot":0,"cush":0}},"player_token":"t"}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false}],"chat":["[Sistem] Mac bitti, oda tekrar hazir."]},"launch":null}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

TEST(lcap_lobby_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenLcap);
  std::string line;
  int reqs = 0, resps = 0;
  std::vector<ServerResponse> rs;
  std::vector<ClientRequest> qs;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    std::string err;
    if (line.rfind("REQ ", 0) == 0) {
      ClientRequest q;
      const bool ok = parse_request(line.substr(4), q, &err);
      if (!ok) std::fprintf(stderr, "  parse_request failed (%s): %s\n", err.c_str(), line.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(q), line.substr(4));
      qs.push_back(q);
      ++reqs;
    } else {
      ServerResponse r;
      const bool ok = line.rfind("RESP ", 0) == 0 && parse_response(line.substr(5), r, &err);
      if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), line.substr(5));
      rs.push_back(r);
      ++resps;
    }
  }
  CHECK_EQ(reqs, 12);   // 3.6 C-PAY-ODA: three cush requests (SetRoomOptions 0, Oyuncu with l_max, CreateRoom Oyuncu); 3.6 TURBO-BOMBA: three turbo
  CHECK_EQ(resps, 5);
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string path = here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_lcap.txt";
    const std::string file = read_file(path);
    if (!file.empty()) {
      CHECK_EQ(file, std::string(kGoldenLcap));
    } else {
      std::fprintf(stderr, "  (note) %s not found: the inline copy is not compared\n", path.c_str());
    }
  }
  if (qs.size() < 6 || rs.size() < 5) return;
  CHECK(qs[0].kind == ClientRequest::Kind::CreateRoom && qs[0].l_max == std::optional<int>(5));
  CHECK(qs[1].caps && qs[1].rehome_of && qs[1].l_max == std::optional<int>(9));
  CHECK(qs[2].kind == ClientRequest::Kind::PollRoom && qs[2].ping_ms == std::optional<int>(42));
  CHECK(!qs[3].ping_ms);
  CHECK(qs[4].kind == ClientRequest::Kind::SetRoomOptions && qs[4].l_max == std::optional<int>(6) && qs[4].player_token);
  CHECK(!qs[5].l_max && !qs[5].player_token);
  CHECK(rs[0].rooms[0].l_max == std::optional<int>(5) && !rs[0].rooms[1].l_max && rs[0].rooms[2].l_max == std::optional<int>(9));
  CHECK(rs[1].room.lcap && rs[1].room.lcap->l_max == 5 && rs[1].room.lcap->bound == 9 && rs[1].room.lcap->live_l == std::optional<int>(10));
  CHECK(rs[1].room.lcap->last && rs[1].room.lcap->last->cause == "link" && rs[1].room.lcap->last->names ==
                                                                              std::vector<std::string>{"Ekin"});
  CHECK(rs[2].room.lcap->last->late_fill && rs[2].room.lcap->last->slots.empty());
  CHECK(!rs[3].room.lcap->last && rs[3].room.lcap->live_slot == std::optional<int>(0));
  CHECK(!rs[4].room.lcap);   // a room created without l_max (or a server before 3.1)
  // [3.6 TURBO-BOMBA] the room's turbo: CreateRoom and SetRoomOptions carry it after cush; RoomLcap only when on
  CHECK(qs[1].turbo == std::optional<int>(2) && qs[1].cush == std::optional<int>(4));
  CHECK(qs[9].kind == ClientRequest::Kind::SetRoomOptions && qs[9].turbo == std::optional<int>(0) && !qs[9].cush);
  CHECK(qs[10].turbo == std::optional<int>(2) && qs[10].cush == std::optional<int>(1));
  CHECK(qs[11].kind == ClientRequest::Kind::CreateRoom && qs[11].turbo == std::optional<int>(2));
  CHECK(!qs[0].turbo && !qs[8].turbo);
  CHECK(rs[2].room.lcap->turbo == std::optional<int>(2) && !rs[1].room.lcap->turbo && !rs[3].room.lcap->turbo);
}

TEST(lcap_lobby_fields_read_leniently) {
  const std::string head =
      R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":false,"players":[],"chat":[])J";
  for (const char* bad : {R"J(,"lcap":5)J", R"J(,"lcap":{"l_max":"5","bound":9})J", R"J(,"lcap":{"bound":9})J", R"J(,"lcap":null)J",
                          R"J(,"lcap":[1])J"}) {
    ServerResponse r;
    std::string err;
    const bool ok = parse_response(head + bad + R"J(},"launch":null}})J", r, &err);
    if (!ok) std::fprintf(stderr, "  %s: %s\n", bad, err.c_str());
    CHECK(ok && !r.room.lcap);
  }
  // a malformed summary drops the summary only
  ServerResponse r;
  std::string err;
  CHECK(parse_response(head + R"J(,"lcap":{"l_max":4,"bound":9,"live_l":"x","last":{"secs":1}}},"launch":null}})J", r, &err));
  CHECK(r.room.lcap && r.room.lcap->l_max == 4 && !r.room.lcap->live_l && !r.room.lcap->last);
  // the room list's l_max: an integer, else absent
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"","host_name":"","player_count":1,"max_players":8,"in_game":false,"l_max":"7"}]}})J",
                       r, &err));
  CHECK(!r.rooms[0].l_max);
  // a request's l_max / ping_ms: a u32, else absent (request_ext), never a refusal of the request
  ClientRequest q;
  CHECK(parse_request(R"J({"CreateRoom":{"room_name":"a","player_name":"b","client_ip_override":null,"l_max":"x"}})J", q, &err));
  CHECK(!q.l_max);
  CHECK(parse_request(R"J({"PollRoom":{"room_id":"a","slot":0,"ping_ms":-3}})J", q, &err));
  CHECK(!q.ping_ms);
  CHECK(parse_request(R"J({"CreateRoom":{"room_name":"a","player_name":"b","client_ip_override":null,"l_max":4000000000}})J", q, &err));
  CHECK(q.l_max && *q.l_max > 9);   // saturated: the lobby clamps it to the stepper (9)
  // SetRoomOptions follows serde: a wrong type refuses the request
  CHECK(!parse_request(R"J({"SetRoomOptions":{"room_id":"a","slot":0,"l_max":"x"}})J", q, &err));
}

TEST(lcap_board_lines) {
  CHECK_EQ(lcap_ms(2), 33);   // ruling 111: the stepper starts at 33 ms
  CHECK_EQ(lcap_ms(3), 50);
  CHECK_EQ(lcap_ms(5), 83);
  CHECK_EQ(lcap_ms(7), 117);
  CHECK_EQ(lcap_ms(9), 150);
  MatchLcap m;
  m.slow_pct = 23;
  m.cause = "link";
  m.slots = {6};
  m.names = {"Ekin"};
  m.rec_l = 4;
  UiText t = lcap_advice_text(m);
  CHECK_EQ(t.tr, std::string("Son oyun: %23 yavaş. Sebep: Ekin'in bağlantısı dalgalı; tavanı yükseltmek herkesi geciktirir. Öneri: 67 ms"));
  CHECK_EQ(t.en, std::string("Last game: 23% slow. Cause: Ekin's connection is spiky; a higher ceiling would delay everyone. Suggested: 67 ms"));
  m.names = {"Ali", "Ayşe"};
  CHECK_EQ(lcap_advice_text(m).tr,
           std::string("Son oyun: %23 yavaş. Sebep: Ali ve Ayşe'nin bağlantısı dalgalı; tavanı yükseltmek herkesi geciktirir. Öneri: 67 ms"));
  CHECK_EQ(lcap_advice_text(m).en,
           std::string("Last game: 23% slow. Cause: Ali and Ayşe's connection is spiky; a higher ceiling would delay everyone. Suggested: 67 ms"));
  m.late_fill = true;
  m.slow_pct = 0;
  m.names = {"Okan"};
  m.rec_l = 5;
  CHECK_EQ(lcap_advice_text(m).tr, std::string("Son oyun akıcı geçti; Okan'ın bağlantısı dalgalıydı, tuşları geç kaldı. Öneri: 83 ms"));
  m = MatchLcap{};
  m.cause = "none";
  m.rec_l = 3;
  CHECK_EQ(lcap_advice_text(m).tr, std::string("Son oyun akıcı geçti. Öneri: 50 ms"));
  m.cause = "ceiling";
  m.slow_pct = 100;
  m.rec_l = 7;
  CHECK_EQ(lcap_advice_text(m).tr, std::string("Son oyun: %100 yavaş. Tavan kısa geldi. Öneri: 117 ms"));
  m.cause = "player";
  m.slow_pct = 8;
  m.names = {"Can"};
  m.rec_l = 5;
  CHECK_EQ(lcap_advice_text(m).tr, std::string("Son oyun: %8 yavaş. Can geride kaldı (cihaz ya da bağlantı). Öneri: 83 ms"));
  m.cause = "network";
  m.names.clear();
  m.rec_l = 9;
  CHECK_EQ(lcap_advice_text(m).tr, std::string("Son oyun: %8 yavaş. Bağlantılar çok uzak; 150 ms bile yetmeyebilir. Öneri: 150 ms"));
  m.cause = "hiccup";
  m.rec_l = 5;
  CHECK_EQ(lcap_advice_text(m).en, std::string("Last game: 8% slow. Short dropouts; the ceiling does not help. Suggested: 83 ms"));
  m.rec_l = 40;   // out of range from a server: shown clamped
  CHECK(lcap_advice_text(m).tr.find("Öneri: 150 ms") != std::string::npos);
  CHECK(lcap_live_text(-1, "x").empty());
  CHECK_EQ(lcap_live_text(4, "Veli").tr, std::string("Ping'e göre: 67 ms"));
  CHECK_EQ(lcap_live_text(2, "Veli").tr, std::string("Ping'e göre: 33 ms"));   // the stepper's lowest (LCAP33)
  CHECK_EQ(lcap_live_text(1, "Veli").tr, std::string("Ping'e göre: 33 ms"));   // below the stepper: its lowest
  CHECK_EQ(lcap_live_text(11, "Nurcan").tr, std::string("Ping'e göre: 150 ms bile yetmez (Nurcan)"));
  CHECK_EQ(lcap_live_text(11, "Nurcan").en, std::string("By ping: even 150 ms is not enough (Nurcan)"));
}

// [3.6 C-ISTEK, H-141] the owner's ceiling below the recommendation (4 Dec: 7 players, 116-166 ms wanted, 50 ms set)
TEST(lcap_raise_hint_for_the_owner) {
  CHECK(ui_lcap_raise_text(-1, 3, 9).empty());                                   // no recommendation yet
  CHECK(ui_lcap_raise_text(4, 5, 9).empty());                                    // fits the ceiling
  CHECK(ui_lcap_raise_text(5, 5, 9).empty());
  CHECK(ui_lcap_raise_text(2, 3, 9).empty());                                    // below it
  CHECK_EQ(ui_lcap_raise_text(7, 3, 9).tr, std::string("Ping'e göre: 117 ms, tavan 50 ms: yükselt"));
  CHECK_EQ(ui_lcap_raise_text(7, 3, 9).en, std::string("By ping: 117 ms, ceiling 50 ms: raise it"));
  // [B-ONAY-278, ruling 278] no ceiling is enough: the line names the room's own limit
  CHECK_EQ(ui_lcap_raise_text(11, 3, 9).tr, std::string("150 ms bile yetmez: en yükseğe çıkar"));
  CHECK_EQ(ui_lcap_raise_text(11, 3, 9).en, std::string("Even 150 ms is not enough: set the highest"));
  CHECK_EQ(ui_lcap_raise_text(11, 3, 5).tr, std::string("83 ms bile yetmez: en yükseğe çıkar"));   // an 83 ms room
  CHECK_EQ(ui_lcap_raise_text(11, 3, 5).en, std::string("Even 83 ms is not enough: set the highest"));
  CHECK(ui_lcap_raise_text(11, 5, 5).empty());                                   // already at the room's limit
  CHECK(ui_lcap_raise_text(11, 9, 9).empty());                                   // already at 150 ms: the plain line says it
  CHECK(ui_lcap_raise_text(7, 5, 5).empty());                                    // the server's bound is 83 ms: nothing to raise to
  CHECK_EQ(ui_lcap_raise_text(7, 3, 5).tr, std::string("Ping'e göre: 83 ms, tavan 50 ms: yükselt"));   // cut to the bound
}

TEST(lcap_settings_written_only_when_set) {
  Settings s;
  std::string j = settings_to_json(s);
  CHECK(j.find("room_lcap") == std::string::npos && j.find("lcap_last") == std::string::npos);
  s.room_lcap = 5;   // the default is not written either
  CHECK(settings_to_json(s).find("room_lcap") == std::string::npos);
  s.room_lcap = 7;
  MatchLcap m;
  m.secs = 300;
  m.slow_pct = 23;
  m.cause = "link";
  m.slots = {6};
  m.names = {"Ekin"};
  m.rec_l = 4;
  s.lcap_last = m;
  j = settings_to_json(s);
  Settings back;
  std::string err;
  CHECK(settings_from_json(j, back, &err));
  CHECK_EQ(back.room_lcap, 7);
  CHECK(back.lcap_last && *back.lcap_last == m);
  // lenient: out of range or malformed values read as the defaults
  CHECK(settings_from_json(R"J({"room_lcap":12,"lcap_last":{"secs":"x"}})J", back, &err));
  CHECK_EQ(back.room_lcap, 0);
  // LCAP33: 33 ms (L = 2) is a legal, remembered pick; L = 1 is outside the stepper
  s.room_lcap = 2;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK_EQ(back.room_lcap, 2);
  CHECK(settings_from_json(R"J({"room_lcap":1})J", back, &err));
  CHECK_EQ(back.room_lcap, 0);
  CHECK(!back.lcap_last);
}

namespace {

class LcapPlatform final : public PlatformServices {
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

class LcapLobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  std::vector<std::optional<int>> l_max_set;
  std::vector<int> room_l_max_set;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_caps(const std::optional<SeatCaps>&) override {}
  void set_server_lost_rule(int, int) override {}
  void set_l_max(const std::optional<int>& l) override { l_max_set.push_back(l); }
  void set_room_l_max(int l) override { room_l_max_set.push_back(l); }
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
    e.server_addr = "127.0.0.1:" LCAP_DEFPORT;
    pending.push_back(e);
  }
};

class LcapLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

struct LcapRig {
  test::Scratch dir;
  LcapPlatform plat;
  LcapLobby lobby;
  LcapLan lan;
  std::unique_ptr<AppMachine> m;
  explicit LcapRig(const std::string& name) : dir(name) {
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
  // this device hosts (slot 0) or joins (slot 1) a two-player room on a 3.1 server (lcap) or an older one
  void seat(int my_slot, bool lcap) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" LCAP_DEFPORT;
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
      lc.l_max = 5;
      lc.bound = 9;
      lc.live_l = 4;
      lc.live_slot = 1;
      s.room.lcap = lc;
    }
    lobby.snap = s;
    lobby.event(LobbyEvent::Kind::Joined);
    tick();
  }
  void summary(const MatchLcap& m) {
    lobby.snap->room.lcap->last = m;
    lobby.event(LobbyEvent::Kind::RoomChanged);
    tick();
  }
};

MatchLcap ekin_summary() {
  MatchLcap m;
  m.secs = 300;
  m.slow_pct = 23;
  m.l_used = 5;
  m.l_max = 5;
  m.wanted_l = 11;
  m.cause = "link";
  m.slots = {1};
  m.names = {"Ekin"};
  m.rec_l = 4;
  return m;
}

}  // namespace

TEST(lcap_machine_owner_room_and_next_room) {
  LcapRig r("lcap-owner");
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.settings.room_lcap_l, 5);   // the default 83 ms
  CHECK(!in.settings.lcap_last.present);
  // the "Oda kur" stepper: remembered for the next room
  UiAction a;
  a.kind = UiActionKind::SetRoomLcap;
  a.value = 7;
  a.index = 0;
  r.m->apply(a);
  r.tick();
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 7);
  CHECK(r.lobby.room_l_max_set.empty());
  a.value = 20;   // clamped
  r.m->apply(a);
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 9);   // the top: 150 ms
  a.value = 2;   // LCAP33: the bottom, 33 ms
  r.m->apply(a);
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 2);
  a.value = 1;   // below the stepper: clamped to 33 ms
  r.m->apply(a);
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 2);
  a.value = 5;   // back to the default, 83 ms
  r.m->apply(a);
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 5);
  // in the room, as its owner, on a 3.1 server
  r.seat(0, true);
  in = r.m->snapshot();
  CHECK(in.room.present && in.room.lcap.present && in.room.lcap.can_edit);
  CHECK_EQ(in.room.lcap.l_max, 5);
  CHECK_EQ(in.room.lcap.bound, 9);
  CHECK_EQ(in.room.lcap.live_name, std::string("Ekin"));
  CHECK_EQ(in.room.lcap.live_text.tr, std::string("Ping'e göre: 67 ms"));
  CHECK(!in.room.lcap.last.present);
  a.value = 6;
  a.index = 1;
  r.m->apply(a);
  CHECK(r.lobby.room_l_max_set == std::vector<int>{6});
  CHECK_EQ(r.m->snapshot().settings.room_lcap_l, 6);   // the owner's last choice is the next room's too
  a.value = 2;   // LCAP33: the owner picks 33 ms in the room; then back to 6 for the checks below
  r.m->apply(a);
  CHECK(r.lobby.room_l_max_set == (std::vector<int>{6, 2}));
  a.value = 6;
  r.m->apply(a);
  r.lobby.room_l_max_set = {6};
  // the match summary: shown in the room and kept for the next "Oda kur"
  r.summary(ekin_summary());
  in = r.m->snapshot();
  CHECK(in.room.lcap.last.present && in.room.lcap.last.cause == "link" && in.room.lcap.last.rec_l == 4);
  CHECK(in.room.lcap.last.text.tr.find("Ekin'in bağlantısı") != std::string::npos);
  CHECK(in.settings.lcap_last.present && in.settings.lcap_last.rec_l == 4);
  // shown, never selected by itself
  CHECK_EQ(in.settings.room_lcap_l, 6);
  // during a match the stepper is off
  r.lobby.snap->room.in_game = true;
  r.lobby.event(LobbyEvent::Kind::RoomChanged);
  r.tick();
  CHECK(!r.m->snapshot().room.lcap.can_edit);
}

TEST(lcap_machine_joiner_and_older_server) {
  LcapRig r("lcap-joiner");
  r.seat(1, true);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.lcap.present && !in.room.lcap.can_edit);
  UiAction a;
  a.kind = UiActionKind::SetRoomLcap;
  a.value = 6;
  a.index = 1;
  r.m->apply(a);
  CHECK(r.lobby.room_l_max_set.empty());   // only the owner changes the room's ceiling
  // a joiner sees the summary too, but does not keep it for its own next room
  r.summary(ekin_summary());
  in = r.m->snapshot();
  CHECK(in.room.lcap.last.present);
  CHECK(!in.settings.lcap_last.present);
  // an older server: no lcap, the fixed 83 ms, nothing sent
  LcapRig o("lcap-old");
  o.seat(0, false);
  in = o.m->snapshot();
  CHECK(in.room.present && !in.room.lcap.present);
  o.m->apply(a);
  CHECK(o.lobby.room_l_max_set.empty());
}
