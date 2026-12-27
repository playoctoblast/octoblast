// [SEY-8] the app's side of the spectator lobby lines (docs/v35/SEY-8.md): the players' `watch` (CreateRoom / JoinRoom) and
// `engine` (StartGame) extensions and the spectator's SpectateRoom / PollSpectate / LeaveSpectate, written by
// app/lobby_proto.cpp byte for byte as net/blt2-net/tests/golden/lobby_spect.txt (SEY-7) has them; absent fields give the
// 3.1 lines; the Spectating answer is kept whole for spect/lobby_spect.h.
#include <string>
#include <vector>

#include "app/app_api.h"
#include "spect/lobby_spect.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2::app;

namespace {
const std::string kWatch = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return out;
  const std::string file = blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_spect.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string line = file.substr(i, j - i);
    if (line.rfind(prefix, 0) == 0) out.push_back(line.substr(std::string(prefix).size()));
    i = j + 1;
  }
  return out;
}
SeatCaps caps3() {
  SeatCaps c;
  c.parent = c.lan_server = c.hostmig = true;
  return c;
}
}  // namespace

TEST(sey8_players_watch_and_engine_lines) {
  const std::vector<std::string> req = golden("REQ ");
  CHECK(req.size() >= 11);
  if (req.size() < 11) return;
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.player_name = "Ali";
  c.client_build = std::string("u3-app-3.5");
  c.net_proto = 2;
  c.caps = caps3();
  c.l_max = 5;
  c.watch = kWatch;
  CHECK_EQ(to_json_line(c), req[0]);
  ClientRequest j;
  j.kind = ClientRequest::Kind::JoinRoom;
  j.room_id = "ODA-007";
  j.player_name = "Bea";
  j.client_build = std::string("u3-app-3.5");
  j.net_proto = 2;
  j.caps = caps3();
  j.watch = kWatch;
  CHECK_EQ(to_json_line(j), req[1]);
  j.watch.reset();   // no watch: the 3.1 line, byte for byte
  CHECK_EQ(to_json_line(j), req[2]);
  ClientRequest s;
  s.kind = ClientRequest::Kind::StartGame;
  s.room_id = "ODA-007";
  s.player_token = std::string("t0");
  const char* engines[] = {"jit-a64", "interp", "jit-x64"};
  for (int k = 0; k < 3; ++k) {
    s.engine = std::string(engines[k]);
    CHECK_EQ(to_json_line(s), req[size_t(3 + k)]);
  }
  s.engine.reset();
  CHECK_EQ(to_json_line(s), req[6]);
  // read back: the server's request_ext reading, lenient (a malformed value reads as absent)
  for (size_t k : {size_t(0), size_t(1), size_t(3)}) {
    ClientRequest r;
    std::string err;
    CHECK(parse_request(req[k], r, &err));
    CHECK_EQ(to_json_line(r), req[k]);
  }
  ClientRequest bad;
  std::string e2;
  CHECK(parse_request("{\"JoinRoom\":{\"room_id\":\"X\",\"player_name\":\"B\",\"client_ip_override\":null,\"watch\":\"zz\"}}", bad, &e2));
  CHECK(!bad.watch);
}

TEST(sey8_spectator_requests_and_answer) {
  const std::vector<std::string> req = golden("REQ ");
  const std::vector<std::string> resp = golden("RESP ");
  CHECK(req.size() >= 11 && resp.size() >= 6);
  if (req.size() < 11) return;
  ClientRequest q;
  q.kind = ClientRequest::Kind::SpectateRoom;
  q.room_id = "ODA-007";
  q.player_name = "Izleyici";
  q.client_build = std::string("u3-app-3.5");
  q.net_proto = 2;
  q.watch = kWatch;
  q.spect_mode = "now";
  CHECK_EQ(to_json_line(q), req[7]);
  q.client_build.reset();
  q.net_proto.reset();
  q.spect_mode = "next";
  CHECK_EQ(to_json_line(q), req[8]);
  ClientRequest p;
  p.kind = ClientRequest::Kind::PollSpectate;
  p.room_id = "ODA-007";
  p.spect = 2;
  p.spect_token = "6e51c0f9a8b34d2e90af11c37b5d8a42";
  CHECK_EQ(to_json_line(p), req[9]);
  p.kind = ClientRequest::Kind::LeaveSpectate;
  CHECK_EQ(to_json_line(p), req[10]);
  int seen = 0;
  for (const std::string& line : resp) {
    if (line.find("\"Spectating\"") == std::string::npos) continue;
    ServerResponse r;
    std::string err;
    CHECK(parse_response(line, r, &err));
    CHECK(r.kind == ServerResponse::Kind::Spectating);
    CHECK_EQ(to_json_line(r), line);
    blt2::spect::lobby::Spectating x;
    CHECK(blt2::spect::lobby::parse_spectating(r.raw, x, &err));
    ++seen;
  }
  CHECK(seen >= 3);
}
