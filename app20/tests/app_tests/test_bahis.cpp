// app20/tests/app_tests/test_bahis.cpp -- v3.1 B13 Ölüler Bahsi, "Kim kazanır?" (PLAN 8.1 rulings 101-102; docs/v31/w1_BAHIS.md):
//   * the wire: net/blt2-net/tests/golden/lobby_bets.txt (SetBet requests, responses with `bets`) parsed and re-emitted byte
//     for byte; a malformed `bets` reads as absent and never fails the response; an old response has no `bets`;
//   * the points: the pick is worth the players alive when it was made, the LAST pick of a round counts (with the points of
//     that moment), a draw (winners mask 0) and an undecided round settle nothing, a withdrawn pick scores nothing;
//   * the gate: only a dead own seat of a live, undecided round in a room whose server takes bets may pick;
//   * the board: a new tracker forgets everything, the server's list and the own pick merge (the own pick shielded until the
//     server echoes it), the points stay with a bettor who left the roster (the seat is latched);
//   * the report card: the Kâhin row exists only while bets were judged, leader by points, ties listed;
//   * [BAHIS2] the direct pick with the pad (BahisPadCursor): the grace after the gate opens, a held key is no fresh press, the
//     first press only shows the cursor, A picks only a shown cursor, cyclic moves in the panel order, a dead cursor seat moves
//     on, the idle hide, one cursor per local player; the PlaceBet value carries a guest bettor (and is the old value without).
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "test_main.h"
#include "ui/bahis.h"
#include "ui/karne_rows.h"
#include "ui/ui_input.h"

using namespace blt2;
using namespace blt2::app;

namespace {

// net/blt2-net/tests/golden/lobby_bets.txt (tests/bets.rs bets_lines_for_the_cpp_app); compared with the file when the source
// tree is next to the build
const char* kGoldenBets = R"GOLDEN(REQ {"SetBet":{"room_id":"ODA-001","slot":2,"player_token":"t","pick":1,"pts":7,"rnd":513}}
REQ {"SetBet":{"room_id":"ODA-001","slot":0,"player_token":"t","pick":7,"pts":8,"rnd":65535}}
REQ {"SetBet":{"room_id":"ODA-001","slot":3,"rnd":4}}
REQ {"SetBet":{"room_id":"ODA-001","slot":3,"player_token":"t","pick":2,"pts":3,"rnd":256,"alive":60}}
REQ {"SetBet":{"room_id":"ODA-001","slot":3,"player_token":"t","pick":4,"pts":5,"rnd":257,"alive":61,"at":1234}}
REQ {"SetBet":{"room_id":"ODA-001","slot":3,"player_token":"t","rnd":257,"alive":61,"at":4000000000}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":1},{"slot":2,"name":"Ayşe","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":2}],"chat":["[Sistem] HOST OYUNU BASLATTI!"],"bets":[]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":1},{"slot":2,"name":"Ayşe","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":2}],"chat":["[Sistem] HOST OYUNU BASLATTI!"],"bets":[{"slot":1,"pick":2,"pts":5,"rnd":256},{"slot":2,"pick":2,"pts":4,"rnd":256},{"slot":1,"pick":0,"pts":3,"rnd":257}]},"launch":null}}
RESP {"JoinedRoom":{"assigned_slot":1,"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":1},{"slot":2,"name":"Ayşe","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":2}],"chat":["[Sistem] HOST OYUNU BASLATTI!"],"bets":[{"slot":2,"pick":7,"pts":8,"rnd":65535}]},"player_token":"t"}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":1},{"slot":2,"name":"Ayşe","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":2}],"chat":["[Sistem] HOST OYUNU BASLATTI!"]},"launch":null}}
RESP {"RoomState":{"room":{"room_id":"ODA-001","room_name":"Ali'nin odası","max_players":8,"in_game":true,"players":[{"slot":0,"name":"Ali","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":20,"aid":0},{"slot":1,"name":"Ekin","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":1},{"slot":2,"name":"Ayşe","ip":"","game_udp_port":26712,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":20,"aid":2}],"chat":["[Sistem] HOST OYUNU BASLATTI!"],"bets":[{"slot":1,"pick":2,"pts":5,"rnd":256,"at":77},{"slot":2,"pick":2,"pts":4,"rnd":256},{"slot":1,"pick":0,"pts":3,"rnd":257,"at":1}]},"launch":null}}
)GOLDEN";

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// a match of `n` players, seats in `dead` dead, own seat `own`, round `key` open, optionally decided
UiMatch match_of(int n, std::initializer_list<int> dead, int own, uint16_t key, bool decided = false) {
  UiMatch m;
  m.kind = MatchKind::Room;
  m.ram.valid = true;
  m.ram.n_players = n;
  m.ram.decided = decided;
  m.karne.round_open = true;
  m.karne.round_key = key;
  for (int s = 0; s < n; ++s) {
    m.ram.slot[size_t(s)].valid = true;
    m.ram.slot[size_t(s)].alive = true;
    m.ram.slot[size_t(s)].kind = s == 7 ? RamKind::Cpu : RamKind::Human;
  }
  for (int d : dead) m.ram.slot[size_t(d)].alive = false;
  (void)own;
  return m;
}

UiSeatMap identity_seats() {
  UiSeatMap s;
  for (int i = 0; i < kMaxPlayers; ++i) {
    s.seat_of_slot[size_t(i)] = int8_t(i);
    s.slot_of_seat[size_t(i)] = int8_t(i);
  }
  return s;
}

UiKarne karne_with(uint32_t tracker, uint32_t game, std::initializer_list<UiBahisResult> results) {
  UiKarne k;
  k.tracker = tracker;
  k.game = game;
  uint32_t i = 0;
  for (const UiBahisResult& r : results) k.results[size_t(i++ % uint32_t(kBahisResultRing))] = r;
  k.results_total = i;
  return k;
}

UiBets bets_of(std::initializer_list<UiBet> l) {
  UiBets b;
  b.supported = true;
  b.list = l;
  return b;
}

}  // namespace

TEST(bahis_lobby_lines_round_trip_byte_identical) {
  std::istringstream in(kGoldenBets);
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
  CHECK_EQ(reqs, 6);    // [3.6 D-KAHIN] + two SetBet with `at`
  CHECK_EQ(resps, 5);   // [3.6 D-KAHIN] + a list with `at`
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut != std::string::npos) {
    const std::string path = here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_bets.txt";
    const std::string file = read_file(path);
    if (!file.empty()) {
      CHECK_EQ(file, std::string(kGoldenBets));
    } else {
      std::fprintf(stderr, "  (note) %s not found: the inline copy is not compared\n", path.c_str());
    }
  }
  if (qs.size() < 4 || rs.size() < 4) return;
  CHECK(qs[3].bet_alive == std::optional<int>(60) && qs[3].bet_pick == std::optional<int>(2));   // [BAHIS2] SetBet.alive
  CHECK(!qs[0].bet_alive);
  CHECK(qs[0].kind == ClientRequest::Kind::SetBet && qs[0].slot == 2 && qs[0].bet_pick == std::optional<int>(1) &&
        qs[0].bet_pts == std::optional<int>(7) && qs[0].bet_rnd == std::optional<uint32_t>(513u) && qs[0].player_token);
  CHECK(qs[1].bet_rnd == std::optional<uint32_t>(65535u) && qs[1].bet_pick == std::optional<int>(7));
  CHECK(!qs[2].bet_pick && !qs[2].bet_pts && qs[2].bet_rnd == std::optional<uint32_t>(4u) && !qs[2].player_token);
  CHECK(rs[0].room.bets && rs[0].room.bets->empty());   // the capability: the server takes bets, nobody picked
  CHECK(rs[1].room.bets && rs[1].room.bets->size() == 3);
  if (rs[1].room.bets && rs[1].room.bets->size() == 3) {
    CHECK((*rs[1].room.bets)[0] == (BetWire{1, 2, 5, 256}));
    CHECK((*rs[1].room.bets)[2] == (BetWire{1, 0, 3, 257}));
  }
  CHECK(rs[2].room.bets && rs[2].room.bets->size() == 1 && (*rs[2].room.bets)[0].rnd == 65535u);
  CHECK(!rs[3].room.bets);   // outside a match / a server before 3.1
  // [3.6 D-KAHIN] SetBet.at and BetWire.at: present where the line has it, absent (not 0) where it does not
  if (qs.size() < 6 || rs.size() < 5) return;
  CHECK(qs[4].bet_at == std::optional<uint32_t>(1234u) && qs[4].bet_alive == std::optional<int>(61) && qs[4].bet_pick == std::optional<int>(4));
  CHECK(qs[5].bet_at == std::optional<uint32_t>(4000000000u) && !qs[5].bet_pick);
  CHECK(!qs[3].bet_at && !qs[0].bet_at);
  CHECK(rs[4].room.bets && rs[4].room.bets->size() == 3);
  if (rs[4].room.bets && rs[4].room.bets->size() == 3) {
    CHECK((*rs[4].room.bets)[0].at == std::optional<uint32_t>(77u));
    CHECK(!(*rs[4].room.bets)[1].at);
    CHECK((*rs[4].room.bets)[2].at == std::optional<uint32_t>(1u));
  }
  if (rs[1].room.bets && !rs[1].room.bets->empty()) CHECK(!(*rs[1].room.bets)[0].at);
}

TEST(bahis_bets_field_reads_leniently) {
  const std::string head =
      R"J({"RoomState":{"room":{"room_id":"A","room_name":"","max_players":8,"in_game":true,"players":[],"chat":[])J";
  auto read = [&](const std::string& tail, ServerResponse& r) {
    std::string err;
    return parse_response(head + tail + "},\"launch\":null}}", r, &err);
  };
  ServerResponse r;
  CHECK(read(R"J(,"bets":[{"slot":1,"pick":2,"pts":5,"rnd":256}])J", r));
  CHECK(r.room.bets && r.room.bets->size() == 1);
  CHECK(read(R"J(,"bets":[{"slot":1,"pick":"x","pts":5,"rnd":256}])J", r));   // malformed entry: the field reads as absent
  CHECK(!r.room.bets);
  CHECK(read(R"J(,"bets":"nope")J", r));
  CHECK(!r.room.bets);
  CHECK(read(R"J(,"bets":[{"slot":1,"pick":2,"pts":5,"rnd":-1}])J", r));
  CHECK(!r.room.bets);
  CHECK(read("", r));
  CHECK(!r.room.bets);
}

TEST(bahis_action_value_round_trip) {
  for (int seat : {0, 3, 7, kBahisWithdraw}) {
    for (int pts : {1, 5, 8}) {
      for (uint16_t key : {uint16_t(0), uint16_t(0x0100), uint16_t(0x0305), uint16_t(0xFFFF)}) {
        const int v = bahis_action_value(seat, pts, key);
        CHECK_EQ(bahis_value_seat(v), seat);
        CHECK_EQ(bahis_value_pts(v), pts);
        CHECK_EQ(int(bahis_value_key(v)), int(key));
      }
    }
  }
}

TEST(bahis_action_value_carries_a_guest_bettor) {
  const int own = bahis_action_value(2, 6, 0x0100);
  CHECK_EQ(own, 65634);   // 2 + 6 << 4 + 0x0100 << 8: every earlier build's value, no bettor bits
  CHECK_EQ(bahis_value_bettor(own), -1);
  CHECK_EQ(bahis_value_bettor(bahis_action_value(2, 6, 0x0100, -1)), -1);
  for (int slot = 0; slot < 8; ++slot) {
    const int v = bahis_action_value(5, 3, 0xABCD, slot);
    CHECK_EQ(bahis_value_bettor(v), slot);
    CHECK_EQ(bahis_value_seat(v), 5);
    CHECK_EQ(bahis_value_pts(v), 3);
    CHECK_EQ(int(bahis_value_key(v)), 0xABCD);
    CHECK(v > 0);
  }
  const int w = bahis_action_value(kBahisWithdraw, 1, 0x0100, 3);
  CHECK_EQ(bahis_value_seat(w), kBahisWithdraw);
  CHECK_EQ(bahis_value_bettor(w), 3);
}

TEST(bahis_pad_cursor_direct_pick) {
  const std::vector<int> order = {0, 2, 3, 6};
  BahisPadCursor c;
  double t = 10.0;
  // the gate opens with the stick already held right (the bomber died while steering): nothing counts, ever, until released
  BahisPadCursor::Out o = c.update(kDsKeyRight, true, order, -1, t);
  CHECK_EQ(o.cursor, -1);
  t += 1.0;   // past the grace
  o = c.update(kDsKeyRight, true, order, -1, t);
  CHECK_EQ(o.cursor, -1);                // still the same hold: not a fresh press
  o = c.update(0, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, -1);
  // A alone never picks
  o = c.update(kDsKeyA, true, order, -1, t += 0.016);
  CHECK_EQ(o.pick, -1);
  CHECK_EQ(o.cursor, -1);
  o = c.update(0, true, order, -1, t += 0.016);
  // the first direction press only shows the cursor: right -> the first alive player
  o = c.update(kDsKeyRight, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 0);
  CHECK_EQ(o.pick, -1);
  o = c.update(0, true, order, -1, t += 0.016);
  // further presses move, cyclically in the order given; down = right, up = left
  o = c.update(kDsKeyDown, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 2);
  o = c.update(0, true, order, -1, t += 0.016);
  o = c.update(kDsKeyLeft, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 0);
  o = c.update(0, true, order, -1, t += 0.016);
  o = c.update(kDsKeyUp, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 6);                 // wraps to the last
  o = c.update(0, true, order, -1, t += 0.016);
  // a held direction does not run on (one press = one step); both directions at once is nothing
  o = c.update(kDsKeyRight, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 0);
  o = c.update(kDsKeyRight, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 0);
  o = c.update(0, true, order, -1, t += 0.016);
  o = c.update(0, true, order, -1, t += 0.016);
  o = c.update(kDsKeyRight | kDsKeyLeft, true, order, -1, t += 0.016);   // both edges at once: nothing moves
  CHECK_EQ(o.cursor, 0);
  o = c.update(0, true, order, -1, t += 0.016);
  // A on the shown cursor picks that seat, once per press (the toggle is the UI's)
  o = c.update(kDsKeyA, true, order, -1, t += 0.016);
  CHECK_EQ(o.pick, 0);
  o = c.update(kDsKeyA, true, order, -1, t += 0.016);
  CHECK_EQ(o.pick, -1);
  o = c.update(0, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 0);                 // the cursor stays on the pick
  // the cursor seat dies: on to the next alive one
  o = c.update(0, true, {2, 3, 6}, -1, t += 0.016);
  CHECK_EQ(o.cursor, 2);
  o = c.update(0, true, {2, 3}, -1, t += 0.016);
  CHECK_EQ(o.cursor, 2);
  o = c.update(0, true, {3}, -1, t += 0.016);
  CHECK_EQ(o.cursor, 3);
  // it hides after kIdleS without a press, and A then does nothing
  o = c.update(0, true, {3}, -1, t += BahisPadCursor::kIdleS + 1.0);
  CHECK_EQ(o.cursor, -1);
  o = c.update(kDsKeyA, true, {3}, -1, t += 0.016);
  CHECK_EQ(o.pick, -1);
  o = c.update(0, true, {3}, -1, t += 0.016);
  // the first press shows the cursor on the player's own pick, else the first (right/down) or last (left/up)
  o = c.update(kDsKeyLeft, true, order, -1, t += 0.016);
  CHECK_EQ(o.cursor, 6);
  o = c.update(0, false, order, -1, t += 0.016);   // the gate closes: gone
  CHECK_EQ(o.cursor, -1);
  o = c.update(0, true, order, 3, t += 0.016);
  o = c.update(0, true, order, 3, t += BahisPadCursor::kGraceS + 0.1);
  o = c.update(kDsKeyRight, true, order, 3, t += 0.016);
  CHECK_EQ(o.cursor, 3);
  // the grace: a press right after the gate opened (the death mash) counts for nothing
  BahisPadCursor d;
  t = 100.0;
  d.update(0, false, order, -1, t);
  o = d.update(0, true, order, -1, t += 0.1);
  o = d.update(kDsKeyRight, true, order, -1, t += 0.1);
  CHECK_EQ(o.cursor, -1);
  o = d.update(0, true, order, -1, t += 0.1);
  o = d.update(kDsKeyRight, true, order, -1, t += BahisPadCursor::kGraceS);
  CHECK_EQ(o.cursor, 0);
  // nobody to pick: closed
  o = d.update(kDsKeyA, true, {}, -1, t += 0.1);
  CHECK_EQ(o.cursor, -1);
  CHECK_EQ(o.pick, -1);
  // suspended (the Tab menu had the pads): a direction held when it ends is no fresh press, the grace starts over, and the
  // cursor is gone (REV-CILAUI-2: a held stick must not count as a press when the UI gives the pads back)
  BahisPadCursor m;
  t = 200.0;
  m.update(0, true, order, -1, t);
  o = m.update(kDsKeyRight, true, order, -1, t += 1.0);
  CHECK_EQ(o.cursor, 0);
  o = m.update(0, true, order, -1, t += 0.1, true);   // the menu opens
  CHECK_EQ(o.cursor, -1);
  o = m.update(0, true, order, -1, t += 0.1, true);
  o = m.update(kDsKeyRight, true, order, -1, t += 0.1);   // the menu closed with the stick held right
  CHECK_EQ(o.cursor, -1);
  o = m.update(kDsKeyRight, true, order, -1, t += 1.0);   // ... still held long after the grace: still no press
  CHECK_EQ(o.cursor, -1);
  o = m.update(0, true, order, -1, t += 0.1);
  o = m.update(kDsKeyRight, true, order, -1, t += 0.1);   // released and pressed again: now it counts
  CHECK_EQ(o.cursor, 0);
}

TEST(bahis_pad_cursors_are_per_local_player) {
  const std::vector<int> order = {0, 1, 4};
  BahisPadCursor p1, p2;
  double t = 5.0;
  p1.update(0, true, order, -1, t);
  p2.update(0, true, order, -1, t);
  t += 1.0;
  p1.update(0, true, order, -1, t);
  p2.update(0, true, order, -1, t);
  // only P2's pad moves: P1's cursor is untouched, and P2's A picks for P2 alone
  BahisPadCursor::Out a = p1.update(0, true, order, -1, t += 0.016);
  BahisPadCursor::Out b = p2.update(kDsKeyRight, true, order, -1, t);
  CHECK_EQ(a.cursor, -1);
  CHECK_EQ(b.cursor, 0);
  p1.update(0, true, order, -1, t += 0.016);
  p2.update(0, true, order, -1, t);
  a = p1.update(0, true, order, -1, t += 0.016);
  b = p2.update(kDsKeyA, true, order, -1, t);
  CHECK_EQ(a.pick, -1);
  CHECK_EQ(b.pick, 0);
}

TEST(bahis_a_guest_bets_for_its_own_slot) {
  // the board keys picks by (lobby slot, round): the owner (slot 1) and its guests (slots 3 and 4) each hold their own pick,
  // a guest's last pick replaces only its own, and each is judged and counted for its seat
  BahisBoard b;
  const UiSeatMap seats = identity_seats();
  const uint16_t k0 = 0x0100;
  UiKarne k;
  k.tracker = 1;
  k.game = 1;
  k.round_open = true;
  k.round_key = k0;
  b.sync(k, bets_of({}), seats, 1.0);
  b.set_own(1, k0, 2, 5, 1.0);
  b.set_own(3, k0, 0, 5, 1.0);
  b.set_own(4, k0, 2, 4, 1.0);
  CHECK_EQ(b.count_on(k0, 2), 2);
  CHECK_EQ(b.count_on(k0, 0), 1);
  b.set_own(3, k0, 2, 3, 1.1);   // the guest changes its mind
  CHECK_EQ(b.count_on(k0, 2), 3);
  CHECK_EQ(b.count_on(k0, 0), 0);
  CHECK(b.pick_of(1, k0) && b.pick_of(1, k0)->pick == 2 && b.pick_of(1, k0)->pts == 5);
  CHECK(b.pick_of(3, k0) && b.pick_of(3, k0)->pick == 2 && b.pick_of(3, k0)->pts == 3);
  b.set_own(4, k0, -1, 0, 1.2);   // a withdrawal touches only that guest
  CHECK_EQ(b.count_on(k0, 2), 2);
  CHECK(b.pick_of(1, k0) && b.pick_of(3, k0) && !b.pick_of(4, k0));
}

TEST(bahis_gate_alive_mask_and_dead_pick) {
  UiBets on = bets_of({});
  UiMatch m = match_of(8, {2, 5}, 2, 0x0100);
  const BahisGate g = bahis_gate(m, on, 2);
  CHECK_EQ(int(g.alive_mask), 0xFF & ~((1 << 2) | (1 << 5)));
  // ruling 115a: a pick on a dead seat is out; a pick on an alive seat is not; no pick / bad seat is not
  CHECK(bahis_pick_dead(m, 5) && bahis_pick_dead(m, 2));
  CHECK(!bahis_pick_dead(m, 0) && !bahis_pick_dead(m, -1) && !bahis_pick_dead(m, 8));
  UiMatch inv = m;
  inv.ram.valid = false;
  CHECK(!bahis_pick_dead(inv, 5));
}

TEST(bahis_gate_who_may_pick) {
  UiBets on = bets_of({});
  UiMatch m = match_of(8, {2, 5}, 2, 0x0100);
  BahisGate g = bahis_gate(m, on, 2);   // own seat 2 is dead, 6 alive
  CHECK(g.open);
  CHECK_EQ(g.alive, 6);
  CHECK(!g.candidate[2] && !g.candidate[5] && g.candidate[0] && g.candidate[7]);
  CHECK_EQ(int(g.key), 0x0100);
  CHECK(!bahis_gate(m, on, 0).open);                     // an alive seat does not pick
  CHECK(!bahis_gate(m, UiBets{}, 2).open);               // a server that does not take bets (3.0, --bets off)
  CHECK(!bahis_gate(m, on, -1).open && !bahis_gate(m, on, 8).open);
  UiMatch d = match_of(8, {2, 5}, 2, 0x0100, true);
  CHECK(!bahis_gate(d, on, 2).open);                     // the round is decided: the winner is known
  UiMatch n = m;
  n.karne.round_open = false;
  CHECK(!bahis_gate(n, on, 2).open);                     // no live round (a Results screen)
  UiMatch inv = m;
  inv.ram.valid = false;
  CHECK(!bahis_gate(inv, on, 2).open);
  UiMatch single = m;
  single.kind = MatchKind::Single;
  CHECK(!bahis_gate(single, on, 2).open);                // single player, party and replays never bet
  single.kind = MatchKind::Replay;
  CHECK(!bahis_gate(single, on, 2).open);
  UiMatch cpu = m;
  cpu.ram.slot[7].alive = false;
  CHECK(!bahis_gate(cpu, on, 7).open);                   // a CPU seat does not bet
  // one alive: the pick is worth 1 point (the owner's scale: 8 alive -> 8, 1 alive -> 1)
  UiMatch last = match_of(8, {0, 1, 2, 3, 4, 5, 6}, 0, 7);
  const BahisGate lg = bahis_gate(last, on, 0);
  CHECK(lg.open);
  CHECK_EQ(lg.alive, 1);
  CHECK(lg.candidate[7]);
  const BahisGate eight = bahis_gate(match_of(8, {}, 0, 1), on, 0);
  CHECK(!eight.open && eight.alive == 8);                // nobody is dead yet: nobody picks
  // 2 players: the dead one picks the only survivor
  UiMatch two = match_of(2, {1}, 1, 1);
  const BahisGate tg = bahis_gate(two, on, 1);
  CHECK(tg.open && tg.alive == 1 && tg.candidate[0]);
}

TEST(bahis_points_last_pick_draw_and_undecided) {
  BahisBoard b;
  const UiSeatMap seats = identity_seats();
  const uint16_t k0 = 0x0100, k1 = 0x0101, k2 = 0x0102, k3 = 0x0103;
  // round 0: slot 3 picks seat 4 with 5 alive, then changes to seat 6 with 3 alive (the last pick counts, 3 points);
  //          slot 2 picks seat 6 with 4 alive; seat 6 wins
  // round 1: a draw (mask 0): nothing for slot 2's pick
  // round 2: undecided (cut short): the pick settles nothing even if the stale mask names the pick
  // round 3: slot 3 picked seat 1 with 8 alive (the owner's top scale); seat 1 wins: 8 points
  UiBets room = bets_of({{3, 6, 3, k0}, {2, 6, 4, k0}, {2, 1, 2, k1}, {2, 5, 2, k2}, {3, 1, 8, k3}});
  b.sync(karne_with(1, 1, {{k0, 0x40, true}, {k1, 0x00, true}, {k2, 0x20, false}, {k3, 0x02, true}}), room, seats, 1.0);
  const BahisBoard::Tally t = b.tally(1);
  CHECK_EQ(int(t.pts[3]), 3 + 8);   // round 0 (3) + round 3 (8)
  CHECK_EQ(int(t.hits[3]), 2);
  CHECK_EQ(int(t.pts[2]), 4);       // only round 0: a draw and an undecided round settle nothing
  CHECK_EQ(int(t.hits[2]), 1);
  CHECK_EQ(int(t.bets[2]), 3);
  CHECK_EQ(t.rounds, 2);            // rounds with a winner: 0 and 3 (the draw and the undecided round are not counted)
  // a pick that was wrong scores nothing
  BahisBoard w;
  w.sync(karne_with(1, 1, {{k0, 0x01, true}}), bets_of({{4, 6, 7, k0}}), seats, 1.0);
  CHECK_EQ(int(w.tally(1).pts[4]), 0);
  CHECK_EQ(int(w.tally(1).bets[4]), 1);
  // the other game's rounds do not count for this game
  CHECK_EQ(int(b.tally(2).pts[3]), 0);
  // the server's list shows only the LAST pick of a slot's round (same key): the board keeps one per (slot, round)
  BahisBoard l;
  l.sync(karne_with(1, 1, {}), bets_of({{3, 4, 5, k0}}), seats, 1.0);
  l.sync(karne_with(1, 1, {}), bets_of({{3, 6, 3, k0}}), seats, 5.0);
  CHECK(l.pick_of(3, k0) && l.pick_of(3, k0)->pick == 6 && l.pick_of(3, k0)->pts == 3);
  CHECK_EQ(l.count_on(k0, 4), 0);
  CHECK_EQ(l.count_on(k0, 6), 1);
  // a winners mask with several bits (a team round, unverified in the game): every named seat wins
  BahisBoard t2;
  t2.sync(karne_with(1, 1, {{k0, 0x14, true}}), bets_of({{1, 2, 6, k0}, {5, 4, 6, k0}, {6, 3, 6, k0}}), seats, 1.0);
  CHECK(t2.tally(1).hits[1] == 1 && t2.tally(1).hits[5] == 1 && t2.tally(1).hits[6] == 0);
}

// [BAHIS3] the round-end card reads the newest judged round and when the board took it in
TEST(bahis_last_settled_is_the_newest_round_with_its_time) {
  BahisBoard b;
  const UiSeatMap seats = identity_seats();
  CHECK(!b.last_settled().has_value());
  const uint16_t k0 = 0x0100, k1 = 0x0101;
  b.sync(karne_with(1, 1, {{k0, 0x04, true}}), bets_of({{0, 2, 6, k0}}), seats, 3.0);
  CHECK(b.last_settled().has_value());
  CHECK(b.last_settled()->key == k0 && b.last_settled()->mask == 0x04 && b.last_settled()->valid && b.last_settled()->at == 3.0);
  // the same frame again takes nothing new in; a second round replaces it with its own time; a cut-short round is not valid
  b.sync(karne_with(1, 1, {{k0, 0x04, true}}), bets_of({{0, 2, 6, k0}}), seats, 4.0);
  CHECK(b.last_settled()->at == 3.0);
  b.sync(karne_with(1, 1, {{k0, 0x04, true}, {k1, 0x20, false}}), bets_of({{0, 2, 6, k0}}), seats, 9.5);
  CHECK(b.last_settled()->key == k1 && !b.last_settled()->valid && b.last_settled()->at == 9.5);
  // the pick of the settled round is still known (the card names it and its points)
  CHECK(b.pick_of(0, k0) && b.pick_of(0, k0)->pick == 2 && b.pick_of(0, k0)->pts == 6);
}

TEST(bahis_counts_on_the_alive_and_the_own_pick_shield) {
  BahisBoard b;
  const UiSeatMap seats = identity_seats();
  const uint16_t k = 0x0200;
  b.sync(karne_with(1, 2, {}), bets_of({{1, 3, 5, k}, {2, 3, 4, k}, {4, 0, 3, k}}), seats, 1.0);
  CHECK_EQ(b.count_on(k, 3), 2);
  CHECK_EQ(b.count_on(k, 0), 1);
  CHECK_EQ(b.count_on(uint16_t(k + 1), 3), 0);   // another round: nothing
  CHECK_EQ(b.bets_in(k), 3);
  // the own pick shows at once (before the server echoes it), and an older server list does not take it back
  b.set_own(6, k, 3, 2, 10.0);
  CHECK_EQ(b.count_on(k, 3), 3);
  b.sync(karne_with(1, 2, {}), bets_of({{1, 3, 5, k}, {2, 3, 4, k}, {4, 0, 3, k}}), seats, 10.5);   // no slot-6 entry yet
  CHECK_EQ(b.count_on(k, 3), 3);
  b.set_own(6, k, 1, 2, 11.0);                                                                        // a quick change of mind
  b.sync(karne_with(1, 2, {}), bets_of({{6, 3, 2, k}}), seats, 11.2);                                  // the OLD echo arrives
  CHECK(b.pick_of(6, k) && b.pick_of(6, k)->pick == 1);                                                  // the newer local pick stays
  b.sync(karne_with(1, 2, {}), bets_of({{6, 1, 2, k}}), seats, 11.6);                                  // now the echo of the new pick
  CHECK(b.pick_of(6, k) && b.pick_of(6, k)->pick == 1);
  // a pick the server never echoed (refused) falls back to the server's list after the shield
  b.set_own(7, k, 2, 5, 20.0);
  b.sync(karne_with(1, 2, {}), bets_of({{1, 3, 5, k}}), seats, 20.5);
  CHECK(b.pick_of(7, k).has_value());
  b.sync(karne_with(1, 2, {}), bets_of({{7, 4, 5, k}}), seats, 20.0 + BahisBoard::kPendingS + 1.0);
  CHECK(b.pick_of(7, k) && b.pick_of(7, k)->pick == 4);
  // a withdrawn pick is gone at once; the server's old entry cannot bring it back during the shield
  b.set_own(7, k, -1, 0, 30.0);
  CHECK(!b.pick_of(7, k));
  b.sync(karne_with(1, 2, {}), bets_of({{7, 4, 5, k}}), seats, 30.3);
  CHECK(!b.pick_of(7, k));
  // a new tracker (a new match) forgets everything: the same round key of the next match starts clean
  b.sync(karne_with(2, 1, {}), bets_of({}), seats, 40.0);
  CHECK_EQ(b.count_on(k, 3), 0);
  CHECK_EQ(int(b.tally(2).pts[1]), 0);
  // a pick another player withdrew (the server no longer lists it) goes from the round in progress
  BahisBoard w2;
  UiKarne open_round = karne_with(1, 2, {});
  open_round.round_open = true;
  open_round.round_key = k;
  w2.sync(open_round, bets_of({{1, 3, 5, k}, {2, 3, 4, k}}), seats, 1.0);
  CHECK_EQ(w2.count_on(k, 3), 2);
  w2.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 2.0);
  CHECK_EQ(w2.count_on(k, 3), 1);
  w2.set_own(6, k, 3, 2, 3.0);
  w2.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 3.5);   // the own pick in flight stays (shielded)
  CHECK_EQ(w2.count_on(k, 3), 2);
  w2.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 3.0 + BahisBoard::kPendingS + 1.0);   // never echoed: the server's list rules
  CHECK_EQ(w2.count_on(k, 3), 1);
  // [3.6 D-KARNE, H-145] a judged earlier round follows the server's list while the server still holds it whole (fewer than two
  // newer picks of that slot listed): a pick withdrawn or refused around the decision goes on every device, whenever it polled
  UiKarne next_round = open_round;
  next_round.round_key = uint16_t(k + 1);
  w2.sync(next_round, bets_of({{2, 3, 4, k}}), seats, 20.0);
  CHECK_EQ(w2.count_on(k, 3), 1);
  w2.sync(next_round, bets_of({{2, 1, 4, uint16_t(k + 1)}}), seats, 21.0);   // slot 2's round-k pick is gone, one newer pick listed
  CHECK_EQ(w2.count_on(k, 3), 0);
  // a round the server trimmed (two newer picks of the slot listed) keeps what was known
  BahisBoard w3;
  w3.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 1.0);
  w3.sync(next_round, bets_of({{2, 1, 4, uint16_t(k + 1)}, {2, 1, 4, uint16_t(k + 2)}}), seats, 30.0);
  CHECK_EQ(w3.count_on(k, 3), 1);
  // a slot that left the room keeps its picks (the server forgets them with the slot)
  UiSeatMap left = seats;
  left.seat_of_slot[2] = -1, left.slot_of_seat[2] = -1;
  BahisBoard w4;
  w4.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 1.0);
  w4.sync(next_round, bets_of({}), left, 30.0);
  CHECK_EQ(w4.count_on(k, 3), 1);
  // another game's rounds are left alone (the card of the game shown)
  BahisBoard w5;
  w5.sync(open_round, bets_of({{2, 3, 4, k}}), seats, 1.0);
  UiKarne game3 = karne_with(1, 3, {});
  w5.sync(game3, bets_of({}), seats, 30.0);
  CHECK_EQ(w5.count_on(k, 3), 1);
  // malformed entries of a server are ignored
  b.sync(karne_with(2, 1, {}), bets_of({{9, 1, 1, 1}, {1, 9, 1, 1}, {1, 1, 0, 1}, {1, 1, 9, 1}, {-1, 1, 1, 1}}), seats, 41.0);
  CHECK_EQ(b.bets_in(1), 0);
}

TEST(bahis_kahin_row_on_the_card) {
  BahisBoard b;
  // seat map: lobby slot 3 plays seat 6, slot 6 plays seat 3 (the stations associated out of order)
  UiSeatMap seats;
  for (int s = 0; s < kMaxPlayers; ++s) {
    seats.seat_of_slot[size_t(s)] = int8_t(s);
    seats.slot_of_seat[size_t(s)] = int8_t(s);
  }
  seats.seat_of_slot[3] = 6, seats.slot_of_seat[6] = 3, seats.seat_of_slot[6] = 3, seats.slot_of_seat[3] = 6;
  const uint16_t k0 = 0x0100, k1 = 0x0101;
  UiKarne k = karne_with(1, 1, {{k0, 0x01, true}, {k1, 0x02, true}});
  k.n_players = 8;
  for (int s = 0; s < 8; ++s) k.seat[size_t(s)].present = true;
  // slot 3 (seat 6): right in round 0 with 6 points; slot 6 (seat 3): right in round 0 with 2 points and in round 1 with 5
  b.sync(k, bets_of({{3, 0, 6, k0}, {6, 0, 2, k0}, {6, 1, 5, k1}, {2, 4, 3, k1}}), seats, 1.0);
  const UiKarne kk = karne_with_kahin(k, b);
  CHECK(kk.kahin_on);
  CHECK_EQ(int(kk.seat[6].kahin_pts), 6);   // slot 3 = seat 6
  CHECK_EQ(int(kk.seat[3].kahin_pts), 7);   // slot 6 = seat 3
  CHECK_EQ(int(kk.seat[3].kahin_hits), 2);
  const std::vector<KarneRow> rows = karne_rows(kk);
  CHECK(rows.back().kind == KarneRowKind::Kumarbaz && rows.back().any && rows.back().value == 7u && rows.back().mask == (1u << 3));
  // a tie lists every tied seat
  b.sync(karne_with(1, 1, {{k0, 0x01, true}, {k1, 0x02, true}}), bets_of({{3, 0, 7, k0}, {6, 0, 2, k0}, {6, 1, 5, k1}}), seats, 2.0);
  const std::vector<KarneRow> tie = karne_rows(karne_with_kahin(k, b));
  CHECK(tie.back().kind == KarneRowKind::Kumarbaz && tie.back().mask == uint8_t((1u << 3) | (1u << 6)));
  // the points stay with a bettor who left the room (the seat was latched while the roster still named it)
  UiSeatMap gone = seats;
  gone.seat_of_slot[3] = -1, gone.slot_of_seat[6] = -1;
  b.sync(k, bets_of({{3, 0, 7, k0}, {6, 0, 2, k0}, {6, 1, 5, k1}}), gone, 3.0);
  CHECK_EQ(int(karne_with_kahin(k, b).seat[6].kahin_pts), 7);
  // no server that takes bets, or nothing judged: no row at all
  BahisBoard none;
  none.sync(k, UiBets{}, seats, 1.0);
  CHECK(!karne_with_kahin(k, none).kahin_on);
  CHECK(karne_rows(karne_with_kahin(k, none)).back().kind != KarneRowKind::Kumarbaz);
  BahisBoard nobody;
  nobody.sync(karne_with(1, 1, {{k0, 0x01, true}}), bets_of({}), seats, 1.0);
  CHECK(!karne_with_kahin(k, nobody).kahin_on);
  // picks were made but none came true: the row is there with a dash
  BahisBoard miss;
  miss.sync(karne_with(1, 1, {{k0, 0x01, true}}), bets_of({{2, 5, 4, k0}}), seats, 1.0);
  const std::vector<KarneRow> mr = karne_rows(karne_with_kahin(k, miss));
  CHECK(mr.back().kind == KarneRowKind::Kumarbaz && !mr.back().any);
}

// [3.6 D-KARNE, H-145] two devices that polled the room at different moments judge the same Kumarbaz row once they polled again: device A
// saw a pick that was withdrawn right before the round was decided, device B never saw it; and the own device of a pick the server refused
// at the decision drops it after the shield. Both end on the server's list.
TEST(bahis_kahin_same_on_every_device_whatever_the_poll_timing) {
  const UiSeatMap seats = identity_seats();
  const uint16_t k0 = 0x0100, k1 = 0x0101;
  UiKarne open0 = karne_with(1, 1, {});
  open0.round_open = true, open0.round_key = k0;
  UiKarne judged = karne_with(1, 1, {{k0, 0x10, true}});   // seat 4 wins round 0
  judged.round_open = true, judged.round_key = k1;
  BahisBoard a, b, own;
  a.sync(open0, bets_of({{1, 4, 6, k0}, {2, 4, 5, k0}}), seats, 1.0);   // A polled while slot 2's pick was listed
  b.sync(open0, bets_of({{1, 4, 6, k0}}), seats, 1.0);                  // B polled after slot 2 withdrew it
  own.sync(open0, bets_of({{1, 4, 6, k0}}), seats, 1.0);
  own.set_own(3, k0, 4, 3, 1.5);                                         // slot 3 picks at the last moment: the server refuses it
  // the round is decided and closed on every device; the next polls bring the server's settled list of round 0
  a.sync(judged, bets_of({{1, 4, 6, k0}}), seats, 2.0);
  b.sync(judged, bets_of({{1, 4, 6, k0}}), seats, 2.0);
  own.sync(judged, bets_of({{1, 4, 6, k0}}), seats, 2.0);
  CHECK_EQ(int(a.tally(1).pts[2]), 0);
  CHECK_EQ(int(own.tally(1).pts[3]), 3);                                 // still shielded: the own pick in flight
  own.sync(judged, bets_of({{1, 4, 6, k0}}), seats, 1.5 + BahisBoard::kPendingS + 0.5);
  const BahisBoard::Tally ta = a.tally(1), tb = b.tally(1), to = own.tally(1);
  CHECK(ta.pts == tb.pts && ta.hits == tb.hits && ta.bets == tb.bets);
  CHECK(to.pts == ta.pts && to.hits == ta.hits && to.bets == ta.bets);
  CHECK_EQ(int(ta.pts[1]), 6);
  CHECK(a.save() == b.save());
}

// [3.6 D-KARNE, H-143] the slot -> seat latch of the Kumarbaz row takes the room's seat map only while a battle round runs: the states the
// map passes through when the match opens (lobby-phase seats) do not stick to a slot that leaves before the first round's map
TEST(bahis_seat_latch_only_from_a_running_round) {
  BahisBoard b;
  UiSeatMap transient = identity_seats();
  transient.seat_of_slot[3] = 5, transient.slot_of_seat[5] = 3, transient.seat_of_slot[5] = 3, transient.slot_of_seat[3] = 5;
  const UiSeatMap settled = identity_seats();
  UiKarne lobby = karne_with(1, 1, {});
  b.sync(lobby, bets_of({}), transient, 1.0);   // the match opened: nothing latched yet, the transient map fills the empty latch
  CHECK_EQ(b.seat_of(3), 5);
  b.sync(lobby, bets_of({}), settled, 1.2);     // outside a round a latched seat is not replaced
  CHECK_EQ(b.seat_of(3), 5);
  UiKarne round = lobby;
  round.round_open = true, round.round_key = 0x0100;
  b.sync(round, bets_of({}), settled, 5.0);     // the first battle round: the settled map
  CHECK_EQ(b.seat_of(3), 3);
  CHECK_EQ(b.seat_of(5), 5);
  UiSeatMap gone = settled;
  gone.seat_of_slot[3] = -1, gone.slot_of_seat[3] = -1;
  b.sync(round, bets_of({}), gone, 6.0);        // a player who leaves keeps the seat latched while it played
  CHECK_EQ(b.seat_of(3), 3);
}

// ── [3.6 D-KAHIN, O-035] the lock with three alive and the 5-second rule: one test per line of the rule ──────────────────────────────

namespace {
UiBahisResult judged_round(uint16_t key, uint8_t mask, uint32_t end, uint8_t alive_end) {
  UiBahisResult r;
  r.key = key;
  r.winner_mask = mask;
  r.valid = true;
  r.end_tick = end;
  r.alive_end = alive_end;
  return r;
}
UiBet bet_at(int slot, int pick, int pts, uint32_t key, uint32_t at) {
  UiBet b{slot, pick, pts, key};
  b.at = at;
  return b;
}
}  // namespace

// rule line 1: with 4 or more alive a dead player's vote is free (give, change, withdraw)
TEST(kahin_free_with_four_or_more_alive) {
  UiMatch m = match_of(8, {0, 1, 2, 3}, 0, 0x0100);   // 4 alive (seats 4..7)
  m.karne.round_tick = 500;
  const BahisGate g = bahis_gate(m, bets_of({}), 0);
  CHECK(g.open && g.alive == 4 && g.tick == 500);
  const std::optional<UiBet> standing = UiBet{0, 5, 5, 0x0100};   // picked with 5 alive
  const BahisGate gp = bahis_gate_with_pick(g, false, standing);
  CHECK(gp.open && !gp.locked && !gp.out);                         // may change or withdraw
  CHECK(!bahis_locked(4, 5) && !bahis_locked(8, 8) && !bahis_locked(4, 4));
}

// rule line 2: with 3 or fewer alive each dead player has ONE vote that cannot be changed; a vote given before stays as the locked vote
TEST(kahin_lock_at_three_alive) {
  UiMatch m = match_of(8, {0, 1, 2, 3, 4}, 0, 0x0100);   // 3 alive (5, 6, 7)
  const BahisGate g = bahis_gate(m, bets_of({}), 0);
  CHECK(g.open && g.alive == 3);
  const BahisGate gp = bahis_gate_with_pick(g, false, UiBet{0, 6, 5, 0x0100});   // given with 5 alive: now locked
  CHECK(!gp.open && gp.locked && !gp.out);
  CHECK(bahis_locked(3, 5) && bahis_locked(2, 8) && bahis_locked(1, 4));
  // a count jumping from 4 straight to 2 is simply "3 or fewer"
  UiMatch two = match_of(8, {0, 1, 2, 3, 4, 5}, 0, 0x0100);
  CHECK(bahis_gate_with_pick(bahis_gate(two, bets_of({}), 0), false, UiBet{0, 6, 4, 0x0100}).locked);
  // the locked pick's points stay the points it was given with (the tally counts 5, not 3)
  BahisBoard b;
  b.sync(karne_with(1, 1, {judged_round(0x0100, 0x40, 900, 0xE0)}), bets_of({bet_at(0, 6, 5, 0x0100, 100)}), identity_seats(), 1.0);
  CHECK_EQ(int(b.tally(1).pts[0]), 5);
}

// rule line 3: a player who dies among the last 3 and has not voted votes once, locked at once, for one of the last 2
TEST(kahin_late_dier_votes_once) {
  UiMatch m = match_of(8, {0, 1, 2, 3, 4, 5}, 5, 0x0100);   // seat 5 died as one of the last 3: 2 alive (6, 7)
  const BahisGate g = bahis_gate(m, bets_of({}), 5);
  CHECK(g.open && g.alive == 2 && g.candidate[6] && g.candidate[7] && !g.candidate[5]);
  CHECK(bahis_gate_with_pick(g, false, std::nullopt).open);          // no vote yet: may vote
  const BahisGate after = bahis_gate_with_pick(g, false, UiBet{5, 7, 2, 0x0100});
  CHECK(!after.open && after.locked);                                // once voted: locked (2 points, never changed)
  CHECK(bahis_locked(4, 3));                                         // a pick given with 3 alive stays locked even if a 4th seat came back
}

// rule line 4: the picked player then dies: the vote scores 0 and there is no new vote
TEST(kahin_locked_pick_dies_scores_zero_no_new_vote) {
  UiMatch m = match_of(8, {0, 1, 2, 3, 4, 6}, 0, 0x0100);   // the pick (seat 6) died; 2 alive
  const BahisGate g = bahis_gate_with_pick(bahis_gate(m, bets_of({}), 0), bahis_pick_dead(m, 6), UiBet{0, 6, 3, 0x0100});
  CHECK(!g.open && g.out && !g.locked);
  // the tally: seat 6 named in the winners mask (a team round) but dying at the decision: 0 points, no hit, still a pick made
  const BahisJudged j = bahis_judge(0x40 | 0x80, true, 900, 0x80, 6, 3, 100);
  CHECK(j.dead && !j.right && j.score == 0);
  BahisBoard b;
  b.sync(karne_with(1, 1, {judged_round(0x0100, 0xC0, 900, 0x80)}), bets_of({bet_at(0, 6, 3, 0x0100, 100), bet_at(1, 7, 3, 0x0100, 100)}),
         identity_seats(), 1.0);
  CHECK(b.tally(1).pts[0] == 0 && b.tally(1).hits[0] == 0 && b.tally(1).bets[0] == 1);
  CHECK(b.tally(1).pts[1] == 3 && b.tally(1).hits[1] == 1);
}

// rule line 5: a vote given in the last 5 s (300 game ticks counted back from the decision) scores 0, even if right
TEST(kahin_last_five_seconds_score_zero) {
  CHECK(!bahis_late(600, 900));        // exactly 5 s before: counts
  CHECK(bahis_late(601, 900));         // 299 ticks before: late
  CHECK(bahis_late(900, 900));
  CHECK(bahis_late(950, 900));         // made after the decision (the frame it was read): late
  CHECK(!bahis_late(0, 900));          // an older app / server: no tick, never late
  CHECK(!bahis_late(899, 0));          // no decision known: never late
  CHECK(bahis_late(10, 200));          // a round shorter than 5 s: every pick in it is within the last 300 ticks
  BahisBoard b;
  const UiSeatMap seats = identity_seats();
  b.sync(karne_with(1, 1, {judged_round(0x0100, 0x80, 900, 0x80)}),
         bets_of({bet_at(0, 7, 4, 0x0100, 600), bet_at(1, 7, 3, 0x0100, 601), bet_at(2, 7, 2, 0x0100, 0), bet_at(3, 6, 2, 0x0100, 700)}), seats, 1.0);
  const BahisBoard::Tally t = b.tally(1);
  CHECK(t.pts[0] == 4 && t.hits[0] == 1);            // on time
  CHECK(t.pts[1] == 0 && t.hits[1] == 0 && t.bets[1] == 1);   // right but late: 0, no hit, counted as a pick
  CHECK(t.pts[2] == 2 && t.hits[2] == 1);            // no tick (older app): judged as before
  CHECK(t.pts[3] == 0 && t.hits[3] == 0);            // wrong and late
  const std::optional<BahisJudged> j1 = b.judged(1, 0x0100);
  CHECK(j1 && j1->right && j1->late && j1->score == 0);
  CHECK(!b.judged(4, 0x0100) && !b.judged(0, 0x0101));
}

// the inputs travel: the own pick keeps its tick, the server's list replaces it, BB2 carries every tick, BB1 still restores
TEST(kahin_ticks_in_the_board_text) {
  const UiSeatMap seats = identity_seats();
  BahisBoard a;
  a.set_own(0, 0x0100, 7, 3, 1.0, 640);
  CHECK(a.pick_of(0, 0x0100) && a.pick_of(0, 0x0100)->at == 640);
  a.sync(karne_with(1, 1, {judged_round(0x0100, 0x80, 900, 0x80)}), bets_of({bet_at(0, 7, 3, 0x0100, 640), bet_at(2, 7, 2, 0x0100, 100)}), seats,
         10.0);
  const std::string s = a.save();
  CHECK(s.rfind("BB2 ", 0) == 0);
  BahisBoard r;
  CHECK(r.restore(s, 1, 1, 1));
  CHECK(r.save() == s);
  CHECK(r.tally(1).pts == a.tally(1).pts && r.tally(1).hits == a.tally(1).hits && r.tally(1).bets == a.tally(1).bets);
  CHECK_EQ(int(a.tally(1).pts[0]), 0);   // 640 + 300 > 900: late
  CHECK_EQ(int(a.tally(1).pts[2]), 2);
  CHECK(r.judged_json(1) == a.judged_json(1));
  // a BB1 text (3.6 before D-KAHIN): no ticks, nothing late, no "dying" check
  BahisBoard o;
  CHECK(o.restore("BB1 1 1 1 0 1 2 3 4 5 6 7 0 256 7 3 256 128 1", 1, 1, 1));
  CHECK_EQ(int(o.tally(1).pts[0]), 3);
  CHECK(o.save().rfind("BB2 ", 0) == 0);
  // a forged tick past 31 bits is clamped the same way on every station
  BahisBoard f;
  f.sync(karne_with(1, 1, {}), bets_of({bet_at(0, 7, 3, 0x0100, 0xFFFFFFF0u)}), seats, 1.0);
  CHECK(f.pick_of(0, 0x0100)->at == kBahisTickMax);
  BahisBoard f2;
  CHECK(f2.restore(f.save(), 1, 1, 0) && f2.save() == f.save());
  CHECK(!f2.restore("BB2 1 1 0 0 1 2 3 4 5 6 7 0 256 7 3 4294967295", 1, 1, 0));   // out of range: refused whole
}

// the judged board is the same on every station whatever the poll order (the gates compare "kahin" byte for byte)
TEST(kahin_judged_json_same_on_every_station) {
  const UiSeatMap seats = identity_seats();
  const uint16_t k0 = 0x0100, k1 = 0x0101;
  UiKarne open0 = karne_with(1, 1, {});
  open0.round_open = true, open0.round_key = k0;
  UiKarne judged = karne_with(1, 1, {judged_round(k0, 0x10, 1200, 0x30)});
  judged.round_open = true, judged.round_key = k1;
  BahisBoard a, b;
  a.sync(open0, bets_of({bet_at(1, 4, 6, k0, 300), bet_at(2, 5, 3, k0, 1000)}), seats, 1.0);
  b.sync(open0, bets_of({bet_at(2, 5, 3, k0, 1000)}), seats, 1.2);
  a.sync(judged, bets_of({bet_at(2, 5, 3, k0, 1000), bet_at(1, 4, 6, k0, 300)}), seats, 2.0);
  b.sync(judged, bets_of({bet_at(1, 4, 6, k0, 300), bet_at(2, 5, 3, k0, 1000)}), seats, 2.5);
  CHECK(a.judged_json(1) == b.judged_json(1));
  const std::string j = a.judged_json(1);
  CHECK(j.find("\"picks\":[[1,4,6,300,1,0,6],[2,5,3,1000,0,1,0]]") != std::string::npos);
  CHECK(j.find("\"pts\":[0,6,0,0,0,0,0,0]") != std::string::npos);
  CHECK(j.find("\"end\":1200,\"alive\":48") != std::string::npos);
}
