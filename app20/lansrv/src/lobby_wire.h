// app20/lansrv/src/lobby_wire.h -- the lobby's JSON lines (ruling 69 F4; docs/V3_LANSRV.md commit 4).
//
// Requests and responses go through app20/app/lobby_proto.cpp (serde's shapes, byte-identical, checked against
// the Rust golden lines by the app's own test_lobby_compat), reused read-only. The F2 fields below are handled here,
// only when present, so every other line is untouched. (Stage 3 commit 1, c1f1ec6, taught lobby_proto.cpp the same
// fields for the app; this server never fills the app's new ServerResponse fields and ignores parse_request's caps /
// rehome_of, so nothing is written twice: V3_LANHOST.md, finding LH-M1, a later clean-up may use the app's fields.)
//   * request: "caps" (CreateRoom/JoinRoom) and "rehome_of" (CreateRoom) of F2 (proto/lobby.rs request_ext; caps
//     with a field of the wrong type read as absent, as serde's SeatCaps);
//   * response (rooms with host migration only, stage 2's ServerResponseExt): "caps" on players with caps,
//     "match" after a room state's "chat", "rehome_of" after a room summary's "features", and an Error's "code"
//     ("ROOM_MOVED"), each appended last in its object as serde's flattened extensions are.
#pragma once

#include <string>

#include "lobby.h"

namespace lansrv {

// One request line (without the trailing newline). false: not UTF-8, not JSON or not a request ("Gecersiz istek.").
bool parse_lobby_request(const std::string& line, LobbyRequest* out);
// The response line without the newline.
std::string lobby_response_line(const LobbyResponse& r);

}  // namespace lansrv
