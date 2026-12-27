// app20/lansrv/tests/test_seed.cpp -- 3.6 DURUM-LANSRV: the C++ twin of the Rust seed work (DURUM-ROLE).
//   - net/blt2-net/tests/golden/seed_records.txt (seed_lobby.rs golden_seed_records): every OK line decodes strictly,
//     encodes back to its body and frames to its R record; every BAD line is refused;
//   - vectors/lobby_seed.txt (a copy of net/blt2-net/tests/golden/lobby_seed.txt, golden_seed_lobby_lines): the REQ
//     lines parse to the seed requests / fields, the RESP lines are this lobby's SeedState and SEED_* error lines;
//   - the caps (seed_wire.rs names and values) and this server's device-sized global cap.
// The relay cases of tests/seed.rs are the relay_seed_*.txt transcripts (test_relay.cpp), the lobby cases of
// tests/seed_lobby.rs lobby_seed_lan.txt (test_lobby.cpp), both generated from the Rust crate (vectors/gen).
#include <cstdio>

#include "lobby.h"
#include "lobby_wire.h"
#include "relay_seed.h"
#include "seed_wire.h"
#include "test_main.h"

using namespace lansrv;

namespace lansrv {
const char* spect_code(const std::string& m);   // lobby_spect.cpp
}

namespace {

std::string rust_golden(const std::string& name) {
#ifdef LANSRV_RUST_GOLDEN_DIR
  return std::string(LANSRV_RUST_GOLDEN_DIR) + "/" + name;
#else
  return "../../net/blt2-net/tests/golden/" + name;
#endif
}

std::vector<std::string> lines_of(const std::string& text) {
  std::vector<std::string> v;
  size_t a = 0;
  while (a < text.size()) {
    size_t e = text.find('\n', a);
    if (e == std::string::npos) e = text.size();
    v.push_back(text.substr(a, e - a));
    a = e + 1;
  }
  return v;
}

std::string hexs(const std::vector<uint8_t>& b) { return seed::hex(b.data(), b.size()); }

}  // namespace

TEST(seed, golden_records_decode_encode_and_refuse) {
  const std::string text = lt::read_file(rust_golden("seed_records.txt"));
  int ok = 0, bad = 0;
  bool saw_max = false;
  for (const auto& l : lines_of(text)) {
    if (l.rfind("# SEED_DATA_MAX ", 0) == 0) {
      CHECK_EQ(std::stoull(l.substr(16)), uint64_t(seed::SEED_DATA_MAX));
      saw_max = true;
      continue;
    }
    if (l.empty() || l[0] == '#') continue;
    const auto f = lt::split(l);
    if (f[0] == "OK") {
      CHECK_EQ(f.size(), size_t(4));
      const auto body = lt::unhex(f[2]);
      seed::SeedRec r;
      CHECK_MSG(seed::SeedRec::decode_body(body.data(), body.size(), &r), "OK line refused: " + f[1]);
      CHECK_MSG(hexs(r.encode_body()) == f[2], "re-encode differs: " + f[1]);
      // frame_r: type, u16 length, rseq 0x01020304, body (little-endian)
      std::vector<uint8_t> fr = {seed::SPEC_SEED, uint8_t(body.size() & 0xFF), uint8_t(body.size() >> 8), 0x04, 0x03, 0x02, 0x01};
      fr.insert(fr.end(), body.begin(), body.end());
      CHECK_MSG(hexs(fr) == f[3], "framed record differs: " + f[1]);
      ++ok;
    } else if (f[0] == "BAD") {
      const auto body = lt::unhex(f.size() > 2 ? f[2] : std::string());
      seed::SeedRec r;
      CHECK_MSG(!seed::SeedRec::decode_body(body.data(), body.size(), &r), "BAD line accepted: " + f[1]);
      ++bad;
    }
  }
  CHECK(saw_max);
  CHECK_EQ(ok, 11);
  CHECK_EQ(bad, 11);
  std::printf("  seed_records.txt: %d OK lines encoded, %d BAD lines refused\n", ok, bad);
}

TEST(seed, golden_lobby_lines) {
  const auto lines = lt::vector_lines("lobby_seed.txt");
  int reqs = 0, resps = 0;
  using SR = LobbyRequest::SeedReq;
  const std::string W = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
  const std::string TOK = "0a1b2c3d4e5f60718293a4b5c6d7e8f9";
  std::vector<std::string> resp_lines;
  for (const auto& l : lines) {
    if (l.rfind("REQ ", 0) == 0) {
      LobbyRequest r;
      CHECK_MSG(parse_lobby_request(l.substr(4), &r), "REQ refused: " + l);
      CHECK(r.spect_req);
      CHECK_EQ(r.req.room_id, std::string("ODA-007"));
      switch (reqs) {
        case 0:   // SeedHost
          CHECK(r.seed_req == SR::Host);
          CHECK_EQ(r.req.slot, 0);
          CHECK(r.req.player_token == std::optional<std::string>(TOK));
          CHECK(r.req.watch == std::optional<std::string>(W));
          break;
        case 1:   // SeedPoll
          CHECK(r.seed_req == SR::Poll);
          CHECK(r.req.player_token == std::optional<std::string>(TOK));
          break;
        case 2:
        case 3:   // JoinAnswer
          CHECK(r.seed_req == SR::Answer);
          CHECK_EQ(int(r.seed_spect), reqs == 2 ? 3 : 4);
          CHECK_EQ(r.seed_accept, reqs == 2);
          break;
        case 4:
        case 5:   // SpectateRoom take + seed (the second with SEC-8's code before it)
          CHECK(r.seed_req == SR::None);
          CHECK(r.req.kind == ClientRequest::Kind::SpectateRoom);
          CHECK_EQ(r.req.spect_mode, std::string("take"));
          CHECK(r.seed);
          if (reqs == 5) CHECK(r.req.join_code == std::optional<std::string>("K7M2PQ"));
          break;
        default:   // RejoinRoom + seed
          CHECK(r.req.kind == ClientRequest::Kind::RejoinRoom);
          CHECK(r.seed);
          CHECK_EQ(r.req.slot, 2);
          break;
      }
      ++reqs;
    } else if (l.rfind("RESP ", 0) == 0) {
      resp_lines.push_back(l.substr(5));
    }
  }
  CHECK_EQ(reqs, 7);
  // this lobby's lines for the same answers
  std::vector<std::string> got;
  got.push_back(lobby_response_line(seed_state_response(
      "ODA-007", {SeedJoin{3, "Yeni", "asked", false}, SeedJoin{4, "Bomber5", "sent", false}, SeedJoin{5, "Oyuncu3", "granted", true}})));
  got.push_back(lobby_response_line(seed_state_response("ODA-007", {})));
  for (const char* m : {"Bu sunucuda durum aktarimi yok.", "Durum aktarimini yalniz macin kurucusu yapar.", "Bu macta durum aktarilmiyor.",
                        "Cevap bekleyen oyuncu yok."}) {
    LobbyResponse r = lobby_error(m);
    const char* c = spect_code(m);
    CHECK_MSG(c != nullptr, std::string("no code for ") + m);
    if (c) r.error_code = std::string(c);
    got.push_back(lobby_response_line(r));
  }
  CHECK_EQ(resp_lines.size(), got.size());
  for (size_t k = 0; k < got.size() && k < resp_lines.size(); ++k) {
    CHECK_MSG(got[k] == resp_lines[k], "RESP " + std::to_string(k) + "\n    want: " + resp_lines[k] + "\n    got:  " + got[k]);
    ++resps;
  }
  // a seed field that is not `true` reads as absent (request_ext); a SeedHost without its watch is not a request
  LobbyRequest r;
  CHECK(parse_lobby_request("{\"RejoinRoom\":{\"room_id\":\"A\",\"slot\":1,\"rejoin_key\":\"k\",\"watch\":\"w\",\"seed\":1}}", &r));
  CHECK(!r.seed);
  CHECK(!parse_lobby_request("{\"SeedHost\":{\"room_id\":\"A\",\"slot\":0,\"player_token\":\"t\"}}", &r));
  CHECK(!parse_lobby_request("{\"JoinAnswer\":{\"room_id\":\"A\",\"slot\":0,\"spect\":1,\"accept\":\"yes\"}}", &r));
  CHECK(parse_lobby_request("{\"SeedPoll\":{\"room_id\":\"A\",\"slot\":0,\"player_token\":null}}", &r));
  CHECK(r.seed_req == SR::Poll && !r.req.player_token);
  std::printf("  lobby_seed.txt: %d REQ lines parsed, %d RESP lines byte for byte\n", reqs, resps);
}

TEST(seed, caps_names_values_and_the_device_global_cap) {
  // seed_wire.rs (DURUM-ROLE.md §3): the same names and values
  CHECK_EQ(seed::SEED_FULL_MAX, size_t(4) << 20);
  CHECK_EQ(seed::SEED_DELTA_MAX, size_t(1) << 20);
  CHECK_EQ(seed::SEED_DATA_MAX, size_t(1056));
  CHECK_EQ(seed::SEED_ROOM_MAX, size_t(6) << 20);
  CHECK_EQ(seed::SEED_RELAY_MAX, size_t(64) << 20);
  CHECK_EQ(seed::SEED_UPLOAD_IDLE_US, uint64_t(10000000));
  CHECK_EQ(seed::SYNC_CAP_US, uint64_t(60000000));
  CHECK_EQ(seed::SYNC_CAP_SETS, uint32_t(3590));
  CHECK_EQ(seed::SEED_MISSES_MAX, uint32_t(3));
  CHECK_EQ(seed::SEED_BYTES_PER_S, uint64_t(192) * 1024);
  CHECK_EQ(seed::SEED_BYTES_PER_S_LAN, uint64_t(1) << 20);
  CHECK_EQ(seed::SEED_BYTES_PER_S_RELAY, uint64_t(2) << 20);
  CHECK_EQ(seed::SEED_INFLIGHT_MAX, size_t(128) * 1024);
  CHECK_EQ(seed::SERVER_FLAG_SEED, uint32_t(4));
  // the LAN server's own global cap: a device hosts one room; two rooms' worth (12 MiB), not the dedicated 64 MiB
  CHECK_EQ(seed::SEED_RELAY_MAX_LAN, size_t(12) << 20);
  seed::SeedState st;
  CHECK_EQ(st.relay_max(), seed::SEED_RELAY_MAX_LAN);
  CHECK_EQ(st.room_max(), seed::SEED_ROOM_MAX);
  st.room_max_set = 5000;
  st.relay_max_set = 7000;
  CHECK_EQ(st.room_max(), size_t(5000));
  CHECK_EQ(st.relay_max(), size_t(7000));
}
