// [3.7 W-LIDER] the client side of the server's leaderboard (docs/v37/W-LIDER.md): the request lines byte for byte as
// net/blt2-net/tests/golden/lobby_stats.txt has them (the Rust server wrote them), the JoinRoom / CreateRoom statistics fields, the answers
// (StatsTable, StatsDone, the STATS_* refusals) with every golden line and with hostile input, the UI's card text both ways, the room
// state's `stats` flag and the two settings keys.
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/stats/stats_wire.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/stats_result.h"

using namespace blt2::app;

namespace {

std::string golden_file(const char* name) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return std::string();
  return blt2::test::read_file(here.substr(0, cut) + "net/blt2-net/tests/golden/" + name);
}

std::vector<std::string> golden(const char* prefix) {
  std::vector<std::string> out;
  const std::string file = golden_file("lobby_stats.txt");
  size_t i = 0;
  while (i < file.size()) {
    size_t j = file.find('\n', i);
    if (j == std::string::npos) j = file.size();
    const std::string l = file.substr(i, j - i);
    i = j + 1;
    if (l.rfind(prefix, 0) != 0) continue;
    std::string rest = l.substr(std::string(prefix).size());
    while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
    out.push_back(rest);
  }
  return out;
}

const std::string kKey = "0000000000000000000000007a7a0001";

lider::Card card(uint32_t game, int n, uint32_t rounds, std::vector<std::array<uint32_t, blt2::kStatsSeatCols>> seats) {
  lider::Card c;
  c.game = game;
  c.n = n;
  c.rounds = rounds;
  c.seats = std::move(seats);
  return c;
}

std::array<uint32_t, blt2::kStatsSeatCols> fill(uint32_t first, uint32_t step) {
  std::array<uint32_t, blt2::kStatsSeatCols> a{};
  for (int i = 0; i < blt2::kStatsSeatCols; ++i) a[size_t(i)] = first + uint32_t(i) * step;
  return a;
}

}  // namespace

TEST(w_lider_request_lines_are_the_golden_lines) {
  const std::vector<std::string> req = golden("REQ");
  CHECK_EQ(req.size(), size_t(7));
  if (req.size() < 7) return;
  CHECK_EQ(lider::report_request("ODA-001", 2, std::string("t"), std::nullopt, card(3, 2, 5, {fill(0, 1), fill(100, 1)})), req[0]);
  CHECK_EQ(lider::report_request("ODA-001", 0, std::string("t"), false, card(1, 3, 1, {fill(1, 0), fill(0, 0), fill(1000000, 0)})), req[1]);
  CHECK_EQ(lider::list_request("", ""), req[2]);
  CHECK_EQ(lider::list_request("kd", kKey), req[3]);
  CHECK_EQ(lider::mine_request(kKey, true, false), req[4]);
  CHECK_EQ(lider::mine_request(kKey, false, true), req[5]);
  // the JoinRoom with the three fields: the lobby codec writes it and reads it back
  ClientRequest j;
  j.kind = ClientRequest::Kind::JoinRoom;
  j.room_id = "ODA-001";
  j.player_name = "Ayşe";
  j.client_build = "v3";
  j.net_proto = 2;
  j.stats_dev = kKey;
  j.stats_label = "Android Redmi A1";
  j.stats_on = true;
  CHECK_EQ(to_json_line(j), req[6]);
  ClientRequest back;
  std::string err;
  CHECK(parse_request(req[6], back, &err));
  CHECK_EQ(to_json_line(back), req[6]);
  CHECK(back.stats_dev == j.stats_dev && back.stats_label == j.stats_label && back.stats_on == j.stats_on);
  // the raw kind passes the line through
  ClientRequest raw;
  raw.kind = ClientRequest::Kind::Stats;
  raw.log_line = req[3];
  CHECK_EQ(to_json_line(raw), req[3]);
}

TEST(w_lider_no_fields_no_change_and_hostile_fields_read_as_absent) {
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "Oda";
  c.player_name = "Bomber1";
  const std::string plain = to_json_line(c);
  CHECK(plain.find("\"dev\"") == std::string::npos && plain.find("\"stats\"") == std::string::npos);
  c.turbo = 2;
  c.stats_dev = kKey;
  c.stats_on = false;
  const std::string line = to_json_line(c);
  CHECK(line.find("\"turbo\":2,\"dev\":\"" + kKey + "\",\"stats\":false}") != std::string::npos);   // after turbo, no dlabel when absent
  ClientRequest back;
  std::string err;
  CHECK(parse_request(line, back, &err));
  CHECK_EQ(to_json_line(back), line);
  // a malformed dev / dlabel / stats reads as absent (the server's request_ext)
  const std::string bad = "{\"JoinRoom\":{\"room_id\":\"R\",\"player_name\":\"P\",\"client_ip_override\":null,\"dev\":\"ABC\",\"dlabel\":5,\"stats\":1}}";
  ClientRequest b;
  CHECK(parse_request(bad, b, &err));
  CHECK(!b.stats_dev && !b.stats_label && !b.stats_on);
  // requests that would break the format are not built
  CHECK(lider::list_request("nope", "").empty());
  CHECK(lider::list_request("", "XYZ").empty());
  CHECK(lider::mine_request("short", true, false).empty());
  CHECK(lider::report_request("", 0, std::nullopt, std::nullopt, card(1, 2, 1, {fill(0, 0), fill(0, 0)})).empty());
  CHECK(lider::report_request("R", 8, std::nullopt, std::nullopt, card(1, 2, 1, {fill(0, 0), fill(0, 0)})).empty());
  CHECK(lider::report_request("R", 0, std::nullopt, std::nullopt, card(1, 2, 1, {fill(0, 0)})).empty());
}

TEST(w_lider_answers_parse_and_hostile_answers_are_refused) {
  const std::vector<std::string> resp = golden("RESP");
  CHECK_EQ(resp.size(), size_t(6));
  if (resp.size() < 6) return;
  for (const std::string& l : resp) {   // the lobby codec keeps every answer whole (raw) and writes it back unchanged
    ServerResponse r;
    std::string err;
    CHECK(parse_response(l, r, &err));
    CHECK_EQ(to_json_line(r), l);
  }
  ServerResponse r;
  std::string err;
  CHECK(parse_response(resp[0], r, &err) && r.kind == ServerResponse::Kind::StatsTable);
  lider::Table t;
  std::string why;
  CHECK(lider::parse_table(r.raw, &t, &why) == lider::Err::None);
  CHECK_EQ(t.rows.size(), size_t(3));
  CHECK_EQ(t.mine.size(), size_t(2));
  CHECK_EQ(t.total, uint32_t(3));
  if (t.rows.size() == 3 && t.mine.size() == 2) {
    CHECK_EQ(t.rows[0].rank, uint32_t(1));
    CHECK_EQ(t.rows[0].name, std::string("Ayşe"));
    CHECK_EQ(t.rows[0].device, std::string("macOS"));
    CHECK_EQ(t.rows[0].v[0], uint64_t(9));    // games
    CHECK_EQ(t.rows[0].v[15], uint64_t(24));  // kahin
    CHECK(t.rows[1].guest && !t.rows[1].mine);
    CHECK(t.rows[2].mine);
    CHECK_EQ(t.mine[1].rank, uint32_t(0));    // a hidden own row: not ranked
    CHECK(t.mine[1].mine);
  }
  CHECK(parse_response(resp[1], r, &err) && lider::parse_table(r.raw, &t, &why) == lider::Err::None && t.rows.empty() && t.sort == "kills");
  bool on = true;
  uint32_t removed = 9;
  CHECK(parse_response(resp[2], r, &err) && r.kind == ServerResponse::Kind::StatsDone);
  CHECK(lider::parse_done(r.raw, &on, &removed, &why) == lider::Err::None && on && removed == 0);
  CHECK(lider::parse_done(resp[3], &on, &removed, &why) == lider::Err::None && !on && removed == 4);
  CHECK(lider::error_class(resp[4]) == lider::Err::Off);
  CHECK(lider::error_class(resp[5]) == lider::Err::Limit);
  CHECK(lider::parse_table(resp[5], &t, &why) == lider::Err::Limit);
  CHECK(lider::error_class("{\"Error\":{\"message\":\"Gecersiz istek.\"}}") == lider::Err::Off);   // an older server
  // columns in another order and an unknown one: mapped by name
  const std::string moved = "{\"StatsTable\":{\"cols\":[\"wins\",\"new\",\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"PS4\",\"s\":[2,7,5]}],\"mine\":[]}}";
  CHECK(lider::parse_table(moved, &t, &why) == lider::Err::None && t.rows.size() == 1 && t.rows[0].v[0] == 5 && t.rows[0].v[1] == 2);
  // hostile: a negative, a too big number, a short row, a name that cleans to nothing, a wrong type, too many rows
  const char* bad[] = {
      "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"x\",\"s\":[-1]}],\"mine\":[]}}",
      "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"x\",\"s\":[1000000001]}],\"mine\":[]}}",
      "{\"StatsTable\":{\"cols\":[\"games\",\"wins\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"x\",\"s\":[1]}],\"mine\":[]}}",
      "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"\\u0001\",\"d\":\"x\",\"s\":[1]}],\"mine\":[]}}",
      "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"x\",\"g\":1,\"s\":[1]}],\"mine\":[]}}",
      "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":\"1\",\"rows\":[],\"mine\":[]}}",
      "{\"StatsDone\":{\"on\":true,\"removed\":-1}}",
      "not json",
  };
  for (const char* b : bad) CHECK(lider::parse_table(b, &t, &why) != lider::Err::None);
  CHECK(lider::parse_done(bad[6], &on, &removed, &why) != lider::Err::None);
  std::string many = "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":101,\"rows\":[";
  for (int i = 0; i < 101; ++i) many += std::string(i ? "," : "") + "{\"r\":" + std::to_string(i + 1) + ",\"n\":\"A\",\"d\":\"x\",\"s\":[1]}";
  many += "],\"mine\":[]}}";
  CHECK(lider::parse_table(many, &t, &why) == lider::Err::Bad);
  // a long, dirty device label is cleaned and cut
  const std::string lbl = "{\"StatsTable\":{\"cols\":[\"games\"],\"sort\":\"\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"A\",\"d\":\"Android \\u0007Very Long Model Name 1234567890\",\"s\":[1]}],\"mine\":[]}}";
  CHECK(lider::parse_table(lbl, &t, &why) == lider::Err::None && t.rows.size() == 1 && t.rows[0].device.size() <= 24 * 4 && t.rows[0].device.find('\x07') == std::string::npos);
}

TEST(w_lider_the_room_state_flag_is_a_strict_boolean) {
  ServerResponse st;
  st.kind = ServerResponse::Kind::RoomState;
  st.room.room_id = "R";
  st.room.room_name = "N";
  st.room.stats = true;
  const std::string line = to_json_line(st);
  CHECK(line.find("\"stats\":true") != std::string::npos);
  ServerResponse r;
  std::string err;
  CHECK(parse_response(line, r, &err));
  CHECK(r.room.stats);
  CHECK_EQ(to_json_line(r), line);
  std::string one = line;
  one.replace(one.find("\"stats\":true"), 12, "\"stats\":1");
  CHECK(parse_response(one, r, &err));
  CHECK(!r.room.stats);
  st.room.stats = false;
  const std::string plain = to_json_line(st);
  CHECK(plain.find("\"stats\"") == std::string::npos);   // absent: the line as before
  CHECK(parse_response(plain, r, &err));
  CHECK(!r.room.stats);
}

TEST(w_lider_the_card_text_goes_both_ways_strictly) {
  blt2::UiKarne k;
  k.game = 7;
  k.n_players = 3;
  k.rounds = 5;
  k.seat[0].round_wins = 3;
  k.seat[0].kills = 9;
  k.seat[0].bombs_set = 120;
  k.seat[1].round_wins = 2;
  k.seat[1].kahin_pts = 4;
  k.seat[2].deaths = 5;
  blt2::StatsResult res;
  CHECK(blt2::stats_result_of(k, &res));
  const std::string text = blt2::stats_result_text(res);
  lider::Card c;
  CHECK(lider::parse_card(text, &c));
  CHECK_EQ(c.game, uint32_t(7));
  CHECK_EQ(c.n, 3);
  CHECK_EQ(c.rounds, uint32_t(5));
  if (c.seats.size() == 3) {
    CHECK_EQ(c.seats[0][0], uint32_t(3));    // rounds won
    CHECK_EQ(c.seats[0][1], uint32_t(9));    // kills
    CHECK_EQ(c.seats[0][10], uint32_t(120)); // bombs set
    CHECK_EQ(c.seats[1][13], uint32_t(4));   // Kâhin points
    CHECK_EQ(c.seats[2][2], uint32_t(5));    // deaths
  }
  // the server's bounds: no game, one seat, nine seats, no rounds, a value over 1e6, more rounds won than played, junk, extra numbers
  blt2::UiKarne none;
  CHECK(!blt2::stats_result_of(none, &res));
  const std::string z14 = " 0 0 0 0 0 0 0 0 0 0 0 0 0 0";
  CHECK(lider::parse_card("W1 7 2 5" + z14 + z14, &c));
  CHECK(!lider::parse_card("W1 0 2 5" + z14 + z14, &c));
  CHECK(!lider::parse_card("W1 7 1 5" + z14, &c));
  CHECK(!lider::parse_card("W1 7 2 0" + z14 + z14, &c));
  CHECK(!lider::parse_card("W1 7 2 5 1000001 0 0 0 0 0 0 0 0 0 0 0 0 0" + z14, &c));
  CHECK(!lider::parse_card("W1 7 2 5 6 0 0 0 0 0 0 0 0 0 0 0 0 0" + z14, &c));
  CHECK(!lider::parse_card("W1 7 2 5" + z14 + z14 + " 1", &c));
  CHECK(!lider::parse_card("W1 7 2 5 -1 0 0 0 0 0 0 0 0 0 0 0 0 0" + z14, &c));
  CHECK(!lider::parse_card("W2 7 2 5" + z14 + z14, &c));
  CHECK(!lider::parse_card("", &c));
}

TEST(w_lider_settings_keys_and_the_device_label) {
  {   // a default file is byte-identical: neither key is written
    Settings s;
    const std::string j = settings_to_json(s);
    CHECK(j.find("stats_") == std::string::npos);
  }
  Settings s;
  s.stats_key = kKey;
  s.stats_on = true;
  Settings back;
  std::string err;
  CHECK(settings_from_json(settings_to_json(s), back, &err));
  CHECK_EQ(back.stats_key, kKey);
  CHECK(back.stats_on);
  Settings h;
  CHECK(settings_from_json("{\"stats_key\":\"ABC\",\"stats_on\":1,\"player_name\":\"Bomber1\"}", h, &err));
  CHECK(h.stats_key.empty() && !h.stats_on);
  CHECK_EQ(h.player_name, std::string("Bomber1"));
  CHECK_EQ(lider::device_label("Android", "Redmi A1"), std::string("Android Redmi A1"));
  CHECK_EQ(lider::device_label("macOS", ""), std::string("macOS"));
  const std::string cut = lider::device_label("Android", "A very long model name that never ends");
  CHECK(!cut.empty() && cut.size() <= 24 * 4 && cut.rfind("Android", 0) == 0);
  CHECK(lider::key_valid(kKey) && !lider::key_valid("0000") && !lider::key_valid(std::string(32, 'A')));
}
