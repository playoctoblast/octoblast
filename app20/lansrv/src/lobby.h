// app20/lansrv/src/lobby.h -- the lobby of the in-process LAN server (ruling 69 F4; docs/V3_LANSRV.md commit 4).
//
// Port of net/blt2-net/src/lobby.rs and lobby_party.rs at 77c6eb5 for LAN mode (one JSON line per TCP connection,
// serde's shapes through app20/app/lobby_proto.cpp, reused read-only):
//   * rooms ODA-NNN, slots, tokens (a token acts only for its slot; a request without a token is refused in every mode since 3.5, SEC1-06), the
//     launch per player with its own ticket, in_game reset on the relay's RoomEmpty, stale players pruned after
//     25 s (relay-alive players stay during a match), a start nobody connected to undone after 90 s;
//   * the abuse limits (create/join per source, chat per player, connection and request caps, strikes in the
//     IO shell), text cleaning, the 8 KB chat budget, the 32 KB response cap;
//   * V22 party (SetLocalPlayers, virtual players, owner_slot/features/party in the responses) -- taken only when
//     --party is on AND the relay core plays virtual stations (RelayPort::party_supported; the commit 4 stub
//     does not, so blt2-lansrv accepts --party on but does not advertise it yet).
// Sans-IO: every entry point takes the server clock (`now`, microseconds, suspension skipped by the IO shell).
//
// V3-HOSTMIG F2 lobby (stage 2: net/blt2-net lobby.rs, lobby_party.rs, proto/lobby.rs at v3/s2-net 1d57e4c; plan §3 F2
// "Lobby", §6 stage 2 commit 3), behind LobbyConfig::hostmig (the server's --hostmig) AND per room: a room uses host
// migration only when its creator's caps say hostmig (plan finding 2); every other room behaves, and answers,
// exactly as before. Checked against stage 2's golden transcripts (lobby_transcripts.json) by ctest lansrv_lobby.
//   * requests: CreateRoom / JoinRoom may carry "caps":{parent, lan_server, lan_port, hostmig} (serde SeatCaps: a
//     field of the wrong type makes the whole caps absent) and CreateRoom "rehome_of"; read only when --hostmig.
//   * in such a room: every seat's caps are kept (no caps = a legacy desktop: parent and LAN server) and listed in
//     the room state (players' "caps"); StartGame fixes match_parent (the owner's slot, PARENT ticket) and the
//     launch takes role and host slot from it; elect_host replaces promote_host and runs at any time, also in a
//     match: when the owner leaves, is absent (no poll for 6 s and no live relay session) or became the match's
//     host statue; the pick is the lowest present real slot with caps.parent, else the lowest present real slot;
//     chat "[Sistem] Oda sahibi artik X."; while a match's host statue stands its seat is never elected (S2 D7);
//   * the relay's HostStatue / ParentLost events mark the match ("match":{parent_slot, host_statue?, parent_lost?}
//     in the room state while in game) and add a chat line; RoomEmpty clears it;
//   * features: "hostmig" per room (after "party"); rehome_of (cut to 64 characters) in the room list;
//   * heartbeat(): a gap >= suspend_us of the server loop on the monotonic or the wall clock closes the LAN rooms
//     with host migration; a request naming one gets Error{message, code:"ROOM_MOVED"} for 120 s (plan finding 8).
// --hostmig stays off by default in blt2-lansrv until the relay core with the host statue (commit 5) is ported
// (docs/V3_LANSRV.md D3): a room must not be told it has host migration while its relay cannot make a statue.
//
// v3.1 LCAP + B10 (net/blt2-net lobby_lcap.rs, lcap.rs; PLAN 8.1 rulings 92, 93, 101), behind LobbyConfig::lcap: a
// CreateRoom with "l_max" makes an LCAP room (its pick clamped to 2..9); SetRoomOptions lets the owner change it until
// the match starts; StartGame gives the relay room the ceiling (pick, never above l_max_bound; 83 ms without a pick) with
// RelayPort::set_room_l_max when below the bound; PollRoom's "ping_ms" and the relay's MatchLcap events feed the room
// state's "lcap" (ceiling, bound, live recommendation, last match summary) and the room list's "l_max". Rooms created
// without "l_max" answer exactly as before.
//
// v3.1 B13 Oluler Bahsi (net/blt2-net lobby_bets.rs), behind LobbyConfig::bets: SetBet (a dead player's pick of the round's
// winner, while a match runs) and the response field "bets" ([{slot, pick, pts, rnd}] in the order the picks were made, `[]`
// while nobody picked = the capability; after "lcap"). Two newest rounds per slot, a leaving player's picks go, cleared at
// StartGame / match end / failed start. The server only stores; the apps judge.
//
// 3.5 SEC-8 (net/blt2-net lobby_private.rs; PLAN 8.1 ruling 166), lobby_private.cpp: private rooms (CreateRoom "private":true gives
// a join code; JoinRoom and SpectateRoom "code" must match it; the room list shows "Ozel oda"; wrong codes are throttled per
// source address; ROOM_CODE / ROOM_CODE_RATE / KICKED) and the host's KickPlayer (the seat leaves the lobby as with LeaveRoom;
// its token is remembered so the kicked app hears KICKED). 3.5 ODA-AT (ruling 254): the room counts each source address's kicks
// (loopback never); kicks 1 and 2 let it join again, the 3rd bans it from that room (KICK_BANNED, also a computer-seat take). A
// public room answers exactly as before.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "lan_limits.h"
#include "relay_port.h"
#include "voice_hub.h"

namespace lansrv {

using blt2::app::ClientRequest;
using blt2::app::LaunchInstruction;
using blt2::app::LobbyPlayer;
using blt2::app::LocalPlayerSpec;
using blt2::app::RoomDetail;
using blt2::app::RoomSummary;
using blt2::app::ServerResponse;

// SEC-3 (lobby.cpp; lobby.rs voice_key_of): a seat's voice key; RJ-SES also keys a returning station / newcomer with it
std::string voice_key_of(const std::array<uint8_t, 32>& secret, uint8_t slot, const std::string& token);

constexpr uint16_t DEFAULT_LOBBY_PORT = 26700;
constexpr uint16_t BASE_GAME_UDP_PORT = 26710;
constexpr uint32_t NET_PROTO = 2;
constexpr size_t CHAT_BYTES_CAP = 8192;
constexpr size_t PLAYER_NAME_CAP = 10;
constexpr size_t ABUSE_TABLE_SLOTS = 4096;
constexpr uint64_t START_TIMEOUT_US = 90000000;
constexpr uint64_t BIND_SECS = 40;   // 3.6 A-BAGLANAMAYAN (lobby.rs BIND_SECS): the default of LobbyConfig::bind_secs
constexpr uint64_t HOST_ABSENT_US = 6000000;   // F2: an owner silent this long is re-elected (lobby.rs HOST_ABSENT_SECS)
constexpr uint64_t SUSPEND_US = 5000000;       // F2: a server loop gap this long is a suspension (lobby.rs SUSPEND_US)
constexpr uint64_t MOVED_KEEP_US = 120000000;  // F2: a moved room's id answers ROOM_MOVED this long (MOVED_KEEP)
constexpr size_t REHOME_TAG_CAP = 64;          // F2: the longest re-home tag kept
constexpr size_t LOCAL_PLAYERS_MAX = 7;

extern const char* const ERR_CREATE_RATE;
extern const char* const ERR_JOIN_RATE;
extern const char* const ERR_CHAT_RATE;
extern const char* const ERR_NO_RANDOM;    // R-2 (3.5 LANSRV-PAR: also lobby_spect.cpp)
extern const char* const ERR_ROOM_MOVED;   // "Oda tasindi: sunucu bir sure durdu." (lobby.rs ERR_ROOM_MOVED)
extern const char* const ERROR_ROOM_MOVED; // Error.code "ROOM_MOVED"
extern const char* const FEATURE_PARTY;
extern const char* const FEATURE_HOSTMIG;

struct LobbyConfig {
  uint8_t mode = 0;  // wmnet::mode::LAN (the only mode blt2-lansrv runs)
  size_t max_conns = 64, max_conns_per_ip = 8, line_cap = 4096, max_rooms = 64, chat_cap = 120, room_name_cap = 32;
  uint64_t ticket_ttl_us = 600000000;
  std::string local_ip;
  uint64_t stale_secs = 25;
  double req_burst = 40, req_per_s = 20;
  bool rate_exempt_loopback = true;
  uint64_t read_deadline_ms = 10000;
  size_t max_rooms_per_ip = 4, max_players_per_ip = 16, resp_cap = 32 * 1024;
  bool party = true;  // --party (on in TEST builds, as blt2-server)
  double create_burst = 6, create_per_s = 0.1, join_burst = 16, join_per_s = 0.5, chat_burst = 6, chat_per_s = 1;
  uint32_t strike_limit = 20;
  uint64_t strike_window_secs = 60, ban_secs = 60;
  bool hostmig = false;  // --hostmig (F2); off by default here until the relay core is ported (D3)
  uint64_t host_absent_us = HOST_ABSENT_US;
  uint64_t suspend_us = SUSPEND_US;
  bool lcap = true;              // v3.1 LCAP + B10 (--lcap, default on)
  uint32_t l_max_bound = 5;      // v3.1 LCAP: the server's own ceiling (its relay policy's max; lobby.rs l_max_bound)
  bool bets = false;             // v3.1 B13 (lobby_bets.rs): SetBet and "bets" (blt2-lansrv --bets, default on there; off here)
  // 3.5 LANSRV-PAR (lobby_spect.rs; REJOIN-1 / REJOIN-LAN): the set store and the return keys of a LAN room
  // (blt2-lansrv `--rejoin on` sets both, as blt2-server `--mode lan --rejoin on`). A LAN server never has plain
  // spectators (SpectateRoom answers SPECT_OFF). Off = every answer as before.
  bool spectate = false;
  bool rejoin = false;
  // 3.5 BOT-2 (lobby.rs LobbyConfig::takeover, BOT-1): SpectateRoom mode "take" (the relay's takeover; needs rejoin)
  bool takeover = false;
  // 3.6 DURUM-LANSRV (lobby.rs LobbyConfig::seed, DURUM-ROLE): SeedHost, SeedPoll, JoinAnswer and the `seed` field of
  // SpectateRoom / RejoinRoom (the relay's seed; needs rejoin). Off (default) = the lobby before it, byte for byte (the new
  // requests answer SEED_OFF, the `seed` field is ignored).
  bool seed = false;
  // 3.7 Y-NOKTA (lobby.rs LobbyConfig::replay_points, 3.7 Y-LANESIT): the relay keeps the round points of its recordings
  // (`--replays on --replay-points on`): a SeedHost answer says `points`, so the match parent sends its replay points
  // (SPEC_SEED point P). Off (default) = the answer as before, byte for byte.
  bool replay_points = false;
  // 3.5 SW-ODA (ruling 148): the device that runs this server (loopback, or its own advertised address) is the room's
  // host device. When its own member leaves (LeaveRoom, or its seat times out) the room closes for everyone (the members'
  // next poll answers "Oda bulunamadi." = their RoomClosed card), and while that member is seated the room's owner never
  // moves to another member (AND11-2). Off = every answer as before (blt2-lansrv child of a desktop host).
  bool host_leave_closes = false;
  // 3.6 A-BAGLANAMAYAN (H-110; lobby.rs LobbyConfig::bind_secs): a started match waits this many seconds for every ticketed
  // seat to bind a relay session; a seat that has not by then is dropped from the starting match (the others are told, the
  // match goes on), the host's seat unbound = the start is undone. 0 = off. blt2-lansrv `--bind-secs N`.
  uint64_t bind_secs = BIND_SECS;
  bool rate_exempt(Ip4 ip) const { return rate_exempt_loopback && ip4_is_loopback(ip); }
  std::string limits_line() const;
};

// F2 seat caps (proto/lobby.rs SeatCaps). A seat without caps is a legacy desktop (Caps::legacy()).
struct Caps {
  bool parent = false, lan_server = false, hostmig = false;
  std::optional<int> lan_port;  // u16
  static Caps legacy() {
    Caps c;
    c.parent = true;
    c.lan_server = true;
    return c;
  }
  bool operator==(const Caps& o) const {
    return parent == o.parent && lan_server == o.lan_server && hostmig == o.hostmig && lan_port == o.lan_port;
  }
};

// F2: the running match of a room with host migration (proto/lobby.rs MatchInfo, RoomDetailExt.match).
struct MatchInfo {
  uint8_t parent_slot = 0;
  bool host_statue = false, parent_lost = false;
};

// Trim, drop control characters, keep at most `max` chars, trim again (lobby::clean_text, Unicode-aware).
std::string clean_text(const std::string& s, size_t max);
// lobby::clean_name (SEC1-19): clean_text at the player name cap, leading '[' dropped.
std::string clean_name(const std::string& s);
// V22: the in-game name of a virtual station (ASCII 0x20-0x7E, at most 10, trailing spaces cut; empty -> P<slot+1>).
std::string game_name(const std::string& name, uint8_t slot);
bool utf8_valid(const std::string& s);
// str::trim: Unicode White_Space at both ends.
std::string trim_unicode(const std::string& s);

struct AbuseCounters {
  uint64_t create_limited = 0, join_limited = 0, chat_limited = 0, unauthorized = 0;
};

// One request as the lobby sees it: the app's ClientRequest plus the F2 extension fields.
struct LobbyRequest {
  ClientRequest req;
  std::optional<Caps> caps;              // CreateRoom / JoinRoom
  std::optional<std::string> rehome_of;  // CreateRoom
  std::optional<uint32_t> l_max;         // v3.1 LCAP: CreateRoom "l_max" (request_ext: a u32, else absent)
  std::optional<uint32_t> ping_ms;       // v3.1 B10: PollRoom "ping_ms"
  bool take = false;                     // 3.5 BOT-2 (request_ext, BOT-1): CreateRoom / JoinRoom "take" (true only)
  std::optional<std::string> sim;        // 3.7 P-YEREL-LANSRV (REPLAY-SIMID): CreateRoom / JoinRoom "sim" (64 lowercase hex, else absent)
  std::optional<uint8_t> com;            // 3.5 BOT-2: PollRoom "com" (aid bitmap, aids 1..7; anything else absent)
  std::optional<uint8_t> free;           // 3.5 GEC-1: PollRoom "free" (the empty seats; the same rule as com)
  // 3.5 LANSRV-PAR: the spectator lane's requests (lobby_proto.cpp parses them on the app side only): SpectateRoom,
  // PollSpectate, LeaveSpectate, RejoinRoom (serde shapes of proto/lobby.rs); `req.kind` names which one
  bool spect_req = false;
  // 3.6 DURUM-LANSRV (lobby_seed.rs, proto/lobby.rs SeedHost / SeedPoll / JoinAnswer; request_ext `seed`): with spect_req,
  // a seed request (req.room_id, req.slot, req.player_token; SeedHost: req.watch; JoinAnswer: seed_spect, seed_accept)
  enum class SeedReq : uint8_t { None, Host, Poll, Answer } seed_req = SeedReq::None;
  bool seed = false;                     // SpectateRoom / RejoinRoom "seed" (true only)
  uint8_t seed_spect = 0;                // JoinAnswer.spect
  bool seed_accept = false;              // JoinAnswer.accept
  // 3.7 P-LANCAST (lobby_cast.rs, proto/lobby.rs CastHost): with spect_req, CastHost (req.room_id, req.slot, req.player_token,
  // req.watch, cast_on); Other = CastOpen / CastPoll / CastClose / ListCasts (a dedicated server's; here CAST_OFF)
  enum class CastReq : uint8_t { None, Host, Other } cast_req = CastReq::None;
  bool cast_on = false;
  // 3.7 N-DONUS (request_ext `end`, proto/lobby.rs end_code): LeaveSpectate's reason (1..40 of a-z 0-9 _ @, else absent); logged only
  std::optional<std::string> end;
};

// One response: the app's ServerResponse plus extension fields the lobby JSON of app20/app does not know yet
// (stage 3 commit 1 adds them there); lobby_wire appends each last in its object, as serde's flattened extensions.
struct LobbyResponse {
  ServerResponse resp;
  std::optional<std::string> error_code;                       // Error: "ROOM_MOVED"
  std::map<std::string, std::string> summary_rehome_of;        // RoomList: room_id -> rehome_of
  std::map<int, Caps> player_caps;                             // JoinedRoom / RoomState: slot -> caps
  std::optional<MatchInfo> room_match;                         // JoinedRoom / RoomState: "match"
  std::map<int, int> player_aid;                               // v3.1 NAME-SEAT: slot -> "aid" (after caps)
  std::map<int, int> player_slow;                              // v3.1 B9 (3.5 LANSRV-OZET): slot -> "slow" 1 or 2 (after aid)
  std::map<std::string, int> summary_l_max;                    // v3.1 LCAP: RoomList room_id -> "l_max" (after rehome_of)
  std::optional<blt2::app::RoomLcap> room_lcap;                // v3.1 LCAP + B10: JoinedRoom / RoomState "lcap" (after match)
  std::optional<std::vector<blt2::app::BetWire>> room_bets;    // v3.1 B13: JoinedRoom / RoomState "bets" (after lcap)
  std::map<int, std::string> player_gone_why;                  // 3.5 VI-1: slot -> "gone_why" (after aid)
  std::optional<std::vector<blt2::app::Departed>> room_departed;   // 3.5 VI-1: "departed" (after bets)
  std::map<std::string, int> summary_com_seats;                    // 3.5 BOT-2: RoomList room_id -> "com_seats" (after l_max)
  std::map<std::string, int> summary_free_seats;                   // 3.5 GEC-1: RoomList room_id -> "free_seats" (after com_seats)
  std::optional<std::vector<blt2::app::Taker>> room_takers;        // 3.5 BOT-2: "takers" (after departed)
  std::set<std::string> summary_private;                           // 3.5 SEC-8: RoomList room_id -> "private":true (after free_seats)
  std::optional<std::string> room_join_code;                       // 3.5 SEC-8: the host's "join_code" (after voice_key)
  std::optional<std::string> room_voice_key;   // SEC-3 (lobby.rs extend_voice): the requesting seat's "voice_key" (after takers)
  // 3.7 P-LANCAST (lobby_cast.rs extend_cast): JoinedRoom / RoomState "cast_ok" (the owner may turn the cast on) and "cast"
  // (it is on: every member's badge), after join_code
  bool room_cast_ok = false, room_cast = false;
  std::optional<blt2::app::LeftOut> room_left_out;   // 3.7 X-GIRIS (RoomDetailExt.left_out), after cast
};

// 3.6 DURUM-LANSRV (proto/lobby.rs JoinAsk): one newcomer of the running match that wants the round-start state
struct SeedJoin {
  uint8_t spect = 0;
  std::string name, state;
  bool ret = false;
};
// lobby_seed.rs seed_state: the SeedState answer (serde's shape: {"SeedState":{"room_id":..,"joins":[..]}})
LobbyResponse seed_state_response(const std::string& room_id, const std::vector<SeedJoin>& joins);

class Lobby {
 public:
  Lobby(LobbyConfig cfg, RelayPort* relay);

  LobbyConfig cfg;
  AbuseCounters abuse;

  LobbyResponse handle(uint64_t now, const LobbyRequest& r, Ip4 peer);
  // Periodic housekeeping without a request (stale players, empty rooms, a start nobody connected to).
  void tick(uint64_t now);
  void on_relay_event(uint64_t now, const RelayEvent& ev);
  // F2 (plan finding 8; lobby.rs heartbeat_at): the server loop is alive at (monotonic, wall clock) microseconds.
  // A gap >= cfg.suspend_us since the last call on either clock means the server was suspended: in LAN mode with
  // --hostmig every room with host migration is closed and answers ROOM_MOVED from then on. Returns the room ids
  // closed (sorted).
  std::vector<std::string> heartbeat(uint64_t mono_us, uint64_t wall_us);
  // The same close for a pause the IO shell measured itself (its suspension-aware clock, or a test's injected gap).
  std::vector<std::string> on_pause(uint64_t gap_us, uint64_t mono_us);
  size_t room_count() const { return rooms_.size(); }
  // 3.5 SW-ODA: close every room at once (the in-process server is stopping); returns how many members (not the host
  // device's own) were seated
  size_t close_all_rooms();
  // 3.7 Q-CILA1 LAN46: how many times the host device's own member closed a room that still had other members (it only grows).
  // The in-process server keeps answering for its stop drain after such a close too: a stop that follows the leave at once (the
  // app hidden, ui/bg_policy.h) left the members' next poll a dead socket, and they waited for a re-home instead of the card.
  uint64_t host_closes_with_members() const { return host_closes_; }
  bool party_on() const;  // --party and a relay that plays virtual stations
  // V3-VOICE (lobby.rs set_voice / voice_sync; docs/V3_LANSRV.md §17): hand the room directory to the voice thread
  // from now on (syncs at once, then after every request and every tick). Each room's seated real players with
  // their lobby tokens are sent when they change, and the rooms that are gone are closed. A virtual (party) player
  // has no token, so a device has one voice seat: its own (one microphone per device, ruling 77).
  void set_voice(std::function<void(VoiceCmd)> sink);

 private:
  struct VPlayer {
    uint8_t owner;
    std::string game_name;
    uint8_t color;
  };
  struct Room {
    std::string room_id, room_name;
    int max_players = 8;
    bool in_game = false;
    std::vector<LobbyPlayer> players;
    std::map<uint8_t, std::string> tokens;
    // SEC-3 (lobby.rs LobbyRoom::voice_secret): never sent; a seat's voice key is voice_key_of(this, slot, token); new at
    // every match end
    std::array<uint8_t, 32> voice_secret{};
    std::map<uint8_t, uint64_t> last_seen;
    std::vector<std::string> chat;
    std::map<uint8_t, wmnet::Ticket> tickets;
    std::optional<uint32_t> relay_room;
    std::map<uint8_t, std::pair<std::string, uint32_t>> net;
    std::optional<uint64_t> started;
    std::map<uint8_t, Ip4> peers;
    std::map<uint8_t, VPlayer> virtuals;  // V22
    std::map<uint8_t, std::pair<double, uint64_t>> chat_rate;
    // F2: host migration for this room, the seats' caps (host-migration rooms only), the match parent fixed at
    // StartGame and what the relay reported about it, the re-home tag
    bool hostmig = false;
    std::map<uint8_t, Caps> caps;
    std::optional<uint8_t> match_parent;
    bool match_host_statue = false, match_parent_lost = false;
    std::optional<std::string> rehome_of;
    // v3.1 NAME-SEAT (lobby.rs LobbyRoom::aids): the DS aid of each slot in the running match, from the relay's
    // SeatMap events, latched (merge_seat_map); cleared at StartGame and when the match ends; listed as "aid"
    std::map<uint8_t, uint8_t> aids;
    std::optional<uint8_t> ds_slots;   // 3.7 X-GIRIS (lobby.rs LobbyRoom::ds_slots): the slots seen in the open DataSharing session
    // v3.1 B9 (lobby.rs LobbyRoom::slow): the relay's newest SlowMark of the running match, by slot; cleared with `aids`;
    // listed as "slow" (1 or 2) while the match runs
    std::array<uint8_t, 8> slow{};
    // v3.1 LCAP + B10 (lobby.rs LobbyRoom::lcap ..): the ceiling pick (an LCAP room when set), the last match summary,
    // the apps' pings and the relay's session round trips, by slot
    std::optional<uint32_t> lcap;
    std::optional<blt2::app::MatchLcap> lcap_last;
    std::optional<int> cush;   // 3.6 C-PAY-ODA (lobby_lcap.rs LobbyRoom::cush): the room's "Yetişme payı" 0 | 1 | 2 | 4; absent = "Oyuncu"
    std::optional<int> turbo;  // 3.6 TURBO-BOMBA (lobby_lcap.rs LobbyRoom::turbo): the room's turbo bomb key, on = 1..4 frames; absent = off
    std::map<uint8_t, uint32_t> pings;
    std::map<uint8_t, RelayEvent::LcapRtt> sess_rtt;
    // v3.1 B13 (lobby_bets.rs LobbyRoom::bets): the picks of the running match in the order they were made; cleared at
    // StartGame, when the match ends and when a start fails; two newest rounds per slot
    std::vector<blt2::app::BetWire> bets;
    // 3.5 VI-1 (lobby.rs LobbyRoom::left / departed / departed_n): the slots whose relay session ended with its own BYE in
    // the running match (cleared with `net`, and when the slot's state is no longer "gone"); the newest departures (at most
    // 4) and how many there were
    std::set<uint8_t> left;
    // 3.6 A-BAGLANAMAYAN (lobby.rs LobbyRoom::nobind / bind_host / bind_done): the real seats that had not bound a relay session
    // when bind_secs ran out (net_state "gone" with gone_why "nobind"), the seat that was the host at StartGame, and whether the
    // check ran for this match; cleared with `net`
    std::set<uint8_t> nobind;
    std::optional<uint8_t> bind_host;
    bool bind_done = false;
    std::vector<blt2::app::Departed> departed;
    uint32_t departed_n = 0;
    // 3.5 SEC-8 (lobby.rs LobbyRoom::code / kicked / kick_count): the private room's join code (empty = public), the tokens of the
    // seats the host removed (at most 8; true = that kick banned it) and (3.5 ODA-AT) how often each source address was kicked
    // from this room (at most 32 addresses)
    std::optional<std::string> code;
    std::vector<std::pair<std::string, bool>> kicked;
    std::vector<std::pair<Ip4, uint8_t>> kick_count;
    // 3.6 KATIL-1 (lobby.rs LobbyRoom::kicked_names, lobby_spect.rs rejoiner_of / kick_rejoiner): the names of the seats the host kicked from
    // the running match (a return keeps its name; cleared with the match), the returning station of a seat, and its kick (its
    // registration goes, its token is told KICKED / KICK_BANNED; returns its index and the relay room of its ticket)
    std::map<uint8_t, std::string> kicked_names;
    std::optional<std::pair<std::string, std::optional<Ip4>>> rejoiner_of(uint8_t slot) const;
    std::optional<std::pair<uint8_t, std::optional<uint32_t>>> kick_rejoiner(uint8_t slot, bool banned);
    bool is_private() const { return code.has_value(); }
    // 3.5 SW-ODA: host_leave_closes + the server's own address (set at creation); a seat whose source address is the
    // server device's own (loopback or `hd_ip`) is the host device's member
    bool hd_on = false;
    Ip4 hd_ip = 0;
    bool host_dev(uint8_t s) const;
    // 3.5 LANSRV-PAR (lobby_spect.rs RoomSpect): the watch identity each seat sent, the returning stations' registrations
    // (never in `players`), the match parent's watch fixed at StartGame (a watchable match only) and the current return
    // key of each real player's slot in the running match
    struct Spectator {
      uint8_t idx = 0;
      std::string name, token, watch;
      uint64_t last_poll = 0;
      std::optional<std::pair<wmnet::Ticket, uint32_t>> ticket;
      bool unwatchable = false, bound = false;
      std::optional<std::pair<uint8_t, uint8_t>> rejoin;   // (slot, aid)
      bool take = false;                    // 3.5 BOT-2 (BOT-1): a newcomer for a computer seat (mode "take")
      std::optional<uint8_t> take_aid;      // the seat the relay named once it is a human seat ("taken<aid>")
      std::optional<Ip4> peer;              // 3.6 KATIL-1: the source address a returning station registered from (the room's kick count)
      std::optional<uint32_t> rtt_ms;       // 3.6 A-YERINE-GEC (H-120): the relay's newest round trip of its driving session
      bool unnamed = false;                 // 3.6 A-YERINE-GEC (H-119): a newcomer sent no name; it is named after its seat
      // 3.6 DURUM-LANSRV (lobby_spect.rs Spectator.seed / seed_state): the registration's seed role (seed::seed_role: NONE,
      // HOST = the match parent's uploader, ASKED, OWN) and its newest state ("asked", "granted", ... JoinAsk.state)
      uint8_t seed = 0;
      std::string seed_state;
      // 3.7 P-LANCAST (lobby_spect.rs Spectator.cast, lobby_cast.rs): the room owner's cast registration (never counted as a spectator)
      bool cast = false;
    };
    size_t spect_count() const;             // 3.6 DURUM-LANSRV (RoomSpect::count): the spectators shown (not the uploader)
    std::set<uint8_t> take_caps;            // 3.5 BOT-2: the seats whose app sent `take`
    std::optional<uint8_t> com;             // 3.5 BOT-2: the running match's computer seats (the parent's PollRoom.com)
    std::optional<uint8_t> free;            // 3.5 GEC-1: the running match's empty seats (the parent's PollRoom.free)
    bool take_ok() const;
    std::optional<uint8_t> com_free() const;
    std::optional<std::pair<uint8_t, uint8_t>> seats_free() const;   // 3.5 GEC-1: (empty, computer) seats left
    std::vector<blt2::app::Taker> takers() const;
    std::map<uint8_t, std::string> watch;
    std::map<uint8_t, std::string> sim;     // 3.7 P-YEREL-LANSRV (lobby_spect.rs RoomSpect.sim, REPLAY-SIMID): slot -> sim
    std::vector<Spectator> specs;
    std::optional<std::string> match_watch;
    std::map<uint8_t, std::string> rejoin_keys;
    // 3.7 N-DONUS (H-424, lobby_spect.rs RoomSpect.driving): the registrations (index -> token, so a later registration on the same
    // index is not taken for it) whose returning session drives its seat again (SpectState "live" = REJOIN_LIVE) and is still up;
    // detail() shows that seat connected with the session's round trip
    std::map<uint8_t, std::string> driving;
    // 3.7 N-CILA (N-HOSTDONUS KI-4, lobby_spect.rs RoomSpect.drove): the same for a session that ended and whose registration still
    // stands: the app's LeaveSpectate often comes a moment after its session's end
    std::map<uint8_t, std::string> drove;
    std::optional<std::string> spect_watch() const;
    void spect_match_end();
    bool rejoin_seat_dropped(uint8_t slot) const;
    // RJ-SES (lobby_spect.rs spect_voice): (spectator index, voice slot) of the returning stations without a lobby seat and
    // the live newcomers; spect_voice_members: their voice directory entries (slot, voice key of the registration token)
    std::vector<std::pair<uint8_t, uint8_t>> spect_voice() const;
    std::vector<std::pair<uint8_t, std::string>> spect_voice_members() const;
    std::optional<uint8_t> rejoin_aid(uint8_t slot) const;
    void note_departed(const std::string& name, const char* why);
    bool bets_put(uint8_t slot, uint32_t rnd, const std::optional<std::pair<int, int>>& pick_pts, std::optional<uint32_t> at = std::nullopt);
    // 3.6 D-KUCUK H-341 (lobby_bets.rs LobbyRoom::bets_apply): the room side of SetBet, shared by a seat's own request and a returning
    // station's: the refusal (no match, ruling 115a, the O-035 lock) or nullopt after the pick is stored
    std::optional<LobbyResponse> bets_apply(uint8_t slot, const std::optional<std::pair<int, int>>& value, uint32_t rnd, std::optional<int> alive,
                                            std::optional<uint32_t> at);

    bool is_virtual(uint8_t s) const { return virtuals.count(s) != 0; }
    std::optional<uint8_t> owner_of(uint8_t s) const;
    std::vector<uint8_t> of_owner(uint8_t owner) const;
    RoomDetail detail(bool hide_ip) const;
    RoomSummary summary(uint8_t mode) const;
    void push_chat(std::string line);
    std::optional<LaunchInstruction> launch_for(uint8_t slot, uint8_t mode) const;
    void promote_host();
    Caps caps_of(uint8_t slot) const;
    bool present(uint8_t slot, uint64_t now, uint64_t absent_us) const;
    // F2 (lobby.rs elect_host): rooms without host migration promote_host(); returns true when the owner changed
    bool elect_host(uint64_t now, uint64_t absent_us, std::optional<uint8_t> exclude);
  };

  LobbyResponse handle_inner(uint64_t now, const LobbyRequest& r, Ip4 peer);
  // 3.5 SEC-8 (lobby_private.cpp)
  std::optional<LobbyResponse> check_code(uint64_t now, const std::string& room_id, const std::optional<std::string>& given, Ip4 peer);
  std::optional<LobbyResponse> check_kick_ban(const std::string& room_id, Ip4 peer) const;   // 3.5 ODA-AT
  LobbyResponse kick_player(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok, uint8_t target);
  bool token_was_kicked(const std::string& room_id, const std::optional<std::string>& tok) const;
  // 3.5 ODA-AT: the answer of a removed seat's token: KICKED (it may join again) or, after the ban kick, KICK_BANNED (nullopt: not kicked)
  std::optional<LobbyResponse> kicked_answer(const std::string& room_id, const std::optional<std::string>& tok) const;
  void voice_sync();
  using SlotFn = std::function<std::optional<LobbyResponse>(Room&, uint8_t)>;
  // virt_ok (v3.1 BAHIS2, lobby.rs slot_op_as): a virtual slot is acted for by its OWNER's token (a guest bets for its seat)
  LobbyResponse slot_op(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                        const SlotFn& f, bool virt_ok = false);
  bool check_token(const Room& room, uint8_t slot, const std::optional<std::string>& tok) const;
  std::pair<size_t, size_t> ip_usage(Ip4 ip) const;
  bool rate_ok(uint64_t now, bool create, Ip4 ip);
  bool hide_ip() const;
  void prune(uint64_t now);
  // 3.6 A-BAGLANAMAYAN (H-110; lobby.rs prune): a started match whose ticketed seats have not all bound a relay session when
  // cfg.bind_secs ran out (somebody has): the unbound children are dropped ("gone" + gone_why "nobind"), an unbound host sets *host_nobind
  void prune_unbound(uint64_t now, Room& room, bool* host_nobind);
  LobbyResponse set_room_options(uint64_t now, const std::string& room_id, uint8_t slot,
                                 const std::optional<std::string>& tok, std::optional<int> l_max,
                                 std::optional<int> cush, std::optional<int> turbo);   // v3.1 LCAP, 3.6 C-PAY-ODA, TURBO-BOMBA
  LobbyResponse set_bet(uint64_t now, const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                        std::optional<int> pick, std::optional<int> pts, std::optional<uint32_t> rnd,
                        std::optional<int> alive, std::optional<uint32_t> at = std::nullopt);   // v3.1 B13 (+ BAHIS2 alive, 3.6 D-KAHIN at)
  LobbyResponse set_local_players(uint64_t now, const std::string& room_id, uint8_t slot,
                                  const std::optional<std::string>& tok, const std::vector<LocalPlayerSpec>& players,
                                  Ip4 peer);
  void owner_left(Room& room, uint8_t slot);
  void close_room_now(std::map<std::string, Room>::iterator it);   // 3.5 SW-ODA: relay room closed, room erased
  void prune_orphans(Room& room);
  void finish(LobbyResponse& r) const;  // the V22 / F2 extension fields of a response
  // 3.5 LANSRV-PAR (lobby_spect.rs): the LAN subset of the spectator lobby (returning stations only)
  bool spect_store() const { return cfg.spectate && cfg.rejoin; }
  LobbyResponse spect_answer(uint64_t now, const Room& room, size_t i, bool points = false) const;
  // 3.6 D-KUCUK H-341 (lobby_spect.rs rejoin_bettor): the registration of a returning station of `slot` that `tok` is the token of
  // (its credential for its own seat's SetBet; never another seat, never a plain spectator)
  std::optional<size_t> rejoin_bettor(const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok) const;
  LobbyResponse spect_request(uint64_t now, const LobbyRequest& r, Ip4 peer);
  void spect_on_start(Room& room, uint8_t parent, const std::optional<std::string>& engine);
  void spect_prune(uint64_t now, Room& room);
  LobbyResponse take_room(uint64_t now, const LobbyRequest& r, Ip4 peer);   // 3.5 BOT-2 (lobby_spect.rs take_room)
  // 3.6 DURUM-LANSRV (lobby_seed.rs): the lobby side of the round-start state transfer
  std::optional<LobbyResponse> seed_parent(const std::string& room_id, uint8_t slot, const std::optional<std::string>& tok,
                                           uint32_t* rr);
  LobbyResponse seed_request(uint64_t now, const LobbyRequest& r);
  LobbyResponse seed_state_answer(const std::string& room_id) const;
  LobbyResponse cast_host(uint64_t now, const LobbyRequest& r);   // 3.7 P-LANCAST (lobby_cast.rs cast_host)
  std::optional<LobbyResponse> seed_check_room(const std::string& room_id) const;
  void seed_mark(const std::string& room_id, const LobbyResponse& answer, uint8_t role);
  void take_poll(const std::string& room_id, uint8_t slot, const LobbyRequest& r);   // 3.5 BOT-2 (take_poll)
  std::vector<std::string> close_moved(uint64_t mono_us, uint64_t gap_us);

  std::map<std::string, Room> rooms_;
  uint64_t room_seq_ = 1;  // lobby.rs room_seq: u64 (SEC1-10)
  RelayPort* relay_;
  RateTable create_rate_, join_rate_;
  std::map<Ip4, std::pair<double, uint64_t>> code_guard_;   // 3.5 SEC-8: wrong join codes per source address (lobby_private.cpp)
  std::optional<std::pair<uint64_t, uint64_t>> alive_;  // F2: the last heartbeat (monotonic, wall clock)
  uint64_t host_closes_ = 0;  // 3.7 Q-CILA1 LAN46 (host_closes_with_members)
  std::map<std::string, uint64_t> moved_;               // F2: rooms closed as moved -> when (monotonic)
  std::function<void(VoiceCmd)> voice_;                                           // V3-VOICE (empty = off)
  std::map<std::string, std::vector<std::pair<uint8_t, std::string>>> voice_sent_;  // what the voice thread has
};

LobbyResponse lobby_error(const std::string& m);
// 3.5 SEC-8
LobbyResponse lobby_error_code(const std::string& m, const char* code);
extern const char* const ERR_ROOM_CODE;
extern const char* const ERR_CODE_RATE;
extern const char* const ERR_KICKED;
extern const char* const ERR_KICK_BANNED;   // 3.5 ODA-AT
extern const char* const ERR_KICK_NOT_HOST;
extern const char* const ERR_KICK_BAD;
const char* private_error_code(const std::string& message);   // "ROOM_CODE" | "ROOM_CODE_RATE" | "KICKED" | "KICK_BANNED" | nullptr
constexpr size_t ROOM_CODE_LEN = 6;
constexpr double CODE_BURST = 5.0;
constexpr double CODE_PER_S = 1.0 / 15.0;
constexpr uint8_t KICK_BAN_AT = 3;          // 3.5 ODA-AT: the kick of one address that bans it from the room
constexpr size_t KICK_KEEP = 8;
constexpr size_t KICK_COUNT_KEEP = 32;      // addresses whose kicks a room counts (the oldest one that is not banned goes first)
constexpr size_t CODE_GUARD_MAX = 4096;
extern const char* const PRIVATE_ROOM_NAME;   // "Ozel oda"
bool new_room_code(std::string* out);          // false when no OS random source (R-2)
std::string norm_room_code(const std::string& s);
bool room_code_eq(const std::string& a, const std::string& b);

// v3.1 LCAP + B10: net/blt2-net src/lcap.rs (the stepper 2..9 = 33..150 ms, default 5 = 83 ms; the server's bound) and lobby_lcap.rs
constexpr uint32_t LCAP_CEIL_MIN = 2, LCAP_CEIL_MAX = 9, LCAP_CEIL_DEFAULT = 5;
constexpr uint32_t LCAP_PING_CAP_MS = 2000;
extern const char* const ERR_LCAP_OFF;
extern const char* const ERR_LCAP_NOT_HOST;
extern const char* const ERR_LCAP_IN_GAME;
// v3.1 B13 (lobby_bets.rs)
extern const char* const ERR_BETS_OFF;
extern const char* const ERR_BETS_NO_MATCH;
extern const char* const ERR_BETS_BAD;
constexpr size_t BET_ROUNDS_PER_SLOT = 2;
constexpr int BET_LOCK_ALIVE = 3;   // 3.6 D-KAHIN (lobby_bets.rs BET_LOCK_ALIVE)
uint32_t lcap_clamp_pick(uint32_t l);
uint32_t lcap_room_ceiling(const std::optional<uint32_t>& pick, uint32_t bound);
// lcap::live_l: a member's session history (has_q: p50, p99.5, its length) or its app's ping (has_q false); the largest
// need (DS frames, uncapped) and its slot (the lowest on a tie)
struct LcapLive {
  uint8_t slot;
  double p50_ms;
  bool has_q;
  double q_ms, hist_s, match_s;
};
std::optional<std::pair<uint32_t, uint8_t>> lcap_live_l(const std::vector<LcapLive>& members);

// v3.1 NAME-SEAT (lobby.rs merge_seat_map): merge a relay SeatMap (aids[slot], > 7 = none) into the latched slot ->
// aid map: every aid named goes to its slot (and leaves any other slot that held it); a slot without one keeps its
// latched aid. True when the map changed.
bool merge_seat_map(std::map<uint8_t, uint8_t>& latched, const std::array<uint8_t, 8>& aids);

}  // namespace lansrv
