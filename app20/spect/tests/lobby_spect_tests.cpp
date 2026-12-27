// app20/spect/tests/lobby_spect_tests.cpp -- the C++ client codec of the lobby's spectator lines (SEY-7).
//
//   lobby_spect_tests golden FILE   every line of net/blt2-net/tests/golden/lobby_spect.txt is read and written again
//                                   byte for byte (both directions: REQ = client to server, RESP = server to client),
//                                   and the values the Rust test put into it are checked
//   lobby_spect_tests unit          refusals, lenient extension fields, 3.1 lines
//   lobby_spect_tests compat FILE   (built with the app's own codec, app/lobby_proto.cpp, read-only) the SAME golden
//                                   lines through the app codec of THIS tree. [3.7 T-CILA3 SPECT-COMPAT-31] Until 3.5 that
//                                   codec was the 3.1 one (it dropped the spectator fields and refused "Spectating"); the
//                                   app has read the spectator answers itself since SEY-7, so the target now checks that
//                                   today's codec reads every golden answer and writes it back unchanged, and still takes
//                                   no spectator request for a known one. The frozen 3.1 client's view of these lines was
//                                   shown by SEY-7 (docs/v35/SEY-7.md) and cannot change: dist/release-3.1 is frozen.
//
// Synthetic data only.
#include "spect/lobby_spect.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef BLT2_WITH_LOBBY_PROTO
#include "app/app_api.h"
#endif

using namespace blt2::spect::lobby;
namespace json = blt2::app::json;

namespace {

int g_fail = 0;
#define CHECK(c, ...)                                           \
  do {                                                          \
    if (!(c)) {                                                 \
      ++g_fail;                                                 \
      std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
      std::fprintf(stderr, __VA_ARGS__);                        \
      std::fprintf(stderr, "\n");                               \
    }                                                           \
  } while (0)

const char* kW = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

bool read_lines(const std::string& path, std::vector<std::string>& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::string l;
  while (std::getline(f, l)) {
    if (!l.empty()) out.push_back(l);
  }
  return true;
}

std::string top_name(const std::string& line) {
  json::Value v;
  if (!json::parse(line, v, nullptr)) return {};
  if (v.is_string()) return v.as_string();
  if (v.is_object() && v.members().size() == 1) return v.members()[0].first;
  return {};
}

// ---- golden ----

int golden(const std::string& path) {
  std::vector<std::string> lines;
  if (!read_lines(path, lines)) {
    std::fprintf(stderr, "cannot read %s\n", path.c_str());
    return 2;
  }
  int reqs = 0, resps = 0, spect_reqs = 0, create_join = 0, starts = 0, lists = 0, details = 0, answers = 0, errors = 0;
  std::vector<std::string> codes;
  for (const std::string& raw : lines) {
    const bool is_req = raw.rfind("REQ ", 0) == 0;
    const bool is_resp = raw.rfind("RESP ", 0) == 0;
    CHECK(is_req || is_resp, "line without REQ/RESP: %s", raw.c_str());
    const std::string line = raw.substr(is_req ? 4 : 5);
    // the DOM keeps key order and serde's escapes: reading and writing the line is the identity
    json::Value dom;
    std::string err;
    CHECK(json::parse(line, dom, &err), "%s: %s", err.c_str(), line.c_str());
    CHECK(json::dump(dom) == line, "DOM round trip: %s", line.c_str());
    const std::string name = top_name(line);
    if (is_req) {
      ++reqs;
      if (name == "SpectateRoom" || name == "PollSpectate" || name == "LeaveSpectate") {
        ++spect_reqs;
        SpectRequest q;
        const bool ok = parse_spect_request(line, q, &err);
        CHECK(ok, "parse_spect_request (%s): %s", err.c_str(), line.c_str());
        if (ok) CHECK(to_json_line(q) == line, "re-emit differs:\n  %s\n  %s", to_json_line(q).c_str(), line.c_str());
      } else if (name == "CreateRoom" || name == "JoinRoom") {
        ++create_join;
        const auto w = request_watch(line);
        // the line without the field plus the field is the line again
        json::Value d = dom;
        json::Value* inner = d.find(name);
        if (inner) inner->erase("watch");
        const std::string base = json::dump(d);
        if (w) {
          CHECK(*w == kW, "watch value");
          CHECK(with_watch(base, *w) == line, "with_watch differs:\n  %s\n  %s", with_watch(base, *w).c_str(), line.c_str());
        } else {
          CHECK(base == line, "a 3.1 line has no watch");
          CHECK(with_watch(base, kW) != base, "with_watch adds it");
        }
      } else if (name == "StartGame") {
        ++starts;
        const auto e = request_engine(line);
        json::Value d = dom;
        if (json::Value* inner = d.find(name)) inner->erase("engine");
        const std::string base = json::dump(d);
        if (e) {
          CHECK(engine_valid(*e), "engine");
          CHECK(with_engine(base, *e) == line, "with_engine differs");
        } else {
          CHECK(base == line, "a 3.1 StartGame has no engine");
        }
      } else {
        CHECK(false, "unexpected REQ: %s", line.c_str());
      }
      continue;
    }
    ++resps;
    if (name == "RoomList") {
      ++lists;
      std::vector<ListExt> ext;
      CHECK(parse_list_ext(line, ext), "RoomList");
      json::Value d = dom;
      json::Value* rooms = d.find("RoomList")->find("rooms");
      CHECK(rooms && rooms->items().size() == ext.size(), "rooms");
      for (size_t i = 0; rooms && i < rooms->items().size(); ++i) {
        json::Value& room = rooms->items()[i];
        strip_list_ext(room);
        write_list_ext(room, ext[i]);
      }
      CHECK(json::dump(d) == line, "RoomList re-emit differs");
      if (ext.size() == 3) {  // the first list of the file: watchable lobby room, watchable match, not watchable
        CHECK(ext[0].spectate && ext[0].watch == std::optional<std::string>(std::string(kW).substr(0, 16)) && ext[0].spectators == 2 &&
                  ext[0].spectators_max == 8 && !ext[0].match_age_s,
              "room 0");
        CHECK(ext[1].spectate && ext[1].spectators == 0 && ext[1].match_age_s == std::optional<uint32_t>(412u), "room 1");
        CHECK(!ext[2].spectate && !ext[2].watch && !ext[2].spectators && !ext[2].spectators_max && !ext[2].match_age_s, "room 2 (3.1 view)");
      }
    } else if (name == "JoinedRoom" || name == "RoomState") {
      ++details;
      const json::Value* room = detail_room(dom);
      CHECK(room != nullptr, "detail room");
      if (!room) continue;
      const DetailExt x = read_detail_ext(*room);
      json::Value d = dom;
      json::Value* r = detail_room(d);
      strip_detail_ext(*r);
      write_detail_ext(*r, x);
      CHECK(json::dump(d) == line, "detail re-emit differs");
      if (details == 1) {
        CHECK(x.spectators && x.spectators->size() == 2 && (*x.spectators)[0] == "Izle1" && x.spectator_count == 2, "detail 1");
      } else if (details == 2) {
        CHECK(x.spectators && x.spectators->empty() && x.spectator_count == 0, "empty list");
      } else if (details == 3) {
        CHECK(!x.spectators && x.spectator_count == 3, "in a match: the count only");
      } else if (details == 4) {
        CHECK(!x.spectators && !x.spectator_count, "not watchable: nothing");
      }
    } else if (name == "Spectating") {
      ++answers;
      Spectating s;
      const bool ok = parse_spectating(line, s, &err);
      CHECK(ok, "parse_spectating (%s): %s", err.c_str(), line.c_str());
      if (ok) {
        CHECK(to_json_line(s) == line, "Spectating re-emit differs:\n  %s\n  %s", to_json_line(s).c_str(), line.c_str());
        if (answers == 1) CHECK(s.view.state == "waiting" && !s.launch && s.spect == 2 && s.view.spectators == 3, "waiting");
        if (answers == 2) CHECK(s.view.state == "ticket" && s.launch && !s.launch->relay_addr && s.launch->relay_room == 12, "ticket");
        if (answers == 3) CHECK(s.launch && s.launch->relay_addr == std::optional<std::string>("203.0.113.9:26700") && s.spect == 0, "relay_addr");
        if (answers == 4) CHECK(s.view.state == "unwatchable" && !s.launch && s.view.match_age_s == std::optional<uint32_t>(60u), "unwatchable");
        if (answers < 5) CHECK(!s.view.turbo, "no turbo field: off (the 3.6 line)");
        if (answers == 5) CHECK(s.view.turbo == std::optional<uint32_t>(2u) && s.spect == 3, "turbo (3.7 M-PARTI2)");
        // a Spectating line is no room list / detail / spectator request
        std::vector<ListExt> ext;
        CHECK(!parse_list_ext(line, ext) && detail_room(dom) == nullptr, "Spectating is its own answer");
      }
    } else if (name == "Error") {
      ++errors;
      std::string m, c;
      CHECK(parse_error(line, &m, &c) && !m.empty(), "Error");
      codes.push_back(c);
    } else if (name == "LeftRoom") {
      CHECK(line == "\"LeftRoom\"", "LeftRoom");
    } else {
      CHECK(false, "unexpected RESP: %s", line.c_str());
    }
  }
  CHECK(reqs == 11 && resps == 16, "counts %d/%d", reqs, resps);   // [3.7 M-PARTI2] + the turbo answer
  CHECK(spect_reqs == 4 && create_join == 3 && starts == 4, "request kinds");
  CHECK(lists == 1 && details == 4 && answers == 5 && errors == 5, "response kinds");
  const std::vector<std::string> want = {kSpectOff, kSpectBuild, kSpectFull, kSpectServerFull, kSpectNotFound};
  CHECK(codes == want, "error codes");
  std::printf("golden: %d lines (%d REQ, %d RESP) read and written again byte for byte, %d failures\n", reqs + resps, reqs, resps, g_fail);
  return g_fail ? 1 : 0;
}

// ---- unit ----

std::string spectating_line(const std::string& tweak_from, const std::string& tweak_to) {
  std::string l =
      R"({"Spectating":{"room_id":"ODA-007","spect":2,"spect_token":"tok","view":{"room_name":"R","in_game":true,"players":[{"name":"Ali","aid":0}],"spectators":3,"spectators_max":8,"state":"ticket","match_age_s":412},"launch":{"ticket":"b2t1.00112233445566778899aabbccddeeff.000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f","relay_room":12}}})";
  if (!tweak_from.empty()) {
    const size_t p = l.find(tweak_from);
    if (p == std::string::npos) {
      ++g_fail;
      std::fprintf(stderr, "FAIL test setup: %s\n", tweak_from.c_str());
      return l;
    }
    l.replace(p, tweak_from.size(), tweak_to);
  }
  return l;
}

int unit() {
  Spectating s;
  std::string err;
  CHECK(parse_spectating(spectating_line("", ""), s, &err), "baseline: %s", err.c_str());
  // refusals: a bad ticket, an index above 7, a missing view / launch / state, a wrong type
  CHECK(!parse_spectating(spectating_line("b2t1.", "b2t2."), s, &err), "ticket tag");
  CHECK(!parse_spectating(spectating_line("ddeeff.", "ddeegg."), s, &err), "ticket hex");
  CHECK(!parse_spectating(spectating_line("\"spect\":2", "\"spect\":8"), s, &err), "spect 8");
  CHECK(!parse_spectating(spectating_line("\"spect\":2", "\"spect\":-1"), s, &err), "spect -1");
  CHECK(!parse_spectating(spectating_line("\"state\":\"ticket\",", ""), s, &err), "no state");
  CHECK(!parse_spectating(spectating_line("\"relay_room\":12", "\"relay_room\":4294967296"), s, &err), "relay_room > u32");
  CHECK(!parse_spectating(spectating_line("\"in_game\":true", "\"in_game\":1"), s, &err), "in_game not bool");
  CHECK(!parse_spectating(R"({"RoomState":{"room":{}}})", s, &err), "another answer");
  CHECK(!parse_spectating("\"LeftRoom\"", s, &err), "unit variant");
  CHECK(!parse_spectating("{\"Spectating\":", s, &err), "truncated");
  // forward compatibility: unknown fields ignored; an unknown state string is kept; a malformed OPTIONAL field reads as absent
  CHECK(parse_spectating(spectating_line("\"relay_room\":12", "\"relay_room\":12,\"future\":[1,2]"), s, &err), "unknown field");
  CHECK(parse_spectating(spectating_line("\"state\":\"ticket\"", "\"state\":\"paused\""), s, &err) && s.view.state == "paused", "unknown state");
  CHECK(parse_spectating(spectating_line("\"match_age_s\":412", "\"match_age_s\":\"x\""), s, &err) && !s.view.match_age_s, "bad match_age_s");
  CHECK(parse_spectating(spectating_line("\"aid\":0", "\"aid\":9"), s, &err) && !s.view.players[0].aid, "bad aid");

  // requests
  SpectRequest q;
  CHECK(!parse_spect_request(R"({"SpectateRoom":{"room_id":"A","player_name":"B","watch":"xyz","mode":"now"}})", q, &err), "bad watch");
  CHECK(!parse_spect_request(std::string(R"({"SpectateRoom":{"room_id":"A","player_name":"B","watch":")") + kW + R"(","mode":"later"}})", q, &err), "bad mode");
  CHECK(!parse_spect_request(R"({"PollSpectate":{"room_id":"A","spect":9,"spect_token":"t"}})", q, &err), "spect 9");
  CHECK(!parse_spect_request(R"({"PollRoom":{"room_id":"A","slot":0}})", q, &err), "a 3.1 request is no spectator request");
  CHECK(!parse_spect_request("\"ListRooms\"", q, &err), "ListRooms");
  CHECK(parse_spect_request(R"({"LeaveSpectate":{"room_id":"A","spect":7,"spect_token":"t","extra":1}})", q, &err) &&
            q.kind == SpectRequest::Kind::Leave && q.spect == 7,
        "leave, unknown field ignored");
  q = SpectRequest{};
  q.kind = SpectRequest::Kind::Spectate;
  q.room_id = "ODA-001";
  q.player_name = "I\"ş\n";  // serde escapes: the quote and the control character, the rest raw
  q.watch = kW;
  q.mode = "next";
  const std::string w = to_json_line(q);
  CHECK(w.find("\\\"") != std::string::npos && w.find("\\n") != std::string::npos && w.find("I") != std::string::npos, "escapes: %s", w.c_str());
  SpectRequest back;
  CHECK(parse_spect_request(w, back, &err) && back.player_name == q.player_name && to_json_line(back) == w, "round trip");

  // 3.0 / 3.1 lines: no feature, nothing set; the extension fields of a malformed value read as absent
  std::vector<ListExt> ext;
  CHECK(parse_list_ext(R"({"RoomList":{"rooms":[{"room_id":"A","room_name":"","host_name":"","player_count":1,"max_players":8,"in_game":false,"features":["party","hostmig"]},{"room_id":"B"}]}})", ext) &&
            ext.size() == 2 && !ext[0].spectate && !ext[0].watch && !ext[0].spectators && !ext[1].spectate,
        "3.1 list");
  CHECK(parse_list_ext(R"({"RoomList":{"rooms":[{"features":["spectate"],"watch":"XYZ","spectators":"2","spectators_max":300,"match_age_s":-3}]}})", ext) &&
            ext.size() == 1 && ext[0].spectate && !ext[0].watch && !ext[0].spectators && !ext[0].spectators_max && !ext[0].match_age_s,
        "malformed fields read as absent");
  CHECK(!parse_list_ext(R"({"RoomList":{"rooms":"x"}})", ext) && !parse_list_ext("\"LeftRoom\"", ext), "not a list");
  json::Value room;
  CHECK(json::parse(R"({"room_id":"A","chat":[],"spectators":["a",3],"spectator_count":999})", room, nullptr), "parse");
  const DetailExt dx = read_detail_ext(room);
  CHECK(!dx.spectators && !dx.spectator_count, "a malformed name list and an out-of-range count read as absent");
  CHECK(request_watch(R"({"CreateRoom":{"room_name":"","player_name":"A","client_ip_override":null,"watch":"B12ECBFED8451C649B745864459E4404A222462011985154DBA2778AAD56E0B1"}})") == std::nullopt, "upper case is no watch");
  CHECK(request_engine(R"({"StartGame":{"room_id":"A","slot":0,"engine":"gpu"}})") == std::nullopt, "unknown engine");
  CHECK(request_engine(R"({"PollRoom":{"room_id":"A","slot":0,"engine":"interp"}})") == std::nullopt, "engine only on StartGame");
  const std::string c31 = R"({"CreateRoom":{"room_name":"","player_name":"A","client_ip_override":null}})";
  CHECK(with_watch(c31, "short") == c31 && with_engine(c31, "interp") == c31, "wrong value or variant: unchanged");
  CHECK(with_watch(R"({"PollRoom":{"room_id":"A","slot":0}})", kW) == R"({"PollRoom":{"room_id":"A","slot":0}})", "not Create/Join");
  std::string msg, code;
  CHECK(parse_error(R"({"Error":{"message":"Gecersiz istek."}})", &msg, &code) && msg == "Gecersiz istek." && code.empty(), "a 3.1 error has no code");
  CHECK(!parse_error("\"LeftRoom\"", &msg, &code), "not an error");
  std::printf("unit: %d failures\n", g_fail);
  return g_fail ? 1 : 0;
}

#ifdef BLT2_WITH_LOBBY_PROTO
// ---- compat: the app codec of this tree on the golden lines ([3.7 T-CILA3] was the 3.1 codec until 3.5) ----
int compat(const std::string& path) {
  using namespace blt2::app;
  std::vector<std::string> lines;
  if (!read_lines(path, lines)) return 2;
  int n_req = 0, n_resp = 0;
  for (const std::string& raw : lines) {
    const bool is_req = raw.rfind("REQ ", 0) == 0;
    const std::string line = raw.substr(is_req ? 4 : 5);
    const std::string name = top_name(line);
    std::string err;
    if (is_req) {
      if (name == "SpectateRoom" || name == "PollSpectate" || name == "LeaveSpectate") {
        ClientRequest q;
        CHECK(!parse_request(line, q, &err), "the app request codec takes a spectator request for garbage (the app writes these through spect/lobby_spect.h; that is why the app sends none to a server without the feature): %s", line.c_str());
        continue;
      }
      ClientRequest q;
      CHECK(parse_request(line, q, &err), "app parse_request (%s): %s", err.c_str(), line.c_str());
      // its line + the extension fields = the golden line
      std::string base = to_json_line(q);
      if (name == "CreateRoom" || name == "JoinRoom") {
        if (auto wv = request_watch(line)) base = with_watch(base, *wv);
      } else if (name == "StartGame") {
        if (auto e = request_engine(line)) base = with_engine(base, *e);
      }
      CHECK(base == line, "app codec + extension differs:\n  %s\n  %s", base.c_str(), line.c_str());
      ++n_req;
    } else {
      // today's codec: every answer, the spectator ones included, reads and writes back as the same JSON
      ServerResponse r;
      CHECK(parse_response(line, r, &err), "app parse_response (%s): %s", err.c_str(), line.c_str());
      json::Value d;
      CHECK(json::parse(line, d, nullptr), "parse");
      CHECK(to_json_line(r) == json::dump(d), "app codec view differs:\n  %s\n  %s", to_json_line(r).c_str(), json::dump(d).c_str());
      ++n_resp;
    }
  }
  CHECK(n_req == 7 && n_resp >= 8, "compat counts %d/%d", n_req, n_resp);
  std::printf("compat: %d request and %d response lines read by the app codec, %d failures\n", n_req, n_resp, g_fail);
  return g_fail ? 1 : 0;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && !std::strcmp(argv[1], "golden")) return golden(argv[2]);
  if (argc >= 2 && !std::strcmp(argv[1], "unit")) return unit();
#ifdef BLT2_WITH_LOBBY_PROTO
  if (argc >= 3 && !std::strcmp(argv[1], "compat")) return compat(argv[2]);
#endif
  std::fprintf(stderr, "usage: lobby_spect_tests golden FILE | unit | compat FILE\n");
  return 2;
}
