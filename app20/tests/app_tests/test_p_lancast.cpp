// [3.7 P-LANCAST] the client side of watching a LAN room over the internet (docs/v37/P-LANCAST.md): the request lines byte for byte as
// net/blt2-net/tests/golden/lobby_cast.txt has them (the Rust server's types wrote them), the answers (CastState with and without the
// source's ticket, CastList, the CAST_* refusals, a RoomList's `cast_rooms`) with every golden line and with hostile input, and the room
// state's `cast_ok` / `cast` flags.
#include <cstdio>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/cast/cast_wire.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;

namespace {

std::vector<std::string> golden(const char* prefix) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  std::vector<std::string> out;
  if (cut == std::string::npos) return out;
  const std::string file = blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_cast.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string l = file.substr(i, j - i);
    i = j + 1;
    if (l.rfind(prefix, 0) != 0) continue;
    out.push_back(l.substr(std::string(prefix).size() + 1));
  }
  return out;
}

const std::string W = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
const std::string TOK = "0a1b2c3d4e5f60718293a4b5c6d7e8f9";
const std::string CT = "ffeeddccbbaa99887766554433221100";

}  // namespace

TEST(p_lancast_request_lines_match_the_rust_server) {
  const std::vector<std::string> want = golden("REQ");
  CHECK_EQ(want.size(), size_t(7));
  std::vector<std::string> got;
  got.push_back(cast::cast_host_line("ODA-001", 0, TOK, W, true));
  got.push_back(cast::cast_host_line("ODA-001", 0, TOK, W, false));
  got.push_back(cast::cast_open_line("Cuma \"aksami\"", "Ali", {"Ali", "Veli", "Ay\xC5\x9F" "e"}, W, "jit-a64"));
  got.push_back(cast::cast_poll_line("ODA-012", CT, {"Ali", "Veli"}, true, 3, W, std::string("interp")));
  got.push_back(cast::cast_poll_line("ODA-012", CT, {}, false, 3, std::nullopt, std::nullopt));
  got.push_back(cast::cast_close_line("ODA-012", CT));
  got.push_back(cast::list_casts_line());
  for (size_t k = 0; k < want.size() && k < got.size(); ++k) CHECK_EQ(got[k], want[k]);
  // the app's request type carries them as a raw line
  ClientRequest r;
  r.kind = ClientRequest::Kind::Cast;
  r.log_line = got[6];
  CHECK_EQ(to_json_line(r), got[6]);
}

TEST(p_lancast_answers_parse_strictly) {
  const std::vector<std::string> resp = golden("RESP");
  CHECK(resp.size() >= 10);
  if (resp.size() < 10) return;
  cast::State s;
  CHECK(cast::parse_state(resp[0], &s));
  CHECK_EQ(s.room_id, std::string("ODA-012"));
  CHECK_EQ(s.cast_token, CT);
  CHECK(!s.in_game && s.watchers == 0 && !s.launch);
  CHECK(cast::parse_state(resp[1], &s));
  CHECK(s.in_game && s.watchers == 3 && s.launch && s.launch->relay_room == 41u && !s.launch->relay_addr);
  CHECK(s.launch && s.launch->ticket.rfind("b2t1.", 0) == 0);
  std::vector<cast::Summary> list;
  CHECK(cast::parse_list(resp[2], &list));
  CHECK_EQ(list.size(), size_t(1));
  if (!list.empty()) {
    CHECK_EQ(list[0].room_name, std::string("Cuma \"aksami\""));
    CHECK_EQ(list[0].players.size(), size_t(3));
    CHECK_EQ(list[0].watch, W.substr(0, 16));
    CHECK(list[0].in_game && list[0].spectators == 3 && list[0].spectators_max == 8);
    CHECK(list[0].match_age_s && *list[0].match_age_s == 75u);
  }
  CHECK(cast::parse_list(resp[3], &list) && list.empty());
  // the app's response type: kinds and raw lines, RoomList's cast_rooms, the codes
  ServerResponse r;
  std::string err;
  CHECK(parse_response(resp[1], r, &err));
  CHECK(r.kind == ServerResponse::Kind::CastState && r.raw == resp[1]);
  CHECK_EQ(to_json_line(r), resp[1]);
  CHECK(parse_response(resp[2], r, &err));
  CHECK(r.kind == ServerResponse::Kind::CastList);
  CHECK(parse_response(resp[4], r, &err));
  CHECK(r.kind == ServerResponse::Kind::RoomList && r.cast_rooms && *r.cast_rooms == 2u);
  CHECK_EQ(to_json_line(r), resp[4]);
  const char* codes[] = {cast::kOff, cast::kFull, cast::kBad, cast::kNotFound, cast::kNotHost};
  for (int k = 0; k < 5; ++k) {
    CHECK(parse_response(resp[size_t(5 + k)], r, &err));
    CHECK(r.kind == ServerResponse::Kind::Error && r.code.value_or("") == codes[k]);
  }
  // hostile input
  CHECK(!cast::parse_state("{\"CastState\":{\"room_id\":\"A\",\"cast_token\":\"t\",\"in_game\":true,\"watchers\":300,\"launch\":null}}", &s));
  CHECK(!cast::parse_state("{\"CastState\":{\"room_id\":\"A\",\"cast_token\":\"t\",\"in_game\":true,\"watchers\":1}}", &s));
  CHECK(!cast::parse_state("{\"CastState\":{\"room_id\":\"A\",\"cast_token\":\"t\",\"in_game\":1,\"watchers\":1,\"launch\":null}}", &s));
  CHECK(!cast::parse_list("{\"CastList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"x\",\"host_name\":\"h\",\"players\":[],"
                          "\"in_game\":false,\"watch\":\"XYZ\",\"spectators\":0,\"spectators_max\":8}]}}", &list));
  std::string many = "{\"CastList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"x\",\"host_name\":\"h\",\"players\":[";
  for (int k = 0; k < 9; ++k) many += std::string(k ? "," : "") + "\"p\"";
  many += "],\"in_game\":false,\"watch\":\"0011223344556677\",\"spectators\":0,\"spectators_max\":8}]}}";
  CHECK(!cast::parse_list(many, &list));
  // a name with a control character is cleaned on arrival
  CHECK(cast::parse_list("{\"CastList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"Ev\\u0007\",\"host_name\":\"h\",\"players\":[\"A\\u0001li\"],"
                         "\"in_game\":false,\"watch\":\"0011223344556677\",\"spectators\":0,\"spectators_max\":8}]}}",
                         &list));
  CHECK(!list.empty() && list[0].room_name == "Ev" && list[0].players[0] == "Ali");
  // [3.7 P-CILA LIST-CAP] more rows than kRoomsMax (a server with --max-rooms above 64): the first 64 are kept, not none
  std::string big = "{\"CastList\":{\"rooms\":[";
  for (int k = 0; k < 70; ++k) {
    char id[16];
    std::snprintf(id, sizeof id, "ODA-%03d", k);
    big += std::string(k ? "," : "") + "{\"room_id\":\"" + id + "\",\"room_name\":\"Ev\",\"host_name\":\"h\",\"players\":[\"A\"],"
           "\"in_game\":true,\"watch\":\"0011223344556677\",\"spectators\":0,\"spectators_max\":8}";
  }
  big += "]}}";
  CHECK(cast::parse_list(big, &list));
  CHECK(list.size() == cast::kRoomsMax && list.front().room_id == "ODA-000" && list.back().room_id == "ODA-063");
}

TEST(p_lancast_room_state_flags) {
  const std::string base =
      "{\"RoomState\":{\"room\":{\"room_id\":\"ODA-001\",\"room_name\":\"Cuma\",\"max_players\":8,\"in_game\":false,\"players\":[],\"chat\":[]";
  ServerResponse r;
  std::string err;
  CHECK(parse_response(base + "}}}", r, &err));
  CHECK(!r.room.cast_ok && !r.room.cast);
  CHECK(parse_response(base + ",\"cast_ok\":true,\"cast\":true}}}", r, &err));
  CHECK(r.room.cast_ok && r.room.cast);
  CHECK_EQ(to_json_line(r), base + ",\"cast_ok\":true,\"cast\":true},\"launch\":null}}");   // (RoomState writes its launch, null here)
  CHECK(parse_response(base + ",\"cast_ok\":1,\"cast\":\"yes\"}}}", r, &err));
  CHECK(!r.room.cast_ok && !r.room.cast);
}
