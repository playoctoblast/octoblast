// app20/spect/lobby_spect.h -- the client side of the lobby's spectator lines (SEY-7; docs/v35/SEY-7.md,
// docs/v31/SEY_PROTOCOL.md §4).
//
// What it is: the typed requests SpectateRoom / PollSpectate / LeaveSpectate, the answer Spectating, the extension
// fields of the room list (`features` "spectate", `watch`, `spectators`, `spectators_max`, `match_age_s`) and of a room's
// detail (`spectators`, `spectator_count`), the `watch` / `engine` request extensions of CreateRoom / JoinRoom /
// StartGame, and the `Error.code` of the SPECT_* refusals. It reads and writes the exact lines of
// net/blt2-net/tests/golden/lobby_spect.txt (serde's field order; `launch` written as null, the optional fields omitted).
//
// Where it lives: standalone, like app20/spect/splr.*: outside the room identity inputs (app20/cmake/blt2_app.cmake
// hashes app20/{session,host,app} only), so SEY-7 leaves the static identity where it was. It uses app/json.h (std only)
// read-only. SEY-8 folds it into app/lobby_proto.cpp and app_api.h's ClientRequest / ServerResponse (an identity-input
// change of its own, in the 3.5 batch); until then nothing in the apps calls it, so a 3.1 line is written and read by
// the existing codec exactly as before.
//
// Reading follows serde and lobby_proto.cpp: unknown fields are ignored, a missing required field is an error, a
// malformed OPTIONAL extension field reads as absent and never fails the whole line.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "app/json.h"

namespace blt2::spect::lobby {

// ---- constants (proto/lobby.rs) ----
inline constexpr const char* kFeatureSpectate = "spectate";
inline constexpr const char* kSpectOff = "SPECT_OFF";
inline constexpr const char* kSpectBuild = "SPECT_BUILD";
inline constexpr const char* kSpectFull = "SPECT_FULL";
inline constexpr const char* kSpectServerFull = "SPECT_SERVER_FULL";
inline constexpr const char* kSpectNotFound = "SPECT_NOT_FOUND";
inline constexpr int kSpectPerRoom = 8;

// A watch identity is 64 lower-case hex digits; watch8 is its first 16.
bool watch_valid(const std::string& w);
// "jit-a64" | "interp" | "jit-x64"
bool engine_valid(const std::string& e);

// ---- the three requests ----
struct SpectRequest {
  enum class Kind { Spectate, Poll, Leave };
  Kind kind = Kind::Spectate;
  std::string room_id;
  // SpectateRoom
  std::string player_name;
  std::optional<std::string> client_build;
  std::optional<uint32_t> net_proto;
  std::string watch;  // 64 hex
  std::string mode;   // "now" | "next"
  // PollSpectate / LeaveSpectate
  int spect = 0;  // 0..7
  std::string spect_token;
};
// false (with `err`) when `line` is not one of the three spectator requests or is malformed.
bool parse_spect_request(const std::string& line, SpectRequest& out, std::string* err);
std::string to_json_line(const SpectRequest& r);  // no trailing newline

// ---- the answer ----
struct SpectPlayer {
  std::string name;
  std::optional<int> aid;
};
struct SpectView {
  std::string room_name;
  bool in_game = false;
  std::vector<SpectPlayer> players;
  int spectators = 0;
  int spectators_max = 0;
  std::string state;  // "waiting" | "ticket" | "unwatchable"
  std::optional<uint32_t> match_age_s;
  bool points = false;   // [G-SUNUCU-NOKTA] SeedHost's answer only: the server keeps round points (absent = false)
  // [3.7 M-PARTI2] the room's turbo bomb (RoomLcap.turbo: DS frames pressed = released, 1..4; after points), so a returning player and
  // a newcomer for a seat follow the room's rule. Absent = off (or a server before 3.7); read leniently
  std::optional<uint32_t> turbo;
  // [3.7 X-GIRIS H-222] the room's "Yetişme payı" (RoomLcap.cush: 0 | 1 | 2 | 4; after turbo) for a player without a lobby seat.
  // Absent = "Oyuncu" (or a server before 3.7); read leniently
  std::optional<uint32_t> cush;
};
struct SpectLaunch {
  std::optional<std::string> relay_addr;  // absent = the lobby's host, same port
  std::string ticket;                      // b2t1.<32 hex>.<64 hex>
  uint32_t relay_room = 0;
};
struct Spectating {
  std::string room_id;
  int spect = 0;
  std::string spect_token;
  SpectView view;
  std::optional<SpectLaunch> launch;  // written as null while absent
};
// false when `line` is not a Spectating answer (any other answer, an Error) or is malformed (a bad ticket text, a spect
// index above 7, a missing required field).
bool parse_spectating(const std::string& line, Spectating& out, std::string* err);
std::string to_json_line(const Spectating& s);

// ---- Error.code ----
// `{"Error":{"message":..,"code":..}}`: true when the line is an Error; `code` is empty without one.
bool parse_error(const std::string& line, std::string* message, std::string* code);

// ---- the room list ----
struct ListExt {
  bool spectate = false;  // `features` carries "spectate": the app shows "Izle"
  std::optional<std::string> watch;       // watch8, 16 hex
  std::optional<int> spectators;
  std::optional<int> spectators_max;
  std::optional<uint32_t> match_age_s;
};
// One entry per room of a RoomList line, in order; false when `line` is not a RoomList. A 3.0 / 3.1 line gives
// default entries (spectate false, nothing set).
bool parse_list_ext(const std::string& line, std::vector<ListExt>& out);
// The fields of one room object: read (never fails) and write (appends watch, spectators, spectators_max, match_age_s
// after the existing keys; `features` gets "spectate" appended when `x.spectate` and it is not there yet).
ListExt read_list_ext(const blt2::app::json::Value& room);
void write_list_ext(blt2::app::json::Value& room, const ListExt& x);
// Removes the five spectator fields from a room object (the 3.1 view of it).
void strip_list_ext(blt2::app::json::Value& room);

// ---- a room's detail (JoinedRoom.room, RoomState.room) ----
struct DetailExt {
  std::optional<std::vector<std::string>> spectators;  // names; outside a match of a watchable room
  std::optional<int> spectator_count;
};
DetailExt read_detail_ext(const blt2::app::json::Value& room);
// appends `spectators`, `spectator_count` (in that order) at the end of the room object
void write_detail_ext(blt2::app::json::Value& room, const DetailExt& x);
void strip_detail_ext(blt2::app::json::Value& room);
// The room object of a JoinedRoom / RoomState line (null when it is neither).
const blt2::app::json::Value* detail_room(const blt2::app::json::Value& line);
blt2::app::json::Value* detail_room(blt2::app::json::Value& line);

// ---- request extensions of CreateRoom / JoinRoom (`watch`) and StartGame (`engine`) ----
// A malformed value reads as absent.
std::optional<std::string> request_watch(const std::string& line);
std::optional<std::string> request_engine(const std::string& line);
// `line` (a request line without the field) with the field appended at the end of the variant's object, as
// proto/lobby.rs request_line does; `line` unchanged when it is not of that variant or the value is malformed.
std::string with_watch(const std::string& line, const std::string& watch);
std::string with_engine(const std::string& line, const std::string& engine);

}  // namespace blt2::spect::lobby
