// app20/tests/app_tests/test_lobby_compat.cpp -- lobby_compat: golden JSON lines parsed and re-emitted byte-identical.
//
// The golden lines below were written by blt2-net's own serde types (net/blt2-net/src/proto/lobby.rs, the
// conformance oracle) with a throwaway program that prints serde_json::to_string of each value (source in
// docs/U3_C_APP.md, "lobby_compat vectors"). They cover every request and response variant, optional fields
// present and absent, client_ip_override/launch as null, the per-member rtt_ms/net_state extension, escapes
// (quote, backslash, newline, tab, a control character), Turkish letters and a 4-byte UTF-8 character.
// "REQ " lines go through parse_request + to_json_line(ClientRequest), "RESP " lines through parse_response +
// to_json_line(ServerResponse); both must give the same bytes back.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"

using namespace blt2;
using namespace blt2::app;

namespace {

const char* kGolden = R"GOLDEN(REQ "ListRooms"
REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Ali","client_ip_override":null}}
REQ {"CreateRoom":{"room_name":"Cuma \"Turnuvası\"","player_name":"Ayşe","client_ip_override":"192.168.1.9","client_build":"u3-app-2.0.0","net_proto":2}}
REQ {"JoinRoom":{"room_id":"ODA-001","player_name":"Veli","client_ip_override":"192.168.1.9"}}
REQ {"JoinRoom":{"room_id":"ODA-002","player_name":"Çağrı","client_ip_override":null,"client_build":"launcher-2.0.0","net_proto":2}}
REQ {"PollRoom":{"room_id":"ODA-001","slot":1}}
REQ {"PollRoom":{"room_id":"ODA-001","slot":7,"player_token":"0123456789abcdef0123456789abcdef"}}
REQ {"SetReady":{"room_id":"ODA-001","slot":1,"ready":true,"player_token":"t"}}
REQ {"SetReady":{"room_id":"ODA-001","slot":2,"ready":false}}
REQ {"SendChat":{"room_id":"ODA-001","slot":1,"message":"selam\n\"tab\"\t\\ / ğ 😀 \u0001","player_token":"t"}}
REQ {"StartGame":{"room_id":"ODA-001","slot":0,"player_token":"t"}}
REQ {"LeaveRoom":{"room_id":"ODA-001","slot":1}}
RESP {"RoomList":{"rooms":[]}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-001","room_name":"Oda","host_name":"Ali","player_count":1,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan"},{"room_id":"ODA-002","room_name":"Eski","host_name":"Host","player_count":8,"max_players":8,"in_game":true}]}}
RESP {"JoinedRoom":{"assigned_slot":0,"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"P0","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12},{"slot":1,"name":"P1","ip":"192.168.1.5","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"stalled","rtt_ms":0},{"slot":3,"name":"P3","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false}],"chat":["[Sistem] 'ODA-001' odasi Ali tarafindan kuruldu.","Veli: selam"]},"player_token":"abcd"}}
RESP {"JoinedRoom":{"assigned_slot":3,"room":{"room_id":"ODA-009","room_name":"","max_players":8,"in_game":false,"players":[],"chat":[]}}}
RESP {"RoomState":{"room":{"room_id":"ODA-009","room_name":"","max_players":8,"in_game":false,"players":[],"chat":[]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"P0","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12},{"slot":1,"name":"P1","ip":"192.168.1.5","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"stalled","rtt_ms":0},{"slot":3,"name":"P3","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false}],"chat":["[Sistem] 'ODA-001' odasi Ali tarafindan kuruldu.","Veli: selam"]},"launch":{"room_id":"ODA-001","assigned_slot":1,"player_name":"P1","host_ip":"192.168.1.5","host_udp_port":26710,"peers_csv":"192.168.1.5:26710","net_mode":"wm","ticket":"b2t1.00112233445566778899aabbccddeeff.00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","role":"child","host_slot":0}}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"P0","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12},{"slot":1,"name":"P1","ip":"192.168.1.5","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"stalled","rtt_ms":0},{"slot":3,"name":"P3","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false}],"chat":["[Sistem] 'ODA-001' odasi Ali tarafindan kuruldu.","Veli: selam"]},"launch":{"room_id":"ODA-001","assigned_slot":0,"player_name":"P0","host_ip":"","host_udp_port":26710,"peers_csv":"","relay_addr":"127.0.0.1:26792"}}}
RESP "LeftRoom"
RESP {"Error":{"message":"Bu oda dolu (8/8)!"}}
)GOLDEN";

}  // namespace

TEST(lobby_compat_golden_lines_round_trip_byte_identical) {
  std::istringstream in(kGolden);
  std::string line;
  int reqs = 0, resps = 0;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    std::string err;
    if (line.rfind("REQ ", 0) == 0) {
      const std::string json = line.substr(4);
      ClientRequest r;
      const bool ok = parse_request(json, r, &err);
      if (!ok) std::fprintf(stderr, "  parse_request failed (%s): %s\n", err.c_str(), json.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), json);
      ++reqs;
    } else if (line.rfind("RESP ", 0) == 0) {
      const std::string json = line.substr(5);
      ServerResponse r;
      const bool ok = parse_response(json, r, &err);
      if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), json.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), json);
      ++resps;
    }
  }
  CHECK_EQ(reqs, 12);
  CHECK_EQ(resps, 9);
}

TEST(lobby_compat_requests_built_in_cpp_match_serde) {
  // what LobbyService sends, built field by field, equals what serde writes for the same value
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "Cuma \"Turnuvası\"";
  c.player_name = "Ayşe";
  c.client_ip_override = "192.168.1.9";
  c.client_build = "u3-app-2.0.0";
  c.net_proto = 2;
  CHECK_EQ(to_json_line(c), std::string(R"J({"CreateRoom":{"room_name":"Cuma \"Turnuvası\"","player_name":"Ayşe","client_ip_override":"192.168.1.9","client_build":"u3-app-2.0.0","net_proto":2}})J"));
  ClientRequest p;
  p.kind = ClientRequest::Kind::PollRoom;
  p.room_id = "ODA-001";
  p.slot = 1;
  CHECK_EQ(to_json_line(p), std::string(R"J({"PollRoom":{"room_id":"ODA-001","slot":1}})J"));
  ClientRequest l;
  CHECK_EQ(to_json_line(l), std::string("\"ListRooms\""));
}

TEST(lobby_compat_reader_follows_serde) {
  ServerResponse r;
  std::string err;
  // unknown fields are ignored; a missing Option field is None
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"future":[1,2]}]},"x":1})J", r, &err) == false);
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"future":[1,2]}]}})J", r, &err));
  CHECK(r.kind == ServerResponse::Kind::RoomList && r.rooms.size() == 1 && !r.rooms[0].net_proto);
  CHECK(parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":false,"players":[],"chat":[]}}})J", r, &err));
  CHECK(!r.launch.has_value());
  // a missing required field or a wrong type is an error
  CHECK(!parse_response(R"J({"Error":{}})J", r, &err));
  CHECK(!parse_response(R"J({"JoinedRoom":{"assigned_slot":"0","room":{}}})J", r, &err));
  CHECK(!parse_response(R"J({"Nope":{}})J", r, &err));
  CHECK(!parse_response("", r, &err));
  // unit variants as a bare string or {"Variant":null}
  CHECK(parse_response("\"LeftRoom\"", r, &err) && r.kind == ServerResponse::Kind::LeftRoom);
  ClientRequest q;
  CHECK(parse_request(R"J({"ListRooms":null})J", q, &err) && q.kind == ClientRequest::Kind::ListRooms);
  // per-member RTT: present, zero and absent all parse; the app maps 0 and absent to "unknown"
  CHECK(parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":23},{"slot":1,"name":"b","ip":"","game_udp_port":1,"ready":false,"is_host":false}],"chat":[]},"launch":null}})J", r, &err));
  CHECK(r.room.players[0].rtt_ms == std::optional<int>(23));
  CHECK(r.room.players[0].net_state == std::optional<std::string>("connected"));
  CHECK(!r.room.players[1].rtt_ms.has_value());
}

// [task G] V22 online party: the new lines, written by blt2-net's serde types (net/blt2-net/tests/party_lobby.rs
// golden_json_lines_for_the_cpp_app asserts these exact strings), round trip byte-identical too.
namespace {

const char* kGoldenParty = R"GOLDEN(REQ {"SetLocalPlayers":{"room_id":"ODA-001","slot":1,"player_token":"t","players":[{"name":"Ayşe","game_name":"Ayse","color":3},{"name":"Can","game_name":"Can"}]}}
REQ {"SetLocalPlayers":{"room_id":"ODA-001","slot":0,"players":[]}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Parti","max_players":8,"in_game":true,"players":[{"slot":0,"name":"P0","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12},{"slot":1,"name":"P1","ip":"","game_udp_port":26711,"ready":true,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":0}],"chat":[]},"launch":{"room_id":"ODA-001","assigned_slot":0,"player_name":"P0","host_ip":"","host_udp_port":26710,"peers_csv":"","net_mode":"wm","ticket":"b2t1.x.y","role":"parent","host_slot":0,"party":[{"slot":1,"name":"P1"}]}}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-001","room_name":"Parti","host_name":"P0","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan","features":["party"]}]}}
)GOLDEN";

}  // namespace

TEST(lobby_compat_party_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenParty);
  std::string line;
  int n = 0;
  while (std::getline(in, line)) {
    std::string err;
    if (line.rfind("REQ ", 0) == 0) {
      ClientRequest r;
      CHECK(parse_request(line.substr(4), r, &err));
      CHECK_EQ(to_json_line(r), line.substr(4));
      ++n;
    } else if (line.rfind("RESP ", 0) == 0) {
      ServerResponse r;
      CHECK(parse_response(line.substr(5), r, &err));
      CHECK_EQ(to_json_line(r), line.substr(5));
      ++n;
    }
  }
  CHECK_EQ(n, 4);
  // the fields, read
  ServerResponse r;
  std::string err;
  std::istringstream in2(kGoldenParty);
  std::vector<std::string> lines;
  while (std::getline(in2, line)) lines.push_back(line);
  CHECK(parse_response(lines[2].substr(5), r, &err));
  CHECK(r.room.players.size() == 2 && !r.room.players[0].owner_slot && r.room.players[1].owner_slot == std::optional<int>(0));
  CHECK(r.launch && r.launch->party && r.launch->party->size() == 1 && (*r.launch->party)[0].slot == 1 &&
        (*r.launch->party)[0].name == "P1");
  CHECK(parse_response(lines[3].substr(5), r, &err));
  CHECK(r.rooms.size() == 1 && r.rooms[0].supports_party());
  ClientRequest q;
  CHECK(parse_request(lines[0].substr(4), q, &err));
  CHECK(q.kind == ClientRequest::Kind::SetLocalPlayers && q.players.size() == 2 && q.players[0].color == std::optional<int>(3) &&
        q.players[0].name == "Ayşe" && !q.players[1].color && q.player_token == std::optional<std::string>("t"));
}

TEST(lobby_compat_party_fields_absent_and_unknown) {
  // a pre-V22 server: no features, no owner_slot, no party; unknown future fields stay ignored
  ServerResponse r;
  std::string err;
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false}]}})J", r, &err));
  CHECK(!r.rooms[0].features && !r.rooms[0].supports_party());
  CHECK(parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":["replay"],"x":{}}]}})J", r, &err));
  CHECK(r.rooms[0].features && !r.rooms[0].supports_party());
  CHECK(!parse_response(R"J({"RoomList":{"rooms":[{"room_id":"A","room_name":"B","host_name":"C","player_count":1,"max_players":8,"in_game":false,"features":"party"}]}})J", r, &err));
  CHECK(parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":2,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":false,"owner_slot":1,"future":3}],"chat":[]},"launch":{"room_id":"A","assigned_slot":1,"player_name":"b","host_ip":"","host_udp_port":1,"peers_csv":"","party":[{"slot":2,"name":"a","x":1}]}}})J", r, &err));
  CHECK(r.room.players[0].owner_slot == std::optional<int>(1));
  CHECK(r.launch && r.launch->party && r.launch->party->size() == 1);
  // what LobbyService sends for a device with no local players
  ClientRequest q;
  q.kind = ClientRequest::Kind::SetLocalPlayers;
  q.room_id = "ODA-001";
  CHECK_EQ(to_json_line(q), std::string(R"J({"SetLocalPlayers":{"room_id":"ODA-001","slot":0,"players":[]}})J"));
}

// [v3 T2] ruling 69 F2, stage 3 commit 1: the host-migration extension fields (caps, rehome_of, features "hostmig",
// match, Error.code). The lines are net/blt2-net/tests/golden/lobby_hostmig.txt, written by serde
// (lobby_compat.rs hostmig_golden_lines_for_the_cpp_app: request_line for requests, ServerResponseExt for responses).
// This copy must equal that file; when the source tree is next to the build (the desktop builds) the test compares them.
namespace {

const char* kGoldenHostmig = R"GOLDEN(REQ {"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":"192.168.1.5","client_build":"u3-app-3.0","net_proto":2,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}}}
REQ {"CreateRoom":{"room_name":"Ali'nin odası","player_name":"Veli","client_ip_override":"192.168.1.7","client_build":"u3-app-3.0","net_proto":2,"caps":{"parent":true,"lan_server":true,"lan_port":28721,"hostmig":true},"rehome_of":"ODA-001@192.168.1.5:26790"}}
REQ {"JoinRoom":{"room_id":"ODA-001","player_name":"Ayşe","client_ip_override":"192.168.1.9","client_build":"u3-app-3.0","net_proto":2,"caps":{"parent":false,"lan_server":false,"hostmig":true}}}
REQ {"JoinRoom":{"room_id":"ODA-001","player_name":"Ayşe","client_ip_override":"192.168.1.9","client_build":"u3-app-3.0","net_proto":2,"caps":{"parent":true,"lan_server":true,"hostmig":false}}}
REQ {"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":"192.168.1.5","client_build":"u3-app-3.0","net_proto":2,"rehome_of":"ODA-002@127.0.0.1:28720"}}
RESP {"RoomList":{"rooms":[{"room_id":"ODA-002","room_name":"Ali'nin odası","host_name":"Veli","player_count":3,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan","features":["party","hostmig"],"rehome_of":"ODA-001@192.168.1.5:26790"},{"room_id":"ODA-003","room_name":"Ali'nin odası","host_name":"Veli","player_count":3,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan","features":["party","hostmig"]},{"room_id":"ODA-004","room_name":"Ali'nin odası","host_name":"Veli","player_count":3,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan","features":["party"]}]}}
RESP {"JoinedRoom":{"assigned_slot":2,"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"192.168.1.5","game_udp_port":26710,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}},{"slot":1,"name":"Veli","ip":"192.168.1.5","game_udp_port":26711,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":28721,"hostmig":true}},{"slot":2,"name":"Ayşe","ip":"192.168.1.5","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":12,"caps":{"parent":false,"lan_server":false,"hostmig":true}},{"slot":3,"name":"Can","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":1},{"slot":4,"name":"Eski","ip":"192.168.1.5","game_udp_port":26714,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12}],"chat":["[Sistem] Ali koptu; mac suruyor.","[Sistem] Oda sahibi artik Veli."]},"player_token":"abcd"}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"192.168.1.5","game_udp_port":26710,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}},{"slot":1,"name":"Veli","ip":"192.168.1.5","game_udp_port":26711,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":28721,"hostmig":true}},{"slot":2,"name":"Ayşe","ip":"192.168.1.5","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":12,"caps":{"parent":false,"lan_server":false,"hostmig":true}},{"slot":3,"name":"Can","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":1},{"slot":4,"name":"Eski","ip":"192.168.1.5","game_udp_port":26714,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12}],"chat":["[Sistem] Ali koptu; mac suruyor.","[Sistem] Oda sahibi artik Veli."],"match":{"parent_slot":0}},"launch":{"room_id":"ODA-001","assigned_slot":1,"player_name":"Veli","host_ip":"192.168.1.5","host_udp_port":26710,"peers_csv":"192.168.1.5:26710","net_mode":"wm","ticket":"b2t1.x.y","role":"child","host_slot":0,"party":[{"slot":3,"name":"Can"}]}}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"192.168.1.5","game_udp_port":26710,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}},{"slot":1,"name":"Veli","ip":"192.168.1.5","game_udp_port":26711,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":28721,"hostmig":true}},{"slot":2,"name":"Ayşe","ip":"192.168.1.5","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":12,"caps":{"parent":false,"lan_server":false,"hostmig":true}},{"slot":3,"name":"Can","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":1},{"slot":4,"name":"Eski","ip":"192.168.1.5","game_udp_port":26714,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12}],"chat":["[Sistem] Ali koptu; mac suruyor.","[Sistem] Oda sahibi artik Veli."],"match":{"parent_slot":0,"host_statue":true}},"launch":{"room_id":"ODA-001","assigned_slot":1,"player_name":"Veli","host_ip":"192.168.1.5","host_udp_port":26710,"peers_csv":"192.168.1.5:26710","net_mode":"wm","ticket":"b2t1.x.y","role":"child","host_slot":0,"party":[{"slot":3,"name":"Can"}]}}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"192.168.1.5","game_udp_port":26710,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}},{"slot":1,"name":"Veli","ip":"192.168.1.5","game_udp_port":26711,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12,"caps":{"parent":true,"lan_server":true,"lan_port":28721,"hostmig":true}},{"slot":2,"name":"Ayşe","ip":"192.168.1.5","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":12,"caps":{"parent":false,"lan_server":false,"hostmig":true}},{"slot":3,"name":"Can","ip":"192.168.1.5","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":1},{"slot":4,"name":"Eski","ip":"192.168.1.5","game_udp_port":26714,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12}],"chat":["[Sistem] Ali koptu; mac suruyor.","[Sistem] Oda sahibi artik Veli."],"match":{"parent_slot":0,"parent_lost":true}},"launch":null}}
RESP {"Error":{"message":"Oda tasindi: sunucu bir sure durdu.","code":"ROOM_MOVED"}}
RESP {"Error":{"message":"Oda bulunamadi."}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

TEST(lobby_compat_hostmig_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenHostmig);
  std::string line;
  int reqs = 0, resps = 0;
  std::vector<std::string> lines;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    lines.push_back(line);
    std::string err;
    if (line.rfind("REQ ", 0) == 0) {
      ClientRequest r;
      const bool ok = parse_request(line.substr(4), r, &err);
      if (!ok) std::fprintf(stderr, "  parse_request failed (%s): %s\n", err.c_str(), line.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), line.substr(4));
      ++reqs;
    } else if (line.rfind("RESP ", 0) == 0) {
      ServerResponse r;
      const bool ok = parse_response(line.substr(5), r, &err);
      if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), line.substr(5));
      ++resps;
    }
  }
  CHECK_EQ(reqs, 5);
  CHECK_EQ(resps, 7);
  // the shared file, when the source tree is there: this copy is byte for byte the serde output
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string path = here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_hostmig.txt";
    const std::string file = read_file(path);
    if (!file.empty()) {
      CHECK_EQ(file, std::string(kGoldenHostmig));
    } else {
      std::fprintf(stderr, "  (note) %s not found: the inline copy is not compared\n", path.c_str());
    }
  }
  // the fields, read
  ClientRequest q;
  std::string err;
  CHECK(parse_request(lines[1].substr(4), q, &err));
  CHECK(q.kind == ClientRequest::Kind::CreateRoom && q.caps && q.caps->parent && q.caps->lan_server &&
        q.caps->lan_port == std::optional<int>(28721) && q.caps->hostmig && q.rehome_of == std::optional<std::string>("ODA-001@192.168.1.5:26790"));
  CHECK(parse_request(lines[2].substr(4), q, &err));
  CHECK(q.kind == ClientRequest::Kind::JoinRoom && q.caps && !q.caps->parent && !q.caps->lan_server && !q.caps->lan_port && q.caps->hostmig);
  CHECK(parse_request(lines[4].substr(4), q, &err));
  CHECK(!q.caps && q.rehome_of == std::optional<std::string>("ODA-002@127.0.0.1:28720"));
  ServerResponse r;
  CHECK(parse_response(lines[5].substr(5), r, &err));
  CHECK(r.rooms.size() == 3 && r.rooms[0].supports_hostmig() && r.rooms[0].supports_party() &&
        r.rooms[0].rehome_of == std::optional<std::string>("ODA-001@192.168.1.5:26790") && !r.rooms[1].rehome_of &&
        !r.rooms[2].supports_hostmig());
  CHECK(parse_response(lines[6].substr(5), r, &err));
  CHECK(r.room.players.size() == 5 && r.room.players[0].caps && r.room.players[0].caps->lan_port == std::optional<int>(26790) &&
        !r.room.players[3].caps && r.room.players[3].owner_slot == std::optional<int>(1) && !r.room.players[4].caps && !r.room.match);
  CHECK(parse_response(lines[8].substr(5), r, &err));
  CHECK(r.room.match && r.room.match->parent_slot == 0 && r.room.match->host_statue && !r.room.match->parent_lost);
  CHECK(parse_response(lines[9].substr(5), r, &err));
  CHECK(r.room.match && r.room.match->parent_lost && !r.room.match->host_statue && !r.launch);
  CHECK(parse_response(lines[10].substr(5), r, &err));
  CHECK(r.kind == ServerResponse::Kind::Error && r.code == std::optional<std::string>(kErrorRoomMoved));
  CHECK(parse_response(lines[11].substr(5), r, &err));
  CHECK(r.kind == ServerResponse::Kind::Error && !r.code);
}

TEST(lobby_compat_hostmig_fields_absent_malformed_and_built) {
  ServerResponse r;
  std::string err;
  // a T1 room: no caps, no match, no rehome_of, no code (the old golden lines above stay byte-identical)
  CHECK(parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true}],"chat":[]},"launch":null}})J", r, &err));
  CHECK(!r.room.match && !r.room.players[0].caps);
  // a response follows serde strictly: caps of the wrong type, a match without parent_slot, a null bool fail
  CHECK(!parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true,"caps":true}],"chat":[]},"launch":null}})J", r, &err));
  CHECK(!parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[],"chat":[],"match":{"host_statue":true}},"launch":null}})J", r, &err));
  CHECK(!parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true,"caps":{"parent":null}}],"chat":[]},"launch":null}})J", r, &err));
  // missing caps fields default (serde default), unknown ones are ignored, null match / caps = absent
  CHECK(parse_response(R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[{"slot":0,"name":"a","ip":"","game_udp_port":1,"ready":true,"is_host":true,"caps":{"hostmig":true,"future":1}}],"chat":[],"match":null},"launch":null}})J", r, &err));
  CHECK(r.room.players[0].caps && r.room.players[0].caps->hostmig && !r.room.players[0].caps->parent && !r.room.match);
  // a request follows request_ext: malformed caps / a non-string rehome_of read as absent, never an error
  ClientRequest q;
  CHECK(parse_request(R"J({"JoinRoom":{"room_id":"A","player_name":"b","client_ip_override":null,"caps":{"lan_port":70000}}})J", q, &err));
  CHECK(!q.caps);
  CHECK(parse_request(R"J({"CreateRoom":{"room_name":"A","player_name":"b","client_ip_override":null,"caps":"x","rehome_of":5}})J", q, &err));
  CHECK(!q.caps && !q.rehome_of);
  // built in C++ as LobbyService does: caps after net_proto; nothing at all without caps (the T1 line)
  ClientRequest c;
  c.kind = ClientRequest::Kind::JoinRoom;
  c.room_id = "ODA-001";
  c.player_name = "Veli";
  c.net_proto = 2;
  CHECK_EQ(to_json_line(c), std::string(R"J({"JoinRoom":{"room_id":"ODA-001","player_name":"Veli","client_ip_override":null,"net_proto":2}})J"));
  SeatCaps sc;
  sc.parent = true;
  sc.lan_server = true;
  sc.lan_port = 28720;
  sc.hostmig = true;
  c.caps = sc;
  c.rehome_of = "ignored for JoinRoom";
  CHECK_EQ(to_json_line(c), std::string(R"J({"JoinRoom":{"room_id":"ODA-001","player_name":"Veli","client_ip_override":null,"net_proto":2,"caps":{"parent":true,"lan_server":true,"lan_port":28720,"hostmig":true}}})J"));
}
