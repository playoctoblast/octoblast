// app20/tests/app_tests/test_durum_app.cpp -- [3.6 DURUM-UYGULAMA] the app's side of the round-start state transfer
// (docs/v36/DURUM-UYGULAMA.md): the lobby lines byte for byte as net/blt2-net/tests/golden/lobby_seed.txt has them, the
// app blob (session/durum_app.*) and its refusals, the scorecard's save / restore (session/karne_ram.*, H-146) and the
// bets' board text (ui/bahis.h). Synthetic data only.
#include <cstring>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "session/durum_app.h"
#include "session/karne_ram.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/bahis.h"

using namespace blt2::app;
using namespace blt2;

namespace {

std::vector<std::string> seed_golden(const char* prefix) {
  std::vector<std::string> out;
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return out;
  const std::string file = blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_seed.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string line = file.substr(i, j - i);
    if (line.rfind(prefix, 0) == 0) out.push_back(line.substr(std::strlen(prefix) + 1));
    i = j + 1;
  }
  return out;
}

const char* kWatch = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
const char* kTok = "0a1b2c3d4e5f60718293a4b5c6d7e8f9";

ClientRequest seed_req(ClientRequest::Kind k) {
  ClientRequest r;
  r.kind = k;
  r.room_id = "ODA-007";
  r.slot = 0;
  r.player_token = std::string(kTok);
  return r;
}

}  // namespace

TEST(durum_lobby_requests_match_the_golden_lines) {
  const std::vector<std::string> g = seed_golden("REQ");
  CHECK_EQ(g.size(), size_t(7));
  if (g.size() < 7) return;
  ClientRequest h = seed_req(ClientRequest::Kind::SeedHost);
  h.watch = std::string(kWatch);
  CHECK_EQ(to_json_line(h), g[0]);
  CHECK_EQ(to_json_line(seed_req(ClientRequest::Kind::SeedPoll)), g[1]);
  ClientRequest a = seed_req(ClientRequest::Kind::JoinAnswer);
  a.spect = 3;
  a.accept = true;
  CHECK_EQ(to_json_line(a), g[2]);
  a.spect = 4;
  a.accept = false;
  CHECK_EQ(to_json_line(a), g[3]);
  ClientRequest s;
  s.kind = ClientRequest::Kind::SpectateRoom;
  s.room_id = "ODA-007";
  s.player_name = "Yeni";
  s.client_build = std::string("u3-app-3.6");
  s.net_proto = 2;
  s.watch = std::string(kWatch);
  s.spect_mode = "take";
  s.seed = true;
  CHECK_EQ(to_json_line(s), g[4]);
  s.client_build.reset();
  s.net_proto.reset();
  s.join_code = std::string("K7M2PQ");
  CHECK_EQ(to_json_line(s), g[5]);
  ClientRequest rj;
  rj.kind = ClientRequest::Kind::RejoinRoom;
  rj.room_id = "ODA-007";
  rj.slot = 2;
  rj.rejoin_key = "00112233445566778899aabbccddeeff";
  rj.watch = std::string(kWatch);
  rj.net_proto = 2;
  rj.seed = true;
  CHECK_EQ(to_json_line(rj), g[6]);
  // without `seed` the lines are the ones before, byte for byte (no "seed" key at all)
  s.seed = false;
  rj.seed = false;
  CHECK(to_json_line(s).find("seed") == std::string::npos);
  CHECK(to_json_line(rj).find("seed") == std::string::npos);
}

TEST(durum_lobby_seed_state_and_refusals_parse) {
  const std::vector<std::string> g = seed_golden("RESP");
  CHECK_EQ(g.size(), size_t(6));
  if (g.size() < 6) return;
  ServerResponse r;
  std::string err;
  CHECK(parse_response(g[0], r, &err));
  CHECK(r.kind == ServerResponse::Kind::SeedState);
  CHECK_EQ(r.seed_room, std::string("ODA-007"));
  CHECK_EQ(r.seed_joins.size(), size_t(3));
  if (r.seed_joins.size() == 3) {
    CHECK(r.seed_joins[0] == (SeedJoin{3, "Yeni", "asked", false}));
    CHECK(r.seed_joins[1] == (SeedJoin{4, "Bomber5", "sent", false}));
    CHECK(r.seed_joins[2] == (SeedJoin{5, "Oyuncu3", "granted", true}));
  }
  CHECK_EQ(to_json_line(r), g[0]);   // the test servers' direction, byte for byte
  CHECK(parse_response(g[1], r, &err));
  CHECK(r.kind == ServerResponse::Kind::SeedState && r.seed_joins.empty());
  const char* codes[] = {"SEED_OFF", "SEED_NOT_PARENT", "SEED_NO_HOST", "SEED_NOT_ASKED"};
  for (int i = 0; i < 4; ++i) {
    CHECK(parse_response(g[size_t(2 + i)], r, &err));
    CHECK(r.kind == ServerResponse::Kind::Error);
    CHECK_EQ(r.code.value_or(""), std::string(codes[i]));
  }
  // hostile SeedState lines are refused, not half-taken
  CHECK(!parse_response("{\"SeedState\":{\"room_id\":\"ODA-007\",\"joins\":[{\"spect\":\"x\",\"name\":\"a\",\"state\":\"asked\"}]}}", r, &err));
  CHECK(!parse_response("{\"SeedState\":{\"room_id\":\"ODA-007\",\"joins\":{}}}", r, &err));
}

// [DURUM-YOLLAR REV2-1] the uploader's next step after its SeedHost: an older server's codeless refusal (it does not know
// the request and counts a strike) and every coded refusal but SPECT_FULL end it for the match; no answer retries.
TEST(durum_seed_host_next_stops_on_an_unknown_request) {
  LobbyResult r;
  std::string err;
  r.ok = false;
  CHECK(seed_host_next(r) == SeedHostNext::Retry);   // no answer: never a strike
  r.ok = true;
  CHECK(parse_response("{\"Error\":{\"message\":\"Gecersiz istek.\"}}", r.response, &err));   // a 3.5 server
  CHECK(r.response.kind == ServerResponse::Kind::Error && !r.response.code);
  CHECK(seed_host_next(r) == SeedHostNext::Off);
  const char* off[] = {"SEED_OFF", "SEED_NOT_PARENT", "SEED_NO_HOST", "ROOM_NOT_FOUND", "SPECT_BUILD", "X"};
  for (const char* c : off) {
    r.response = ServerResponse{};
    r.response.kind = ServerResponse::Kind::Error;
    r.response.code = std::string(c);
    CHECK(seed_host_next(r) == SeedHostNext::Off);
  }
  r.response.code = std::string("SPECT_FULL");
  CHECK(seed_host_next(r) == SeedHostNext::Retry);
  r.response = ServerResponse{};
  r.response.kind = ServerResponse::Kind::Spectating;
  CHECK(seed_host_next(r) == SeedHostNext::Start);
  r.response.kind = ServerResponse::Kind::RoomState;   // not an answer to SeedHost
  CHECK(seed_host_next(r) == SeedHostNext::Off);
}

TEST(durum_app_blob_round_trip_and_refusals) {
  namespace da = blt2::session::durum_app;
  da::Parts p;
  p.karne = {1, 2, 3, 4, 5};
  p.app = "BB1 1 0 0 -1 -1 -1 -1 -1 -1 -1 -1";
  std::vector<uint8_t> b;
  CHECK(da::encode(p, &b));
  CHECK_EQ(b.size(), size_t(16 + 5 + p.app.size()));
  CHECK(std::memcmp(b.data(), "B2DA", 4) == 0);
  da::Parts q;
  CHECK(da::decode(b.data(), b.size(), &q));
  CHECK(q.karne == p.karne && q.app == p.app);
  CHECK_EQ(da::fnv(b.data(), b.size()), da::fnv(b.data(), b.size()));
  // refusals: short, bad magic, bad version, lengths that do not add up, trailing bytes, too large parts
  CHECK(!da::decode(b.data(), 10, &q));
  std::vector<uint8_t> x = b;
  x[0] = 'X';
  CHECK(!da::decode(x.data(), x.size(), &q));
  x = b;
  x[4] = 9;
  CHECK(!da::decode(x.data(), x.size(), &q));
  x = b;
  x.push_back(0);
  CHECK(!da::decode(x.data(), x.size(), &q));
  x = b;
  x[8] = 0xFF;   // karne_len
  CHECK(!da::decode(x.data(), x.size(), &q));
  da::Parts big;
  big.app.assign(da::kAppPartMax + 1, 'a');
  CHECK(!da::encode(big, &b));
  big.app.clear();
  big.karne.assign(da::kMax, 1);
  CHECK(!da::encode(big, &b));
}

TEST(durum_karne_save_restore_round_trip) {
  namespace k = blt2::session::karne;
  k::Tracker a;
  a.set_enabled(true);
  std::vector<uint8_t> ram(0x400000, 0);
  for (uint64_t f = 0; f < 50; ++f) a.update(ram.data(), uint32_t(ram.size()), f);
  const std::vector<uint8_t> s = a.save();
  CHECK(!s.empty());
  k::Tracker b;
  b.set_enabled(true);
  CHECK(b.restore(s.data(), s.size()));
  CHECK(b.save() == s);
  CHECK_EQ(b.card_fnv(), a.card_fnv());
  CHECK(b.serial() != a.serial());   // the restored tracker is a new one for the UI (the bets' board starts over)
  // refusals leave the tracker as it was
  std::vector<uint8_t> bad = s;
  bad.pop_back();
  const uint32_t ser = b.serial();
  CHECK(!b.restore(bad.data(), bad.size()));
  bad = s;
  bad[0] ^= 0xFF;
  CHECK(!b.restore(bad.data(), bad.size()));
  CHECK(!b.restore(nullptr, 0));
  CHECK_EQ(b.serial(), ser);
}

// [review round 1] a host's blob with a bomb or flame player number outside 0..8 is refused (it would index the per-seat
// counters: a throw counts at holder - 1); before the fix restore() took holder 200 and the next update() wrote past an
// std::array<uint32_t, 8>
TEST(durum_karne_restore_refuses_out_of_range_players) {
  namespace k = blt2::session::karne;
  std::vector<uint8_t> ram(k::kRamSize, 0);
  auto w8 = [&](uint32_t a, uint8_t v) { ram[a & (k::kRamSize - 1u)] = v; };
  auto w16 = [&](uint32_t a, uint16_t v) { w8(a, uint8_t(v)); w8(a + 1u, uint8_t(v >> 8)); };
  auto w32 = [&](uint32_t a, uint32_t v) { w16(a, uint16_t(v)); w16(a + 2u, uint16_t(v >> 16)); };
  // a two-seat battle with one thrown bomb of seat 1 (held by seat 2) in table slot 0
  w32(k::kSceneCur, k::kSceneBattle);
  w32(k::kBlockPtr, k::kBlockSelf);
  w8(k::kPlayerCount, 2);
  const uint32_t o0 = 0x02200000u, o1 = 0x02201000u, bp = 0x02300000u;
  w32(k::kSlotTable, o0);
  w32(k::kSlotTable + 4u, o1);
  w16(o0 + 0x1C8u, 0);
  w16(o1 + 0x1C8u, 1);
  w32(k::kBombTable, bp);
  w8(bp + 0x17Cu, 1);    // owner
  w8(bp + 0x42u, 5);     // state: thrown
  w8(bp + 0x189u, 2);    // holder
  w16(bp + 0x178u, 10);  // fuse
  k::Tracker host;
  host.set_enabled(true);
  host.update(ram.data(), k::kRamSize, 1);
  const std::vector<uint8_t> s = host.save();
  // the layout's tail (docs/v36/DURUM-UYGULAMA.md §4): bombs 127 x 13 B, flames 96 x 18 B, flame_next 4, frame + tick 16,
  // the debug counters 8 x 32 + 7 x 4
  const size_t tail = 4 + 16 + 8 * 32 + 7 * 4;
  CHECK(s.size() > tail + 96 * 18 + size_t(k::kBombSlots) * 13);
  const size_t bombs = s.size() - tail - 96 * 18 - size_t(k::kBombSlots) * 13;
  const size_t flames = bombs + size_t(k::kBombSlots) * 13;
  CHECK(s[bombs] == 0x00 && s[bombs + 1] == 0x00 && s[bombs + 2] == 0x30 && s[bombs + 3] == 0x02);   // bomb_[0].ptr
  CHECK_EQ(int(s[bombs + 4]), 1);   // owner
  CHECK_EQ(int(s[bombs + 9]), 2);   // holder
  {
    k::Tracker ok;
    ok.set_enabled(true);
    CHECK(ok.restore(s.data(), s.size()));
  }
  struct Case { size_t at; uint8_t v; };
  const Case cases[] = {
      {bombs + 4, 9},   {bombs + 4, 0xFF},   // bomb owner
      {bombs + 8, 9},   {bombs + 8, 0xFF},   // bomb kicker
      {bombs + 9, 9},   {bombs + 9, 200},    // bomb holder (the reviewer's case)
      {flames + 0, 9},  {flames + 0, 0xFF},  // flame owner
      {flames + 7, 9},  {flames + 7, 0xFF},  // flame kicker
      {flames + 8, 9},  {flames + 8, 0xFF},  // flame holder
  };
  for (const Case& c : cases) {
    std::vector<uint8_t> bad = s;
    bad[c.at] = c.v;
    if (c.at == bombs + 9) bad[bombs + 12] = 0;   // the throw not counted yet: update() would count it at holder - 1
    k::Tracker nc;
    nc.set_enabled(true);
    const std::vector<uint8_t> before = nc.save();
    CHECK(!nc.restore(bad.data(), bad.size()));
    CHECK(nc.save() == before);   // nothing changed
  }
  // 8 is the largest player number and is taken; the next update with an invalid RAM holder byte keeps it and counts the
  // throw in range (seat 2 is the host's own count from frame 1)
  std::vector<uint8_t> edge = s;
  edge[bombs + 9] = 8;
  edge[bombs + 12] = 0;
  k::Tracker nc;
  nc.set_enabled(true);
  CHECK(nc.restore(edge.data(), edge.size()));
  w8(bp + 0x189u, 0);
  nc.update(ram.data(), k::kRamSize, 2);
  CHECK(nc.json().find("\"thrown_bombs\":[0,1,0,0,0,0,0,1]") != std::string::npos);
}

TEST(durum_bets_board_text_round_trip) {
  using blt2::BahisBoard;
  UiKarne k;
  k.tracker = 7;
  k.game = 1;
  k.round_open = false;
  UiBets bets;
  bets.supported = true;
  bets.list.push_back(UiBet{2, 3, 4, uint32_t(0x0101)});   // slot 2 picks seat 3 for 4 points in round 0x0101
  bets.list.push_back(UiBet{5, 1, 2, uint32_t(0x0102)});
  UiSeatMap seats;
  BahisBoard a;
  a.sync(k, bets, seats, 1.0);
  k.results_total = 1;
  k.results[0].key = 0x0101;
  k.results[0].winner_mask = 1u << 3;
  k.results[0].valid = true;
  a.sync(k, bets, seats, 2.0);
  const std::string t = a.save();
  CHECK(t.rfind("BB2 1 2 1", 0) == 0);   // [3.6 D-KAHIN] BB2: + the ticks (BB1 still restores: test_bahis.cpp)
  BahisBoard b;
  CHECK(b.restore(t, 9, 1, 1));
  CHECK_EQ(b.save(), t);
  CHECK(b.supported());
  const BahisBoard::Tally ta = a.tally(1), tb = b.tally(1);
  CHECK(ta.pts == tb.pts && ta.hits == tb.hits && ta.bets == tb.bets && ta.rounds == tb.rounds);
  CHECK_EQ(int(tb.pts[2]), 4);
  // the restored board takes the next round once (results_total 1 already seen), not again
  UiKarne k2 = k;
  k2.tracker = 9;
  b.sync(k2, bets, seats, 3.0);
  CHECK_EQ(b.rounds_judged(), size_t(1));
  // malformed texts are refused and leave the board alone
  BahisBoard c;
  CHECK(!c.restore("", 1, 1, 0));
  CHECK(!c.restore("BB1 1 1 0", 1, 1, 0));
  CHECK(!c.restore(t + " 5", 1, 1, 0));
  CHECK(!c.restore("BB1 1 1 0 -1 -1 -1 -1 -1 -1 -1 -1 9 1 1 1", 1, 1, 0));   // slot 9
  CHECK(!c.restore("BB3" + t.substr(3), 1, 1, 0));
  CHECK(!c.restore("BB1" + t.substr(3), 1, 1, 0));   // [3.6 D-KAHIN] a BB2 body read as BB1: left-over numbers, refused
  CHECK(!c.supported() && c.rounds_judged() == 0);
}
