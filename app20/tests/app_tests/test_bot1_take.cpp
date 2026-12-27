// [BOT-1] a newcomer takes a computer player's seat (docs/v35/BOT-1.md): the app's lobby lines (the room list's
// "takeover" feature and com_seats, the room's takers, CreateRoom / JoinRoom `take`, PollRoom `com`), lenient reads, the
// lines without them byte for byte (the TAKE_READY body is pinned in tests/session_spect/spect_test.cpp).
#include "app/app_api.h"
#include "test_main.h"

using namespace blt2;
using namespace blt2::app;

TEST(bot1_room_list_and_room_state_carry_the_takeover_fields) {
  ServerResponse r;
  std::string err;
  const std::string line =
      "{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\",\"player_count\":2,\"max_players\":8,"
      "\"in_game\":true,\"features\":[\"rejoin\",\"takeover\"],\"com_seats\":5}]}}";
  CHECK(parse_response(line, r, &err));
  CHECK(r.rooms.size() == 1);
  if (r.rooms.size() != 1) return;
  CHECK(r.rooms[0].supports_takeover());
  CHECK(r.rooms[0].com_seats && *r.rooms[0].com_seats == 5);
  CHECK_EQ(to_json_line(r), line);   // read and written byte for byte
  // lenient: a malformed count reads as absent; no feature = no takeover
  ServerResponse b;
  CHECK(parse_response("{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\",\"player_count\":2,"
                       "\"max_players\":8,\"in_game\":true,\"com_seats\":\"x\"}]}}", b, &err));
  CHECK(b.rooms.size() == 1 && !b.rooms[0].supports_takeover() && !b.rooms[0].com_seats);
  // the room's takers: waiting (no aid) and playing seat 3; a malformed entry is skipped
  ServerResponse s;
  const std::string st =
      "{\"RoomState\":{\"room\":{\"room_id\":\"A\",\"room_name\":\"a\",\"max_players\":8,\"in_game\":true,\"players\":[],\"chat\":[],"
      "\"takers\":[{\"name\":\"Yeni\"},{\"name\":\"Ece\",\"aid\":3,\"done\":true},{\"aid\":2}]}}}";
  CHECK(parse_response(st, s, &err));
  CHECK(s.room.takers && s.room.takers->size() == 2);
  if (s.room.takers && s.room.takers->size() == 2) {
    CHECK((*s.room.takers)[0].name == "Yeni" && !(*s.room.takers)[0].aid && !(*s.room.takers)[0].done);
    CHECK((*s.room.takers)[1].aid && *(*s.room.takers)[1].aid == 3 && (*s.room.takers)[1].done);
  }
  // [3.6 A-YERINE-GEC H-120] the relay's round trip of a newcomer's session (rtt_ms after done), written back byte for byte;
  // a zero, negative, huge or non-number round trip reads as absent
  ServerResponse t;
  const std::string tt =
      "{\"RoomState\":{\"room\":{\"room_id\":\"A\",\"room_name\":\"a\",\"max_players\":8,\"in_game\":true,\"players\":[],\"chat\":[],"
      "\"takers\":[{\"name\":\"Ece\",\"aid\":3,\"done\":true,\"rtt_ms\":37},{\"name\":\"A\",\"rtt_ms\":0},{\"name\":\"B\",\"rtt_ms\":-4},"
      "{\"name\":\"C\",\"rtt_ms\":70000},{\"name\":\"D\",\"rtt_ms\":\"x\"}]}}}";
  CHECK(parse_response(tt, t, &err));
  CHECK(t.room.takers && t.room.takers->size() == 5);
  if (t.room.takers && t.room.takers->size() == 5) {
    CHECK((*t.room.takers)[0].rtt_ms && *(*t.room.takers)[0].rtt_ms == 37);
    for (size_t i = 1; i < 5; ++i) CHECK(!(*t.room.takers)[i].rtt_ms);
    CHECK(to_json_line(t).find("\"done\":true,\"rtt_ms\":37}") != std::string::npos);
  }
}

TEST(bot1_requests_carry_take_and_com_only_when_set) {
  ClientRequest c;
  c.kind = ClientRequest::Kind::JoinRoom;
  c.room_id = "A";
  c.player_name = "p";
  const std::string plain = to_json_line(c);
  CHECK(plain.find("take") == std::string::npos);
  c.take = true;
  const std::string with = to_json_line(c);
  CHECK(with.find(",\"take\":true}") != std::string::npos);
  ClientRequest back;
  std::string err;
  CHECK(parse_request(with, back, &err) && back.take);
  ClientRequest p;
  p.kind = ClientRequest::Kind::PollRoom;
  p.room_id = "A";
  CHECK(to_json_line(p).find("com") == std::string::npos);
  p.com = 0xFC;
  CHECK(to_json_line(p).find(",\"com\":252") != std::string::npos);
  ClientRequest pb;
  CHECK(parse_request(to_json_line(p), pb, &err) && pb.com && *pb.com == 0xFC);
}
