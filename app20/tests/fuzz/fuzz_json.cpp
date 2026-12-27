// app20/tests/fuzz/fuzz_json.cpp -- [SEC-4] target lobby_json (harness e): every reader of a lobby line the app gets
// from a server it does not control (a stranger's LAN room, a forged discovery reply, an on-path lobby):
//   json::parse (with the SEC1-16 caps) and its dump round trip; parse_response / parse_request with a re-emit round
//   trip; the LAN discovery reply fields (app/lan_discovery.cpp); the spectator lines (spect/lobby_spect.h); the
//   event and server-replay lines (app/events/event_wire.h, app/replay/server_replays.h).
// Seeds: the REQ/RESP lines of net/blt2-net/tests/golden/lobby_*.txt (synthetic, written by our own servers).
#include <cstddef>
#include <cstdint>
#include <string>

#include "app/app_api.h"
#include "app/events/event_wire.h"
#include "app/json.h"
#include "app/replay/server_replays.h"
#include "fz.h"
#include "spect/lobby_spect.h"

using namespace blt2::app;

namespace {
const char* const kDict[] = {"{\"", "\":", "\"}", "[", "]", "null", "true", "false", "1e309", "-0", "18446744073709551616",
                             "-9223372036854775809", "9007199254740993", "\\u0000", "\\ud800", "\\udc00\\ud800", "\"\\",
                             "[[[[[[[[[[[[[[[[", "{\"a\":{\"a\":{\"a\":", "\"RoomState\"", "\"JoinedRoom\"", "\"RoomList\"",
                             "\"Error\"", "\"launch\"", "\"players\"", "\"slot\"", "\"room_id\"", "\"relay_addr\"",
                             "\"player_token\"", "\"Spectating\"", "\"ReplayPart\"", "\"EventList\"", "\"nonce\"", nullptr};
}

FZ_TARGET(lobby_json, 64 * 1024, kDict) {
  const std::string s = blt2::fz::str(data, size);
  {
    json::Value v;
    std::string err;
    if (json::parse(s, v, &err)) {
      const std::string out = json::dump(v);
      json::Value w;
      FZ_CHECK("lobby_json", json::parse(out, w, &err));   // our own dump must read back
      (void)json::dump_pretty(v);
      // the LAN discovery reply (lan_discovery.cpp): the same reads on any document
      (void)v["v"].as_int(-1);
      (void)v["nonce"].is_string();
      if (v["lobby"].is_int()) (void)(static_cast<int>(v["lobby"].as_int()) & 0xFFFF);
      if (v["relay"].is_int()) (void)(static_cast<int>(v["relay"].as_int()) & 0xFFFF);
      if (v["proto"].is_int()) (void)static_cast<int>(v["proto"].as_int());
      (void)blt2::spect::lobby::read_list_ext(v);
      (void)blt2::spect::lobby::read_detail_ext(v);
    }
  }
  {
    ServerResponse r;
    std::string err;
    if (parse_response(s, r, &err)) {
      blt2::fz::note(true);
      const std::string line = to_json_line(r);
      ServerResponse r2;
      FZ_CHECK("lobby_json", parse_response(line, r2, &err));
      (void)server_reply_known(r.message);
      (void)server_text_shown(r.message);
    }
  }
  {
    ClientRequest q;
    std::string err;
    if (parse_request(s, q, &err)) {
      blt2::fz::note(true);
      const std::string line = to_json_line(q);
      ClientRequest q2;
      FZ_CHECK("lobby_json", parse_request(line, q2, &err));
    }
  }
  {
    namespace sl = blt2::spect::lobby;
    std::string err, msg, code;
    sl::SpectRequest sr;
    (void)sl::parse_spect_request(s, sr, &err);
    sl::Spectating sp;
    (void)sl::parse_spectating(s, sp, &err);
    (void)sl::parse_error(s, &msg, &code);
    std::vector<sl::ListExt> le;
    (void)sl::parse_list_ext(s, le);
  }
  {
    std::string why, token;
    evt::List el;
    (void)evt::parse_list(s, 0, &el, &why);
    evt::Event ev;
    (void)evt::parse_saved(s, &ev, &token, &why);
    (void)evt::parse_deleted(s, "5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f5f", &why);
    srep::List rl;
    (void)srep::parse_list(s, 0, &rl, &why);
    srep::Part rp;
    (void)srep::parse_part(s, std::string(64, '5'), 0, &rp, &why);
    (void)evt::clean_text(s, 40);
    (void)evt::clean_name(s);
    (void)srep::clean_name(s);
  }
}

FZ_SEEDS(lobby_json) {
  std::vector<blt2::fz::Bytes> out;
  for (const char* f : {"lobby_bets.txt", "lobby_events.txt", "lobby_hostmig.txt", "lobby_lcap.txt", "lobby_leave.txt",
                        "lobby_private.txt", "lobby_replays.txt", "lobby_seats.txt", "lobby_spect.txt"}) {
    for (const std::string& l : blt2::fz::golden_lines(f)) {
      const size_t at = l.find_first_of("{\"");
      if (at != std::string::npos) out.push_back(blt2::fz::bytes(l.substr(at)));
    }
  }
  // the LAN discovery reply and a few hand-made shapes
  out.push_back(blt2::fz::bytes("{\"v\":2,\"nonce\":\"00112233\",\"lobby\":26790,\"relay\":26791,\"proto\":3}"));
  out.push_back(blt2::fz::bytes("{\"Error\":{\"message\":\"Oda bulunamadi: ODA-001\",\"code\":\"room_moved\"}}"));
  out.push_back(blt2::fz::bytes("{\"RoomList\":{\"rooms\":[]}}"));
  out.push_back(blt2::fz::bytes("\"ListRooms\""));
  return out;
}
