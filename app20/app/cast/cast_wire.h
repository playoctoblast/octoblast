// app20/app/cast/cast_wire.h -- [3.7 P-LANCAST] the client's wire code for watching a LAN room over the internet (owner ruling 354;
// docs/v37/P-LANCAST.md; byte-exact lines net/blt2-net/tests/golden/lobby_cast.txt, written by the Rust server's types).
//
// Pure functions, std + app/json.h + app/events/event_wire.h (the server's text cleaning) only, no platform API: every client builds it.
//   * CastHost goes to the room's own LAN server (only when the room state carries `cast_ok`): the owner turns the cast on / off;
//   * CastOpen / CastPoll / CastClose / ListCasts go to the internet server (only when its RoomList carries `cast_rooms`).
// Every field of a server answer is hostile here: names are cleaned again on arrival, counts are bounded before anything is
// allocated, numbers are range-checked.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace blt2::app::cast {

constexpr size_t kPlayersMax = 8;     // names a cast room carries (lobby_cast.rs CAST_PLAYERS_MAX)
constexpr size_t kRoomsMax = 64;      // cast rooms read from a CastList (the server's default max_rooms); more rows are not read (P-CILA LIST-CAP)
constexpr double kPollEveryS = 1.0;   // the host's CastPoll (the server closes a room after 30 s of silence)

std::string cast_host_line(const std::string& room_id, int slot, const std::optional<std::string>& player_token,
                           const std::string& watch, bool on);
std::string cast_open_line(const std::string& room_name, const std::string& host_name, const std::vector<std::string>& players,
                           const std::string& watch, const std::string& engine);
std::string cast_poll_line(const std::string& room_id, const std::string& cast_token, const std::vector<std::string>& players,
                           bool in_game, uint32_t match_n, const std::optional<std::string>& watch,
                           const std::optional<std::string>& engine);
std::string cast_close_line(const std::string& room_id, const std::string& cast_token);
std::string list_casts_line();

// CastState: the cast room, its token, its watchers, and while the LAN match runs the source's ticket for the match's relay room
struct Launch {
  std::optional<std::string> relay_addr;
  std::string ticket;
  uint32_t relay_room = 0;
};
struct State {
  std::string room_id, cast_token;
  bool in_game = false;
  int watchers = 0;
  std::optional<Launch> launch;
};
bool parse_state(const std::string& line, State* out);

// one row of CastList (the internet list's "LAN" rows: watch only)
struct Summary {
  std::string room_id, room_name, host_name;
  std::vector<std::string> players;
  bool in_game = false;
  std::string watch;   // watch8: 16 hex (the app greys "İzle" out unless it is its own)
  int spectators = 0, spectators_max = 8;
  std::optional<uint32_t> match_age_s;
};
bool parse_list(const std::string& line, std::vector<Summary>* out);

// the CAST_* codes (an Error's `code`)
constexpr const char* kOff = "CAST_OFF";
constexpr const char* kFull = "CAST_FULL";
constexpr const char* kBad = "CAST_BAD";
constexpr const char* kNotFound = "CAST_NOT_FOUND";
constexpr const char* kNotHost = "CAST_NOT_HOST";

}  // namespace blt2::app::cast
