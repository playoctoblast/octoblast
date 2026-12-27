//! Lobby JSON-lines protocol (TCP 26700).
//!
//! Wire-compatible with the launcher's current `launcher/src/protocol.rs`:
//! same type names, variant names and field names. Every addition is an
//! `Option` with `#[serde(default)]`, so requests from today's launcher
//! parse here, and responses from here parse in today's launcher (serde
//! ignores unknown fields). `tests/lobby_compat.rs` compiles the launcher's
//! own protocol.rs and checks both directions.
//!
//! V22 online party (docs/V22_PARTY_NET.md): `SetLocalPlayers` puts a
//! device's local players 2..8 into its room as virtual players. Responses
//! carry three new optional fields: `LobbyPlayer.owner_slot`,
//! `RoomSummary.features` and `LaunchInstruction.party`. The structs above
//! keep their shape (code built against them, the launcher among it, keeps
//! compiling); the server writes [`ServerResponseExt`], the same response
//! with those fields flattened in at the end, byte-identical to
//! [`ServerResponse`] while none is set.
//!
//! V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2; stage 2): optional
//! extension fields again, so neither the request nor the response types
//! change shape (the launcher keeps compiling against them):
//! - requests: `CreateRoom` / `JoinRoom` may carry `caps` ([`SeatCaps`]) and
//!   `CreateRoom` `rehome_of` (a LAN re-home tag) inside the variant object,
//!   after the existing fields; the server reads them with [`request_ext`]
//!   and a client writes them with [`request_line`];
//! - responses ([`ServerResponseExt`], only for rooms with host migration):
//!   `RoomSummaryExt.features` lists `"hostmig"` and `rehome_of`;
//!   `LobbyPlayerExt.caps`; `RoomDetailExt.match` ([`MatchInfo`]) while a
//!   match runs; `Error.code` = [`ERROR_ROOM_MOVED`] for a room the server
//!   closed after its own suspension.
//!
//! v3.1 NAME-SEAT: `LobbyPlayerExt.aid` (after `caps`), in every room while a
//! match runs, once the relay has seated the player: its DS aid, i.e. which
//! bomber (colour, HUD seat) it plays. The aids follow the order in which the
//! stations associated, not the lobby slots. An older app ignores the field;
//! an app on an older server sees none and keeps aid = slot. No NET_PROTO
//! change.
//!
//! v3.1 B9: `LobbyPlayerExt.slow` (after `aid`), 1 or 2 while the relay
//! judges that the player slows the room (`blt2-server --slow-mark on`),
//! while a match runs. Additive like `aid`: older apps ignore it, an app on an
//! older server sees none. No NET_PROTO change.
//!
//! v3.1 B13 Oluler Bahsi (docs/v31/w1_BAHIS.md): a player who is dead in the
//! round picks who wins it. The picks travel through the lobby, not the relay
//! and not the chat (chat strips control characters, shows every line to a
//! 3.0 app, keeps 60 lines and rate-limits per player): a new request
//! [`ClientRequest::SetBet`] and one optional response field
//! `RoomDetailExt.bets` ([`BetWire`], while a match runs, only on a server
//! started with `--bets on`). The server stores and relays; each app computes
//! the result from its own emulated RAM and the points from the alive count it
//! saw at the pick. A 3.0 app ignores `bets`; a 3.1 app sends `SetBet` only to
//! a room whose state carries `bets` (an older server would take the unknown
//! request for garbage). No NET_PROTO change.
//!
//! v3.1 LCAP + B10 (PLAN §8.1 rulings 92, 93, 101; `crate::lcap`): the room
//! creator's key-delay ceiling and the ceiling recommendation, optional
//! fields again:
//! - requests: `CreateRoom.l_max` (the creator's ceiling in DS frames,
//!   2..=9 = 33..150 ms) and `PollRoom.ping_ms` (the app's own lobby round
//!   trip) after the variant's own fields ([`request_ext`] /
//!   [`request_line`]); a new request [`ClientRequest::SetRoomOptions`]
//!   (the owner changes the ceiling until the match starts), sent only to a
//!   room whose state carries `lcap` (an older server takes an unknown
//!   request for garbage);
//! - responses, only for rooms created with `l_max` on a server with the
//!   feature: `RoomSummaryExt.l_max` (the ceiling in force, for the room
//!   list) and `RoomDetailExt.lcap` ([`RoomLcap`]: the ceiling, the server's
//!   own bound, the live recommendation from the members' round trips, the
//!   last match's summary [`MatchLcap`]). A 3.0 app ignores them; a 3.1 app
//!   on an older server sees no `lcap` and keeps the fixed 83 ms.

//!
//! 3.5 VI-1 "X odadan çıktı" (docs/v35/VI-1.md): a deliberate leave told apart from a lost connection, two optional response
//! fields: `LobbyPlayerExt.gone_why` ("left", only with `net_state` "gone": the player's relay session ended with its own BYE)
//! and `RoomDetailExt.departed` (the newest <= 4 departures `{n, name, why}`, why "left" | "lost"). Absent = nothing to say, so a
//! room without a departure is byte-identical to a server before VI-1; an older app ignores both; an app on an older server sees
//! neither and keeps "koptu". No request changes, no NET_PROTO change.
//!
//! 3.5 SEY-7 spectators (docs/v35/SEY-7.md, docs/v31/SEY_PROTOCOL.md §4), all optional / additive:
//! - requests: [`ClientRequest::SpectateRoom`], [`ClientRequest::PollSpectate`], [`ClientRequest::LeaveSpectate`]
//!   (sent only to a room whose list entry carries the feature `"spectate"`; an older server would take them for
//!   garbage); `CreateRoom` / `JoinRoom` may carry `watch` (64 hex) and `StartGame` `engine` after the variant's own
//!   fields ([`request_ext`] / [`request_line`]);
//! - responses: [`ServerResponse::Spectating`] answers only those requests; `RoomSummaryExt.watch` / `spectators` /
//!   `spectators_max` / `match_age_s` and `features` += `"spectate"` for a watchable room; `RoomDetailExt.spectators` /
//!   `spectator_count`; `Error.code` = one of the `SPECT_*` codes.
//! Spectators are never in `players`. Every 3.0 / 3.1 line is byte-identical.
//!
//! 3.5 REJOIN-1 (docs/v35/REJOIN-1.md), additive again, only on a server started with `--rejoin on` (with
//! `--spectate on`) and only for a watchable match:
//! - responses: `LaunchInstructionExt.rejoin` (the player's own return key for this match, in its own launch only);
//!   `features` += `"rejoin"` for such a room; `ServerResponseExt::Spectating.rejoin` ([`RejoinInfo`]) in the answers
//!   of a returning station's registration; `Error.code` = one of the `REJOIN_*` codes;
//! - requests: [`ClientRequest::RejoinRoom`] (sent only by an app that holds a return key from such a launch).
//! Every 3.0 / 3.1 / SEY line is byte-identical.
//!
//! 3.6 D-KUCUK (H-341), additive again, only on a server started with `--bets on` (with `--rejoin on`): a returning station has
//! no lobby seat, so the answers of its registration carry the match's picks and the players' lobby slots
//! (`ServerResponseExt::Spectating.bets`, [`RejoinBets`]), and its `SetBet` is taken with the registration's `spect_token` as
//! `player_token` for its own seat (the answer is then Spectating, not RoomState). Every other line is byte-identical.

//!
//! 3.5 SEC-8 private rooms and the host kick (docs/v35/SEC-8.md, ruling 166), additive again:
//! - requests: `CreateRoom.private` (true) makes a private room; `JoinRoom.code` and `SpectateRoom.code` carry the join code
//!   (after the variant's own fields, [`request_ext`] / [`request_line`]); a new request [`ClientRequest::KickPlayer`]
//!   (the host removes a seat);
//! - responses: `RoomSummaryExt.private` (true; the room's name and host name are hidden in the list) and
//!   `RoomDetailExt.join_code` (the code, only in the answers of the room's current host, inside the B2L/3 channel);
//!   `Error.code` = [`ROOM_CODE`] / [`ROOM_CODE_RATE`] / [`KICKED`] (ODA-AT: [`KICK_BANNED`]); `Departed.why` may be `"kicked"`.
//! A public room, and every line of a room that is not private, is byte-identical to a server before SEC-8.
//!
//! 3.5 ODA-YETKI (docs/v35/ODA-YETKI.md, rulings 213 and 214), additive again, only on a dedicated server with
//! `--owner-ops on` (the default in `--mode dedicated`; never in LAN mode):
//! - requests: [`ClientRequest::CloseRoom`] (the room's owner closes the room: every member gets the closed-room answer)
//!   and [`ClientRequest::TransferHost`] (the owner hands the room to the seat `target`, outside a match); sent only to a
//!   room whose state carries `owner_ops` (an older server, or one with the feature off, takes them for garbage);
//! - responses: `RoomSummaryExt.features` += [`FEATURE_OWNER_OPS`] and `RoomDetailExt.owner_ops` (true) for every room of
//!   such a server. A server with the feature off writes every line byte for byte as before.
//!
//! 3.5 SURUM-BILDIRIM (docs/v35/SURUM-BILDIRIM.md, ruling 265), additive again, only on a dedicated server whose operator set
//! `--latest-version` / `--latest-build` (and optionally `--latest-download`): `ServerResponseExt::RoomList.latest`
//! ([`LatestVersion`]) after `rooms`. Unset, or a LAN server: every line byte for byte as before. No request changes.
//!
//! 3.6 C-PAY-ODA (docs/v36/C-PAY-ODA.md, owner 7 Dec 2026), the room's "Yetişme payı" (the late-fill catch-up's cushion
//! maximum, Gelişmiş's personal setting), additive again and only for an LCAP room:
//! - requests: `CreateRoom.cush` (after `speed`) and `SetRoomOptions.cush` (after `l_max`): 0 | 1 | 2 | 4 = every member
//!   uses that maximum, [`CUSH_PLAYER`] = "Oyuncu" (every member its own setting); any other value reads as absent
//!   (CreateRoom: "Oyuncu"; SetRoomOptions: unchanged);
//! - responses: `RoomLcap.cush` (after `last`): the room's number; absent = "Oyuncu". A room left at "Oyuncu" (the
//!   default) is byte-identical to a server before C-PAY-ODA; an older app ignores the field and keeps its own setting;
//!   an app on an older server sees no `cush` and keeps its own setting too.
//!
//! 3.6 TURBO-BOMBA (docs/v36/TURBO-BOMBA.md, 3 Dec 2026: a lobby setting switches it), the room's turbo bomb
//! key (a device key that presses and releases the DS A button while held; input only, the game is not patched),
//! additive again and only for an LCAP room:
//! - requests: `CreateRoom.turbo` (after `cush`) and `SetRoomOptions.turbo` (after `cush`): 0 = off, 1..=4 = on with
//!   that many DS frames pressed and as many released ([`turbo_choice`]); any other value reads as absent (CreateRoom:
//!   off; SetRoomOptions: unchanged);
//! - responses: `RoomLcap.turbo` (after `cush`): the room's 1..=4; absent = off. A room with turbo off (the default) is
//!   byte-identical to a server before TURBO-BOMBA; an app on an older server sees no `turbo` and keeps its turbo key
//!   off; an older app ignores the field (it has no turbo key).

//!
//! 3.7 W-LIDER (docs/v37/W-LIDER.md, rulings 328-331): the server-wide leaderboard ("Liderlik tablosu"), additive again, only on a
//! dedicated server started with `--stats on`:
//! - requests: `CreateRoom` / `JoinRoom` may carry `dev` (the installation's random statistics key, 32 hex; the server keeps only a
//!   hash of it), `dlabel` (the device label, e.g. "macOS", "Redmi A1") and `stats` (the player's "İstatistiklere gir" toggle) after
//!   the variant's own fields ([`request_ext`] / [`request_line`]); new requests [`ClientRequest::StatsReport`] (a station's
//!   scorecard of a finished game, seat numbers only; sent only to a room whose state carries `stats`), [`ClientRequest::StatsList`]
//!   and [`ClientRequest::StatsMine`] (the leaderboard page; an older server answers "Gecersiz istek." without a code);
//! - responses: `RoomSummaryExt.features` += [`FEATURE_STATS`] and `RoomDetailExt.stats` (true) for every room of such a server;
//!   [`ServerResponse::StatsTable`] and [`ServerResponse::StatsDone`]; `Error.code` = one of the `STATS_*` codes.
//! A game counts only when a majority of the match's stations (at least two, more than half) sent the same scorecard
//! (`crate::lobby_stats`). A server without the feature writes every line byte for byte as before.

use serde::{Deserialize, Serialize};

pub const DEFAULT_LOBBY_PORT: u16 = 26700;
pub const BASE_GAME_UDP_PORT: u16 = 26710;
pub const DISCOVERY_MAGIC: &str = "BLT2_DISCOVER_V1";
pub const DISCOVERY_MAGIC_V2: &str = "BLT2_DISCOVER_V2";
/// Network protocol generation advertised by this server.
pub const NET_PROTO: u32 = 2;
/// V3-HOSTMIG F2: the feature name of a room with host migration
/// (`RoomSummaryExt.features`).
pub const FEATURE_HOSTMIG: &str = "hostmig";
/// V3-HOSTMIG F2: `Error.code` of a room the server closed after its own
/// loop was suspended for >= t_drop (a sleeping laptop, a suspended
/// Switch): the app re-homes at once (plan finding 8).
pub const ERROR_ROOM_MOVED: &str = "ROOM_MOVED";
/// SEY-7: the feature name of a watchable room (`RoomSummaryExt.features`).
pub const FEATURE_SPECTATE: &str = "spectate";
/// SEY-7: `Error.code` of the spectator requests (SEY_PROTOCOL §4.4).
pub const SPECT_OFF: &str = "SPECT_OFF";
pub const SPECT_BUILD: &str = "SPECT_BUILD";
pub const SPECT_FULL: &str = "SPECT_FULL";
pub const SPECT_SERVER_FULL: &str = "SPECT_SERVER_FULL";
pub const SPECT_NOT_FOUND: &str = "SPECT_NOT_FOUND";
/// REJOIN-1: the feature name of a room whose dropped players may return (`RoomSummaryExt.features`).
pub const FEATURE_REJOIN: &str = "rejoin";
/// BOT-1 (`docs/v35/BOT-1.md`): the feature name of a room whose running match has computer players' seats a newcomer
/// may take at the next round start (`RoomSummaryExt.features`; `com_seats` says how many).
pub const FEATURE_TAKEOVER: &str = "takeover";
/// 3.6 DURUM-ROLE: the feature name of a room whose running match's parent sends the round-start state (it registered
/// SeedHost): a newcomer may ask for it (`SpectateRoom mode "take"` with `seed`).
pub const FEATURE_SEED: &str = "seed";
/// BOT-1: `Error.code` of `SpectateRoom mode "take"`: the server or the room takes no newcomer for a computer seat (a
/// player's app without the feature, or the server's `--takeover off`); no computer seat is free.
pub const TAKE_OFF: &str = "TAKE_OFF";
pub const TAKE_NONE: &str = "TAKE_NONE";
/// REJOIN-1: `Error.code` of RejoinRoom: the server takes no returns; the match ended (or another one runs); the key
/// is not this seat's current key; the seat's player is live (not dropped).
pub const REJOIN_OFF: &str = "REJOIN_OFF";
pub const REJOIN_ENDED: &str = "REJOIN_ENDED";
pub const REJOIN_DENIED: &str = "REJOIN_DENIED";
pub const REJOIN_LIVE_SEAT: &str = "REJOIN_LIVE_SEAT";
/// 3.6 DURUM-ROLE (`blt2-server --seed on`; `docs/v36/DURUM-ROLE.md`): `Error.code` of SeedHost / SeedPoll / JoinAnswer and
/// of a `seed` SpectateRoom: the server has no state transfer; the request is not the running match's parent; the match
/// parent registered no uploader (nobody can send the state, so no newcomer is asked for); no newcomer of that index
/// waits for an answer.
pub const SEED_OFF: &str = "SEED_OFF";
pub const SEED_NOT_PARENT: &str = "SEED_NOT_PARENT";
pub const SEED_NO_HOST: &str = "SEED_NO_HOST";
pub const SEED_NOT_ASKED: &str = "SEED_NOT_ASKED";
/// 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`): `Error.code` of CastHost / CastOpen / CastPoll / CastClose: the server takes no
/// cast (a dedicated server without `--lan-cast on`, or a LAN server without the set store); the server or this address
/// has no room for another cast room; a field breaks a bound (watch, engine, names); no such cast room (or a wrong token);
/// CastHost from a seat that is not the room's owner.
pub const CAST_OFF: &str = "CAST_OFF";
pub const CAST_FULL: &str = "CAST_FULL";
pub const CAST_BAD: &str = "CAST_BAD";
pub const CAST_NOT_FOUND: &str = "CAST_NOT_FOUND";
pub const CAST_NOT_HOST: &str = "CAST_NOT_HOST";
/// B5-1 (3.5, `blt2-server --replays on`; docs/v35/B5_PROTOCOL.md): `Error.code` of ListReplays / GetReplay.
pub const REPLAY_OFF: &str = "REPLAY_OFF";
pub const REPLAY_NOT_FOUND: &str = "REPLAY_NOT_FOUND";
pub const REPLAY_BUSY: &str = "REPLAY_BUSY";
pub const REPLAY_BAD: &str = "REPLAY_BAD";
/// 3.7 P-YEREL (`blt2-server --replay-upload on`; B5_PROTOCOL §B.9): `Error.code` of ReplayUpBegin / ReplayUpPart. A server
/// before 3.7 does not know the requests (an app sends them only to a server whose ReplayList said `upload: true`).
/// UP_OFF: this server takes no uploads; UP_BAD: a field breaks a bound, a part is out of order or the hash differs;
/// UP_TOO_BIG: above the per-upload cap or the uploads' share; UP_LIMIT: too many uploads from this address (try later);
/// UP_BUSY: too many uploads running now; UP_INVALID: the file is not a match this server can store (structure, set
/// stream, too short, no setup block).
pub const REPLAY_UP_OFF: &str = "REPLAY_UP_OFF";
pub const REPLAY_UP_BAD: &str = "REPLAY_UP_BAD";
pub const REPLAY_UP_TOO_BIG: &str = "REPLAY_UP_TOO_BIG";
pub const REPLAY_UP_LIMIT: &str = "REPLAY_UP_LIMIT";
pub const REPLAY_UP_BUSY: &str = "REPLAY_UP_BUSY";
pub const REPLAY_UP_INVALID: &str = "REPLAY_UP_INVALID";
/// 3.7 Z-SUNUCU (`blt2-server --spiker`; docs/v37/SPIKER_PROTOCOL.md): `Error.code` of SpikerGet / SpikerWrite. A server without
/// the feature (every 3.6 server) does not know the requests: an app sends them only to a server whose ReplayList carries `spiker`.
/// OFF: this server writes no lines (now); BAD: a field breaks a bound; NOT_FOUND: the server does not hold that match; LIMIT: too
/// many requests from this address, or the day's / the month's cap is reached; BUSY: the writer is busy or down, try later.
pub const SPIKER_OFF: &str = "SPIKER_OFF";
pub const SPIKER_BAD: &str = "SPIKER_BAD";
pub const SPIKER_NOT_FOUND: &str = "SPIKER_NOT_FOUND";
pub const SPIKER_LIMIT: &str = "SPIKER_LIMIT";
pub const SPIKER_BUSY: &str = "SPIKER_BUSY";
/// 3.7 Z-SUNUCU: `SpikerState.state`: no lines yet (send the list), being written (ask again after `wait_ms`), tried and none came.
pub const SPIKER_NONE: &str = "none";
pub const SPIKER_WRITING: &str = "writing";
pub const SPIKER_FAILED: &str = "failed";
/// EVT-SRV (3.5, `blt2-server --events on`; docs/v35/EVT-SRV.md §3): `Error.code` of the event calendar requests.
pub const EVENT_OFF: &str = "EVENT_OFF";
pub const EVENT_BAD: &str = "EVENT_BAD";
pub const EVENT_TIME: &str = "EVENT_TIME";
pub const EVENT_NOT_FOUND: &str = "EVENT_NOT_FOUND";
pub const EVENT_DENIED: &str = "EVENT_DENIED";
pub const EVENT_FULL: &str = "EVENT_FULL";
pub const EVENT_ANSWERS_FULL: &str = "EVENT_ANSWERS_FULL";
pub const EVENT_LIMIT: &str = "EVENT_LIMIT";
pub const EVENT_BUSY: &str = "EVENT_BUSY";
/// 3.6 H-GUNLUK-YUKLE (`blt2-server --logs on`; docs/v36/H-GUNLUK-YUKLE.md): `Error.code` of LogBegin / LogPart. A server before
/// 3.6 does not know the requests: it answers "Gecersiz istek." WITHOUT a code (the app reads that as "this server does not take
/// logs"). LOG_OFF: this server takes none (the switch is off, or a LAN server); LOG_BAD: a field breaks a bound, the part is out of
/// order, or the hash does not match; LOG_TOO_BIG: the upload is above the per-upload cap; LOG_LIMIT: too many uploads from this
/// address or device (try again later); LOG_FULL: the server's disk quota is used up; LOG_BUSY: too many uploads running now.
pub const LOG_OFF: &str = "LOG_OFF";
pub const LOG_BAD: &str = "LOG_BAD";
pub const LOG_TOO_BIG: &str = "LOG_TOO_BIG";
pub const LOG_LIMIT: &str = "LOG_LIMIT";
pub const LOG_FULL: &str = "LOG_FULL";
pub const LOG_BUSY: &str = "LOG_BUSY";
/// 3.7 W-LIDER (`blt2-server --stats on`): `Error.code` of StatsReport / StatsList / StatsMine. STATS_OFF: this server keeps no
/// leaderboard (the switch is off, a LAN server); STATS_BAD: a field breaks a bound (never retried); STATS_LIMIT: too many requests
/// from this address (try later); STATS_BUSY: the store could not take the change now.
pub const STATS_OFF: &str = "STATS_OFF";
pub const STATS_BAD: &str = "STATS_BAD";
pub const STATS_LIMIT: &str = "STATS_LIMIT";
pub const STATS_BUSY: &str = "STATS_BUSY";
/// 3.7 W-LIDER: the feature name of a room whose server counts finished games into the leaderboard (`RoomSummaryExt.features`;
/// the room state says the same with `stats: true`).
pub const FEATURE_STATS: &str = "stats";
/// 3.7 W-LIDER: the per-seat numbers of a [`StatsResult`] seat, in this order (the karne's own tallies, `app20/session/karne_ram.*`,
/// plus the UI's Kâhin points): rounds won, kills, deaths, self-kills, kick / throw / combo kills, longest streak, kills from the
/// grave, items, bombs set, key-mode goals, key steals, Kumarbaz (Kâhin) points.
pub const STATS_SEAT_COLS: [&str; 14] =
    ["rounds", "kills", "deaths", "self", "kick", "throw", "combo", "streak", "grave", "items", "bombs", "goals", "steals", "kahin"];
/// 3.7 W-LIDER: the stored numbers of a leaderboard row ([`StatsRowWire::s`]), in this order: games, wins, then the seat columns
/// (the streak is the longest of any game, everything else a sum). `rate` (wins / games) and `kd` (kills / deaths) are computed.
pub const STATS_COLS: [&str; 16] = [
    "games", "wins", "rounds", "kills", "deaths", "self", "kick", "throw", "combo", "streak", "grave", "items", "bombs", "goals", "steals", "kahin",
];
/// 3.7 W-LIDER: the sort keys StatsList takes: every stored column plus the two computed ones; anything else = the default order
/// (wins, then win rate, then kills).
pub const STATS_SORTS: [&str; 18] = [
    "games", "wins", "rate", "rounds", "kills", "deaths", "kd", "self", "kick", "throw", "combo", "streak", "grave", "items", "bombs", "goals",
    "steals", "kahin",
];
/// 3.7 W-LIDER: a device's statistics key / a device label's bounds.
pub fn stats_key_valid(k: &str) -> bool {
    k.len() == 32 && k.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
pub const STATS_LABEL_MAX: usize = 24;
/// SEC-8: `Error.code` of a private room's join code: missing or wrong; too many wrong ones from one address (the
/// request is not even compared); the seat was removed by the host (also what the kicked player's own requests get).
pub const ROOM_CODE: &str = "ROOM_CODE";
pub const ROOM_CODE_RATE: &str = "ROOM_CODE_RATE";
pub const KICKED: &str = "KICKED";
/// ODA-AT (3.5, ruling 254): `Error.code` of the kick that banned the player from the room (the third kick of its address)
/// and of every later join of that address to that room. A KICKED player may join again.
pub const KICK_BANNED: &str = "KICK_BANNED";
/// HIZ-KAPI (3.5, ruling 200): `Error.code` of a dedicated-server room refused because the app's speed test did not pass (or was
/// not done): `CreateRoom` / `JoinRoom.speed` was not `true` and the server runs `--speed-gate on` (the default in dedicated mode).
pub const SPEED_GATE: &str = "SPEED_GATE";
/// ODA-YETKI (3.5): the feature name of a room whose owner may close it and hand it on (`RoomSummaryExt.features`; the room
/// state says the same with `owner_ops: true`).
pub const FEATURE_OWNER_OPS: &str = "owner_ops";
/// SEC-8: the room codes' alphabet (32 symbols: no 0, 1, I, O) and length (5 bits each = 30 bits).
pub const ROOM_CODE_ALPHABET: &[u8; 32] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
pub const ROOM_CODE_LEN: usize = 6;
/// SEY-7: the engines a StartGame may name (`engine`), index = the relay's `host_engine` byte.
pub const ENGINES: [&str; 3] = ["jit-a64", "interp", "jit-x64"];
/// SEY-7: a watch identity is 64 lower-case hex digits (SEY_PROTOCOL §3).
pub fn watch_valid(w: &str) -> bool {
    w.len() == 64 && w.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

/// V3-HOSTMIG F2: what a seat's device can do (`caps` of CreateRoom /
/// JoinRoom). A seat without caps is a legacy desktop ([`SeatCaps::legacy`]).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct SeatCaps {
    /// may be the parent (the WM host) of a match
    #[serde(default)]
    pub parent: bool,
    /// can run a LAN server (re-home successor)
    #[serde(default)]
    pub lan_server: bool,
    /// the port its LAN server would use
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub lan_port: Option<u16>,
    /// its app takes host migration (session side); a room uses host
    /// migration only when its creator says so (plan finding 2)
    #[serde(default)]
    pub hostmig: bool,
}

impl SeatCaps {
    /// A seat that sent no caps: a desktop app before stage 3.
    pub fn legacy() -> SeatCaps {
        SeatCaps { parent: true, lan_server: true, lan_port: None, hostmig: false }
    }
}

/// V3-HOSTMIG F2: the extension fields of one request line.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct RequestExt {
    pub caps: Option<SeatCaps>,
    pub rehome_of: Option<String>,
    /// v3.1 LCAP: `CreateRoom.l_max`, the creator's key-delay ceiling (DS
    /// frames; the lobby clamps it, `crate::lcap::clamp_pick`)
    pub l_max: Option<u32>,
    /// v3.1 B10: `PollRoom.ping_ms`, the app's own lobby round trip (ms)
    pub ping_ms: Option<u32>,
    /// SEY-7: `CreateRoom` / `JoinRoom.watch`, the seat's watch identity (64 hex; a malformed one reads as absent)
    pub watch: Option<String>,
    /// SEY-7: `StartGame.engine` (one of [`ENGINES`]; anything else reads as absent)
    pub engine: Option<String>,
    /// BOT-1 (`docs/v35/BOT-1.md`): `CreateRoom` / `JoinRoom.take` = true: the seat's app makes a computer player's seat
    /// a human one at a round start when the set stream asks for it (anything but `true` reads as absent)
    pub take: bool,
    /// BOT-1: `PollRoom.com`, the computer players' seats (aid bitmap) of the running match as the polling app's own game
    /// shows them (read from the match parent only)
    pub com: Option<u8>,
    /// REPLAY-SIMID (`docs/v35/REPLAY-SIMID.md`): `CreateRoom` / `JoinRoom.sim`, the seat's simulation watch identity (64 hex,
    /// after `take`; a malformed one reads as absent). A `--replays on` server keys the stored match of a parent that sent it by
    /// its first 16 hex (B5_PROTOCOL §B.8, key "sim8").
    pub sim: Option<String>,
    /// GEC-1 (`docs/v35/GEC-1.md`): `PollRoom.free`, the EMPTY seats (aid bitmap, player kind 0; none in a team match) of
    /// the running match as the polling app's own game shows them (read from the match parent only)
    pub free: Option<u8>,
    /// SEC-8: `CreateRoom.private` = true (anything but `true` reads as absent)
    pub private: bool,
    /// SEC-8: `JoinRoom.code` / `SpectateRoom.code`, the private room's join code (at most 32 characters; the lobby
    /// normalises and compares it)
    pub code: Option<String>,
    /// HIZ-KAPI (`docs/v35/HIZ-KAPI.md`): `CreateRoom` / `JoinRoom.speed`, the app's device speed verdict: `true` = passed the test
    /// (or a fixed-hardware console); `false` = failed or never ran. Absent (a 3.1 app) reads as `None`. NOT a security boundary: a
    /// modified app can send `true`; it keeps honest slow devices out of rooms they would spoil, nothing more.
    pub speed: Option<bool>,
    /// 3.6 C-PAY-ODA: `CreateRoom.cush`, the room's catch-up cushion choice ([`cush_choice`]: 0 | 1 | 2 | 4 or
    /// [`CUSH_PLAYER`]; anything else reads as absent = "Oyuncu")
    pub cush: Option<u32>,
    /// 3.6 TURBO-BOMBA: `CreateRoom.turbo`, the room's turbo bomb key ([`turbo_choice`]: 0 = off, 1..=4 = on; anything
    /// else reads as absent = off)
    pub turbo: Option<u32>,
    /// 3.6 DURUM-ROLE: `SpectateRoom.seed` / `RejoinRoom.seed` = true: the newcomer (or the returning player) wants the
    /// round-start state from the match parent (anything but `true` reads as absent). A server without `--seed on`
    /// ignores it.
    pub seed: bool,
    /// 3.7 W-LIDER: `CreateRoom` / `JoinRoom.dev` (32 lower-case hex: the installation's statistics key; a malformed one reads as
    /// absent), `dlabel` (the device label, at most [`STATS_LABEL_MAX`] characters after cleaning) and `stats` (the player's
    /// "İstatistiklere gir" toggle; anything but a bool reads as absent = off)
    pub dev: Option<String>,
    pub dlabel: Option<String>,
    pub stats: Option<bool>,
    /// 3.7 N-DONUS: `LeaveSpectate.end`, why the app ends its view or return ([`end_code`]: at most [`END_CODE_MAX`] characters
    /// of `a-z 0-9 _ @`; anything else reads as absent). The event log only (`spect_leave`); a 3.6 server ignores it.
    pub end: Option<String>,
}

/// 3.7 N-DONUS: the longest `LeaveSpectate.end`.
pub const END_CODE_MAX: usize = 40;

/// 3.7 N-DONUS: a requested `LeaveSpectate.end`: 1..=[`END_CODE_MAX`] characters of `a-z 0-9 _ @`, else None (malformed = absent).
pub fn end_code(v: Option<&str>) -> Option<String> {
    v.filter(|e| !e.is_empty() && e.len() <= END_CODE_MAX && e.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'@'))
        .map(|e| e.to_string())
}

/// 3.6 C-PAY-ODA: the wire value of "Oyuncu" (every member uses its own Gelişmiş "Yetişme payı") in `CreateRoom.cush` /
/// `SetRoomOptions.cush`. Responses never carry it: there "Oyuncu" is an absent `RoomLcap.cush`.
pub const CUSH_PLAYER: u32 = 255;

/// 3.6 C-PAY-ODA: a requested `cush`: one of 0, 1, 2, 4 or [`CUSH_PLAYER`], else None (malformed = absent).
pub fn cush_choice(v: Option<u32>) -> Option<u32> {
    v.filter(|c| matches!(*c, 0 | 1 | 2 | 4 | CUSH_PLAYER))
}

/// 3.6 TURBO-BOMBA: the most DS frames a room's turbo bomb key holds the A button (and as many it releases it).
pub const TURBO_HALF_MAX: u32 = 4;

/// 3.6 TURBO-BOMBA: a requested `turbo`: 0 (off) or 1..=[`TURBO_HALF_MAX`] (on, frames pressed = frames released), else
/// None (malformed = absent).
pub fn turbo_choice(v: Option<u32>) -> Option<u32> {
    v.filter(|t| *t <= TURBO_HALF_MAX)
}

/// V3-HOSTMIG F2: the extension fields of a request line (`caps`,
/// `rehome_of` inside a `CreateRoom` / `JoinRoom` object; anything else,
/// or a malformed value, reads as absent).
pub fn request_ext(line: &str) -> RequestExt {
    let Ok(v) = serde_json::from_str::<serde_json::Value>(line) else {
        return RequestExt::default();
    };
    let num = |o: &serde_json::Map<String, serde_json::Value>, k: &str| -> Option<u32> {
        o.get(k).and_then(|x| x.as_u64()).filter(|x| *x <= u32::MAX as u64).map(|x| x as u32)
    };
    // v3.1 B10: the poll's own round trip
    if let Some(o) = v.get("PollRoom").and_then(|o| o.as_object()) {
        // BOT-1: the parent's computer seats (aids 1..7)
        let com = num(o, "com").filter(|c| *c <= 0xFE && c & 1 == 0).map(|c| c as u8);
        // GEC-1: the parent's empty seats (aids 1..7)
        let free = num(o, "free").filter(|c| *c <= 0xFE && c & 1 == 0).map(|c| c as u8);
        return RequestExt { ping_ms: num(o, "ping_ms"), com, free, ..RequestExt::default() };
    }
    // SEC-8: a spectator's code; 3.6 DURUM-ROLE: its `seed`
    if let Some(o) = v.get("SpectateRoom").and_then(|o| o.as_object()) {
        return RequestExt { code: code_field(o), seed: o.get("seed").and_then(|t| t.as_bool()) == Some(true), ..RequestExt::default() };
    }
    // 3.7 N-DONUS: why a view / return ends
    if let Some(o) = v.get("LeaveSpectate").and_then(|o| o.as_object()) {
        return RequestExt { end: end_code(o.get("end").and_then(|e| e.as_str())), ..RequestExt::default() };
    }
    // 3.6 DURUM-ROLE: a returning player's `seed`
    if let Some(o) = v.get("RejoinRoom").and_then(|o| o.as_object()) {
        return RequestExt { seed: o.get("seed").and_then(|t| t.as_bool()) == Some(true), ..RequestExt::default() };
    }
    // SEY-7: the match parent's engine
    if let Some(o) = v.get("StartGame").and_then(|o| o.as_object()) {
        let engine = o.get("engine").and_then(|e| e.as_str()).filter(|e| ENGINES.contains(e)).map(|e| e.to_string());
        return RequestExt { engine, ..RequestExt::default() };
    }
    let create = v.get("CreateRoom").and_then(|o| o.as_object());
    let Some(o) = create.or_else(|| v.get("JoinRoom").and_then(|o| o.as_object())) else {
        return RequestExt::default();
    };
    RequestExt {
        watch: o.get("watch").and_then(|w| w.as_str()).filter(|w| watch_valid(w)).map(|w| w.to_string()),
        engine: None,
        caps: o.get("caps").and_then(|c| serde_json::from_value::<SeatCaps>(c.clone()).ok()),
        rehome_of: o.get("rehome_of").and_then(|r| r.as_str()).map(|s| s.to_string()),
        // v3.1 LCAP: CreateRoom only
        l_max: if create.is_some() { num(o, "l_max") } else { None },
        ping_ms: None,
        take: o.get("take").and_then(|t| t.as_bool()) == Some(true),
        com: None,
        sim: o.get("sim").and_then(|w| w.as_str()).filter(|w| watch_valid(w)).map(|w| w.to_string()),
        free: None,
        private: create.is_some() && o.get("private").and_then(|t| t.as_bool()) == Some(true),
        code: if create.is_some() { None } else { code_field(o) },
        speed: o.get("speed").and_then(|t| t.as_bool()),
        // C-PAY-ODA: CreateRoom only
        cush: if create.is_some() { cush_choice(num(o, "cush")) } else { None },
        // TURBO-BOMBA: CreateRoom only
        turbo: if create.is_some() { turbo_choice(num(o, "turbo")) } else { None },
        seed: false,
        // 3.7 W-LIDER
        dev: o.get("dev").and_then(|w| w.as_str()).filter(|w| stats_key_valid(w)).map(|w| w.to_string()),
        dlabel: o.get("dlabel").and_then(|w| w.as_str()).filter(|w| w.chars().count() <= 64).map(|w| w.to_string()),
        stats: o.get("stats").and_then(|t| t.as_bool()),
        end: None,
    }
}

/// SEC-8: the `code` string of a request object (at most 32 characters, else absent).
fn code_field(o: &serde_json::Map<String, serde_json::Value>) -> Option<String> {
    o.get("code").and_then(|c| c.as_str()).filter(|c| c.chars().count() <= 32).map(|c| c.to_string())
}

/// V3-HOSTMIG F2: the request line (no newline) with the extension fields
/// after the variant's own fields: `{"CreateRoom":{...,"caps":{...},
/// "rehome_of":"..."}}`; byte-identical to `serde_json::to_string(req)`
/// without extensions or for other variants.
pub fn request_line(req: &ClientRequest, ext: &RequestExt) -> String {
    let base = serde_json::to_string(req).unwrap_or_default();
    let applies = matches!(req, ClientRequest::CreateRoom { .. } | ClientRequest::JoinRoom { .. });
    let mut add = String::new();
    if applies {
        if let Some(c) = ext.caps.as_ref() {
            add.push_str(&format!(",\"caps\":{}", serde_json::to_string(c).unwrap_or_default()));
        }
        if let (Some(r), ClientRequest::CreateRoom { .. }) = (ext.rehome_of.as_ref(), req) {
            add.push_str(&format!(",\"rehome_of\":{}", serde_json::to_string(r).unwrap_or_default()));
        }
        // v3.1 LCAP: after the V3-HOSTMIG fields
        if let (Some(l), ClientRequest::CreateRoom { .. }) = (ext.l_max, req) {
            add.push_str(&format!(",\"l_max\":{}", l));
        }
        // SEY-7: after the LCAP field
        if let Some(w) = ext.watch.as_ref() {
            add.push_str(&format!(",\"watch\":{}", serde_json::to_string(w).unwrap_or_default()));
        }
        // BOT-1: after the SEY-7 field
        if ext.take {
            add.push_str(",\"take\":true");
        }
        // REPLAY-SIMID: after the BOT-1 field
        if let Some(w) = ext.sim.as_ref() {
            add.push_str(&format!(",\"sim\":{}", serde_json::to_string(w).unwrap_or_default()));
        }
        // SEC-8: after the REPLAY-SIMID field
        if let (true, ClientRequest::CreateRoom { .. }) = (ext.private, req) {
            add.push_str(",\"private\":true");
        }
        if let (Some(c), ClientRequest::JoinRoom { .. }) = (ext.code.as_ref(), req) {
            add.push_str(&format!(",\"code\":{}", serde_json::to_string(c).unwrap_or_default()));
        }
        // HIZ-KAPI: after the SEC-8 fields
        if let Some(sp) = ext.speed {
            add.push_str(if sp { ",\"speed\":true" } else { ",\"speed\":false" });
        }
        // C-PAY-ODA: after the HIZ-KAPI field, CreateRoom only
        if let (Some(c), ClientRequest::CreateRoom { .. }) = (ext.cush, req) {
            add.push_str(&format!(",\"cush\":{}", c));
        }
        // TURBO-BOMBA: after the C-PAY-ODA field, CreateRoom only
        if let (Some(t), ClientRequest::CreateRoom { .. }) = (ext.turbo, req) {
            add.push_str(&format!(",\"turbo\":{}", t));
        }
        // 3.7 W-LIDER: after the TURBO-BOMBA field
        if let Some(d) = ext.dev.as_ref() {
            add.push_str(&format!(",\"dev\":{}", serde_json::to_string(d).unwrap_or_default()));
        }
        if let Some(d) = ext.dlabel.as_ref() {
            add.push_str(&format!(",\"dlabel\":{}", serde_json::to_string(d).unwrap_or_default()));
        }
        if let Some(on) = ext.stats {
            add.push_str(if on { ",\"stats\":true" } else { ",\"stats\":false" });
        }
    }
    // SEC-8: a spectator's code, after SpectateRoom's own fields
    if let (Some(c), ClientRequest::SpectateRoom { .. }) = (ext.code.as_ref(), req) {
        add.push_str(&format!(",\"code\":{}", serde_json::to_string(c).unwrap_or_default()));
    }
    // 3.6 DURUM-ROLE: after SEC-8's code
    if ext.seed && matches!(req, ClientRequest::SpectateRoom { .. } | ClientRequest::RejoinRoom { .. }) {
        add.push_str(",\"seed\":true");
    }
    // SEY-7: the match parent's engine
    if let (Some(e), ClientRequest::StartGame { .. }) = (ext.engine.as_ref(), req) {
        add.push_str(&format!(",\"engine\":{}", serde_json::to_string(e).unwrap_or_default()));
    }
    // v3.1 B10
    if let (Some(p), ClientRequest::PollRoom { .. }) = (ext.ping_ms, req) {
        add.push_str(&format!(",\"ping_ms\":{}", p));
    }
    // BOT-1
    if let (Some(c), ClientRequest::PollRoom { .. }) = (ext.com, req) {
        add.push_str(&format!(",\"com\":{}", c));
    }
    // GEC-1: after com
    if let (Some(c), ClientRequest::PollRoom { .. }) = (ext.free, req) {
        add.push_str(&format!(",\"free\":{}", c));
    }
    if add.is_empty() || !base.ends_with("}}") {
        return base;
    }
    format!("{}{}}}}}", &base[..base.len() - 2], add)
}

/// v3.1 LCAP + B10 (`RoomDetailExt.lcap`): the key-delay ceiling of a room
/// created with `l_max`, and what the server recommends for it.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RoomLcap {
    /// the ceiling in force (DS frames; L = 2..=9 = 33..150 ms): the
    /// creator's (or the owner's later) choice, at most `bound`
    pub l_max: u32,
    /// the server's own ceiling (`--l-max`): the most a room can choose
    pub bound: u32,
    /// the live recommendation (DS frames, uncapped: above 9 no ceiling
    /// covers it) from the present members' round trips: the relay's
    /// session history of this room for a member that has one, else the
    /// ping its app reports with its polls; absent while nobody has either
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub live_l: Option<u32>,
    /// the member whose round trip sets `live_l`
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub live_slot: Option<u8>,
    /// the summary of the room's last match (absent before one ended)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub last: Option<MatchLcap>,
    /// 3.6 C-PAY-ODA: the room's "Yetişme payı" (0 | 1 | 2 | 4: every member's cushion maximum); absent = "Oyuncu"
    /// (every member its own setting)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cush: Option<u32>,
    /// 3.6 TURBO-BOMBA: the room's turbo bomb key, on: DS frames pressed (= frames released), 1..=4; absent = off
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub turbo: Option<u32>,
}

/// v3.1 B10: the server's summary of one match (a DataSharing session with
/// at least `lcap::MIN_JUDGED` judged 10-s windows; `crate::lcap::recommend`).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct MatchLcap {
    /// judged match time (s)
    pub secs: u32,
    /// share of that time the room ran slow (0..=100: windows with a tick
    /// ratio below `lcap::SLOW_RATIO`)
    pub slow_pct: u32,
    /// the highest L in force, and the room's ceiling then (DS frames)
    pub l_used: u32,
    pub l_max: u32,
    /// what the automatic rule wanted for everyone (3.6: at most 9, the protocol's ceiling; a need above it is `cause` network)
    pub wanted_l: u32,
    /// "none" (smooth), "ceiling" (a higher ceiling makes it smooth),
    /// "link" (one or two players' spiky links, `slots`: never a higher
    /// ceiling), "player" (a player held the room up without a long round
    /// trip: a slow device), "network" (everyone's round trip is too long
    /// even for 150 ms), "hiccup" (outages the room shared: no ceiling helps)
    pub cause: String,
    /// the players of "link" / "player" (lobby slots), at most two
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub slots: Vec<u8>,
    /// their names (the lobby fills them in)
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub names: Vec<String>,
    /// the recommended ceiling (DS frames, 2..=9)
    pub rec_l: u32,
    /// B15 late fill was on: the room never waited for a late player, and
    /// the rule sized the ceiling on the players' normal round trip (p95)
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub late_fill: bool,
}

/// V3-HOSTMIG F2: the running match of a room with host migration
/// (`RoomDetailExt.match`).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct MatchInfo {
    /// the slot that holds the match's PARENT ticket (fixed at StartGame;
    /// the room owner may change during the match)
    pub parent_slot: u8,
    /// the relay made the parent a host statue: the match goes on
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub host_statue: bool,
    /// the parent was lost with no statue: the match ends natively
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub parent_lost: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LobbyPlayer {
    pub slot: u8,
    pub name: String,
    pub ip: String,
    pub game_udp_port: u16,
    pub ready: bool,
    pub is_host: bool,
    /// "lobby" | "connected" | "stalled" | "gone" (relay view; extension).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub net_state: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rtt_ms: Option<u32>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RoomSummary {
    pub room_id: String,
    pub room_name: String,
    pub host_name: String,
    pub player_count: usize,
    pub max_players: usize,
    pub in_game: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub net_proto: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub mode: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RoomDetail {
    pub room_id: String,
    pub room_name: String,
    pub max_players: usize,
    pub in_game: bool,
    pub players: Vec<LobbyPlayer>,
    pub chat: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LaunchInstruction {
    pub room_id: String,
    pub assigned_slot: u8,
    pub player_name: String,
    pub host_ip: String,
    pub host_udp_port: u16,
    pub peers_csv: String,
    /// "wm" (B2W/2 relay) or "legacy". Absent = legacy.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub net_mode: Option<String>,
    /// UDP relay address; absent = same host as the lobby, same port.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub relay_addr: Option<String>,
    /// `b2t1.<id>.<secret>` (see proto::crypto::Ticket::encode).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ticket: Option<String>,
    /// "parent" | "child".
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub role: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub host_slot: Option<u8>,
}

/// V22: one local player of a device (`SetLocalPlayers`).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LocalPlayerSpec {
    /// Shown in the room (cleaned like a player name).
    pub name: String,
    /// In-game name (MBUserInfo): ASCII 0x20-0x7E, at most 10 characters
    /// (the app's runner_name); anything else -> `P<slot+1>`.
    pub game_name: String,
    /// MBUserInfo favoriteColor 0..15 (default: the slot).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub color: Option<u8>,
}

/// V22: a virtual player of the launch's owner, in key order (ascending
/// slot = the order of the PARTY_INPUT keys).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct PartySlot {
    pub slot: u8,
    pub name: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum ClientRequest {
    ListRooms,
    CreateRoom {
        room_name: String,
        player_name: String,
        client_ip_override: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        client_build: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        net_proto: Option<u32>,
    },
    JoinRoom {
        room_id: String,
        player_name: String,
        client_ip_override: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        client_build: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        net_proto: Option<u32>,
    },
    PollRoom {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    SetReady {
        room_id: String,
        slot: u8,
        ready: bool,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    SendChat {
        room_id: String,
        slot: u8,
        message: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    StartGame {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    LeaveRoom {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    /// V22: the device's full list of local players besides itself (0..7;
    /// empty removes them), from a seated real player, only while the room
    /// is not in a match. Answer: RoomState (or Error).
    SetLocalPlayers {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        players: Vec<LocalPlayerSpec>,
    },
    /// v3.1 LCAP: the owner sets the room's key-delay ceiling (`l_max`, DS
    /// frames, clamped to 2..=9 and the server's bound) while the room is
    /// not in a match. Only for a room whose state carries `lcap`. Answer:
    /// RoomState (or Error).
    SetRoomOptions {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        l_max: Option<u32>,
        /// 3.6 C-PAY-ODA: the room's "Yetişme payı" (0 | 1 | 2 | 4, or [`CUSH_PLAYER`] = "Oyuncu"; absent or any other
        /// value: unchanged)
        #[serde(default, skip_serializing_if = "Option::is_none")]
        cush: Option<u32>,
        /// 3.6 TURBO-BOMBA: the room's turbo bomb key (0 = off, 1..=4 = on; absent or any other value: unchanged)
        #[serde(default, skip_serializing_if = "Option::is_none")]
        turbo: Option<u32>,
    },
    /// v3.1 B13: a dead player's pick for the round `rnd` (the app's round
    /// key: game serial and rounds played): `pick` = the DS aid (seat) it
    /// thinks wins, `pts` = the players alive when it picked (1..=8); no
    /// `pick` withdraws the pick. Only while a match runs, only for a room
    /// whose state carries `bets`. Last pick for the same `rnd` wins. Answer:
    /// RoomState (or Error).
    SetBet {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        pick: Option<u8>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        pts: Option<u8>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        rnd: Option<u32>,
        /// v3.1 BAHIS2 (ruling 115a): the seats the sender sees alive (bit s = seat s). A stored pick for this `rnd`
        /// whose seat is not in the mask is OUT: the request is refused, the pick stays (it scores 0).
        #[serde(default, skip_serializing_if = "Option::is_none")]
        alive: Option<u8>,
        /// 3.6 D-KAHIN (O-035): the game tick of the round at which the pick was made on the sender's game (1..; the apps'
        /// 5-second rule counts back from the round's decision with it). Its presence also marks the 3.6 rule: a stored pick
        /// is LOCKED (no change, no withdrawal) once it was made with 3 or fewer alive or the sender sees 3 or fewer alive.
        /// Stored and listed with the pick ([`BetWire::at`]). An older app sends none and is judged as before.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        at: Option<u32>,
    },
    /// SEY-7: register as a spectator of a watchable room (`watch` = the app's full watch identity, `mode` "now" |
    /// "next"). Answer: Spectating (or Error with a `SPECT_*` code). Only for a room whose list entry carries
    /// the feature `"spectate"`.
    SpectateRoom {
        room_id: String,
        player_name: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        client_build: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        net_proto: Option<u32>,
        watch: String,
        mode: String,
    },
    /// SEY-7: the registration's heartbeat (about once a second; 30 s of silence drops it). Answer: Spectating.
    PollSpectate { room_id: String, spect: u8, spect_token: String },
    /// SEY-7: leave. Answer: LeftRoom.
    LeaveSpectate { room_id: String, spect: u8, spect_token: String },
    /// REJOIN-1: the player of `slot` (dropped from the running match) returns with the return key of its launch
    /// (`rejoin_key`, 32 hex) and its app's watch identity. Answer: Spectating with `rejoin` (a returning station's
    /// registration, a NEW key: the old one is spent), or Error with a `REJOIN_*` / `SPECT_*` code. Sent only by an app
    /// that holds a key from a launch of this server.
    RejoinRoom {
        room_id: String,
        slot: u8,
        rejoin_key: String,
        watch: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        client_build: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        net_proto: Option<u32>,
    },
    /// SEC-8 (3.5, ruling 166): the host removes the seat `target` from its room (not itself, not a party guest). Answer:
    /// RoomState (or Error). The removed player's own requests then get `Error.code` [`KICKED`]. Sent only by an app of this
    /// server's generation (an older server takes it for garbage).
    KickPlayer {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        target: u8,
    },
    /// ODA-YETKI (3.5, ruling 213): the room's owner closes the room. Every member's next request answers "Oda bulunamadi."
    /// (their RoomClosed card); a running match's relay sessions get BYE ROOM_CLOSED; the room leaves the list. Answer:
    /// LeftRoom (or Error). Sent only to a room whose state carries `owner_ops`.
    CloseRoom {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    /// ODA-YETKI (3.5, ruling 214): the room's owner makes the seat `target` the owner (a present real player of the room,
    /// not itself, not a party guest, not a spectator, and in a room with host migration one whose caps may be a match
    /// parent), only while no match runs. Answer: RoomState (or Error). Sent only to a room whose state carries `owner_ops`.
    TransferHost {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        target: u8,
    },
    /// B5-1 (3.5): the server's stored match replays, newest first, `page` 0.. of at most 24. Answer: ReplayList, or
    /// Error with a `REPLAY_*` code (`REPLAY_OFF` on a server without the store).
    ListReplays {
        #[serde(default)]
        page: u32,
    },
    /// B5-1: at most 12 KiB of the stored file `id` (64 hex, from a ReplayList) from byte `offset`. Answer:
    /// ReplayPart, or Error with a `REPLAY_*` code.
    GetReplay {
        id: String,
        #[serde(default)]
        offset: u64,
        /// G-SUNUCU-NOKTA: the match's round points (`<id>.b5p`, [`ReplayItem::points`]) instead of the replay itself;
        /// sent only when true (a 3.5 request is unchanged; only an item with `points` makes an app ask)
        #[serde(default, skip_serializing_if = "is_false")]
        points: bool,
        /// 3.6 G-ONE-CIKAN-2: the match's voice activity markers (`<id>.b5t`, [`ReplayItem::talk`]) instead of the
        /// replay itself; sent only when true (only an item with `talk` makes an app ask; both `points` and `talk`
        /// true is REPLAY_BAD)
        #[serde(default, skip_serializing_if = "is_false")]
        talk: bool,
    },
    /// EVT-SRV (3.5): the server's event calendar, soonest first, `page` 0.. of at most
    /// [`crate::event_store::PAGE_ITEMS`]; `key` (optional, 32 hex) = this device's answer key: its own answers carry
    /// `me`. Answer: EventList, or Error with an `EVENT_*` code (`EVENT_OFF` on a server without the calendar).
    ListEvents {
        #[serde(default)]
        page: u32,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        key: Option<String>,
        /// EVT-BELKI: the app knows the third answer "maybe". Absent (an older app) = the answers "maybe" are left out of
        /// every answer, so an older app never reads a word it cannot parse. The EventList answer says `maybe: true` back.
        #[serde(default, skip_serializing_if = "is_false")]
        maybe: bool,
    },
    /// EVT-SRV: a new event (`start_unix` UTC seconds). Answer: EventSaved with the owner `token` (32 hex; the app
    /// keeps it: only it can edit or delete the event), or Error.
    CreateEvent {
        title: String,
        start_unix: u64,
        #[serde(default)]
        room: String,
        #[serde(default)]
        text: String,
        name: String,
    },
    /// EVT-SRV: replace an event's title, time, room, text and creator name (the answers stay). Answer: EventSaved.
    EditEvent {
        id: String,
        token: String,
        title: String,
        start_unix: u64,
        #[serde(default)]
        room: String,
        #[serde(default)]
        text: String,
        name: String,
        /// EVT-BELKI: as in ListEvents (the answer lists in the EventSaved answer)
        #[serde(default, skip_serializing_if = "is_false")]
        maybe: bool,
    },
    /// EVT-SRV: delete an event (its creator). Answer: EventDeleted.
    DeleteEvent { id: String, token: String },
    /// EVT-SRV: this device's answer (`key`, 32 hex, random per installation) under `name`: yes, no, or none (withdraw).
    /// Answer: EventSaved (no token).
    /// EVT-BELKI: `answer` may be "maybe" only with `maybe: true` (the app knows the word); otherwise EVENT_BAD.
    AnswerEvent {
        id: String,
        key: String,
        name: String,
        answer: EventAnswerReq,
        #[serde(default, skip_serializing_if = "is_false")]
        maybe: bool,
    },
    /// 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`): the running match's parent registers the uploader of the round-start
    /// state (`watch` = its watch identity, the match's). Answer: Spectating (a spectator registration whose ticket's
    /// session may send SPEC_SEED; kept alive with PollSpectate, not counted as a spectator), or Error (`SEED_*`,
    /// `SPECT_*`). Sent only to a server whose room carries the feature "seed".
    SeedHost {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        watch: String,
    },
    /// 3.6 DURUM-ROLE: the match parent's view of the newcomers that asked for the state. Answer: SeedState.
    SeedPoll {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    /// 3.6 DURUM-ROLE: the match parent's answer for newcomer `spect` (ruling 287 item 2: only a new player is asked; a
    /// player returning to its own seat never is). Answer: SeedState, or Error (`SEED_NOT_ASKED`).
    JoinAnswer {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        spect: u8,
        accept: bool,
    },
    /// 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`, owner ruling 354), to a LAN server only: the room's owner turns the cast on
    /// (`on`, `watch` = its app's watch identity) or off. On: answer Spectating, the host's *cast registration* (a spectator
    /// registration that is not counted or listed as one; its ticket comes at every StartGame whose parent has this watch;
    /// kept alive with PollSpectate; the room's state then carries `cast: true` for every member). Off: answer LeftRoom.
    /// Error: `CAST_OFF` (no set store), `CAST_NOT_HOST`. Sent only to a room whose state carries `cast_ok`.
    CastHost {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        watch: String,
        on: bool,
    },
    /// 3.7 P-LANCAST, to a dedicated server whose RoomList carries `cast_rooms`: the LAN host's app opens a cast room (a
    /// watch-only room: no seats, no join, no "Yerine geç"), named as its LAN room, with its host's and players' names.
    /// Answer: CastState (with the room's `cast_token`), or Error (`CAST_*`).
    CastOpen {
        room_name: String,
        host_name: String,
        #[serde(default)]
        players: Vec<String>,
        watch: String,
        engine: String,
    },
    /// 3.7 P-LANCAST: the cast room's heartbeat (about once a second; 30 s of silence closes the room) with the LAN room's
    /// names and its match: `in_game` with `match_n` (the LAN host's count of started matches) makes the server open the
    /// match's relay room once (watchers get their tickets; the answer's `launch` is the source's ticket); not in game closes
    /// it. `watch` / `engine`: the match parent's, when they changed. Answer: CastState, or Error.
    CastPoll {
        room_id: String,
        cast_token: String,
        #[serde(default)]
        players: Vec<String>,
        in_game: bool,
        #[serde(default)]
        match_n: u32,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        watch: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        engine: Option<String>,
    },
    /// 3.7 P-LANCAST: the host stops the cast; the room and its watchers' registrations go. Answer: LeftRoom.
    CastClose { room_id: String, cast_token: String },
    /// 3.7 P-LANCAST: the cast rooms (a dedicated server whose RoomList carries `cast_rooms`). Answer: CastList.
    ListCasts,
    /// 3.6 H-GUNLUK-YUKLE (docs/v36/H-GUNLUK-YUKLE.md): a player starts uploading its own app log (a zstd file the app made
    /// from its log files; the personal data was stripped on the device). `total` = bytes of the compressed upload, `sha256` its
    /// hash (64 hex), `raw` = bytes before compression, `player` / `room` = the name and the lobby room the app was last in
    /// ("" = none), `dev` = 32 hex derived from the installation's random key (never the key itself), `os`, `build`, `net` =
    /// the app's room identity (16 hex), `t0` / `t1` = unix seconds of the first and the last log line (0 = unknown), `strip` =
    /// what the device removed (kind -> count), `files` = the log files' names. Every field is hostile input: the store bounds
    /// and cleans each one. Answer: LogReady, or Error with a `LOG_*` code.
    LogBegin {
        total: u64,
        sha256: String,
        #[serde(default)]
        raw: u64,
        #[serde(default)]
        player: String,
        #[serde(default)]
        room: String,
        #[serde(default)]
        dev: String,
        #[serde(default)]
        os: String,
        #[serde(default)]
        build: String,
        #[serde(default)]
        net: String,
        #[serde(default)]
        t0: u64,
        #[serde(default)]
        t1: u64,
        #[serde(default)]
        strip: std::collections::BTreeMap<String, u32>,
        #[serde(default)]
        files: Vec<String>,
    },
    /// H-GUNLUK-YUKLE: the next bytes of the upload `up` (32 hex, from LogReady), from byte `offset` (the next one the server
    /// expects), as lower-case hex (at most [`crate::log_store::PART_MAX`] bytes). Answer: LogAck, LogDone (the last part), or
    /// Error with a `LOG_*` code.
    LogPart { up: String, offset: u64, data: String },
    /// 3.7 P-YEREL (B5_PROTOCOL §B.9): a LAN room's host starts uploading one of its matches as a stored-match file (the
    /// B5 format the server writes itself; never the local replay file). `total` = bytes, `sha256` = SHA-256 of the whole
    /// file (64 hex), `src` = "lan" | "party", `by` = the uploader's name (cleaned). Answer: ReplayUpReady, or Error with a
    /// `REPLAY_UP_*` code.
    ReplayUpBegin {
        total: u64,
        sha256: String,
        src: String,
        #[serde(default)]
        by: String,
        /// 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA; only to a server whose ReplayList says `upload_points`): the last `points`
        /// bytes of the upload are the match's round points (`<id>.b5p`, `crate::replay_points`) after its file; `total` and
        /// `sha256` cover both. Absent / 0 = the file alone (the line as before, byte for byte).
        #[serde(default, skip_serializing_if = "is_zero_u64")]
        points: u64,
    },
    /// 3.7 P-YEREL: the next bytes of the upload `up` (32 hex, from ReplayUpReady) from byte `offset`, as lower-case hex (at
    /// most [`crate::replay_upload::PART_MAX`] bytes). Answer: ReplayUpAck, ReplayUpDone (the last part), or Error.
    ReplayUpPart { up: String, offset: u64, data: String },
    /// 3.7 Z-SUNUCU (docs/v37/SPIKER_PROTOCOL.md): the commentator's lines of the stored match `id` (64 hex). Answer: SpikerLines,
    /// SpikerState, or Error with a `SPIKER_*` code. Sent only to a server whose ReplayList carries `spiker`.
    SpikerGet { id: String },
    /// 3.7 Z-SUNUCU: write the lines of match `id`: `v` = the list's version (at most ReplayList `spiker`), `m` = its moments
    /// ([`crate::proto::spiker::Moment`]: numbers only). Answer: as SpikerGet (`writing` at once; the server never waits).
    SpikerWrite { id: String, v: u32, m: Vec<crate::proto::spiker::Moment> },
    /// 3.7 W-LIDER: a station's scorecard of a finished game of the running match (sent once per game when its The Result shows;
    /// only to a room whose state carries `stats`). `on` = the sender's "İstatistiklere gir" toggle now (absent: as its join said);
    /// `res` = the karne's numbers by seat (no names). Answer: RoomState (or Error with a `STATS_*` code). The server counts the
    /// game when a majority of the match's stations sent the same `res` (`crate::lobby_stats`).
    StatsReport {
        room_id: String,
        slot: u8,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        on: Option<bool>,
        res: StatsResult,
    },
    /// 3.7 W-LIDER: the leaderboard: the top rows by `sort` (one of [`STATS_SORTS`]; anything else = the default order) and, with
    /// `key` (this device's statistics key, 32 hex), this device's own rows wherever they rank. Answer: StatsTable, or Error with a
    /// `STATS_*` code (`STATS_OFF` on a server without it).
    StatsList {
        #[serde(default)]
        sort: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        key: Option<String>,
    },
    /// 3.7 W-LIDER (ruling 331): this device's choice: `on` false hides its rows (and no game of it is counted while off), true
    /// shows them again; `reset` true deletes every row of the device (all its names). Answer: StatsDone, or Error.
    StatsMine {
        key: String,
        on: bool,
        #[serde(default, skip_serializing_if = "is_false")]
        reset: bool,
    },
}

/// 3.7 W-LIDER: a finished game's scorecard as a station tallied it (`StatsReport.res`): `game` = the karne's game serial of the
/// match, `n` = the game's seats (2..=8), `rounds` = the rounds it counted, `seats` = `n` rows of [`STATS_SEAT_COLS`] numbers each
/// (index = the seat = the DS aid). Every station of a lockstep match tallies the same bytes (3.6 D-KARNE).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct StatsResult {
    pub game: u32,
    pub n: u8,
    pub rounds: u32,
    pub seats: Vec<Vec<u32>>,
}

/// 3.7 W-LIDER: one leaderboard row (`StatsTable.rows` / `mine`): `r` = its rank in this order (1..), `n` = the player's name,
/// `d` = the device label, `g` = a Party guest of that device, `m` = one of the asking device's own rows, `s` = the numbers in the
/// order of the answer's `cols` ([`STATS_COLS`]). The device itself is never named or identified.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct StatsRowWire {
    pub r: u32,
    pub n: String,
    pub d: String,
    #[serde(default, skip_serializing_if = "is_false")]
    pub g: bool,
    #[serde(default, skip_serializing_if = "is_false")]
    pub m: bool,
    pub s: Vec<u64>,
}

/// 3.6 DURUM-ROLE (`SeedState.joins`): one newcomer of the running match that wants the round-start state. `state`:
/// "asked" (waits for the host's answer), "granted", "refused", then the relay's "sent" (its J's containers went out),
/// "ready" (it loaded and caught up), "done" (it plays from this round on), "missed" (not ready in time: it tries the
/// next round), "failed", "cancel". `ret` = a player returning to its own seat (never asked).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct JoinAsk {
    pub spect: u8,
    pub name: String,
    pub state: String,
    #[serde(default, skip_serializing_if = "is_false")]
    pub ret: bool,
}

/// EVT-SRV: an answer as a device sends it.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum EventAnswerReq {
    Yes,
    No,
    None,
    /// EVT-BELKI (3.5): "belki". A server before EVT-BELKI refuses the line as unreadable (`"Gecersiz istek."`, no code).
    Maybe,
}

/// EVT-SRV: an answer as the list shows it.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum EventAnswer {
    Yes,
    No,
    /// EVT-BELKI: listed only to an app that sent `maybe: true`
    Maybe,
}

fn is_zero_u64(v: &u64) -> bool {
    *v == 0
}

fn is_zero_u32(v: &u32) -> bool {
    *v == 0
}

fn is_false(b: &bool) -> bool {
    !*b
}

/// EVT-SRV: one answer of an event (`me`: the ListEvents / AnswerEvent key's own answer; absent otherwise).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct EventAnswerView {
    pub name: String,
    pub answer: EventAnswer,
    #[serde(default, skip_serializing_if = "is_false")]
    pub me: bool,
}

/// EVT-SRV: one event as the apps see it (no token, no key, no address).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct EventView {
    /// 16 lower-case hex, random
    pub id: String,
    pub title: String,
    /// UTC seconds
    pub start_unix: u64,
    pub room: String,
    pub text: String,
    /// the creator's display name
    pub creator: String,
    pub created_unix: u64,
    /// 1 at creation, +1 at every edit and answer
    pub rev: u32,
    /// in the order of the first answer
    pub answers: Vec<EventAnswerView>,
}

/// B5-1: a player of a stored match (its DS aid and its name as the match showed it).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ReplayPlayer {
    pub aid: u8,
    pub name: String,
}

/// B5-1: one stored match in a ReplayList.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ReplayItem {
    /// the match id (64 hex): the GetReplay key
    pub id: String,
    /// when the server stored it (unix seconds)
    pub created_unix: u64,
    pub duration_ms: u64,
    pub sets: u32,
    pub players: Vec<ReplayPlayer>,
    /// the stored file's size (GetReplay's `total`)
    pub bytes: u64,
    /// watch8 (16 hex) of the match parent: the app plays only a replay of its own watch identity
    pub watch: String,
    /// the match parent's engine ("jit-a64" | "interp" | "jit-x64")
    pub engine: String,
    /// REPLAY-SIMID: sim8 (16 hex) of the match parent when the stored file carries it (key "sim8"): an app of the same
    /// simulation plays the file whatever its watch8. Absent = the item as before, byte for byte.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub sim: Option<String>,
    /// G-SUNUCU-NOKTA: the size of the match's round points (`GetReplay { points: true }`'s `total`) when the server
    /// kept them. Absent = no points (the item as before, byte for byte).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub points: Option<u64>,
    /// 3.6 G-ONE-CIKAN-2: the size of the match's voice activity markers (`GetReplay { talk: true }`'s `total`) when the
    /// server has a `.b5t` for it. Absent = none (the item as before, byte for byte; a 3.5 / early-3.6 app ignores it).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub talk: Option<u64>,
    /// 3.7 P-YEREL: an uploaded match: "lan" | "party" (absent = the server recorded it; an older app ignores it)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub src: Option<String>,
    /// 3.7 P-YEREL: the uploader's name (with `src`; absent when none was given)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub by: Option<String>,
}

/// REJOIN-1: a returning station's registration (`ServerResponseExt::Spectating.rejoin`): its lobby slot, the DS aid
/// of its seat in the running match and its current return key (the one to use next time; the app keeps it).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RejoinInfo {
    pub slot: u8,
    pub aid: u8,
    pub key: String,
}

/// RJ-SES: the voice seat of a returning station or a live newcomer that has no lobby seat (`Spectating.voice`): the
/// slot it speaks on and that registration's voice key (as `RoomDetailExt.voice_key`: only in its own answers).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SpectVoice {
    pub slot: u8,
    pub voice_key: String,
}

/// 3.6 D-KUCUK (H-341, `ServerResponseExt::Spectating.bets`): what a returning station (a registration with `rejoin`) sees of
/// the running match's picks. It has no lobby seat, so it cannot read the room's members: `slots[i]` is the lobby slot of
/// `view.players[i]` (the same order), `list` the picks as `RoomDetailExt.bets` lists them. Sent only while the match runs, only
/// to a returning station and only by a server started with `--bets on`; absent otherwise.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RejoinBets {
    pub slots: Vec<u8>,
    pub list: Vec<BetWire>,
}

/// SEY-7: a player as a spectator sees it (no IP, no token, no caps).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SpectPlayer {
    pub name: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub aid: Option<u8>,
}

/// SEY-7: what a spectator sees of its room (`Spectating.view`).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SpectView {
    pub room_name: String,
    pub in_game: bool,
    pub players: Vec<SpectPlayer>,
    pub spectators: u8,
    pub spectators_max: u8,
    /// "waiting" | "ticket" | "unwatchable"
    pub state: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub match_age_s: Option<u32>,
    /// G-SUNUCU-NOKTA: only in the answer of SeedHost, when the server keeps round points (`--replays on
    /// --replay-points on`): the uploader may send its replay points (SPEC_SEED point P). Absent = it never does.
    #[serde(default, skip_serializing_if = "is_false")]
    pub points: bool,
    /// 3.7 M-PARTI2 (H-384): the room's turbo bomb key (`RoomLcap.turbo`: on = DS frames pressed = released, 1..=4), so a returning
    /// player and a newcomer for a seat follow the room's rule as every member does. Absent = off; an older server never writes it
    /// (the app then keeps the turbo off there, as before), an older app ignores it.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub turbo: Option<u32>,
    /// 3.7 X-GIRIS (H-222): the room's "Yetisme payi" (`RoomLcap.cush`: 0 | 1 | 2 | 4), so a player without a lobby seat (a newcomer, a
    /// player back after an app restart) plays with the room's number. Absent = "Oyuncu" (its own setting), or a server before 3.7.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cush: Option<u32>,
}

/// SEY-7: the spectator's relay ticket (`b2t1.<id>.<secret>`, inside the B2L/3 channel like every ticket).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct SpectLaunch {
    /// UDP relay address; absent = the lobby's host, same port.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub relay_addr: Option<String>,
    pub ticket: String,
    pub relay_room: u32,
}

/// 3.7 P-LANCAST: one cast room of `CastList` (a LAN room watched over the internet; watch only). `watch` = watch8 (16 hex)
/// of the LAN match (the app greys "İzle" out when it is not its own); `players` = the LAN room's player names.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct CastSummary {
    pub room_id: String,
    pub room_name: String,
    pub host_name: String,
    pub players: Vec<String>,
    pub in_game: bool,
    pub watch: String,
    pub spectators: u8,
    pub spectators_max: u8,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub match_age_s: Option<u32>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum ServerResponse {
    RoomList {
        rooms: Vec<RoomSummary>,
    },
    JoinedRoom {
        assigned_slot: u8,
        room: RoomDetail,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    RoomState {
        room: RoomDetail,
        launch: Option<LaunchInstruction>,
    },
    LeftRoom,
    Error {
        message: String,
    },
    /// SEY-7: the answer of SpectateRoom and PollSpectate (`launch` is written as `null` while there is no ticket).
    Spectating {
        room_id: String,
        spect: u8,
        spect_token: String,
        view: SpectView,
        launch: Option<SpectLaunch>,
    },
    /// B5-1: the answer of ListReplays (`total` = stored matches, `more` = a later page has items). 3.7 P-YEREL: `upload`
    /// true = this server takes ReplayUpBegin (absent = it does not: the answer as before, byte for byte).
    ReplayList {
        items: Vec<ReplayItem>,
        page: u32,
        more: bool,
        total: u32,
        #[serde(default, skip_serializing_if = "is_false")]
        upload: bool,
        /// 3.7 Y-LANESIT: true = an upload may carry the match's round points (ReplayUpBegin `points`); absent = never send them
        #[serde(default, skip_serializing_if = "is_false")]
        upload_points: bool,
        /// 3.7 Z-SUNUCU: the commentator's list version this server takes (SpikerGet / SpikerWrite); absent = never send them
        #[serde(default, skip_serializing_if = "is_zero_u32")]
        spiker: u32,
    },
    /// B5-1: the answer of GetReplay: `data` = the bytes from `offset` as lower-case hex (1..=12 KiB); `total` and
    /// `sha256` (of the whole file) are the same in every part of one file.
    ReplayPart { id: String, offset: u64, total: u64, sha256: String, data: String },
    /// EVT-SRV: the answer of ListEvents (`total` = events, `more` = a later page has items, `now_unix` = the
    /// server's clock).
    EventList {
        items: Vec<EventView>,
        page: u32,
        more: bool,
        total: u32,
        now_unix: u64,
        /// EVT-BELKI: this server knows "maybe" (sent only when the request said `maybe: true`; absent = not known)
        #[serde(default, skip_serializing_if = "is_false")]
        maybe: bool,
    },
    /// EVT-SRV: the answer of CreateEvent (with `token`), EditEvent and AnswerEvent (without).
    EventSaved {
        event: EventView,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        token: Option<String>,
    },
    /// EVT-SRV: the answer of DeleteEvent.
    EventDeleted { id: String },
    /// 3.6 DURUM-ROLE: the answer of SeedPoll and JoinAnswer: the newcomers that asked for the state.
    SeedState { room_id: String, joins: Vec<JoinAsk> },
    /// 3.7 P-LANCAST: the answer of CastOpen and CastPoll: the cast room, its token, its watchers, and while the LAN match runs
    /// the source's ticket for the match's relay room (`launch`, written as `null` while there is none).
    CastState { room_id: String, cast_token: String, in_game: bool, watchers: u8, launch: Option<SpectLaunch> },
    /// 3.7 P-LANCAST: the answer of ListCasts.
    CastList { rooms: Vec<CastSummary> },
    /// 3.6 H-GUNLUK-YUKLE: the answer of LogBegin: the upload's id (32 hex), the most bytes one LogPart may carry and the most
    /// bytes the server takes per upload.
    LogReady { up: String, part_max: u32, max_bytes: u64 },
    /// H-GUNLUK-YUKLE: the answer of a LogPart that is not the last: the next offset the server expects.
    LogAck { up: String, next: u64 },
    /// H-GUNLUK-YUKLE: the answer of the last LogPart: the upload is stored (`id` = its short id, 8 hex; `bytes` = what was
    /// stored).
    LogDone { up: String, id: String, bytes: u64 },
    /// 3.7 P-YEREL: the answer of ReplayUpBegin: the upload's id (32 hex), the most bytes one part may carry, the most bytes
    /// one upload may have.
    ReplayUpReady { up: String, part_max: u32, max_bytes: u64 },
    /// 3.7 P-YEREL: the answer of a ReplayUpPart that is not the last: the next offset the server expects.
    ReplayUpAck { up: String, next: u64 },
    /// 3.7 P-YEREL: the answer of the last ReplayUpPart: the match id (64 hex) under which others find it; `stored` false =
    /// the server already had this match (nothing was replaced).
    ReplayUpDone {
        up: String,
        id: String,
        stored: bool,
        /// 3.7 Y-LANESIT: the upload's round points were stored with it (absent = none sent, or not kept: the match plays without
        /// round jumps)
        #[serde(default, skip_serializing_if = "is_false")]
        points: bool,
    },
    /// 3.7 W-LIDER: the answer of StatsList: the column names of every row's `s`, the order used, the rows the server holds
    /// (`total`, hidden devices left out), the top rows and the asking device's own rows.
    StatsTable { cols: Vec<String>, sort: String, total: u32, rows: Vec<StatsRowWire>, mine: Vec<StatsRowWire> },
    /// 3.7 W-LIDER: the answer of StatsMine: the device's choice as stored, and how many rows a reset deleted.
    StatsDone { on: bool, removed: u32 },
    /// 3.7 Z-SUNUCU: the written lines of match `id`: the list version they were written from, the style's code, one line per moment.
    SpikerLines { id: String, v: u32, style: String, lines: Vec<crate::proto::spiker::Line> },
    /// 3.7 Z-SUNUCU: no lines (yet): `state` = [`SPIKER_NONE`] | [`SPIKER_WRITING`] | [`SPIKER_FAILED`]; `wait_ms` = ask again then.
    SpikerState {
        id: String,
        state: String,
        #[serde(default, skip_serializing_if = "is_zero_u32")]
        wait_ms: u32,
    },
}

// ------------------------------------------------------------------ V22 wire extension

/// [`LobbyPlayer`] plus `owner_slot` (V22: a virtual player's owner; absent
/// for real players).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LobbyPlayerExt {
    #[serde(flatten)]
    pub p: LobbyPlayer,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub owner_slot: Option<u8>,
    /// V3-HOSTMIG F2: the seat's caps (rooms with host migration; absent =
    /// a legacy desktop)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub caps: Option<SeatCaps>,
    /// v3.1 NAME-SEAT: the player's DS aid in the running match (0..7: the
    /// bomber the game draws in colour `aid`, its HUD seat), as the relay
    /// associated it; absent before the relay seated the player, outside a
    /// match and on servers before 3.1 (the apps then take aid = slot).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub aid: Option<u8>,
    /// v3.1 B9: 1 or 2 while the relay judges that this player slows the
    /// room (who leaves the sets late, not the ping; with late fill: whose
    /// keys are being replaced); absent = no mark, outside a match, and on
    /// servers before B9 or with `--slow-mark off`. Shown to everybody.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub slow: Option<u8>,
    /// 3.5 VI-1: why a "gone" player is gone: `"left"` = the player left on
    /// purpose ("Odadan çık", a clean end of its relay session); absent = the
    /// connection was lost, or the server does not say (today's "koptu").
    /// Only ever present together with `net_state` "gone". Additive: an older
    /// app ignores it; an app on an older server sees none and shows "koptu".
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub gone_why: Option<String>,
}

/// [`RoomSummary`] plus `features` (V22: `["party"]` on a server that takes
/// SetLocalPlayers).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RoomSummaryExt {
    #[serde(flatten)]
    pub s: RoomSummary,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub features: Option<Vec<String>>,
    /// V3-HOSTMIG F2: the re-home tag the room was created with
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rehome_of: Option<String>,
    /// v3.1 LCAP: the room's key-delay ceiling in force (DS frames; rooms
    /// created with `l_max` only)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub l_max: Option<u32>,
    /// SEY-7 (with `features` "spectate"): watch8 (16 hex) of the room's owner, or of the match's parent during a
    /// match; the app greys "İzle" out when it is not its own
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub watch: Option<String>,
    /// SEY-7: spectators registered in the room (waiting and watching), and the room's limit (8)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spectators: Option<u8>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spectators_max: Option<u8>,
    /// SEY-7: seconds since the running match was started (an upper bound of the DataSharing session's age)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub match_age_s: Option<u32>,
    /// BOT-1 (with `features` "takeover"): the running match's computer players' seats nobody has taken yet
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub com_seats: Option<u8>,
    /// GEC-1 (with `features` "takeover"): the running match's EMPTY seats a newcomer may join (a newcomer goes to an empty
    /// seat first, so `com_seats` counts what is left of the computer seats after them); absent while there is none
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub free_seats: Option<u8>,
    /// SEC-8: true for a private room (its `room_name` and `host_name` are replaced by [`PRIVATE_ROOM_NAME`] and an empty
    /// string in the list); absent for a public room
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub private: Option<bool>,
}

/// BOT-1 (`RoomDetailExt.takers`): a newcomer of the running match: waiting for a computer player's seat (`aid` None
/// until the relay gave it one) or playing it (`done`: the seat is a human seat in the game since a round start).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Taker {
    pub name: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub aid: Option<u8>,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub done: bool,
    /// 3.6 A-YERINE-GEC (H-120): the relay's round trip of the newcomer's session (ms), as a member's `rtt_ms`; absent before
    /// a sample (an older server never writes it, an older app ignores it)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rtt_ms: Option<u32>,
    /// 3.7 X-GIRIS (H-106): the voice seat of the newcomer that plays (`Spectating.voice.slot` of its own registration), so the others
    /// show its speaking mark on its bomber; absent before it plays and on servers before 3.7
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub voice: Option<u8>,
}

/// v3.1 B13: one pick of the running match (`RoomDetailExt.bets`). `slot` =
/// the bettor's lobby slot, `pick` = the DS aid it picked, `pts` = what the
/// pick is worth (the players alive when it was made), `rnd` = the app's
/// round key. The server keeps the two newest rounds of every slot.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct BetWire {
    pub slot: u8,
    pub pick: u8,
    pub pts: u8,
    pub rnd: u32,
    /// 3.6 D-KAHIN: the pick's game tick of the round ([`ClientRequest::SetBet`] `at`); absent for a pick without one (an older
    /// app reads the list as before)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub at: Option<u32>,
}

/// [`RoomDetail`] with [`LobbyPlayerExt`] players (same field order).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RoomDetailExt {
    pub room_id: String,
    pub room_name: String,
    pub max_players: usize,
    pub in_game: bool,
    pub players: Vec<LobbyPlayerExt>,
    pub chat: Vec<String>,
    /// V3-HOSTMIG F2: the running match (rooms with host migration only)
    #[serde(rename = "match", default, skip_serializing_if = "Option::is_none")]
    pub match_: Option<MatchInfo>,
    /// v3.1 LCAP + B10: the room's ceiling and recommendation (rooms created
    /// with `l_max` only)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub lcap: Option<RoomLcap>,
    /// v3.1 B13: the picks of the running match (empty list = the server takes
    /// bets and nobody has picked); absent outside a match and on servers
    /// without the feature
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub bets: Option<Vec<BetWire>>,
    /// SEY-7: the spectators' names (a watchable room, outside a match only)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spectators: Option<Vec<String>>,
    /// SEY-7: the spectators' number (a watchable room, in and outside a match)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spectator_count: Option<u8>,
    /// 3.5 VI-1: the newest players who left the room (at most [`DEPARTED_MAX`]), oldest first, so that
    /// the others can say "X left the room" or "X lost the connection" once. `n` counts the room's
    /// departures from 1 (an app remembers the newest `n` it has shown; the first state it sees only sets
    /// that mark). Absent while nobody has left and on servers before VI-1.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub departed: Option<Vec<Departed>>,
    /// BOT-1: the running match's newcomers for computer seats (absent while there is none, and on servers without it)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub takers: Option<Vec<Taker>>,
    /// SEC-3 (SEC1-02): the requesting seat's voice key (32 hex; B2V/2's HKDF input), only in the seat's own answers
    /// (JoinedRoom, and the RoomState of its PollRoom / SetReady / StartGame with its token). Made by the server from a
    /// per-room secret that is new for every match, and from the seat's token; it crosses the network only inside the
    /// encrypted lobby (B2L/3).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub voice_key: Option<String>,
    /// SEC-8: a private room's join code (6 symbols of [`ROOM_CODE_ALPHABET`]), only in the answers to the room's current
    /// host (the creator's JoinedRoom, then the RoomState of its own requests); it crosses the network only inside the
    /// encrypted lobby (B2L/3) and is never logged.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub join_code: Option<String>,
    /// ODA-YETKI (3.5): true when the server takes CloseRoom and TransferHost for this room (a dedicated server with
    /// `--owner-ops on`); absent elsewhere, so an app shows "Odayı kapat" / "Sahipliği devret" only where they work.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub owner_ops: Option<bool>,
    /// 3.7 W-LIDER: true when the server counts this room's finished games into its leaderboard (`--stats on`); absent elsewhere, so
    /// an app sends StatsReport only where it is taken.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub stats: Option<bool>,
    /// 3.7 P-LANCAST (LAN servers with the set store): `cast_ok` true = the room's owner may turn the cast on (CastHost);
    /// `cast` true = the owner turned it on: this room's matches can be watched over the internet (every member's app shows
    /// it). Absent elsewhere (the line before 3.7, byte for byte).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cast_ok: Option<bool>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cast: Option<bool>,
    /// 3.7 X-GIRIS (H-125): the running match's DataSharing session is open and these members' devices are not in it (they came too
    /// late, or never connected). In the first seconds of every match it also names the members whose games are still associating
    /// again (the session opens before them), so an app acts on it only when its own game is not on that way. Absent while everybody plays, before the session opens, outside a match and on servers before
    /// 3.7 (the line is then byte-identical). An older app ignores it.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub left_out: Option<LeftOut>,
}

/// 3.7 X-GIRIS (`RoomDetailExt.left_out`): the lobby slots of the members that are not in the running match (no virtual players), and
/// how many seats a newcomer may take in it now (SpectateRoom mode "take"; absent = none, or the match takes no newcomers).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LeftOut {
    pub slots: Vec<u8>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub seats: Option<u8>,
}

/// 3.5 VI-1: one departure (`RoomDetailExt.departed`). `why` = `"left"` (LeaveRoom) or `"lost"` (the lobby
/// pruned a member that stopped polling). Virtual (party) players are not listed.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Departed {
    pub n: u32,
    pub name: String,
    pub why: String,
}

/// SEC-8: what the room list shows in place of a private room's name.
pub const PRIVATE_ROOM_NAME: &str = "Ozel oda";

/// How many departures a room state lists.
pub const DEPARTED_MAX: usize = 4;

/// [`LaunchInstruction`] plus `party` (V22: the owner's virtual players in
/// key order; only in the owner's own launch).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LaunchInstructionExt {
    #[serde(flatten)]
    pub l: LaunchInstruction,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub party: Option<Vec<PartySlot>>,
    /// REJOIN-1: this player's return key for the running match (32 hex; `--rejoin on` servers, watchable matches)
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rejoin: Option<String>,
}

/// 3.5 SURUM-BILDIRIM (docs/v35/SURUM-BILDIRIM.md, ruling 265): the newest released version a dedicated server announces in
/// its room list (`RoomList.latest`). Only a notice: the app shows it as plain text and never opens, downloads or runs
/// anything. `build` is the release's build number (the commit count the apps show beside the version, "3.5 (1234)"); an app
/// whose own build number is lower shows the card once per start. `download` is one short line of text (a web address, for
/// example), shown as text only.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct LatestVersion {
    pub version: String,
    pub build: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub download: Option<String>,
}

/// SURUM-BILDIRIM: the bounds of [`LatestVersion`] (the server refuses to start with values outside them; the apps drop a
/// notice that breaks them, and clean the download line again on their side).
pub const LATEST_VERSION_MAX: usize = 16;
pub const LATEST_DOWNLOAD_MAX: usize = 120;

impl LatestVersion {
    /// The operator's settings checked: `version` 1..=16 of `0-9 A-Z a-z . - + space` (no space at either end); `build`
    /// 1..=2^31-1; `download` (optional; empty = none) at most 120 characters, none of them a control character (C0, DEL,
    /// C1), a line or paragraph separator, a bidirectional control or a zero-width character. Nothing is altered: a bad
    /// value is an error, so what the operator typed is exactly what the apps receive.
    pub fn checked(version: &str, build: u64, download: Option<&str>) -> Result<LatestVersion, String> {
        let v_ok = !version.is_empty()
            && version.chars().count() <= LATEST_VERSION_MAX
            && version.chars().all(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '+' | ' '))
            && !version.starts_with(' ')
            && !version.ends_with(' ');
        if !v_ok {
            return Err(format!("version must be 1..={} of 0-9 A-Z a-z . - + (inner spaces)", LATEST_VERSION_MAX));
        }
        if build == 0 || build > i32::MAX as u64 {
            return Err("build must be 1..=2147483647".into());
        }
        let download = match download.map(str::trim) {
            None | Some("") => None,
            Some(d) => {
                if d.chars().count() > LATEST_DOWNLOAD_MAX {
                    return Err(format!("download must be at most {} characters", LATEST_DOWNLOAD_MAX));
                }
                if let Some(c) = d.chars().find(|c| !notice_char_ok(*c)) {
                    return Err(format!("download holds a control or invisible character (U+{:04X})", c as u32));
                }
                Some(d.to_string())
            }
        };
        Ok(LatestVersion { version: version.to_string(), build: build as u32, download })
    }
}

/// SURUM-BILDIRIM: a character the notice may show (the C++ app's `ui/update_notice.h` has the same rule).
pub fn notice_char_ok(c: char) -> bool {
    let u = c as u32;
    !(u < 0x20
        || (0x7f..=0x9f).contains(&u)
        || (0x200b..=0x200f).contains(&u)
        || (0x2028..=0x202e).contains(&u)
        || (0x2060..=0x206f).contains(&u)
        || u == 0xfeff
        || (0xfff9..=0xfffb).contains(&u))
}

/// [`ServerResponse`] as the server writes it since V22.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum ServerResponseExt {
    RoomList {
        rooms: Vec<RoomSummaryExt>,
        /// 3.5 SURUM-BILDIRIM: the newest released version, as the dedicated server's operator set it ([`LatestVersion`]);
        /// absent = not configured, a LAN server, or a server before SURUM-BILDIRIM (the line is then byte-identical).
        #[serde(default, skip_serializing_if = "Option::is_none")]
        latest: Option<LatestVersion>,
        /// 3.7 P-LANCAST: the server's cast rooms (a dedicated server with `--lan-cast on` writes it, 0 included; the app then
        /// asks ListCasts when it is above 0). Absent = the line before 3.7, byte for byte.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        cast_rooms: Option<u32>,
    },
    JoinedRoom {
        assigned_slot: u8,
        room: RoomDetailExt,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        player_token: Option<String>,
    },
    RoomState {
        room: RoomDetailExt,
        launch: Option<LaunchInstructionExt>,
    },
    LeftRoom,
    Error {
        message: String,
        /// V3-HOSTMIG F2: a machine-readable reason ([`ERROR_ROOM_MOVED`])
        #[serde(default, skip_serializing_if = "Option::is_none")]
        code: Option<String>,
    },
    /// SEY-7: as [`ServerResponse::Spectating`]; REJOIN-1: `rejoin` for a returning station's registration.
    Spectating {
        room_id: String,
        spect: u8,
        spect_token: String,
        view: SpectView,
        launch: Option<SpectLaunch>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        rejoin: Option<RejoinInfo>,
        /// RJ-SES: the voice seat of a returning station / live newcomer without a lobby seat (after `rejoin`)
        #[serde(default, skip_serializing_if = "Option::is_none")]
        voice: Option<SpectVoice>,
        /// 3.6 D-KUCUK H-341: the match's picks and the players' lobby slots for a returning station (after `voice`)
        #[serde(default, skip_serializing_if = "Option::is_none")]
        bets: Option<RejoinBets>,
    },
    /// B5-1: as [`ServerResponse::ReplayList`] (3.7 P-YEREL: with `upload`).
    ReplayList {
        items: Vec<ReplayItem>,
        page: u32,
        more: bool,
        total: u32,
        #[serde(default, skip_serializing_if = "is_false")]
        upload: bool,
        /// 3.7 Y-LANESIT: true = an upload may carry the match's round points (ReplayUpBegin `points`); absent = never send them
        #[serde(default, skip_serializing_if = "is_false")]
        upload_points: bool,
        /// 3.7 Z-SUNUCU: the commentator's list version this server takes (SpikerGet / SpikerWrite); absent = never send them
        #[serde(default, skip_serializing_if = "is_zero_u32")]
        spiker: u32,
    },
    /// B5-1: as [`ServerResponse::ReplayPart`].
    ReplayPart { id: String, offset: u64, total: u64, sha256: String, data: String },
    /// EVT-SRV: the answer of ListEvents (`total` = events, `more` = a later page has items, `now_unix` = the
    /// server's clock).
    EventList {
        items: Vec<EventView>,
        page: u32,
        more: bool,
        total: u32,
        now_unix: u64,
        /// EVT-BELKI: this server knows "maybe" (sent only when the request said `maybe: true`; absent = not known)
        #[serde(default, skip_serializing_if = "is_false")]
        maybe: bool,
    },
    /// EVT-SRV: the answer of CreateEvent (with `token`), EditEvent and AnswerEvent (without).
    EventSaved {
        event: EventView,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        token: Option<String>,
    },
    /// EVT-SRV: the answer of DeleteEvent.
    EventDeleted { id: String },
    /// 3.6 DURUM-ROLE: the answer of SeedPoll and JoinAnswer: the newcomers that asked for the state.
    SeedState { room_id: String, joins: Vec<JoinAsk> },
    /// 3.7 P-LANCAST: the answer of CastOpen and CastPoll: the cast room, its token, its watchers, and while the LAN match runs
    /// the source's ticket for the match's relay room (`launch`, written as `null` while there is none).
    CastState { room_id: String, cast_token: String, in_game: bool, watchers: u8, launch: Option<SpectLaunch> },
    /// 3.7 P-LANCAST: the answer of ListCasts.
    CastList { rooms: Vec<CastSummary> },
    /// 3.6 H-GUNLUK-YUKLE: the answer of LogBegin: the upload's id (32 hex), the most bytes one LogPart may carry and the most
    /// bytes the server takes per upload.
    LogReady { up: String, part_max: u32, max_bytes: u64 },
    /// H-GUNLUK-YUKLE: the answer of a LogPart that is not the last: the next offset the server expects.
    LogAck { up: String, next: u64 },
    /// H-GUNLUK-YUKLE: the answer of the last LogPart: the upload is stored (`id` = its short id, 8 hex; `bytes` = what was
    /// stored).
    LogDone { up: String, id: String, bytes: u64 },
    /// 3.7 P-YEREL: the answer of ReplayUpBegin: the upload's id (32 hex), the most bytes one part may carry, the most bytes
    /// one upload may have.
    ReplayUpReady { up: String, part_max: u32, max_bytes: u64 },
    /// 3.7 P-YEREL: the answer of a ReplayUpPart that is not the last: the next offset the server expects.
    ReplayUpAck { up: String, next: u64 },
    /// 3.7 P-YEREL: the answer of the last ReplayUpPart: the match id (64 hex) under which others find it; `stored` false =
    /// the server already had this match (nothing was replaced).
    ReplayUpDone {
        up: String,
        id: String,
        stored: bool,
        /// 3.7 Y-LANESIT: the upload's round points were stored with it (absent = none sent, or not kept: the match plays without
        /// round jumps)
        #[serde(default, skip_serializing_if = "is_false")]
        points: bool,
    },
    /// 3.7 W-LIDER: the answer of StatsList: the column names of every row's `s`, the order used, the rows the server holds
    /// (`total`, hidden devices left out), the top rows and the asking device's own rows.
    StatsTable { cols: Vec<String>, sort: String, total: u32, rows: Vec<StatsRowWire>, mine: Vec<StatsRowWire> },
    /// 3.7 W-LIDER: the answer of StatsMine: the device's choice as stored, and how many rows a reset deleted.
    StatsDone { on: bool, removed: u32 },
    /// 3.7 Z-SUNUCU: the written lines of match `id`: the list version they were written from, the style's code, one line per moment.
    SpikerLines { id: String, v: u32, style: String, lines: Vec<crate::proto::spiker::Line> },
    /// 3.7 Z-SUNUCU: no lines (yet): `state` = [`SPIKER_NONE`] | [`SPIKER_WRITING`] | [`SPIKER_FAILED`]; `wait_ms` = ask again then.
    SpikerState {
        id: String,
        state: String,
        #[serde(default, skip_serializing_if = "is_zero_u32")]
        wait_ms: u32,
    },
}

impl From<LobbyPlayer> for LobbyPlayerExt {
    fn from(p: LobbyPlayer) -> Self {
        LobbyPlayerExt { p, owner_slot: None, caps: None, aid: None, slow: None, gone_why: None }
    }
}

impl From<RoomDetail> for RoomDetailExt {
    fn from(r: RoomDetail) -> Self {
        RoomDetailExt {
            room_id: r.room_id,
            room_name: r.room_name,
            max_players: r.max_players,
            in_game: r.in_game,
            players: r.players.into_iter().map(Into::into).collect(),
            chat: r.chat,
            match_: None,
            lcap: None,
            bets: None,
            spectators: None,
            spectator_count: None,
            departed: None,
            takers: None,
            voice_key: None,
            join_code: None,
            owner_ops: None,
            stats: None,
            cast_ok: None,
            cast: None,
            left_out: None,
        }
    }
}

impl From<RoomDetailExt> for RoomDetail {
    fn from(r: RoomDetailExt) -> Self {
        RoomDetail {
            room_id: r.room_id,
            room_name: r.room_name,
            max_players: r.max_players,
            in_game: r.in_game,
            players: r.players.into_iter().map(|p| p.p).collect(),
            chat: r.chat,
        }
    }
}

impl From<ServerResponse> for ServerResponseExt {
    /// No extension set: serializes byte-identically to the original.
    fn from(r: ServerResponse) -> Self {
        match r {
            ServerResponse::RoomList { rooms } => ServerResponseExt::RoomList {
                latest: None,
                cast_rooms: None,
                rooms: rooms.into_iter().map(|s| RoomSummaryExt { s, features: None, rehome_of: None, l_max: None, watch: None, spectators: None, spectators_max: None, match_age_s: None, com_seats: None, free_seats: None, private: None }).collect(),
            },
            ServerResponse::JoinedRoom { assigned_slot, room, player_token } => {
                ServerResponseExt::JoinedRoom { assigned_slot, room: room.into(), player_token }
            }
            ServerResponse::RoomState { room, launch } => ServerResponseExt::RoomState {
                room: room.into(),
                launch: launch.map(|l| LaunchInstructionExt { l, party: None, rejoin: None }),
            },
            ServerResponse::LeftRoom => ServerResponseExt::LeftRoom,
            ServerResponse::Error { message } => ServerResponseExt::Error { message, code: None },
            ServerResponse::Spectating { room_id, spect, spect_token, view, launch } => {
                ServerResponseExt::Spectating { room_id, spect, spect_token, view, launch, rejoin: None, voice: None, bets: None }
            }
            ServerResponse::ReplayList { items, page, more, total, upload, upload_points, spiker } => {
                ServerResponseExt::ReplayList { items, page, more, total, upload, upload_points, spiker }
            }
            ServerResponse::ReplayPart { id, offset, total, sha256, data } => ServerResponseExt::ReplayPart { id, offset, total, sha256, data },
            ServerResponse::EventList { items, page, more, total, now_unix, maybe } => ServerResponseExt::EventList { items, page, more, total, now_unix, maybe },
            ServerResponse::EventSaved { event, token } => ServerResponseExt::EventSaved { event, token },
            ServerResponse::EventDeleted { id } => ServerResponseExt::EventDeleted { id },
            ServerResponse::SeedState { room_id, joins } => ServerResponseExt::SeedState { room_id, joins },
            ServerResponse::CastState { room_id, cast_token, in_game, watchers, launch } => ServerResponseExt::CastState { room_id, cast_token, in_game, watchers, launch },
            ServerResponse::CastList { rooms } => ServerResponseExt::CastList { rooms },
            ServerResponse::LogReady { up, part_max, max_bytes } => ServerResponseExt::LogReady { up, part_max, max_bytes },
            ServerResponse::LogAck { up, next } => ServerResponseExt::LogAck { up, next },
            ServerResponse::LogDone { up, id, bytes } => ServerResponseExt::LogDone { up, id, bytes },
            ServerResponse::ReplayUpReady { up, part_max, max_bytes } => ServerResponseExt::ReplayUpReady { up, part_max, max_bytes },
            ServerResponse::ReplayUpAck { up, next } => ServerResponseExt::ReplayUpAck { up, next },
            ServerResponse::ReplayUpDone { up, id, stored, points } => ServerResponseExt::ReplayUpDone { up, id, stored, points },
            ServerResponse::StatsTable { cols, sort, total, rows, mine } => ServerResponseExt::StatsTable { cols, sort, total, rows, mine },
            ServerResponse::StatsDone { on, removed } => ServerResponseExt::StatsDone { on, removed },
            ServerResponse::SpikerLines { id, v, style, lines } => ServerResponseExt::SpikerLines { id, v, style, lines },
            ServerResponse::SpikerState { id, state, wait_ms } => ServerResponseExt::SpikerState { id, state, wait_ms },
        }
    }
}

impl From<ServerResponseExt> for ServerResponse {
    /// Drops the V22 fields (what a pre-V22 reader sees).
    fn from(r: ServerResponseExt) -> Self {
        match r {
            ServerResponseExt::RoomList { rooms, .. } => ServerResponse::RoomList { rooms: rooms.into_iter().map(|s| s.s).collect() },
            ServerResponseExt::JoinedRoom { assigned_slot, room, player_token } => {
                ServerResponse::JoinedRoom { assigned_slot, room: room.into(), player_token }
            }
            ServerResponseExt::RoomState { room, launch } => {
                ServerResponse::RoomState { room: room.into(), launch: launch.map(|l| l.l) }
            }
            ServerResponseExt::LeftRoom => ServerResponse::LeftRoom,
            ServerResponseExt::Error { message, .. } => ServerResponse::Error { message },
            ServerResponseExt::Spectating { room_id, spect, spect_token, view, launch, .. } => {
                ServerResponse::Spectating { room_id, spect, spect_token, view, launch }
            }
            ServerResponseExt::ReplayList { items, page, more, total, upload, upload_points, spiker } => {
                ServerResponse::ReplayList { items, page, more, total, upload, upload_points, spiker }
            }
            ServerResponseExt::ReplayPart { id, offset, total, sha256, data } => ServerResponse::ReplayPart { id, offset, total, sha256, data },
            ServerResponseExt::EventList { items, page, more, total, now_unix, maybe } => ServerResponse::EventList { items, page, more, total, now_unix, maybe },
            ServerResponseExt::EventSaved { event, token } => ServerResponse::EventSaved { event, token },
            ServerResponseExt::EventDeleted { id } => ServerResponse::EventDeleted { id },
            ServerResponseExt::SeedState { room_id, joins } => ServerResponse::SeedState { room_id, joins },
            ServerResponseExt::CastState { room_id, cast_token, in_game, watchers, launch } => ServerResponse::CastState { room_id, cast_token, in_game, watchers, launch },
            ServerResponseExt::CastList { rooms } => ServerResponse::CastList { rooms },
            ServerResponseExt::LogReady { up, part_max, max_bytes } => ServerResponse::LogReady { up, part_max, max_bytes },
            ServerResponseExt::LogAck { up, next } => ServerResponse::LogAck { up, next },
            ServerResponseExt::LogDone { up, id, bytes } => ServerResponse::LogDone { up, id, bytes },
            ServerResponseExt::ReplayUpReady { up, part_max, max_bytes } => ServerResponse::ReplayUpReady { up, part_max, max_bytes },
            ServerResponseExt::ReplayUpAck { up, next } => ServerResponse::ReplayUpAck { up, next },
            ServerResponseExt::ReplayUpDone { up, id, stored, points } => ServerResponse::ReplayUpDone { up, id, stored, points },
            ServerResponseExt::StatsTable { cols, sort, total, rows, mine } => ServerResponse::StatsTable { cols, sort, total, rows, mine },
            ServerResponseExt::StatsDone { on, removed } => ServerResponse::StatsDone { on, removed },
            ServerResponseExt::SpikerLines { id, v, style, lines } => ServerResponse::SpikerLines { id, v, style, lines },
            ServerResponseExt::SpikerState { id, state, wait_ms } => ServerResponse::SpikerState { id, state, wait_ms },
        }
    }
}
