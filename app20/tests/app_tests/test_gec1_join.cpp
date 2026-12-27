// [GEC-1] a newcomer joins an EMPTY seat of a running match at a round start (docs/v35/GEC-1.md): the seat rule every
// station runs (session/gec_seats.h: empty seats, none in a team match), the app's lobby lines (RoomSummary free_seats,
// PollRoom free), the lines without them byte for byte, the approved texts (owner, 24 Nov 2026).
#include <array>
#include <cstdint>

#include "app/app_api.h"
#include "app/strings.h"
#include "session/gec_seats.h"
#include "test_main.h"

using namespace blt2;
using namespace blt2::app;

namespace {
struct Ram {
  std::array<uint8_t, 17> kinds{};   // 0x0210E0AC.. (8) then teams at +9: 0x0210E0B5..
  Ram() {
    for (int s = 0; s < 8; ++s) kinds[9 + s] = 4;   // no team
  }
  uint8_t operator()(uint32_t a) const {
    if (a >= 0x0210E0ACu && a < 0x0210E0ACu + 17u) return kinds[a - 0x0210E0ACu];
    return 0;
  }
  void kind(int s, uint8_t k) { kinds[s] = k; }
  void team(int s, uint8_t t) { kinds[9 + s] = t; }
};
}  // namespace

TEST(gec1_empty_seats_and_the_team_rule) {
  using session::gec::free_seats;
  using session::gec::team_match;
  Ram r;
  r.kind(0, 1);
  r.kind(1, 1);
  CHECK(!team_match(r));
  CHECK_EQ(int(free_seats(r, 0x03)), 0xFC);   // seats 2..7 empty
  r.kind(2, 5);
  r.kind(3, 4);
  CHECK_EQ(int(free_seats(r, 0x03)), 0xF0);   // the computer seats are not empty
  CHECK_EQ(int(free_seats(r, 0x13)), 0xE0);   // a member is never free (a joined seat before its kind changed)
  // a team match: no empty seat is offered or taken
  r.team(0, 0);
  r.team(1, 1);
  CHECK(team_match(r));
  CHECK_EQ(int(free_seats(r, 0x03)), 0);
  // an empty seat's own team byte does not make a team match; only present seats count
  Ram e;
  e.kind(0, 1);
  e.kind(1, 1);
  e.team(5, 2);
  CHECK(!team_match(e));
  CHECK_EQ(int(free_seats(e, 0x03)), 0xFC);
  // not the game's table (another screen's bytes): no team mode
  Ram g;
  g.kind(0, 9);
  g.team(1, 0);
  CHECK(!team_match(g));
}

TEST(gec1_room_list_free_seats_and_poll_free) {
  ServerResponse r;
  std::string err;
  const std::string line =
      "{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\",\"player_count\":2,\"max_players\":8,"
      "\"in_game\":true,\"features\":[\"rejoin\",\"takeover\"],\"com_seats\":2,\"free_seats\":4}]}}";
  CHECK(parse_response(line, r, &err));
  CHECK(r.rooms.size() == 1);
  if (r.rooms.size() != 1) return;
  CHECK(r.rooms[0].supports_takeover());
  CHECK(r.rooms[0].free_seats && *r.rooms[0].free_seats == 4);
  CHECK(r.rooms[0].com_seats && *r.rooms[0].com_seats == 2);
  CHECK_EQ(to_json_line(r), line);   // read and written byte for byte
  ServerResponse b;
  CHECK(parse_response("{\"RoomList\":{\"rooms\":[{\"room_id\":\"A\",\"room_name\":\"a\",\"host_name\":\"h\",\"player_count\":2,"
                       "\"max_players\":8,\"in_game\":true,\"free_seats\":9}]}}", b, &err));
  CHECK(b.rooms.size() == 1 && !b.rooms[0].free_seats);   // lenient: out of range reads as absent
  ClientRequest p;
  p.kind = ClientRequest::Kind::PollRoom;
  p.room_id = "A";
  p.com = 0x0C;
  const std::string bot1 = to_json_line(p);
  CHECK(bot1.find("free") == std::string::npos);   // no free = BOT-1's line
  p.free = 0xF0;
  const std::string with = to_json_line(p);
  CHECK(with.find(",\"com\":12,\"free\":240}") != std::string::npos);
  ClientRequest pb;
  CHECK(parse_request(with, pb, &err) && pb.free && *pb.free == 0xF0 && pb.com && *pb.com == 0x0C);
}

TEST(gec1_texts_are_the_approved_ones) {
  CHECK_EQ(std::string(str::take_button().tr), std::string("Katıl"));
  CHECK_EQ(std::string(str::take_button().en), std::string("Join"));
  CHECK_EQ(std::string(str::join_row_seats(3).tr), std::string(" \xC2\xB7 3 boş yer"));
  CHECK_EQ(std::string(str::join_row_seats(1).en), std::string(" \xC2\xB7 1 free seat"));
  CHECK_EQ(std::string(str::join_row_seats(2).en), std::string(" \xC2\xB7 2 free seats"));
  CHECK_EQ(std::string(str::join_impossible_none().tr), std::string("Bu oyunda boş yer kalmadı."));
  CHECK_EQ(std::string(str::join_impossible_none().en), std::string("No free seat is left in this game."));
  CHECK_EQ(std::string(str::join_room_line("Ali", 3).tr), std::string("Ali, 3. bombacı olarak oyuna katıldı."));
  CHECK_EQ(std::string(str::join_room_line("Ali", 3).en), std::string("Ali joined the game as bomber 3."));
  CHECK_EQ(std::string(str::take_wait_seat(3).tr), std::string("Tur bitince 3. bombacı senin."));
}
