// app20/tests/app_tests/test_leave_wire.cpp -- [3.5 VI-1] "X odadan çıktı" vs "X koptu": the wire fields.
//
// net/blt2-net/tests/golden/lobby_leave.txt (tests/leave_wire.rs leave_lines_for_the_cpp_app, serde's lines) parsed and
// re-emitted byte for byte: LobbyPlayer.gone_why ("left", with net_state "gone") and RoomDetail.departed (the newest
// departures {n, name, why}). Also: both fields read leniently (a wrong type reads as absent, never an error), and the line of a
// server before VI-1 (neither field) round-trips unchanged.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"

using namespace blt2;
using namespace blt2::app;

namespace {

// net/blt2-net/tests/golden/lobby_leave.txt; compared with the file when the source tree is next to the build
const char* kGoldenLeave = R"GOLDEN(RESP {"RoomState":{"room":{"room_id":"ODA-007","room_name":"Cuma Aksami","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Veli","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":21,"aid":1,"gone_why":"left"},{"slot":2,"name":"Can","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":22,"aid":2},{"slot":3,"name":"Ayşe","ip":"","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"stalled","rtt_ms":23,"aid":3}],"chat":["[Sistem] Veli odadan ayrildi."]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-007","room_name":"Cuma Aksami","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"aid":0},{"slot":3,"name":"Ayşe","ip":"","game_udp_port":26713,"ready":false,"is_host":false,"aid":3}],"chat":["[Sistem] Veli odadan ayrildi."],"departed":[{"n":1,"name":"Veli","why":"left"},{"n":2,"name":"Can","why":"lost"}]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-007","room_name":"Cuma Aksami","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Veli","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":21,"aid":1}],"chat":["[Sistem] Veli odadan ayrildi."]},"launch":null}}
RESP {"JoinedRoom":{"assigned_slot":1,"room":{"room_id":"ODA-007","room_name":"Cuma Aksami","max_players":8,"in_game":false,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"aid":0},{"slot":1,"name":"Gül","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"aid":1}],"chat":["[Sistem] Veli odadan ayrildi."],"departed":[{"n":7,"name":"Veli","why":"left"}]},"player_token":"abcd"}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

TEST(leave_wire_golden_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenLeave);
  std::string line;
  std::vector<std::string> lines;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    lines.push_back(line);
    CHECK(line.rfind("RESP ", 0) == 0);
    ServerResponse r;
    std::string err;
    const bool ok = parse_response(line.substr(5), r, &err);
    if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
    CHECK(ok);
    CHECK_EQ(to_json_line(r), line.substr(5));
  }
  CHECK_EQ(lines.size(), size_t(4));
  // the file this copy comes from, when the source tree is there
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string file = read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_leave.txt");
    if (!file.empty()) CHECK_EQ(file, std::string(kGoldenLeave));
  }
  // the fields, read
  ServerResponse r;
  std::string err;
  CHECK(parse_response(lines[0].substr(5), r, &err));
  CHECK(r.room.players.size() == 4 && !r.room.departed);
  CHECK(!r.room.players[0].gone_why && r.room.players[1].gone_why == std::optional<std::string>("left") &&
        r.room.players[1].net_state == std::optional<std::string>("gone") && !r.room.players[2].gone_why &&
        r.room.players[2].net_state == std::optional<std::string>("gone"));   // Can lost the connection: no reason, "koptu"
  CHECK(parse_response(lines[1].substr(5), r, &err));
  CHECK(r.room.departed && r.room.departed->size() == 2);
  if (r.room.departed && r.room.departed->size() == 2) {
    CHECK((*r.room.departed)[0] == (Departed{1, "Veli", "left"}));
    CHECK((*r.room.departed)[1] == (Departed{2, "Can", "lost"}));
  }
  CHECK(parse_response(lines[2].substr(5), r, &err));   // a server before VI-1
  CHECK(!r.room.departed && !r.room.players[1].gone_why);
}

TEST(leave_wire_read_is_lenient) {
  const std::string head = R"({"RoomState":{"room":{"room_id":"R","room_name":"O","max_players":8,"in_game":true,"players":[)";
  const std::string pl = R"({"slot":1,"name":"V","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"gone")";
  auto parse = [&](const std::string& player_tail, const std::string& room_tail, ServerResponse& r) {
    std::string err;
    const bool ok = parse_response(head + pl + player_tail + R"(}],"chat":[])" + room_tail + R"(},"launch":null}})", r, &err);
    if (!ok) std::fprintf(stderr, "  parse failed: %s\n", err.c_str());
    return ok;
  };
  ServerResponse r;
  // gone_why of a wrong type, departed of a wrong type or with bad entries: absent / skipped, never an error
  CHECK(parse(R"(,"gone_why":7)", R"(,"departed":"x")", r));
  CHECK(!r.room.players[0].gone_why && !r.room.departed);
  CHECK(parse(R"(,"gone_why":"left")", R"(,"departed":[{"n":1,"name":"A","why":"left"},{"n":"x","name":"B","why":"lost"},{"n":3,"name":"C"},{"n":4,"name":"D","why":"lost"}])", r));
  CHECK(r.room.players[0].gone_why == std::optional<std::string>("left"));
  CHECK(r.room.departed && r.room.departed->size() == 2 && (*r.room.departed)[1].n == 4);
  // an unknown reason is kept as it is (the app words only "left"; everything else is "koptu")
  CHECK(parse(R"(,"gone_why":"something-new")", "", r));
  CHECK(r.room.players[0].gone_why == std::optional<std::string>("something-new") && !r.room.departed);
}
