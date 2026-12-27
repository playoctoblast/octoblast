//! Lobby service (TCP 26700, one JSON line per connection), wire-compatible
//! with today's launcher (`launcher/src/bin/lobby_server.rs` semantics),
//! plus the fixes of PLAN §4.4/§4.5 that do not need launcher changes:
//!
//! - the launch goes to the host by `is_host`, not slot 0 ([NET] 1(a));
//! - `in_game` is reset when the relay reports the room's runners gone
//!   ([NET] 1(b)); a room can start again;
//! - `JoinedRoom` returns a `player_token`; a request that carries a token
//!   must match it, and dedicated mode requires it ([NET] 1(d));
//! - player IPs are hidden in dedicated mode ([NET] 1(e));
//! - caps: 4 KB request line, connections (global and per IP), rooms, chat
//!   and room-name lengths, chat history;
//! - `StartGame` issues one relay ticket per player (role from `is_host`)
//!   and registers the room with the relay; each player's `LaunchInstruction`
//!   carries only its own ticket.
//!
//! The legacy launch fields (host_ip, host_udp_port, peers_csv) are still
//! filled in LAN mode so today's launcher keeps working unchanged.
//!
//! M8 (PLAN §4.4, dedicated server on the internet):
//! - a request names a slot, but the slot is authorised by its token alone
//!   (constant-time compare): a token acts only for the slot it was issued
//!   for, a mismatching slot is refused, and token-less requests are refused
//!   (dedicated mode from M8; LAN mode too from 3.5, SEC1-06);
//! - per-IP request rate limit in the accept loop (fixed-size table;
//!   loopback exempt by default so local harnesses are unaffected);
//! - dedicated mode: per-IP caps on rooms hosted and players seated;
//! - a whole-request read deadline (a slow sender cannot hold one of the
//!   capped connections for 4096 x the read timeout);
//! - names, room names and chat lose control characters; the chat history
//!   is capped in bytes, and any response above `resp_cap` is replaced by
//!   an error, so PollRoom/ListRooms responses stay bounded.
//!
//! V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2; stage 2), behind
//! `LobbyConfig::hostmig` (the server's `--hostmig`) **and** per room: a
//! room uses host migration only when its creator's `caps` say `hostmig`
//! (plan finding 2); every other room behaves, and answers, exactly as
//! before. In such a room:
//! - every seat's `caps` are kept (no caps = a legacy desktop: parent and
//!   LAN server) and listed in the room state;
//! - the room owner (`is_host`) and the match parent are separate: StartGame
//!   fixes `match_parent` (the owner's slot, which gets the PARENT ticket)
//!   and `launch_for` takes role and host slot from it;
//! - `elect_host` replaces `promote_host` and may run at any time, also
//!   during a match: when the owner leaves, is absent (no poll for
//!   `host_absent_secs` = 6 and no live relay session), or became a host
//!   statue. The new owner is the lowest present real slot with
//!   `caps.parent` (the lowest present real slot if none has it); a chat
//!   line names it;
//! - the relay's HostStatue / ParentLost events mark the match
//!   (`RoomDetailExt.match`) and add a chat line; RoomEmpty clears it;
//! - CreateRoom may carry `rehome_of` (a LAN re-home tag), echoed in the
//!   room list;
//! - LAN mode: when the server's own loop was suspended for >= t_drop (5 s,
//!   [`Lobby::heartbeat`]: a sleeping laptop), such rooms are closed and a
//!   request naming one gets the error `ROOM_MOVED` (plan finding 8).

use std::collections::{HashMap, HashSet};
use std::io::{Read, Write};
use std::net::{IpAddr, TcpListener, TcpStream};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime};

use crate::proto::crypto::Ticket;
use crate::proto::lobby::*;
use crate::proto::wire::{mode, role};
use crate::relay::RelayEvent;
use crate::server::RelayCmd;
use crate::util::{hex, os_random};
use crate::voice::hub::VoiceCmd;

/// V22 online party: local players of a device (a child module, so the
/// hooks below stay one line each; re-exported as `crate::lobby_party`).
#[path = "lobby_party.rs"]
pub mod lobby_party;

/// v3.1 LCAP + B10: the room's key-delay ceiling and its recommendation (a
/// child module, like `lobby_party`).
#[path = "lobby_lcap.rs"]
pub mod lobby_lcap;

/// v3.1 B13 Oluler Bahsi: SetBet and `RoomDetailExt.bets` (a child module,
/// like `lobby_lcap`; docs/v31/w1_BAHIS.md).
#[path = "lobby_bets.rs"]
pub mod lobby_bets;

/// 3.5 SEY-7: spectators (SpectateRoom / PollSpectate / LeaveSpectate; a child module, like `lobby_bets`).
#[path = "lobby_spect.rs"]
pub mod lobby_spect;

/// 3.5 SEC-8: private rooms (join code, hidden name) and the host kick (a child module, like `lobby_spect`).
#[path = "lobby_private.rs"]
pub mod lobby_private;

/// 3.5 HIZ-KAPI: the speed gate of dedicated-server rooms (`CreateRoom` / `JoinRoom.speed`; a child module, like `lobby_private`).
#[path = "lobby_speed.rs"]
pub mod lobby_speed;

/// 3.5 ODA-YETKI: the owner closes the room or hands it on (dedicated servers; a child module, like `lobby_private`).
#[path = "lobby_owner.rs"]
pub mod lobby_owner;

/// 3.7 W-LIDER: the leaderboard's lobby side (StatsReport, the seats' devices, the majority; a child module, like `lobby_bets`).
#[path = "lobby_stats.rs"]
pub mod lobby_stats;

#[derive(Clone, Debug)]
pub struct LobbyConfig {
    pub mode: u8,
    pub max_conns: usize,
    pub max_conns_per_ip: usize,
    pub line_cap: usize,
    pub max_rooms: usize,
    pub chat_cap: usize,
    pub room_name_cap: usize,
    pub ticket_ttl_us: u64,
    pub local_ip: String,
    pub stale_secs: u64,
    /// M8: requests (= connections) per source IP: burst and refill per
    /// second. A launcher sends about one PollRoom per 1.2 s plus a
    /// ListRooms per 2.5 s, so 8 players behind one NAT stay far below.
    pub req_burst: f64,
    pub req_per_s: f64,
    /// Loopback sources skip the request rate limit (test harnesses that
    /// run many instances on one machine).
    pub rate_exempt_loopback: bool,
    /// Whole request line must arrive within this time (ms).
    pub read_deadline_ms: u64,
    /// Dedicated mode: rooms hosted / players seated per source IP.
    pub max_rooms_per_ip: usize,
    pub max_players_per_ip: usize,
    /// Serialized response cap (bytes); a larger one becomes an error.
    pub resp_cap: usize,
    /// V22 online party: SetLocalPlayers and the response extensions
    /// (`lobby_party`); default as the relay's (`--party`).
    pub party: bool,
    /// v3 public server (ACIK_ISLER V3-PUB): CreateRoom per source IP,
    /// burst and refill per second (every mode; loopback exempt with
    /// `rate_exempt_loopback`). `create_burst <= 0` = off.
    pub create_burst: f64,
    pub create_per_s: f64,
    /// JoinRoom per source IP (8 friends behind one NAT join well inside
    /// the burst). `join_burst <= 0` = off.
    pub join_burst: f64,
    pub join_per_s: f64,
    /// SendChat per seated player (room + slot). Over the limit the line is
    /// refused with an error; it never counts as a strike. `<= 0` = off.
    pub chat_burst: f64,
    pub chat_per_s: f64,
    /// Strikes per source IP (garbage, an oversized line, a slow sender):
    /// `strike_limit` within `strike_window_secs` ban the source for
    /// `ban_secs` (connections closed at accept). `strike_limit == 0` = off.
    pub strike_limit: u32,
    pub strike_window_secs: u64,
    pub ban_secs: u64,
    /// V3-HOSTMIG F2 (module doc): host migration for rooms whose creator
    /// asks for it; default as the relay's (`--hostmig`).
    pub hostmig: bool,
    /// V3-HOSTMIG F2: an owner silent this long (no poll, no live relay
    /// session) is replaced (plan §3 F2: 6 s).
    pub host_absent_secs: u64,
    /// V3-HOSTMIG F2: a gap of the server's own loop at least this long is
    /// a suspension (LAN rooms with host migration close with ROOM_MOVED).
    pub suspend_us: u64,
    /// v3.1 LCAP + B10 (`lobby_lcap`): rooms created with `l_max` get their
    /// own key-delay ceiling and the recommendation fields (blt2-server
    /// `--lcap on|off`, default on).
    pub lcap: bool,
    /// v3.1 LCAP: the server's own ceiling (its relay's `--l-max`), the most
    /// a room can choose.
    pub l_max_bound: u32,
    /// v3.1 B13 (`lobby_bets`): SetBet and `RoomDetailExt.bets` (blt2-server
    /// `--bets on|off`, default on there; off here, so earlier transcripts and
    /// tests are unchanged).
    pub bets: bool,
    /// SEC-2 (3.5): the B2L/3 channel's static keys (blt2-server
    /// `--lobby-key FILE`, up to two); empty = a fresh key for this run
    /// ([`serve`] makes one: LAN rooms, tests).
    pub chan_keys: crate::lobby_chan::ServerKeys,
    /// SEC-2: the channel's session table limits.
    pub chan_limits: crate::lobby_chan::ChanLimits,
    /// 3.5 SEY-7 (`lobby_spect`): spectators on this server (blt2-server `--spectate on`, dedicated mode only);
    /// off by default, so every earlier transcript is unchanged.
    pub spectate: bool,
    /// REJOIN-1 (`docs/v35/REJOIN-1.md`): return keys at StartGame and RejoinRoom (the relay's `--rejoin`; needs
    /// `spectate`). Off (default) = the lobby before it, byte for byte.
    pub rejoin: bool,
    /// BOT-1 (`docs/v35/BOT-1.md`): `SpectateRoom mode "take"` (a newcomer takes a computer player's seat at the next
    /// round start; the relay's `--takeover`; needs `rejoin`). Off (default) = the lobby before it, byte for byte.
    pub takeover: bool,
    /// 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`): SeedHost, SeedPoll, JoinAnswer and the `seed` field of SpectateRoom /
    /// RejoinRoom (the relay's `--seed`; needs `rejoin`). Off (default) = the lobby before it, byte for byte (the new
    /// requests answer an error, the `seed` field is ignored).
    pub seed: bool,
    /// 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`, `lobby_cast`): a dedicated server takes cast rooms (CastOpen / CastPoll /
    /// CastClose / ListCasts; needs `spectate`). Off (default) = the lobby before it, byte for byte (the requests answer
    /// CAST_OFF, the RoomList has no `cast_rooms`).
    pub lan_cast: bool,
    /// 3.5 ODA-KAPAT (ruling 210; the C++ LAN server's `host_leave_closes`, SW-ODA ruling 148): in LAN mode the device that runs
    /// this server (loopback, or its own advertised address `local_ip`) owns its room: when that device's own member leaves
    /// (LeaveRoom: the Room screen, the Tab menu during a match, the app closing) or times out, the room closes for everyone
    /// (the members' next poll answers "Oda bulunamadi." = their RoomClosed card, a running match's sessions get BYE ROOM_CLOSED),
    /// and while that member is seated the room's owner never moves to another member. Dedicated mode ignores it (host
    /// migration stays as it is there). Off (default) = the lobby before it, byte for byte.
    pub host_leave_closes: bool,
    /// B5-1 (`crate::lobby_replay`): the server's replay store (blt2-server `--replays on`); None = every replay
    /// request answers REPLAY_OFF.
    pub replays: Option<Arc<crate::replay_store::Store>>,
    /// 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA, H-410): the relay keeps the round points of its recordings (`--replays on
    /// --replay-points on`), also in LAN mode where `replays` stays None (a LAN server lists nothing): a SeedHost answer says
    /// `points`, so the match parent sends its replay points (G-SUNUCU-NOKTA). False = as before (dedicated: `replays`' own
    /// `points` decides).
    pub replay_points: bool,
    /// EVT-SRV (`crate::lobby_events`): the server's event calendar (blt2-server `--events on`, dedicated mode only);
    /// None = every event request answers EVENT_OFF.
    pub events: Option<Arc<crate::event_store::EventStore>>,
    /// 3.7 W-LIDER (`lobby_stats`): the server's leaderboard (blt2-server `--stats on`, dedicated mode only); None = no room carries
    /// `stats`, StatsReport / StatsList / StatsMine answer STATS_OFF.
    pub stats: Option<Arc<crate::stats_store::StatsStore>>,
    /// 3.7 X-MASTER (`master`): `--list-on`: the master's ListVerify probe is answered with this run's facts (dedicated only).
    pub list_on: Option<crate::master::ListOn>,
    /// 3.7 X-MASTER (`srv_password`): `--server-password-file`: every request of a session waits for its password proof.
    pub server_pw: Option<Arc<crate::srv_password::PwGate>>,
    /// 3.6 H-GUNLUK-YUKLE (`crate::lobby_logs`): the server's log upload store (blt2-server `--logs on`, dedicated mode only); None =
    /// every log request answers LOG_OFF.
    pub logs: Option<Arc<crate::log_store::LogStore>>,
    /// 3.7 P-YEREL (`crate::replay_upload`): the uploads of LAN matches into the replay store (blt2-server `--replay-upload on`,
    /// dedicated mode only); None = ReplayUpBegin / ReplayUpPart answer REPLAY_UP_OFF and ReplayList has no `upload`.
    pub replay_uploads: Option<Arc<crate::replay_upload::Uploads>>,
    /// 3.7 Z-SUNUCU (`crate::spiker`): the commentator's lines of the stored matches (blt2-server `--spiker`, dedicated mode only);
    /// None = SpikerGet / SpikerWrite answer SPIKER_OFF and ReplayList has no `spiker`.
    pub spiker: Option<Arc<crate::spiker::Spiker>>,
    /// 3.5 HIZ-KAPI (`lobby_speed`): a dedicated server refuses `CreateRoom` / `JoinRoom` whose `speed` is not `true`
    /// (blt2-server `--speed-gate on|off`, default on in dedicated mode). Off here (and in LAN mode, whatever the flag says), so every
    /// earlier transcript and test is unchanged.
    pub speed_gate: bool,
    /// 3.5 ODA-YETKI (`lobby_owner`, rulings 213 and 214): CloseRoom and TransferHost for the rooms' owners (blt2-server
    /// `--owner-ops on|off`, default on in dedicated mode). Dedicated mode only (a LAN server never takes them, whatever the
    /// flag says). Off here, so every earlier transcript and test is unchanged.
    pub owner_ops: bool,
    /// 3.5 SURUM-BILDIRIM (`lobby_owner::extend_latest`, ruling 265): the newest released version this dedicated server announces
    /// in its room list (blt2-server `--latest-version` / `--latest-build` / `--latest-download`, or BLT2_LATEST_*). Dedicated
    /// mode only (a LAN server never sends it, whatever is set). None here, so every earlier transcript and test is unchanged.
    pub latest: Option<LatestVersion>,
    /// 3.6 A-BAGLANAMAYAN (H-110): a started match waits this many seconds for every ticketed seat to bind a relay session. A
    /// seat that has not bound by then is dropped from the starting match (the others are told, the match goes on without
    /// it); the host's seat unbound = the start is undone (the room is ready again). 0 = off (the lobby before it: only the
    /// 90 s [`START_TIMEOUT`] of a match nobody connected to). Default [`BIND_SECS`]; blt2-server `--bind-secs`.
    pub bind_secs: u64,
}

/// Chat history byte budget per room (M8: bounds the PollRoom response).
pub const CHAT_BYTES_CAP: usize = 8192;
/// Player name length (chars).
pub const PLAYER_NAME_CAP: usize = 10;
/// v3: slots of the per-IP create/join rate tables and of the strike table.
pub const ABUSE_TABLE_SLOTS: usize = 4096;

/// V3-HOSTMIG F2: owner absence, suspension gap, how long a moved room's id
/// keeps answering ROOM_MOVED, the longest re-home tag kept.
pub const HOST_ABSENT_SECS: u64 = 6;
pub const SUSPEND_US: u64 = 5_000_000;
pub const MOVED_KEEP: Duration = Duration::from_secs(120);
pub const REHOME_TAG_CAP: usize = 64;
/// V3-HOSTMIG F2: the error text of a moved room (`Error.code` ROOM_MOVED).
pub const ERR_ROOM_MOVED: &str = "Oda tasindi: sunucu bir sure durdu.";

/// The server's ASCII Turkish refusals of the v3 limits (user-facing text).
pub const ERR_CREATE_RATE: &str = "Cok sik oda kuruluyor; biraz bekleyip tekrar dene.";
pub const ERR_JOIN_RATE: &str = "Cok sik katilma istegi; biraz bekleyip tekrar dene.";
pub const ERR_CHAT_RATE: &str = "Cok hizli yaziyorsun; biraz bekle.";

impl LobbyConfig {
    pub fn new(mode_: u8, local_ip: String) -> Self {
        LobbyConfig {
            mode: mode_,
            max_conns: 64,
            max_conns_per_ip: 8,
            line_cap: 4096,
            max_rooms: 64,
            chat_cap: 120,
            room_name_cap: 32,
            ticket_ttl_us: 600_000_000,
            local_ip,
            stale_secs: 25,
            req_burst: 40.0,
            req_per_s: 20.0,
            rate_exempt_loopback: true,
            read_deadline_ms: 10_000,
            max_rooms_per_ip: 4,
            max_players_per_ip: 16,
            resp_cap: 32 * 1024,
            party: crate::relay::vstation::PARTY_DEFAULT,
            create_burst: 6.0,
            create_per_s: 0.1,
            join_burst: 16.0,
            join_per_s: 0.5,
            chat_burst: 6.0,
            chat_per_s: 1.0,
            strike_limit: 20,
            strike_window_secs: 60,
            ban_secs: 60,
            hostmig: crate::relay::HOSTMIG_DEFAULT,
            host_absent_secs: HOST_ABSENT_SECS,
            suspend_us: SUSPEND_US,
            lcap: true,
            l_max_bound: crate::dsseq::L_AUTO_MAX_DEFAULT,
            bets: false,
            chan_keys: crate::lobby_chan::ServerKeys::default(),
            chan_limits: crate::lobby_chan::ChanLimits::default(),
            spectate: false,
            rejoin: false,
            takeover: false,
            seed: false,
            lan_cast: false,
            host_leave_closes: false,
            replays: None,
            replay_points: false,
            events: None,
            stats: None,
            list_on: None,
            server_pw: None,
            logs: None,
            replay_uploads: None,
            spiker: None,
            speed_gate: false,
            owner_ops: false,
            latest: None,
            bind_secs: BIND_SECS,
        }
    }

    /// `ip` skips the per-IP and per-player rate limits and the strikes
    /// (loopback test harnesses, many local instances on one server); the
    /// connection and room caps still apply.
    pub fn rate_exempt(&self, ip: IpAddr) -> bool {
        self.rate_exempt_loopback && ip.is_loopback()
    }

    /// The request-line cap for a request line: [`Self::line_cap`] for everything, [`crate::log_store::LINE_CAP`] for a `LogPart` of a
    /// server with the log store (its hex data does not fit 4096 bytes). Another request that is longer than `line_cap` stays
    /// "Istek cok uzun." with a strike, whatever the store says.
    pub fn line_cap_for(&self, line: &[u8]) -> usize {
        if self.logs.is_some() && line.starts_with(b"{\"LogPart\"") {
            self.line_cap.max(crate::log_store::LINE_CAP)
        } else if self.replay_uploads.is_some() && line.starts_with(b"{\"ReplayUpPart\"") {
            self.line_cap.max(crate::replay_upload::LINE_CAP) // 3.7 P-YEREL
        } else if self.spiker.is_some() && line.starts_with(b"{\"SpikerWrite\"") {
            self.line_cap.max(crate::proto::spiker::LINE_CAP) // 3.7 Z-SUNUCU
        } else {
            self.line_cap
        }
    }

    /// The largest request line any request may have on this server.
    pub fn line_cap_max(&self) -> usize {
        let mut c = self.line_cap;
        if self.logs.is_some() {
            c = c.max(crate::log_store::LINE_CAP);
        }
        if self.replay_uploads.is_some() {
            c = c.max(crate::replay_upload::LINE_CAP); // 3.7 P-YEREL
        }
        if self.spiker.is_some() {
            c = c.max(crate::proto::spiker::LINE_CAP); // 3.7 Z-SUNUCU
        }
        c
    }

    /// One line for the boot log: the effective abuse limits.
    pub fn limits_line(&self) -> String {
        format!(
            "conns={}/{}perip req={}+{}/s create={}+{}/s join={}+{}/s chat={}+{}/s rooms={} rooms/ip={} players/ip={} \
             strikes={}/{}s ban={}s line={}B deadline={}ms loopback_exempt={}",
            self.max_conns,
            self.max_conns_per_ip,
            self.req_burst,
            self.req_per_s,
            self.create_burst,
            self.create_per_s,
            self.join_burst,
            self.join_per_s,
            self.chat_burst,
            self.chat_per_s,
            self.max_rooms,
            self.max_rooms_per_ip,
            self.max_players_per_ip,
            self.strike_limit,
            self.strike_window_secs,
            self.ban_secs,
            self.line_cap,
            self.read_deadline_ms,
            self.rate_exempt_loopback
        )
    }
}

/// Trim, drop control characters (newlines, ANSI escapes, NUL...), keep at
/// most `max` chars.
pub fn clean_text(s: &str, max: usize) -> String {
    s.trim().chars().filter(|c| !c.is_control()).take(max).collect::<String>().trim().to_string()
}

/// SEC1-19: a player name as the lobby keeps it: [`clean_text`] at
/// `PLAYER_NAME_CAP`, with leading `[` dropped, so no name can start a chat
/// line (`Name: text`) that the apps render as a system line (`[Sistem] ...`).
/// A name that is only brackets becomes empty (the caller's default name).
pub fn clean_name(s: &str) -> String {
    let t = s.trim().trim_start_matches('[');
    clean_text(t, PLAYER_NAME_CAP)
}

/// Constant-time string equality (token checks).
fn ct_eq(a: &str, b: &str) -> bool {
    let (a, b) = (a.as_bytes(), b.as_bytes());
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

struct LobbyRoom {
    room_id: String,
    room_name: String,
    max_players: usize,
    in_game: bool,
    players: Vec<LobbyPlayer>,
    tokens: HashMap<u8, String>,
    /// SEC-3 (SEC1-02): the room's voice secret (server only, never sent): a seat's voice key is
    /// [`voice_key_of`] (this secret, slot, token); a new secret at every match end, so every match has its own keys
    voice_secret: [u8; 32],
    last_seen: HashMap<u8, Instant>,
    chat: Vec<String>,
    tickets: HashMap<u8, Ticket>,
    relay_room: Option<u32>,
    net: HashMap<u8, (String, u32)>,
    /// When StartGame issued the tickets (M6: a start whose runners never
    /// reach the relay is undone after START_TIMEOUT, so the room can start
    /// again instead of staying `in_game` forever).
    started: Option<Instant>,
    /// M8: the TCP source address of each seated player (per-IP caps in
    /// dedicated mode; never sent to clients).
    peers: HashMap<u8, IpAddr>,
    /// V22: the room's virtual players (their owners' local players).
    party: lobby_party::RoomParty,
    /// 3.5 ODA-KAPAT: `host_leave_closes` (LAN mode) and the server's own address, fixed at creation (see [`LobbyRoom::host_dev`]).
    hd_on: bool,
    hd_ip: Option<IpAddr>,
    /// v3: SendChat token buckets per seated slot (at most 8 per room).
    chat_rate: HashMap<u8, (f64, u64)>,
    /// V3-HOSTMIG F2 (module doc): host migration for this room, the
    /// seats' caps, the match parent fixed at StartGame and what the relay
    /// reported about it, the re-home tag.
    hostmig: bool,
    caps: HashMap<u8, SeatCaps>,
    match_parent: Option<u8>,
    match_host_statue: bool,
    match_parent_lost: bool,
    rehome_of: Option<String>,
    /// v3.1 NAME-SEAT: the DS aid of each slot in the running match, from the
    /// relay's SeatMap events, latched (a slot keeps its aid while the relay
    /// briefly has none for it; an aid moves to the slot the relay names
    /// now). Cleared at StartGame and when the match ends. Sent to the apps
    /// as `LobbyPlayerExt.aid`.
    aids: HashMap<u8, u8>,
    /// 3.7 X-GIRIS (H-125): the slots seen in the match's open DataSharing session (the relay's DsSlots, latched while it is open);
    /// None = not open. Cleared with `aids`.
    ds_slots: Option<u8>,
    /// v3.1 B9: the slow-mark level (0..=2) of each slot in the running
    /// match, the relay's newest SlowMark. Cleared with `aids`. Sent as
    /// `LobbyPlayerExt.slow`.
    slow: [u8; 8],
    /// v3.1 LCAP + B10 (`lobby_lcap`): the creator's / owner's ceiling pick
    /// (Some = an LCAP room), the last match's summary, the pings the apps
    /// report and the relay's session round trips, by slot.
    lcap: Option<u32>,
    lcap_last: Option<MatchLcap>,
    /// 3.6 C-PAY-ODA (`lobby_lcap`): the room's "Yetişme payı" (0 | 1 | 2 | 4); None = "Oyuncu" (an LCAP room only)
    cush: Option<u32>,
    /// 3.6 TURBO-BOMBA (`lobby_lcap`): the room's turbo bomb key, on = 1..=4 frames; None = off (an LCAP room only)
    turbo: Option<u32>,
    pings: HashMap<u8, u32>,
    sess_rtt: HashMap<u8, crate::lcap::SlotRtt>,
    /// v3.1 B13 (`lobby_bets`): the picks of the running match, in the order
    /// they were made. Cleared at StartGame, when the match ends and when a
    /// start fails. Sent as `RoomDetailExt.bets`.
    bets: Vec<BetWire>,
    /// 3.5 SEY-7 (`lobby_spect`): the seats' watch identities and the registered spectators (never in `players`).
    spect: lobby_spect::RoomSpect,
    /// 3.5 VI-1: the slots whose relay session ended with its own BYE (a deliberate leave) in the running match;
    /// cleared with `net` and when the slot's relay state is no longer "gone". Sent as `LobbyPlayerExt.gone_why`.
    left: HashSet<u8>,
    /// 3.5 VI-1: the newest departures (at most [`DEPARTED_MAX`]) and how many there were; sent as
    /// `RoomDetailExt.departed`.
    departed: Vec<Departed>,
    departed_n: u32,
    /// 3.5 SEC-8 (`lobby_private`): the private room's join code (None = a public room), the tokens of the seats the host
    /// removed (the kicked app is told `KICKED`, or `KICK_BANNED` when that kick banned it), and (3.5 ODA-AT, ruling 254)
    /// how often each source address was kicked from this room (the KICK_BAN_AT-th kick bans it from the room).
    code: Option<String>,
    kicked: Vec<(String, bool)>,
    kick_count: Vec<(IpAddr, u8)>,
    /// 3.6 KATIL-1: the name of a seat the host kicked from the RUNNING match (by slot), so a returning station (REJOIN-1) keeps it and
    /// the room's player list can show the seat again while it plays; cleared with the match
    kicked_names: HashMap<u8, String>,
    /// 3.6 A-BAGLANAMAYAN (H-110): the real seats that had not bound a relay session when `bind_secs` ran out (dropped from the
    /// starting match; `LobbyPlayerExt.gone_why` "nobind" with their net_state "gone"), the seat that was the match's host at
    /// StartGame, and whether the check ran for this match. Cleared with `net`.
    nobind: HashSet<u8>,
    bind_host: Option<u8>,
    bind_done: bool,
    /// 3.7 W-LIDER (`lobby_stats`): the seats' devices, the running match's stations and players, the scorecards they sent
    stats: lobby_stats::RoomStats,
}

/// M6: a started room with no runner session at the relay after this long
/// goes back to the lobby state (tickets voided, relay room closed).
const START_TIMEOUT: Duration = Duration::from_secs(90);
/// 3.6 A-BAGLANAMAYAN (H-110): the default of [`LobbyConfig::bind_secs`]. Binds on real rooms took 0.5-21 s after StartGame
/// (2 Dec 2026 server log: the slowest were console boots), so 40 s keeps every slow start and ends a hang well before the
/// two minutes a stuck room lasted.
pub const BIND_SECS: u64 = 40;

/// v3 public server: what the limits refused since start (boot/stats log,
/// tests). Counted in `Lobby::handle` and in the accept loop.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct AbuseCounters {
    pub create_limited: u64,
    pub join_limited: u64,
    pub chat_limited: u64,
    pub unauthorized: u64,
}

pub struct Lobby {
    pub cfg: LobbyConfig,
    rooms: HashMap<String, LobbyRoom>,
    /// SEC1-10: u64, so a CreateRoom loop can never wrap it (was u32).
    room_seq: u64,
    relay: Option<Sender<RelayCmd>>,
    /// v2.1 event log (off unless the server turns it on), drained by the
    /// server main loop.
    pub evlog: crate::evlog::LobbyLog,
    /// v3: CreateRoom / JoinRoom per source IP (fixed memory).
    create_rate: crate::util::RateTable,
    join_rate: crate::util::RateTable,
    clock: crate::util::Clock,
    pub abuse: AbuseCounters,
    /// V3-VOICE: the voice thread's room directory (None = voice off) and
    /// what was last sent to it per room.
    voice: Option<Sender<VoiceCmd>>,
    voice_sent: HashMap<String, Vec<(u8, String)>>,
    /// V3-HOSTMIG F2: the server loop's last heartbeat (monotonic and wall
    /// clock) and the rooms closed with ROOM_MOVED (id -> when).
    alive: Option<(Instant, SystemTime)>,
    moved: HashMap<String, Instant>,
    /// 3.5 SEC-8: wrong join codes per source address (`lobby_private::CodeGuard`).
    code_guard: lobby_private::CodeGuard,
    /// 3.7 P-LANCAST: the dedicated server's cast rooms
    casts: lobby_spect::lobby_cast::Casts,
}

fn token() -> String {
    let mut b = [0u8; 16];
    os_random(&mut b);
    hex(&b)
}

/// SEC-3 (SEC1-02): the seat a request speaks for, when it carries a token (the answers that get its voice key).
pub fn voice_seat(req: &ClientRequest) -> Option<(String, u8, String)> {
    match req {
        ClientRequest::PollRoom { room_id, slot, player_token: Some(t) }
        | ClientRequest::SetReady { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::StartGame { room_id, slot, player_token: Some(t) }
        | ClientRequest::SendChat { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::SetLocalPlayers { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::SetRoomOptions { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::SetBet { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::KickPlayer { room_id, slot, player_token: Some(t), .. }
        | ClientRequest::TransferHost { room_id, slot, player_token: Some(t), .. } => Some((room_id.clone(), *slot, t.clone())),
        _ => None,
    }
}

/// SEC-3: a room's voice secret (OS random).
fn voice_secret() -> [u8; 32] {
    let mut b = [0u8; 32];
    os_random(&mut b);
    b
}

/// SEC-3 (SEC1-02): a seat's voice key = hex(HMAC-SHA256(voice_secret, "B2V/2 key" | slot | token)[0..16]): new with
/// the seat's token and with every match (the secret rotates), unknown to anyone who only saw the token. The voice
/// hub and the seat's app derive B2V/2's session keys from it (`voice::derive_raw`).
pub fn voice_key_of(secret: &[u8; 32], slot: u8, token: &str) -> String {
    use hmac::{Hmac, KeyInit, Mac};
    let mut m = <Hmac<sha2::Sha256> as KeyInit>::new_from_slice(secret).expect("hmac key");
    m.update(b"B2V/2 key");
    m.update(&[slot]);
    m.update(token.as_bytes());
    hex(&m.finalize().into_bytes()[..16])
}
fn err(m: &str) -> ServerResponse {
    ServerResponse::Error {
        message: m.to_string(),
    }
}

/// Event log: the request kind.
fn req_name(r: &ClientRequest) -> &'static str {
    match r {
        ClientRequest::ListRooms => "list",
        ClientRequest::CreateRoom { .. } => "create",
        ClientRequest::JoinRoom { .. } => "join",
        ClientRequest::PollRoom { .. } => "poll",
        ClientRequest::SetReady { .. } => "ready",
        ClientRequest::SendChat { .. } => "chat",
        ClientRequest::StartGame { .. } => "start",
        ClientRequest::LeaveRoom { .. } => "leave",
        ClientRequest::SetLocalPlayers { .. } => "party",
        ClientRequest::SetRoomOptions { .. } => "options",
        ClientRequest::SetBet { .. } => "bet",
        ClientRequest::SpectateRoom { .. } => "spectate",
        ClientRequest::PollSpectate { .. } => "spect_poll",
        ClientRequest::LeaveSpectate { .. } => "spect_leave",
        ClientRequest::RejoinRoom { .. } => "rejoin",
        ClientRequest::KickPlayer { .. } => "kick",
        ClientRequest::CloseRoom { .. } => "close",
        ClientRequest::TransferHost { .. } => "transfer",
        ClientRequest::ListReplays { .. } => "replay_list",
        ClientRequest::GetReplay { .. } => "replay_get",
        ClientRequest::ListEvents { .. } => "evt_list",
        ClientRequest::CreateEvent { .. } => "evt_create",
        ClientRequest::EditEvent { .. } => "evt_edit",
        ClientRequest::DeleteEvent { .. } => "evt_delete",
        ClientRequest::AnswerEvent { .. } => "evt_answer",
        ClientRequest::SeedHost { .. } => "seed_host",
        ClientRequest::SeedPoll { .. } => "seed_poll",
        ClientRequest::JoinAnswer { .. } => "join_answer",
        ClientRequest::CastHost { .. } => "cast_host",
        ClientRequest::CastOpen { .. } => "cast_open",
        ClientRequest::CastPoll { .. } => "cast_poll",
        ClientRequest::CastClose { .. } => "cast_close",
        ClientRequest::ListCasts => "cast_list",
        ClientRequest::LogBegin { .. } => "log_begin",
        ClientRequest::LogPart { .. } => "log_part",
        ClientRequest::ReplayUpBegin { .. } => "replay_up_begin",
        ClientRequest::ReplayUpPart { .. } => "replay_up_part",
        ClientRequest::SpikerGet { .. } => "spiker_get",
        ClientRequest::SpikerWrite { .. } => "spiker_write",
        ClientRequest::StatsReport { .. } => "stats_report",
        ClientRequest::StatsList { .. } => "stats_list",
        ClientRequest::StatsMine { .. } => "stats_mine",
    }
}

/// V3-HOSTMIG F2: the room a request names.
fn req_room_id(r: &ClientRequest) -> Option<&str> {
    match r {
        ClientRequest::ListRooms | ClientRequest::CreateRoom { .. } => None,
        // 3.7 P-LANCAST: a cast room is not a lobby room (no ROOM_MOVED for it)
        ClientRequest::CastOpen { .. } | ClientRequest::CastPoll { .. } | ClientRequest::CastClose { .. } | ClientRequest::ListCasts => None,
        ClientRequest::ListReplays { .. } | ClientRequest::GetReplay { .. } => None,
        ClientRequest::LogBegin { .. } | ClientRequest::LogPart { .. } => None,
        ClientRequest::ReplayUpBegin { .. } | ClientRequest::ReplayUpPart { .. } => None,
        ClientRequest::SpikerGet { .. } | ClientRequest::SpikerWrite { .. } => None,
        ClientRequest::StatsList { .. } | ClientRequest::StatsMine { .. } => None,
        ClientRequest::ListEvents { .. }
        | ClientRequest::CreateEvent { .. }
        | ClientRequest::EditEvent { .. }
        | ClientRequest::DeleteEvent { .. }
        | ClientRequest::AnswerEvent { .. } => None,
        ClientRequest::JoinRoom { room_id, .. }
        | ClientRequest::PollRoom { room_id, .. }
        | ClientRequest::SetReady { room_id, .. }
        | ClientRequest::SendChat { room_id, .. }
        | ClientRequest::StartGame { room_id, .. }
        | ClientRequest::LeaveRoom { room_id, .. }
        | ClientRequest::SetLocalPlayers { room_id, .. }
        | ClientRequest::SetRoomOptions { room_id, .. }
        | ClientRequest::SetBet { room_id, .. }
        | ClientRequest::StatsReport { room_id, .. }
        | ClientRequest::KickPlayer { room_id, .. }
        | ClientRequest::CloseRoom { room_id, .. }
        | ClientRequest::TransferHost { room_id, .. }
        | ClientRequest::SpectateRoom { room_id, .. }
        | ClientRequest::PollSpectate { room_id, .. }
        | ClientRequest::LeaveSpectate { room_id, .. }
        | ClientRequest::RejoinRoom { room_id, .. }
        | ClientRequest::SeedHost { room_id, .. }
        | ClientRequest::SeedPoll { room_id, .. }
        | ClientRequest::JoinAnswer { room_id, .. }
        | ClientRequest::CastHost { room_id, .. } => Some(room_id.as_str()),
    }
}

/// Event log: the host's slot.
fn host_slot(room: &LobbyRoom) -> Option<u8> {
    room.players.iter().find(|p| p.is_host).map(|p| p.slot)
}

/// Event log: `host_change` when promote_host picked a new host.
fn ev_host_change(log: &mut crate::evlog::LobbyLog, room: &LobbyRoom, before: Option<u8>) {
    let now = host_slot(room);
    if log.on && now.is_some() && now != before {
        log.push(Some(&room.room_id), room.relay_room, "host_change", vec![("slot", now.into()), ("from", before.into())]);
    }
}

/// v3.1 NAME-SEAT: merge a relay SeatMap (`aids[slot]`, NO_AID = none) into
/// the latched slot -> aid map: every aid the relay names goes to its slot
/// (and leaves any other slot that held it); a slot the relay has no aid for
/// keeps its latched one. True when the map changed.
pub fn merge_seat_map(latched: &mut HashMap<u8, u8>, aids: &[u8; 8]) -> bool {
    let before = latched.clone();
    for (slot, &aid) in aids.iter().enumerate() {
        if aid > 7 {
            continue;
        }
        latched.retain(|s, a| *a != aid || *s == slot as u8);
        latched.insert(slot as u8, aid);
    }
    *latched != before
}

impl LobbyRoom {
    fn detail(&self, hide_ip: bool) -> RoomDetail {
        let mut d = RoomDetail {
            room_id: self.room_id.clone(),
            room_name: self.room_name.clone(),
            max_players: self.max_players,
            in_game: self.in_game,
            players: self
                .players
                .iter()
                .map(|p| {
                    let mut p = p.clone();
                    if hide_ip {
                        p.ip = String::new();
                    }
                    if let Some((st, rtt)) = self.net.get(&p.slot) {
                        p.net_state = Some(st.clone());
                        p.rtt_ms = Some(*rtt);
                    }
                    p
                })
                .collect(),
            chat: self.chat.clone(),
        };
        // 3.6 KATIL-1: a returning station that plays a seat the host kicked (no lobby seat any more) is listed, so the host can kick it
        // again (`kick_player` ends its registration); the list entry is for the others' screens only (the station has no lobby token)
        for (slot, name) in self.spect.rejoiners_without_seat(&self.players) {
            let (net_state, rtt_ms) = self.net.get(&slot).map_or((None, None), |(st, rtt)| (Some(st.clone()), Some(*rtt)));
            d.players.push(LobbyPlayer {
                slot,
                name,
                ip: String::new(),
                game_udp_port: BASE_GAME_UDP_PORT,
                ready: true,
                is_host: false,
                net_state,
                rtt_ms,
            });
        }
        // 3.7 N-DONUS (H-424): a returning station that plays its seat again is connected, whatever the seat's old session left
        if self.in_game {
            for (slot, rtt) in self.spect.driving_returners() {
                for p in d.players.iter_mut().filter(|p| p.slot == slot) {
                    p.net_state = Some("connected".to_string());
                    p.rtt_ms = Some(rtt);
                }
            }
        }
        self.party.mirror(&mut d.players);
        d
    }

    fn summary(&self, mode_: u8) -> RoomSummary {
        RoomSummary {
            room_id: self.room_id.clone(),
            // SEC-8: a private room's names are not in the list
            room_name: if self.is_private() { PRIVATE_ROOM_NAME.to_string() } else { self.room_name.clone() },
            host_name: if self.is_private() {
                String::new()
            } else {
                self.players.iter().find(|p| p.is_host).map(|p| p.name.clone()).unwrap_or_else(|| "Host".into())
            },
            player_count: self.players.len(),
            max_players: self.max_players,
            in_game: self.in_game,
            net_proto: Some(NET_PROTO),
            mode: Some(if mode_ == mode::DEDICATED { "dedicated" } else { "lan" }.into()),
        }
    }

    fn push_chat(&mut self, line: String) {
        self.chat.push(line);
        if self.chat.len() > 60 {
            let d = self.chat.len() - 60;
            self.chat.drain(0..d);
        }
        // M8: byte budget as well (60 lines of 4-byte chars would be ~32 KB)
        let mut total: usize = self.chat.iter().map(|l| l.len()).sum();
        while total > CHAT_BYTES_CAP && self.chat.len() > 1 {
            total -= self.chat.remove(0).len();
        }
    }

    /// 3.5 VI-1: remember a departure for `RoomDetailExt.departed` (`why` = "left" | "lost").
    fn note_departed(&mut self, name: &str, why: &str) {
        self.departed_n = self.departed_n.wrapping_add(1).max(1);
        self.departed.push(Departed { n: self.departed_n, name: name.to_string(), why: why.to_string() });
        while self.departed.len() > DEPARTED_MAX {
            self.departed.remove(0);
        }
    }

    fn launch_for(&self, slot: u8, mode_: u8) -> Option<LaunchInstruction> {
        if !self.in_game {
            return None;
        }
        if let (true, Some(mp)) = (self.hostmig, self.match_parent) {
            return self.launch_for_parent(slot, mode_, mp);
        }
        let me = self.players.iter().find(|p| p.slot == slot)?;
        let host = self.players.iter().find(|p| p.is_host)?;
        let lan = mode_ == mode::LAN;
        let peers: Vec<String> = self
            .players
            .iter()
            .filter(|p| p.slot != slot && !self.party.is_virtual(p.slot))
            .map(|p| format!("{}:{}", p.ip, p.game_udp_port))
            .collect();
        Some(LaunchInstruction {
            room_id: self.room_id.clone(),
            assigned_slot: slot,
            player_name: me.name.clone(),
            host_ip: if lan { host.ip.clone() } else { String::new() },
            host_udp_port: host.game_udp_port,
            peers_csv: if lan { peers.join(",") } else { String::new() },
            net_mode: Some("wm".into()),
            relay_addr: None,
            ticket: self.tickets.get(&slot).map(|t| t.encode()),
            role: Some(if me.is_host { "parent" } else { "child" }.into()),
            host_slot: Some(host.slot),
        })
    }

    /// V3-HOSTMIG F2: the launch with role and host slot from the match
    /// parent fixed at StartGame (the owner may have changed since; the
    /// parent may even have left the room).
    fn launch_for_parent(&self, slot: u8, mode_: u8, mp: u8) -> Option<LaunchInstruction> {
        let me = self.players.iter().find(|p| p.slot == slot)?;
        let host = self.players.iter().find(|p| p.slot == mp);
        let lan = mode_ == mode::LAN;
        let peers: Vec<String> = self
            .players
            .iter()
            .filter(|p| p.slot != slot && !self.party.is_virtual(p.slot))
            .map(|p| format!("{}:{}", p.ip, p.game_udp_port))
            .collect();
        Some(LaunchInstruction {
            room_id: self.room_id.clone(),
            assigned_slot: slot,
            player_name: me.name.clone(),
            host_ip: if lan { host.map(|h| h.ip.clone()).unwrap_or_default() } else { String::new() },
            host_udp_port: host.map_or(BASE_GAME_UDP_PORT + mp as u16, |h| h.game_udp_port),
            peers_csv: if lan { peers.join(",") } else { String::new() },
            net_mode: Some("wm".into()),
            relay_addr: None,
            ticket: self.tickets.get(&slot).map(|t| t.encode()),
            role: Some(if slot == mp { "parent" } else { "child" }.into()),
            host_slot: Some(mp),
        })
    }

    /// V3-HOSTMIG F2: the seat's caps (none = a legacy desktop).
    /// 3.5 ODA-KAPAT: a real seat whose TCP source address is the server device's own (loopback, or `hd_ip`): the host
    /// device's own member.
    fn host_dev(&self, slot: u8) -> bool {
        if !self.hd_on || self.party.is_virtual(slot) {
            return false;
        }
        self.peers.get(&slot).map_or(false, |a| a.is_loopback() || self.hd_ip == Some(*a))
    }

    fn caps_of(&self, slot: u8) -> SeatCaps {
        self.caps.get(&slot).cloned().unwrap_or_else(SeatCaps::legacy)
    }

    /// V3-HOSTMIG F2: `slot` is present: a live relay session in a match, or
    /// a poll within `absent`.
    fn present(&self, slot: u8, now: Instant, absent: Duration) -> bool {
        let relay_alive = self.in_game && self.net.get(&slot).map_or(false, |(st, _)| st == "connected" || st == "stalled");
        relay_alive || self.last_seen.get(&slot).map_or(false, |t| now.saturating_duration_since(*t) < absent)
    }

    /// V3-HOSTMIG F2 (module doc): keep the owner while it is present (and
    /// not `exclude`d, nor the seat of the running match's host statue),
    /// else elect the lowest present real
    /// slot with caps.parent (the lowest present real slot when none has
    /// it); with no owner at all and nobody present, the lowest real slot
    /// (as promote_host). Works during a match too. Returns (old, new) when
    /// the owner changed. Rooms without host migration: promote_host.
    fn elect_host(&mut self, now: Instant, absent: Duration, exclude: Option<u8>) -> Option<(Option<u8>, u8)> {
        if !self.hostmig {
            self.promote_host();
            return None;
        }
        // the seat of a match's host statue cannot lead the room while that
        // match runs (its app is gone, or it is a stale old host)
        let exclude = exclude.or(if self.in_game && self.match_host_statue { self.match_parent } else { None });
        let owner = self.players.iter().find(|p| p.is_host).map(|p| p.slot);
        if let Some(o) = owner {
            if Some(o) != exclude && self.present(o, now, absent) {
                return None;
            }
            // 3.5 ODA-KAPAT: the host device's own member keeps the room while it is seated, silent or not (its app may be
            // in the background while this very server keeps running); its leave or its timeout closes the room
            if Some(o) != exclude && self.host_dev(o) {
                return None;
            }
        }
        let mut real: Vec<u8> = self
            .players
            .iter()
            .map(|p| p.slot)
            .filter(|s| !self.party.is_virtual(*s) && Some(*s) != owner && Some(*s) != exclude)
            .collect();
        real.sort_unstable();
        let here: Vec<u8> = real.iter().copied().filter(|s| self.present(*s, now, absent)).collect();
        let pick = here.iter().copied().find(|s| self.caps_of(*s).parent).or_else(|| here.first().copied());
        let pick = match (pick, owner) {
            (Some(p), _) => p,
            (None, None) => real.iter().copied().find(|s| self.caps_of(*s).parent).or_else(|| real.first().copied())?,
            (None, Some(_)) => return None,
        };
        for p in self.players.iter_mut() {
            p.is_host = p.slot == pick;
            if p.slot == pick {
                p.ready = true;
            }
        }
        let name = self.players.iter().find(|p| p.slot == pick).map(|p| p.name.clone()).unwrap_or_default();
        self.push_chat(format!("[Sistem] Oda sahibi artik {}.", name));
        Some((owner, pick))
    }

    fn promote_host(&mut self) {
        if !self.players.iter().any(|p| p.is_host) && !self.in_game {
            self.players.sort_by_key(|p| p.slot);
            let party = &self.party;
            if let Some(f) = self.players.iter_mut().find(|p| !party.is_virtual(p.slot)) {
                f.is_host = true;
                f.ready = true;
            }
        }
    }
}

impl Lobby {
    pub fn new(cfg: LobbyConfig, relay: Option<Sender<RelayCmd>>) -> Self {
        let create_rate = crate::util::RateTable::new(ABUSE_TABLE_SLOTS, cfg.create_burst, cfg.create_per_s);
        let join_rate = crate::util::RateTable::new(ABUSE_TABLE_SLOTS, cfg.join_burst, cfg.join_per_s);
        Lobby {
            cfg,
            rooms: HashMap::new(),
            room_seq: 1,
            relay,
            evlog: crate::evlog::LobbyLog::default(),
            create_rate,
            join_rate,
            clock: crate::util::Clock::new(),
            abuse: AbuseCounters::default(),
            voice: None,
            voice_sent: HashMap::new(),
            alive: None,
            moved: HashMap::new(),
            code_guard: Default::default(),
            casts: Default::default(),
        }
    }

    /// V3-HOSTMIG F2 (plan finding 8): the server loop is alive now (call
    /// it from the main loop, every ~20 ms). A gap of at least `suspend_us`
    /// since the last call, on the monotonic or the wall clock (macOS and
    /// Linux monotonic clocks stop during system sleep), means the server
    /// was suspended: in LAN mode every room with host migration is closed
    /// and answers ROOM_MOVED from then on. Returns the rooms closed.
    pub fn heartbeat(&mut self) -> Vec<String> {
        self.heartbeat_at(Instant::now(), SystemTime::now())
    }

    /// [`Lobby::heartbeat`] at explicit times (tests).
    pub fn heartbeat_at(&mut self, now: Instant, wall: SystemTime) -> Vec<String> {
        let gap = self.alive.map(|(i, w)| {
            let a = now.saturating_duration_since(i);
            let b = wall.duration_since(w).unwrap_or_default();
            a.max(b)
        });
        self.alive = Some((now, wall));
        self.moved.retain(|_, t| now.saturating_duration_since(*t) < MOVED_KEEP);
        match gap {
            Some(g) if g.as_micros() as u64 >= self.cfg.suspend_us => self.close_moved(now, g),
            _ => Vec::new(),
        }
    }

    /// 3.5 ODA-KAPAT: close one room at once (relay room closed: a running match's sessions get BYE ROOM_CLOSED; the room
    /// erased, so the members' next poll answers "Oda bulunamadi."). `why` is the event log's reason.
    fn close_room_now(&mut self, id: &str, why: &'static str) {
        self.evlog.room_close(id, why);
        if let Some(r) = self.rooms.remove(id) {
            if let (Some(rr), Some(tx)) = (r.relay_room, self.relay.as_ref()) {
                let _ = tx.send(RelayCmd::CloseRoom(rr));
            }
        }
    }

    /// V3-HOSTMIG F2: close every LAN room with host migration as moved.
    fn close_moved(&mut self, now: Instant, gap: Duration) -> Vec<String> {
        if !self.cfg.hostmig || self.cfg.mode != mode::LAN {
            return Vec::new();
        }
        let ids: Vec<String> = self.rooms.iter().filter(|(_, r)| r.hostmig).map(|(id, _)| id.clone()).collect();
        for id in &ids {
            if let Some(r) = self.rooms.remove(id) {
                if let (Some(rr), Some(tx)) = (r.relay_room, self.relay.as_ref()) {
                    let _ = tx.send(RelayCmd::CloseRoom(rr));
                }
            }
            self.evlog.room_close(id, "room_moved");
            self.moved.insert(id.clone(), now);
        }
        if !ids.is_empty() {
            eprintln!("[lobby] server loop paused {} ms: {} room(s) closed as moved", gap.as_millis(), ids.len());
        }
        ids
    }

    /// V3-VOICE: hand the room directory to the voice thread from now on.
    pub fn set_voice(&mut self, tx: Sender<VoiceCmd>) {
        self.voice = Some(tx);
        self.voice_sync();
    }

    /// V3-VOICE: send the voice thread every room whose voice members
    /// (seated real players with their lobby token) changed, and close the
    /// rooms that are gone. A virtual (party) player has no token, so a
    /// device has one voice seat: its own (one microphone per device).
    fn voice_sync(&mut self) {
        let Some(tx) = self.voice.as_ref() else { return };
        for (id, room) in self.rooms.iter() {
            // SEC-3 (SEC1-02): the seats' voice keys, never their lobby tokens
            let mut members: Vec<(u8, String)> = room
                .players
                .iter()
                .filter(|p| !room.party.is_virtual(p.slot))
                .filter_map(|p| room.tokens.get(&p.slot).map(|t| (p.slot, voice_key_of(&room.voice_secret, p.slot, t))))
                .collect();
            members.extend(room.spect_voice_members()); // RJ-SES: returning stations and live newcomers without a lobby seat
            members.sort();
            if self.voice_sent.get(id) != Some(&members) {
                let _ = tx.send(VoiceCmd::Room { room_id: id.clone(), members: members.clone() });
                self.voice_sent.insert(id.clone(), members);
            }
        }
        let gone: Vec<String> = self.voice_sent.keys().filter(|id| !self.rooms.contains_key(*id)).cloned().collect();
        for id in gone {
            let _ = tx.send(VoiceCmd::CloseRoom(id.clone()));
            self.voice_sent.remove(&id);
        }
    }

    pub fn room_count(&self) -> usize {
        self.rooms.len()
    }

    /// v3: a request with a wrong token (counted; never a strike: after a
    /// server restart room ids start again at ODA-001, so an app still
    /// polling its old room with its old token would otherwise ban its
    /// whole NAT; a 128-bit token is not guessed by retrying anyway).
    fn unauthorized(&mut self) {
        self.abuse.unauthorized += 1;
    }

    /// v3: a per-IP rate table allows `ip` now (off when its burst is <= 0,
    /// exempt sources always pass).
    fn rate_ok(&mut self, create: bool, ip: IpAddr) -> bool {
        let burst = if create { self.cfg.create_burst } else { self.cfg.join_burst };
        if burst <= 0.0 || self.cfg.rate_exempt(ip) {
            return true;
        }
        let now = self.clock.now_us();
        let key = crate::util::limit_key(ip); // F6: an IPv6 source is its /64
        if create {
            self.create_rate.allow(now, key)
        } else {
            self.join_rate.allow(now, key)
        }
    }

    /// Periodic housekeeping without a request (M6): stale players leave,
    /// empty rooms close, a start nobody connected to is undone. Before
    /// this, pruning ran only inside `handle`, so a room whose launchers
    /// had all gone stayed forever and the server never became idle.
    /// SEC-3 (SEC1-02): the requesting seat's voice key in its own answer: JoinedRoom (the new seat and its token are
    /// in the answer), or the RoomState of a seat request ([`voice_seat`]) whose token is the seat's.
    pub fn extend_voice(&self, x: &mut ServerResponseExt, seat: Option<(String, u8, String)>) {
        let (room, slot, tok) = match x {
            ServerResponseExt::JoinedRoom { assigned_slot, room, player_token: Some(t) } => {
                let (s, t) = (*assigned_slot, t.clone());
                (room, s, t)
            }
            ServerResponseExt::RoomState { room, .. } => match seat {
                Some((id, s, t)) if id == room.room_id => (room, s, t),
                _ => return,
            },
            _ => return,
        };
        let Some(lr) = self.rooms.get(&room.room_id) else { return };
        if lr.tokens.get(&slot) == Some(&tok) && !lr.party.is_virtual(slot) {
            room.voice_key = Some(voice_key_of(&lr.voice_secret, slot, &tok));
        }
    }

    /// 3.7 X-MASTER: (players, rooms) for the master's list.
    pub fn list_counts(&self) -> (u32, u32) {
        let players: usize = self.rooms.values().map(|r| r.players.len()).sum();
        (players as u32, self.rooms.len() as u32)
    }

    pub fn tick(&mut self) {
        self.prune();
        self.voice_sync();
    }

    fn hide_ip(&self) -> bool {
        self.cfg.mode == mode::DEDICATED
    }

    fn prune(&mut self) {
        self.cast_prune(); // 3.7 P-LANCAST
        let now = Instant::now();
        let stale = Duration::from_secs(self.cfg.stale_secs);
        let absent = Duration::from_secs(self.cfg.host_absent_secs);
        let mut empty = Vec::new();
        let bind_wait = Duration::from_secs(self.cfg.bind_secs);
        for room in self.rooms.values_mut() {
            let mut never_connected = room.in_game
                && room.net.is_empty()
                && room.started.map_or(false, |t| now.duration_since(t) >= START_TIMEOUT);
            // 3.6 A-BAGLANAMAYAN (H-110): somebody bound, but a ticketed seat has not when `bind_secs` ran out (once per match)
            let mut host_nobind = false;
            if !bind_wait.is_zero()
                && room.in_game
                && !room.bind_done
                && !room.net.is_empty()
                && room.started.map_or(false, |t| now.duration_since(t) >= bind_wait)
            {
                room.bind_done = true;
                // only seats that are still in the room (a seat that left after the start has nobody to drop)
                let mut unbound: Vec<u8> = room
                    .tickets
                    .keys()
                    .copied()
                    .filter(|s| !room.net.contains_key(s) && room.players.iter().any(|p| p.slot == *s))
                    .collect();
                unbound.sort_unstable();
                host_nobind = room.bind_host.map_or(false, |h| unbound.contains(&h));
                // the host's seat unbound: the start is undone (below), only the host is named; else each unbound seat is dropped
                let named: Vec<u8> = if host_nobind { room.bind_host.into_iter().collect() } else { unbound };
                for s in named {
                    let name = room.players.iter().find(|p| p.slot == s).map(|p| p.name.clone()).unwrap_or_default();
                    if self.evlog.on {
                        let role = if room.bind_host == Some(s) { "parent" } else { "child" };
                        let f = vec![("slot", s.into()), ("role", role.into()), ("secs", bind_wait.as_secs().into())];
                        self.evlog.push(Some(&room.room_id), room.relay_room, "bind_timeout", f);
                    }
                    if host_nobind {
                        room.push_chat(format!("[Sistem] {} oyuna baglanamadi (host); oyun iptal edildi, oda tekrar hazir.", name));
                    } else {
                        // the seat is dropped from the starting match: "gone" (a K1 drop for the apps) with its own reason
                        room.net.insert(s, ("gone".to_string(), 0));
                        room.nobind.insert(s);
                        room.push_chat(format!("[Sistem] {} oyuna bağlanamadı; oyun onsuz sürüyor.", name));
                    }
                }
                never_connected = never_connected || host_nobind;
            }
            if never_connected {
                if self.evlog.on {
                    let f = vec![("why", if host_nobind { "host_nobind" } else { "no_connect" }.into())];
                    self.evlog.push(Some(&room.room_id), room.relay_room, "start_failed", f);
                }
                room.in_game = false;
                room.net.clear();   // 3.6 A-BAGLANAMAYAN: empty in the old case; the bound children's states when the host never bound
                room.left.clear();
                room.nobind.clear();
                room.match_parent = None;
                room.match_host_statue = false;
                room.match_parent_lost = false;
                room.tickets.clear();
                room.aids.clear();
                room.ds_slots = None; // X-GIRIS
                room.bets.clear();
                room.stats.end(); // W-LIDER
                room.slow = [0; 8];
                room.started = None;
                room.spect_match_end();
                room.voice_secret = voice_secret(); // SEC-3: every match its own voice keys
                for p in &room.players {
                    room.last_seen.insert(p.slot, now);
                }
                if let (Some(rr), Some(tx)) = (room.relay_room.take(), self.relay.as_ref()) {
                    let _ = tx.send(RelayCmd::CloseRoom(rr));
                }
                if !host_nobind {
                    room.push_chat("[Sistem] Oyun baslatilamadi (kimse baglanmadi), oda tekrar hazir.".into());
                }
            }
        }
        let party = self.cfg.party;
        let mut closing: Vec<String> = Vec::new();
        for (id, room) in self.rooms.iter_mut() {
            for (idx, _) in room.spect_prune(now, self.relay.as_ref()) {
                if self.evlog.on {
                    self.evlog.push(Some(id), room.relay_room, "spect_leave", vec![("spect", idx.into()), ("why", "timeout".into())]);
                }
            }
            let mut gone = Vec::new();
            let host_before = host_slot(room);
            let in_game = room.in_game;
            let net = room.net.clone();
            room.players.retain(|p| {
                // V22: a virtual player lives as long as its owner (below)
                if room.party.is_virtual(p.slot) {
                    return true;
                }
                // in-game liveness comes from relay sessions, not GUI polls
                let relay_alive = in_game
                    && net
                        .get(&p.slot)
                        .map_or(false, |(st, _)| st == "connected" || st == "stalled");
                let alive = relay_alive
                    || room
                        .last_seen
                        .get(&p.slot)
                        .map_or(false, |t| now.duration_since(*t) < stale);
                if !alive {
                    gone.push((p.slot, p.name.clone(), room.last_seen.get(&p.slot).copied()));
                }
                alive
            });
            if self.evlog.on && !gone.is_empty() {
                // CILA2 W1-F-PRUNESTAMP: stamped with the member's last contact
                // (the prune notices it up to `stale_secs` later)
                let wall = crate::util::unix_ms();
                for (s, _, seen) in &gone {
                    let t = seen.map_or(wall, |x| wall.saturating_sub(now.saturating_duration_since(x).as_millis() as u64));
                    let f = vec![("slot", (*s).into()), ("why", "timeout".into())];
                    self.evlog.push_at(t, Some(id), room.relay_room, "leave", f);
                }
            }
            // 3.5 ODA-KAPAT: the host device's own member timed out: the room closes (before: the seat alone was removed)
            if gone.iter().any(|(s, _, _)| room.host_dev(*s)) {
                closing.push(id.clone());
                continue;
            }
            let gone: Vec<String> = gone
                .into_iter()
                .map(|(s, n, _)| {
                    room.peers.remove(&s);
                    room.caps.remove(&s);
                    if party {
                        // V22 (G-V2): its slot may become a virtual player's
                        room.tokens.remove(&s);
                    }
                    n
                })
                .collect();
            for n in gone {
                room.push_chat(format!("[Sistem] {} zaman aşımı nedeniyle ayrıldı.", n));
                room.note_departed(&n, "lost");   // 3.5 VI-1
            }
            lobby_party::prune_orphans(room);
            if room.players.is_empty() {
                empty.push(id.clone());
            } else {
                room.elect_host(now, absent, None);
                ev_host_change(&mut self.evlog, room, host_before);
            }
        }
        for id in closing {
            self.close_room_now(&id, "host_timeout");
        }
        for id in empty {
            self.evlog.room_close(&id, "timeout");
            if let Some(r) = self.rooms.remove(&id) {
                if let (Some(rr), Some(tx)) = (r.relay_room, self.relay.as_ref()) {
                    let _ = tx.send(RelayCmd::CloseRoom(rr));
                }
            }
        }
    }

    /// Relay feedback: session states and "all runners gone".
    pub fn on_relay_event(&mut self, ev: &RelayEvent) {
        match ev {
            RelayEvent::RoomEmpty(rr) => {
                for room in self.rooms.values_mut() {
                    if room.relay_room == Some(*rr) {
                        if self.evlog.on {
                            let secs = room.started.map(|t| t.elapsed().as_secs());
                            self.evlog.push(Some(&room.room_id), Some(*rr), "match_end", vec![("secs", secs.into())]);
                        }
                        room.in_game = false;
                        room.net.clear();
                        room.left.clear();
                        room.nobind.clear();   // 3.6 A-BAGLANAMAYAN
                        room.kicked_names.clear();   // 3.6 KATIL-1
                        room.aids.clear();
                        room.ds_slots = None; // X-GIRIS
                        room.bets.clear();
                        room.stats.end(); // W-LIDER
                        room.slow = [0; 8];
                        room.tickets.clear();
                        room.started = None;
                        room.spect_match_end();
                room.voice_secret = voice_secret(); // SEC-3: every match its own voice keys
                        let now = Instant::now();
                        for p in &room.players {
                            room.last_seen.insert(p.slot, now);
                        }
                        room.push_chat("[Sistem] Mac bitti, oda tekrar hazir.".into());
                        if let Some(tx) = self.relay.as_ref() {
                            let _ = tx.send(RelayCmd::CloseRoom(*rr));
                        }
                        room.relay_room = None;
                        room.match_parent = None;
                        room.match_host_statue = false;
                        room.match_parent_lost = false;
                    }
                }
            }
            RelayEvent::MemberState {
                room: rr,
                slot,
                state,
                rtt_ms,
            } => {
                for room in self.rooms.values_mut() {
                    if room.relay_room == Some(*rr) {
                        room.net.insert(*slot, (state.to_string(), *rtt_ms));
                        if *state != "gone" {
                            room.left.remove(slot);   // 3.5 VI-1: back (rejoin) or alive: no leave to report
                            room.nobind.remove(slot);   // 3.6 A-BAGLANAMAYAN: it bound after all (late): a seat of the match again
                        }
                    }
                }
                if *state == "gone" {
                    self.stats_on_leave(*rr); // 3.7 X-MASTER, ruling 348 (b)
                }
            }
            RelayEvent::MemberLeft { room: rr, slot } => {
                // 3.5 VI-1: this slot's session ended with its own BYE; the MemberState "gone" that follows is a leave
                for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(*rr)) {
                    room.left.insert(*slot);
                }
            }
            RelayEvent::HostStatue { room: rr, slot } => {
                let absent = Duration::from_secs(self.cfg.host_absent_secs);
                let now = Instant::now();
                for room in self.rooms.values_mut().filter(|r| r.hostmig && r.relay_room == Some(*rr)) {
                    room.match_host_statue = true;
                    let name = room.players.iter().find(|p| p.slot == *slot).map(|p| p.name.clone()).unwrap_or_else(|| "Host".into());
                    if room.left.contains(slot) {
                        room.push_chat(format!("[Sistem] {} odadan ayrildi; mac suruyor.", name));   // 3.5 VI-1
                    } else {
                        room.push_chat(format!("[Sistem] {} koptu; mac suruyor.", name));
                    }
                    // the statue's seat cannot lead the room any more
                    let before = host_slot(room);
                    if before == Some(*slot) {
                        room.elect_host(now, absent, Some(*slot));
                        ev_host_change(&mut self.evlog, room, before);
                    }
                }
            }
            RelayEvent::ParentLost { room: rr, slot } => {
                for room in self.rooms.values_mut().filter(|r| r.hostmig && r.relay_room == Some(*rr)) {
                    room.match_parent_lost = true;
                    if room.left.contains(slot) {
                        room.push_chat("[Sistem] Host odadan ayrildi; mac bitti.".into());   // 3.5 VI-1
                    } else {
                        room.push_chat("[Sistem] Host koptu; mac bitti.".into());
                    }
                }
            }
            RelayEvent::SlowMark { room: rr, marks } => {
                for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(*rr) && r.in_game) {
                    if room.slow != *marks && self.evlog.on {
                        let v: Vec<serde_json::Value> = marks.iter().map(|m| (*m).into()).collect();
                        self.evlog.push(Some(&room.room_id), Some(*rr), "slow_mark", vec![("marks", v.into())]);
                    }
                    room.slow = *marks;
                }
            }
            RelayEvent::MatchLcap { .. } => self.lcap_event(ev),
            RelayEvent::SeatMap { room: rr, aids } => {
                for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(*rr)) {
                    if merge_seat_map(&mut room.aids, aids) && self.evlog.on {
                        let v: Vec<serde_json::Value> =
                            (0..8u8).map(|s| room.aids.get(&s).map_or(serde_json::Value::Null, |a| (*a).into())).collect();
                        self.evlog.push(Some(&room.room_id), Some(*rr), "seats", vec![("aids", v.into())]);
                    }
                }
            }
            RelayEvent::DsSlots { room: rr, slots } => {
                for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(*rr) && r.in_game) {
                    room.ds_slots = if *slots == 0 { None } else { Some(room.ds_slots.unwrap_or(0) | slots) };
                }
            }
            // SEY-5 / SEY-7: spectator sessions (information only: a registration lives on the lobby's poll)
            RelayEvent::SpectState { room: rr, spect, state } => self.spect_event(*rr, *spect, state),
            // 3.6 A-YERINE-GEC (H-120): a newcomer's round trip for its row
            RelayEvent::SpectRtt { room: rr, spect, rtt_ms } => self.spect_rtt(*rr, *spect, *rtt_ms),
        }
    }

    /// M8: the slot a request may act for comes from its token. The token
    /// is compared (constant time) against every seated slot's token; the
    /// request is authorised only when the token belongs to exactly the
    /// slot it names. SEC1-06 (3.5): a request without a token is refused in
    /// every mode, LAN included (before, LAN accepted token-less requests for
    /// any slot, so anyone on the Wi-Fi could read every seat's ticket, kick
    /// players or start the match; every 3.1 app sends its token).
    fn check_token(&self, room: &LobbyRoom, slot: u8, tok: &Option<String>) -> bool {
        match tok {
            Some(t) => {
                let mut owner: Option<u8> = None;
                for (s, exp) in room.tokens.iter() {
                    if ct_eq(t, exp) {
                        owner = Some(*s);
                    }
                }
                owner == Some(slot)
            }
            None => false,
        }
    }

    /// Dedicated mode: (rooms hosted, players seated) from `ip`'s source
    /// (F6: the same /64 for IPv6, `util::limit_key`).
    fn ip_usage(&self, ip: IpAddr) -> (usize, usize) {
        let key = crate::util::limit_key(ip);
        let mut rooms = 0;
        let mut players = 0;
        for r in self.rooms.values() {
            let host_slot = r.players.iter().find(|p| p.is_host).map(|p| p.slot);
            for (s, a) in r.peers.iter() {
                if crate::util::limit_key(*a) == key {
                    players += 1;
                    if Some(*s) == host_slot {
                        rooms += 1;
                    }
                }
            }
        }
        (rooms, players)
    }

    pub fn handle(&mut self, req: ClientRequest, peer_ip: IpAddr) -> ServerResponse {
        self.handle_ext(req, RequestExt::default(), peer_ip)
    }

    /// [`Lobby::handle`] with the request line's V3-HOSTMIG extension
    /// fields ([`request_ext`]).
    pub fn handle_ext(&mut self, req: ClientRequest, ext: RequestExt, peer_ip: IpAddr) -> ServerResponse {
        // V3-HOSTMIG F2: a request served right after a suspension (before
        // the main loop's next heartbeat) sees the gap too
        if self.alive.is_some() {
            self.heartbeat();
        }
        let r = self.handle_inner(req, ext, peer_ip);
        self.voice_sync();
        r
    }

    fn handle_inner(&mut self, req: ClientRequest, ext: RequestExt, peer_ip: IpAddr) -> ServerResponse {
        self.prune();
        // V3-HOSTMIG F2: a room closed after the server's suspension
        if let Some(id) = req_room_id(&req) {
            if !self.rooms.contains_key(id) && self.moved.contains_key(id) {
                return err(ERR_ROOM_MOVED);
            }
        }
        self.evlog.set_req(req_name(&req));
        let hide = self.hide_ip();
        let mode_ = self.cfg.mode;
        let resolve_ip = |ov: &Option<String>, local: &str| -> String {
            if let Some(o) = ov {
                let t = o.trim();
                if !t.is_empty() && t != "127.0.0.1" && t.len() <= 64 {
                    return t.to_string();
                }
            }
            if peer_ip.is_loopback() {
                local.to_string()
            } else {
                peer_ip.to_string()
            }
        };
        match req {
            ClientRequest::ListRooms => {
                let mut v: Vec<RoomSummary> = self.rooms.values().map(|r| r.summary(mode_)).collect();
                v.sort_by(|a, b| a.room_id.cmp(&b.room_id));
                ServerResponse::RoomList { rooms: v }
            }
            ClientRequest::CreateRoom {
                room_name,
                player_name,
                client_ip_override,
                ..
            } => {
                if let Err(e) = self.check_speed(&ext) {
                    return e;   // HIZ-KAPI
                }
                if !self.rate_ok(true, peer_ip) {
                    self.abuse.create_limited += 1;
                    self.evlog.reject(None, None, "create_rate");
                    return err(ERR_CREATE_RATE);
                }
                // 3.7 P-LANCAST: the cast rooms count (0 without --lan-cast)
                if self.rooms.len() + self.casts.len() >= self.cfg.max_rooms {
                    self.evlog.reject(None, None, "server_full");
                    return err("Sunucu dolu: oda kurulamiyor.");
                }
                if hide {
                    let (rooms, players) = self.ip_usage(peer_ip);
                    let rooms = rooms + self.casts.from_ip(peer_ip); // 3.7 P-LANCAST
                    if rooms >= self.cfg.max_rooms_per_ip || players >= self.cfg.max_players_per_ip {
                        self.evlog.reject(None, None, "ip_cap");
                        return err("Bu baglantidan cok fazla oda/oyuncu var.");
                    }
                }
                let room_id = format!("ODA-{:03}", self.room_seq);
                self.room_seq = self.room_seq.wrapping_add(1);
                let pname = clean_name(&player_name);
                let pname = if pname.is_empty() { "Bomber1".to_string() } else { pname };
                let rname = clean_text(&room_name, self.cfg.room_name_cap);
                let rname: String = if rname.is_empty() { format!("{} Arenasi", pname) } else { rname };
                let ip = resolve_ip(&client_ip_override, &self.cfg.local_ip);
                let tok = token();
                let mut room = LobbyRoom {
                    room_id: room_id.clone(),
                    room_name: rname,
                    max_players: 8,
                    in_game: false,
                    players: vec![LobbyPlayer {
                        slot: 0,
                        name: pname.clone(),
                        ip,
                        game_udp_port: BASE_GAME_UDP_PORT,
                        ready: true,
                        is_host: true,
                        net_state: None,
                        rtt_ms: None,
                    }],
                    tokens: HashMap::from([(0u8, tok.clone())]),
                    voice_secret: voice_secret(),
                    last_seen: HashMap::from([(0u8, Instant::now())]),
                    chat: vec![format!("[Sistem] '{}' odasi {} tarafindan kuruldu.", room_id, pname)],
                    tickets: HashMap::new(),
                    relay_room: None,
                    net: HashMap::new(),
                    started: None,
                    peers: HashMap::from([(0u8, peer_ip)]),
                    party: Default::default(),
                    hd_on: self.cfg.host_leave_closes && self.cfg.mode == mode::LAN,
                    hd_ip: self.cfg.local_ip.parse().ok(),
                    chat_rate: HashMap::new(),
                    hostmig: false,
                    caps: HashMap::new(),
                    match_parent: None,
                    match_host_statue: false,
                    match_parent_lost: false,
                    rehome_of: None,
                    aids: HashMap::new(),
                    ds_slots: None,
                    bets: Vec::new(),
                    slow: [0; 8],
                    lcap: None,
                    lcap_last: None,
                    cush: None,
                    turbo: None,
                    pings: HashMap::new(),
                    sess_rtt: HashMap::new(),
                    spect: Default::default(),
                    left: HashSet::new(),
                    departed: Vec::new(),
                    departed_n: 0,
                    code: None,
                    kicked: Vec::new(),
                    kick_count: Vec::new(),
                    kicked_names: HashMap::new(),
                    nobind: HashSet::new(),
                    bind_host: None,
                    bind_done: false,
                    stats: Default::default(),
                };
                self.private_create(&mut room, &ext); // SEC-8
                room.spect.set_watch(0, ext.watch.clone());
                room.spect.set_sim(0, ext.sim.clone()); // REPLAY-SIMID
                room.spect.set_take(0, ext.take); // BOT-1
                self.lcap_create(&mut room, &ext);
                lobby_stats::stats_seat(self.stats_store().as_ref(), &mut room, 0, &ext); // W-LIDER
                // V3-HOSTMIG F2: only a creator that asks for it (finding 2)
                if self.cfg.hostmig && ext.caps.as_ref().map_or(false, |c| c.hostmig) {
                    room.hostmig = true;
                    room.caps.insert(0, ext.caps.clone().unwrap());
                    room.rehome_of = ext.rehome_of.as_ref().map(|t| clean_text(t, REHOME_TAG_CAP)).filter(|t| !t.is_empty());
                }
                let detail = room.detail(hide);
                room.last_seen.insert(0, Instant::now());
                if room.host_dev(0) {
                    // 3.5 ODA-KAPAT: the host device owns one room; an older room it still owns (a rename + new room, a
                    // leave that never reached the server) is stale and closes now, so the list never shows two
                    let stale: Vec<String> = self
                        .rooms
                        .iter()
                        .filter(|(_, r)| r.players.iter().any(|p| p.is_host && r.host_dev(p.slot)))
                        .map(|(id, _)| id.clone())
                        .collect();
                    for id in stale {
                        self.close_room_now(&id, "host_replaced");
                    }
                }
                self.evlog.push(Some(&room_id), None, "room_create", vec![("slot", 0.into()), ("name", pname.clone().into())]);
                self.rooms.insert(room_id, room);
                ServerResponse::JoinedRoom {
                    assigned_slot: 0,
                    room: detail,
                    player_token: Some(tok),
                }
            }
            ClientRequest::JoinRoom {
                room_id,
                player_name,
                client_ip_override,
                ..
            } => {
                let local = self.cfg.local_ip.clone();
                if let Err(e) = self.check_speed(&ext) {
                    return e;   // HIZ-KAPI
                }
                if !self.rate_ok(false, peer_ip) {
                    self.abuse.join_limited += 1;
                    self.evlog.reject(None, None, "join_rate");
                    return err(ERR_JOIN_RATE);
                }
                if hide && self.rooms.contains_key(&room_id) {
                    let (_, players) = self.ip_usage(peer_ip);
                    if players >= self.cfg.max_players_per_ip {
                        self.evlog.reject(Some(&room_id), None, "ip_cap");
                        return err("Bu baglantidan cok fazla oyuncu var.");
                    }
                }
                // SEC-8: a banned address (ODA-AT: the third kick), then a private room's code (a room that does not exist falls through)
                if let Err(e) = self.check_kick_ban(&room_id, peer_ip) {
                    return e;
                }
                if let Err(e) = self.check_code(&room_id, &ext.code, peer_ip) {
                    return e;
                }
                let stats_store = self.stats_store(); // W-LIDER
                let Some(room) = self.rooms.get_mut(&room_id) else {
                    self.evlog.reject(None, None, "not_found");
                    return err(&format!("Oda bulunamadi: {}", room_id.chars().take(16).collect::<String>()));
                };
                if room.in_game {
                    self.evlog.reject(Some(&room_id), room.relay_room, "in_game");
                    return err("Bu odada mac suruyor.");
                }
                if room.players.len() >= room.max_players {
                    self.evlog.reject(Some(&room_id), room.relay_room, "room_full");
                    return err("Bu oda dolu (8/8)!");
                }
                let Some(slot) = (0..8u8).find(|c| !room.players.iter().any(|p| p.slot == *c) && !room.party.is_virtual(*c)) else {
                    self.evlog.reject(Some(&room_id), room.relay_room, "no_slot");
                    return err("Bos slot kalmadi!");
                };
                let ip = resolve_ip(&client_ip_override, &local);
                let name = clean_name(&player_name);
                let name = if name.is_empty() { format!("Bomber{}", slot + 1) } else { name };
                room.peers.insert(slot, peer_ip);
                room.spect.set_watch(slot, ext.watch.clone());
                room.spect.set_sim(slot, ext.sim.clone()); // REPLAY-SIMID
                room.spect.set_take(slot, ext.take); // BOT-1
                room.lcap_forget(slot);
                lobby_stats::stats_seat(stats_store.as_ref(), room, slot, &ext); // W-LIDER
                room.players.push(LobbyPlayer {
                    slot,
                    name: name.clone(),
                    ip,
                    game_udp_port: BASE_GAME_UDP_PORT + slot as u16,
                    ready: slot == 0,
                    is_host: false,
                    net_state: None,
                    rtt_ms: None,
                });
                let host_before = host_slot(room);
                if room.hostmig {
                    // a seat's caps are its own (never a pruned player's)
                    match ext.caps.clone() {
                        Some(c) => room.caps.insert(slot, c),
                        None => room.caps.remove(&slot),
                    };
                }
                room.players.sort_by_key(|p| p.slot);
                room.last_seen.insert(slot, Instant::now());
                room.elect_host(Instant::now(), Duration::from_secs(self.cfg.host_absent_secs), None);
                let tok = token();
                room.tokens.insert(slot, tok.clone());
                room.push_chat(format!("[Sistem] {} odaya katildi (Slot {}).", name, slot));
                if self.evlog.on {
                    let f = vec![("slot", slot.into()), ("name", name.clone().into())];
                    self.evlog.push(Some(&room_id), room.relay_room, "join", f);
                    ev_host_change(&mut self.evlog, room, host_before);
                }
                ServerResponse::JoinedRoom {
                    assigned_slot: slot,
                    room: room.detail(hide),
                    player_token: Some(tok),
                }
            }
            ClientRequest::PollRoom {
                room_id,
                slot,
                player_token,
            } => {
                let r = self.slot_op(&room_id, slot, &player_token, |room, slot, _| {
                    let _ = room;
                    let _ = slot;
                    None
                });
                if matches!(r, ServerResponse::RoomState { .. }) {
                    self.lcap_poll(&room_id, slot, &ext); // v3.1 B10: the app's own round trip
                    self.take_poll(&room_id, slot, &ext); // BOT-1: the parent's computer seats
                }
                r
            }
            ClientRequest::SetReady {
                room_id,
                slot,
                ready,
                player_token,
            } => self.slot_op(&room_id, slot, &player_token, move |room, slot, _| {
                if let Some(p) = room.players.iter_mut().find(|p| p.slot == slot) {
                    p.ready = ready;
                }
                None
            }),
            ClientRequest::SendChat {
                room_id,
                slot,
                message,
                player_token,
            } => {
                let cap = self.cfg.chat_cap;
                // v3: per seated player, after the token check (an unseated
                // sender cannot drain a player's bucket)
                let (burst, rate) = (self.cfg.chat_burst, self.cfg.chat_per_s);
                let limited = burst > 0.0 && !self.cfg.rate_exempt(peer_ip);
                let now = self.clock.now_us();
                let refused = std::cell::Cell::new(false);
                let rf = &refused;
                let resp = self.slot_op(&room_id, slot, &player_token, move |room, slot, _| {
                    let m = clean_text(&message, cap);
                    if m.is_empty() {
                        return None;
                    }
                    if limited && !crate::util::bucket_take(room.chat_rate.entry(slot).or_insert((0.0, 0)), now, burst, rate) {
                        rf.set(true);
                        return Some(err(ERR_CHAT_RATE));
                    }
                    let sender = room
                        .players
                        .iter()
                        .find(|p| p.slot == slot)
                        .map(|p| p.name.clone())
                        .unwrap_or_else(|| format!("Slot{}", slot));
                    room.push_chat(format!("{}: {}", sender, m));
                    None
                });
                if refused.get() {
                    self.abuse.chat_limited += 1;
                    let rr = self.rooms.get(&room_id).and_then(|r| r.relay_room);
                    self.evlog.reject(Some(&room_id), rr, "chat_rate");
                }
                resp
            }
            ClientRequest::StartGame {
                room_id,
                slot,
                player_token,
            } => {
                let relay = self.relay.clone();
                let ttl = self.cfg.ticket_ttl_us;
                let was_in_game = self.rooms.get(&room_id).map(|r| r.in_game);
                let lcap_bound = (self.cfg.lcap, self.cfg.l_max_bound);
                let (spect_on, engine) = (self.spect_store(), ext.engine.clone());
                let rejoin_on = self.cfg.rejoin;
                let not_host = std::cell::Cell::new(false);
                let nh = &not_host;
                let resp = self.slot_op(&room_id, slot, &player_token, move |room, slot, _| {
                    let is_host = room.players.iter().any(|p| p.slot == slot && p.is_host);
                    if !is_host {
                        nh.set(true);
                        return Some(err("Sadece oda sahibi (Host) oyunu baslatabilir!"));
                    }
                    if !room.in_game {
                        room.in_game = true;
                        room.started = Some(Instant::now());
                        room.net.clear();
                        room.left.clear();
                        room.nobind.clear();   // 3.6 A-BAGLANAMAYAN
                        room.bind_host = Some(slot);
                        room.bind_done = false;
                        room.kicked_names.clear();   // 3.6 KATIL-1
                        room.aids.clear();
                        room.ds_slots = None; // X-GIRIS
                        room.bets.clear();
                        room.slow = [0; 8];
                        room.tickets.clear();
                        if room.hostmig {
                            // V3-HOSTMIG F2: the owner's slot holds the PARENT ticket
                            room.match_parent = Some(slot);
                            room.match_host_statue = false;
                            room.match_parent_lost = false;
                        }
                        let mut members = Vec::new();
                        for p in &room.players {
                            if room.party.is_virtual(p.slot) {
                                continue; // V22: no ticket, the relay plays it
                            }
                            let t = Ticket::random();
                            let r = if p.is_host { role::PARENT } else { role::CHILD };
                            members.push((t.clone(), p.slot, r));
                            room.tickets.insert(p.slot, t);
                        }
                        room.stats.start(&room.players, &room.party); // W-LIDER: the match's stations
                        if let Some(tx) = relay.as_ref() {
                            let (rtx, rrx) = std::sync::mpsc::channel();
                            let _ = tx.send(RelayCmd::OpenRoom {
                                name: room.room_id.clone(),
                                members,
                                ttl_us: ttl,
                                dev: false,
                                hostmig: Some(room.hostmig),
                                reply: rtx,
                            });
                            room.relay_room = rrx.recv_timeout(Duration::from_secs(2)).ok();
                            // 3.5 SEY-7: right after OpenRoom, the parent's watch and engine make the room watchable
                            room.spect_on_start(Some(tx), room.relay_room, spect_on, slot, engine.as_deref());
                            room.rejoin_on_start(spect_on && rejoin_on); // REJOIN-1: the players' return keys
                            if let (Some(rr), false) = (room.relay_room, room.party.virtuals.is_empty()) {
                                let _ = tx.send(RelayCmd::SetVirtuals { room: rr, virtuals: room.party.specs() });
                            }
                            // v3.1 LCAP: the room's own ceiling (lobby_lcap)
                            if let (Some(rr), (true, bound)) = (room.relay_room, lcap_bound) {
                                let l = room.lcap_ceiling(bound);
                                if l < bound {
                                    let _ = tx.send(RelayCmd::SetRoomLMax { room: rr, l_max: l });
                                }
                            }
                        }
                        room.push_chat(
                            "[Sistem] Oyun başladı.".into(),
                        );
                    }
                    None
                });
                if self.evlog.on {
                    self.ev_start(&room_id, was_in_game, not_host.get());
                }
                resp
            }
            ClientRequest::LeaveRoom {
                room_id,
                slot,
                player_token,
            } => {
                let ok = match self.rooms.get(&room_id) {
                    // V22 (G-V1): only its owner's leave removes a virtual player
                    Some(r) => self.check_token(r, slot, &player_token) && !r.party.is_virtual(slot),
                    None => true,
                };
                if !ok {
                    // SEC-8: a kicked app's leave is simply answered
                    if self.token_was_kicked(&room_id, &player_token) {
                        return ServerResponse::LeftRoom;
                    }
                    let rr = self.rooms.get(&room_id).and_then(|r| r.relay_room);
                    self.evlog.reject(Some(&room_id), rr, "unauthorized");
                    self.unauthorized();
                    return err("Yetkisiz istek.");
                }
                // 3.5 ODA-KAPAT (ruling 210): the host device's own member leaves its room: the room closes at once
                if self.rooms.get(&room_id).map_or(false, |r| r.host_dev(slot) && r.players.iter().any(|p| p.slot == slot)) {
                    self.close_room_now(&room_id, "host_left");
                    return ServerResponse::LeftRoom;
                }
                let mut remove = false;
                if let Some(room) = self.rooms.get_mut(&room_id) {
                    let host_before = host_slot(room);
                    if let Some(pos) = room.players.iter().position(|p| p.slot == slot) {
                        let p = room.players.remove(pos);
                        room.lcap_forget(slot);
                        room.bets_forget(slot);
                        room.last_seen.remove(&slot);
                        room.tokens.remove(&slot);
                        room.peers.remove(&slot);
                        room.push_chat(format!("[Sistem] {} odadan ayrildi.", p.name));
                        room.note_departed(&p.name, "left");   // 3.5 VI-1
                        lobby_party::owner_left(room, slot);
                        if self.evlog.on {
                            let f = vec![("slot", slot.into()), ("why", "left".into())];
                            self.evlog.push(Some(&room_id), room.relay_room, "leave", f);
                        }
                    }
                    if room.players.is_empty() {
                        remove = true;
                    } else {
                        room.caps.remove(&slot);
                        room.elect_host(Instant::now(), Duration::from_secs(self.cfg.host_absent_secs), None);
                        ev_host_change(&mut self.evlog, room, host_before);
                    }
                }
                if remove {
                    self.evlog.room_close(&room_id, "empty");
                    if let Some(r) = self.rooms.remove(&room_id) {
                        if let (Some(rr), Some(tx)) = (r.relay_room, self.relay.as_ref()) {
                            let _ = tx.send(RelayCmd::CloseRoom(rr));
                        }
                    }
                } else if let Some(rr) = self.rooms.get(&room_id).and_then(|r| r.relay_room) {
                    self.stats_on_leave(rr); // 3.7 X-MASTER, ruling 348 (b): a leaver no longer holds up the game's count
                }
                ServerResponse::LeftRoom
            }
            ClientRequest::SetLocalPlayers {
                room_id,
                slot,
                player_token,
                players,
            } => self.set_local_players(&room_id, slot, &player_token, players, peer_ip),
            ClientRequest::SetRoomOptions {
                room_id,
                slot,
                player_token,
                l_max,
                cush,
                turbo,
            } => self.set_room_options(&room_id, slot, &player_token, l_max, cush, turbo, peer_ip),
            ClientRequest::SetBet {
                room_id,
                slot,
                player_token,
                pick,
                pts,
                rnd,
                alive,
                at,
            } => self.set_bet(&room_id, slot, &player_token, pick, pts, rnd, alive, at, peer_ip),
            ClientRequest::KickPlayer { room_id, slot, player_token, target } => self.kick_player(&room_id, slot, &player_token, target, peer_ip),
            // 3.5 ODA-YETKI: the owner closes the room / hands it on (dedicated servers with --owner-ops on)
            ClientRequest::CloseRoom { room_id, slot, player_token } => self.close_room_req(&room_id, slot, &player_token),
            ClientRequest::TransferHost { room_id, slot, player_token, target } => self.transfer_host(&room_id, slot, &player_token, target),
            // 3.7 P-LANCAST: a cast room's watchers (the spectators' requests, unchanged)
            ClientRequest::SpectateRoom { room_id, player_name, watch, mode, .. } if self.casts.has(&room_id) => {
                self.cast_spectate(&room_id, &player_name, &watch, &mode, peer_ip)
            }
            ClientRequest::PollSpectate { room_id, spect, spect_token } if self.casts.has(&room_id) => {
                self.cast_poll_spectate(&room_id, spect, &spect_token)
            }
            ClientRequest::LeaveSpectate { room_id, spect, spect_token } if self.casts.has(&room_id) => {
                self.cast_leave_spectate(&room_id, spect, &spect_token)
            }
            ClientRequest::SpectateRoom { room_id, player_name, watch, mode, .. } => {
                // ODA-AT: an address the room banned cannot come back by taking a computer seat either (watching stays open)
                if mode == "take" {
                    if let Err(e) = self.check_kick_ban(&room_id, peer_ip) {
                        return e;
                    }
                }
                // SEC-8: a private room needs its code to be watched (and to take a computer seat) as well
                if let Err(e) = self.check_code(&room_id, &ext.code, peer_ip) {
                    return e;
                }
                // 3.6 DURUM-ROLE: a newcomer that asks for the round-start state (only where the parent sends it)
                if ext.seed && mode == "take" && self.cfg.seed {
                    if let Err(e) = self.seed_check_room(&room_id) {
                        return e;
                    }
                }
                let r = self.spectate_room(&room_id, &player_name, &watch, &mode, peer_ip);
                if ext.seed && mode == "take" {
                    self.seed_mark(&room_id, &r, crate::seed_wire::seed_role::ASKED);
                } else if ext.seed && mode == "now" {
                    // DURUM-YOLLAR: a spectator of a running match watches from the next round (never asked, never waited for)
                    self.seed_mark(&room_id, &r, crate::seed_wire::seed_role::WATCH);
                }
                r
            }
            ClientRequest::PollSpectate { room_id, spect, spect_token } => self.poll_spectate(&room_id, spect, &spect_token),
            ClientRequest::LeaveSpectate { room_id, spect, spect_token } => self.leave_spectate(&room_id, spect, &spect_token, ext.end.as_deref()),
            ClientRequest::RejoinRoom { room_id, slot, rejoin_key, watch, .. } => {
                let r = self.rejoin_room(&room_id, slot, &rejoin_key, &watch, peer_ip);
                // 3.6 DURUM-ROLE: a player returning to its own seat gets the state without a question (ruling 287 item 2)
                if ext.seed {
                    self.seed_mark(&room_id, &r, crate::seed_wire::seed_role::OWN);
                }
                r
            }
            // 3.6 DURUM-ROLE (docs/v36/DURUM-ROLE.md)
            ClientRequest::SeedHost { room_id, slot, player_token, watch } => self.seed_host(&room_id, slot, &player_token, &watch, peer_ip),
            ClientRequest::SeedPoll { room_id, slot, player_token } => self.seed_poll(&room_id, slot, &player_token),
            ClientRequest::JoinAnswer { room_id, slot, player_token, spect, accept } => {
                self.join_answer(&room_id, slot, &player_token, spect, accept)
            }
            // 3.7 P-LANCAST (docs/v37/P-LANCAST.md, lobby_cast)
            ClientRequest::CastHost { room_id, slot, player_token, watch, on } => self.cast_host(&room_id, slot, &player_token, &watch, on),
            ClientRequest::CastOpen { room_name, host_name, players, watch, engine } => {
                self.cast_open(&room_name, &host_name, &players, &watch, &engine, peer_ip)
            }
            ClientRequest::CastPoll { room_id, cast_token, players, in_game, match_n, watch, engine } => {
                self.cast_poll(&room_id, &cast_token, &players, in_game, match_n, watch.as_deref(), engine.as_deref())
            }
            ClientRequest::CastClose { room_id, cast_token } => self.cast_close(&room_id, &cast_token),
            ClientRequest::ListCasts => self.list_casts(),
            // B5-1: answered in process_request before the lock (crate::lobby_replay); a direct call gets this
            ClientRequest::ListReplays { .. } | ClientRequest::GetReplay { .. } => err(crate::lobby_replay::ERR_REPLAY_OFF),
            ClientRequest::ReplayUpBegin { .. } | ClientRequest::ReplayUpPart { .. } => err(crate::lobby_replay::ERR_UP_OFF),
            ClientRequest::SpikerGet { .. } | ClientRequest::SpikerWrite { .. } => err(crate::lobby_spiker::ERR_SPIKER_OFF),
            // EVT-SRV: answered in process_request before the lock (crate::lobby_events); a direct call gets this
            ClientRequest::ListEvents { .. }
            | ClientRequest::CreateEvent { .. }
            | ClientRequest::EditEvent { .. }
            | ClientRequest::DeleteEvent { .. }
            | ClientRequest::AnswerEvent { .. } => err(crate::lobby_events::ERR_EVENT_OFF),
            // 3.6 H-GUNLUK-YUKLE: answered in process_request before the lock (crate::lobby_logs); a direct call gets this
            ClientRequest::LogBegin { .. } | ClientRequest::LogPart { .. } => err(crate::lobby_logs::ERR_LOG_OFF),
            // 3.7 W-LIDER
            ClientRequest::StatsReport { room_id, slot, player_token, on, res } => self.stats_report(&room_id, slot, &player_token, on, res),
            ClientRequest::StatsList { .. } | ClientRequest::StatsMine { .. } => err(lobby_stats::ERR_STATS_OFF),
        }
    }

    /// Event log after a StartGame: `start` (members, rr) when it started
    /// the match, `start_failed` when the relay gave no room, `reject
    /// not_host` when a child asked.
    fn ev_start(&mut self, room_id: &str, was_in_game: Option<bool>, not_host: bool) {
        let Some(room) = self.rooms.get(room_id) else {
            return;
        };
        if not_host {
            self.evlog.reject(Some(room_id), room.relay_room, "not_host");
            return;
        }
        if was_in_game != Some(false) || !room.in_game {
            return;
        }
        let members: Vec<serde_json::Value> = room
            .players
            .iter()
            .filter(|p| !room.party.is_virtual(p.slot))
            .map(|p| serde_json::json!({"slot": p.slot, "name": p.name, "host": p.is_host}))
            .collect();
        let rr = room.relay_room;
        self.evlog.started(room_id);
        let mut f = vec![("members", members.into())];
        // 3.6 C-PAY-ODA: an LCAP room's "Yetişme payı" at the match start ("player" = every member its own setting)
        if self.cfg.lcap && room.lcap.is_some() {
            f.push(("cush", room.cush.map_or_else(|| serde_json::Value::from("player"), serde_json::Value::from)));
            // 3.6 TURBO-BOMBA: the room's turbo bomb key at the match start (0 = off)
            f.push(("turbo", room.turbo.unwrap_or(0).into()));
        }
        self.evlog.push(Some(room_id), rr, "start", f);
        if self.relay.is_some() && rr.is_none() {
            self.evlog.push(Some(room_id), None, "start_failed", vec![("why", "relay".into())]);
        }
    }

    fn slot_op(
        &mut self,
        room_id: &str,
        slot: u8,
        tok: &Option<String>,
        f: impl FnOnce(&mut LobbyRoom, u8, u8) -> Option<ServerResponse>,
    ) -> ServerResponse {
        self.slot_op_as(room_id, slot, tok, false, f)
    }

    /// [`Lobby::slot_op`]; with `virt_ok` a virtual slot (V22 party) is acted for by its OWNER's token (v3.1 BAHIS2: a
    /// guest on the same device bets for its own seat). The owner's token is the only credential: a virtual slot has
    /// none of its own (G-V2), and another device's token names another owner, so it is refused as before.
    fn slot_op_as(
        &mut self,
        room_id: &str,
        slot: u8,
        tok: &Option<String>,
        virt_ok: bool,
        f: impl FnOnce(&mut LobbyRoom, u8, u8) -> Option<ServerResponse>,
    ) -> ServerResponse {
        let hide = self.hide_ip();
        let mode_ = self.cfg.mode;
        let ok = match self.rooms.get(room_id) {
            // V22 (G-V1): a virtual slot is never acted for, with or without a token
            Some(r) => match r.party.owner_of(slot) {
                Some(owner) if virt_ok => self.check_token(r, owner, tok),
                _ => self.check_token(r, slot, tok) && !r.party.is_virtual(slot),
            },
            None => {
                self.evlog.reject(None, None, "not_found");
                return err("Oda bulunamadi.");
            }
        };
        if !ok {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            // SEC-8: the token of a seat the host removed is told so (not an unauthorised request)
            if let Some(m) = self.kicked_answer(room_id, tok) {
                self.evlog.reject(Some(room_id), rr, "kicked");
                return err(m);
            }
            self.evlog.reject(Some(room_id), rr, "unauthorized");
            self.unauthorized();
            return err("Yetkisiz istek.");
        }
        let room = self.rooms.get_mut(room_id).unwrap();
        if !room.players.iter().any(|p| p.slot == slot) {
            self.evlog.reject(Some(room_id), room.relay_room, "not_seated");
            return err("Bu slot odada degil.");
        }
        room.last_seen.insert(slot, Instant::now());
        if let Some(e) = f(room, slot, mode_) {
            return e;
        }
        let launch = room.launch_for(slot, mode_);
        ServerResponse::RoomState {
            room: room.detail(hide),
            launch,
        }
    }
}

struct ConnGuard {
    global: Arc<AtomicUsize>,
    per_ip: Arc<Mutex<HashMap<IpAddr, usize>>>,
    ip: IpAddr,
}

impl Drop for ConnGuard {
    fn drop(&mut self) {
        self.global.fetch_sub(1, Ordering::SeqCst);
        if let Ok(mut m) = self.per_ip.lock() {
            if let Some(c) = m.get_mut(&self.ip) {
                *c -= 1;
                if *c == 0 {
                    m.remove(&self.ip);
                }
            }
        }
    }
}

/// Read one request line of at most `cap` bytes that must be complete
/// within `deadline` (M8: each read gets only the time that is left, so a
/// slow sender cannot stretch a connection to cap x read timeout).
/// Returns (bytes, complete): complete = ended with '\n'. `Err(true)`: the
/// deadline passed (v3: a strike), `Err(false)`: closed or failed early.
#[allow(dead_code)]
fn read_request_line(stream: &TcpStream, cap: usize, deadline: Duration) -> Result<(Vec<u8>, bool), bool> {
    read_request_line_until(stream, cap, Instant::now() + deadline)
}

/// [`read_request_line`] against an absolute end (SEC-2: one deadline for the
/// whole connection, whatever it carries).
fn read_request_line_until(stream: &TcpStream, cap: usize, end: Instant) -> Result<(Vec<u8>, bool), bool> {
    let mut buf: Vec<u8> = Vec::with_capacity(256);
    let mut chunk = [0u8; 1024];
    loop {
        let left = end.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err(true);
        }
        let _ = stream.set_read_timeout(Some(left.min(Duration::from_secs(5)).max(Duration::from_millis(1))));
        let want = (cap - buf.len()).min(chunk.len());
        if want == 0 {
            return Ok((buf, false));
        }
        let n = match (&*stream).read(&mut chunk[..want]) {
            Ok(0) => return if buf.is_empty() { Err(false) } else { Ok((buf, false)) },
            Ok(n) => n,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            // a read timeout (at most 5 s of silence, as before v3): a slow sender
            Err(e) if matches!(e.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut) => return Err(true),
            Err(_) => return Err(false),
        };
        if let Some(p) = chunk[..n].iter().position(|b| *b == b'\n') {
            buf.extend_from_slice(&chunk[..=p]);
            return Ok((buf, true));
        }
        buf.extend_from_slice(&chunk[..n]);
        if buf.len() >= cap {
            return Ok((buf, false));
        }
    }
}

/// SEC-2: exactly `buf.len()` bytes before `end` (same timeout rules as the
/// line reader). `Err(true)`: the deadline or a 5 s silence, `Err(false)`:
/// closed or failed.
fn read_exact_until(stream: &TcpStream, buf: &mut [u8], end: Instant) -> Result<(), bool> {
    let mut off = 0;
    while off < buf.len() {
        let left = end.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err(true);
        }
        let _ = stream.set_read_timeout(Some(left.min(Duration::from_secs(5)).max(Duration::from_millis(1))));
        match (&*stream).read(&mut buf[off..]) {
            Ok(0) => return Err(false),
            Ok(n) => off += n,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) if matches!(e.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut) => return Err(true),
            Err(_) => return Err(false),
        }
    }
    Ok(())
}

/// v3: the accept loop's strike table, shared with the connection threads.
#[derive(Clone)]
struct Strikes {
    table: Arc<Mutex<crate::util::StrikeTable>>,
    clock: crate::util::Clock,
}

impl Strikes {
    fn strike(&self, ip: IpAddr) {
        if let Ok(mut t) = self.table.lock() {
            t.strike(self.clock.now_us(), crate::util::limit_key(ip)); // F6: an IPv6 source is its /64
        }
    }
}

/// One JSON request (the plaintext inside the channel) -> (the JSON response
/// text, no newline; strike). Unchanged lobby semantics since M8/v3.
fn process_request(bytes: &[u8], complete: bool, lobby: &Arc<Mutex<Lobby>>, cfg: &LobbyConfig, peer: IpAddr, sid: &[u8; 16]) -> (String, bool) {
    // 3.7 X-MASTER: the master's listing probe, the server password (`master::pre_request`)
    if (cfg.list_on.is_some() || cfg.server_pw.is_some()) && (complete || bytes.len() < cfg.line_cap_for(bytes)) {
        let text = String::from_utf8_lossy(bytes);
        let facts = || lobby.lock().map(|l| l.list_counts()).unwrap_or((0, 0));
        if let Some(r) = crate::master::pre_request(&text, cfg.list_on.as_ref(), cfg.server_pw.as_deref(), sid, peer, facts) {
            return (r, false);
        }
    }
    let mut strike = false;
    let resp = if !complete && bytes.len() >= cfg.line_cap_for(bytes) {
        strike = true;
        err("Istek cok uzun.").into()
    } else {
        let text = std::str::from_utf8(bytes).ok().map(|s| s.trim());
        match text.and_then(|s| serde_json::from_str::<ClientRequest>(s).ok()) {
            // B5-1: the replay requests never take the lobby's lock (a download part reads a file)
            Some(req) if crate::lobby_replay::is_replay_request(&req) => crate::lobby_replay::answer_full(&req, cfg.replays.as_ref(), cfg.replay_uploads.as_ref(), cfg.spiker.as_ref())
                .unwrap_or_else(|| err("Gecersiz istek.").into()),
            // 3.7 P-YEREL: the uploads never take the lobby's lock either (the uploads and the store have their own)
            Some(req) if crate::lobby_replay::is_upload_request(&req) => {
                crate::lobby_replay::answer_upload(&req, cfg.replay_uploads.as_ref(), peer, cfg.rate_exempt(peer)).unwrap_or_else(|| err("Gecersiz istek.").into())
            }
            // 3.7 Z-SUNUCU: the commentator's requests never take the lobby's lock and never wait for its program
            Some(req) if crate::lobby_spiker::is_spiker_request(&req) => {
                crate::lobby_spiker::answer(&req, cfg.spiker.as_ref(), peer, cfg.rate_exempt(peer)).unwrap_or_else(|| err("Gecersiz istek.").into())
            }
            // EVT-SRV: the event requests never take the lobby's lock either (the calendar has its own)
            Some(req) if crate::lobby_events::is_event_request(&req) => {
                crate::lobby_events::answer(&req, cfg.events.as_ref(), peer, cfg.rate_exempt(peer)).unwrap_or_else(|| err("Gecersiz istek.").into())
            }
            // 3.6 H-GUNLUK-YUKLE: the log upload requests never take the lobby's lock either (the store has its own)
            // 3.7 W-LIDER: the leaderboard page's requests never take the lobby's lock either (the store has its own)
            Some(req) if lobby_stats::is_stats_request(&req) => {
                let store = if cfg.mode == mode::DEDICATED { cfg.stats.as_ref() } else { None };
                lobby_stats::answer(&req, store, peer, cfg.rate_exempt(peer)).unwrap_or_else(|| err("Gecersiz istek.").into())
            }
            Some(req) if crate::lobby_logs::is_log_request(&req) => {
                crate::lobby_logs::answer(&req, cfg.logs.as_ref(), cfg.replays.as_ref(), peer, cfg.rate_exempt(peer)).unwrap_or_else(|| err("Gecersiz istek.").into())
            }
            // 3.5 ODA-YETKI: a server without the feature (LAN mode, or --owner-ops off) treats the two owner requests as it did
            // before they existed: an unknown request (garbage, a strike)
            Some(req) if crate::lobby::lobby_owner::is_owner_request(&req) && !(cfg.owner_ops && cfg.mode == mode::DEDICATED) => {
                strike = true;
                err("Gecersiz istek.").into()
            }
            Some(req) => match lobby.lock() {
                // V22: the extended response (byte-identical without party)
                Ok(mut l) => {
                    // V3-HOSTMIG F2: caps / rehome_of (read only when on); v3.1
                    // LCAP / B10: l_max / ping_ms (lobby_lcap reads them only when on)
                    let mut ext = request_ext(text.unwrap_or_default());
                    if !l.cfg.hostmig {
                        ext.caps = None;
                        ext.rehome_of = None;
                    }
                    let seat = voice_seat(&req);
                    let r = l.handle_ext(req, ext, peer);
                    let mut x = l.extend(r);
                    l.extend_private(&mut x, &seat); // SEC-8
                    l.extend_voice(&mut x, seat);
                    x
                }
                Err(_) => err("Sunucu kilit hatasi").into(),
            },
            None => {
                strike = true;
                err("Gecersiz istek.").into()
            }
        }
    };
    let mut j = serde_json::to_string::<ServerResponseExt>(&resp).unwrap_or_default();
    if j.len() > cfg.resp_cap {
        j = serde_json::to_string(&err("Yanit cok buyuk.")).unwrap_or_default();
    }
    (j, strike)
}

/// SEC-2: the largest frame body a client may send (a REQ around one
/// request line of `line_cap`).
fn max_client_body(cfg: &LobbyConfig) -> usize {
    (cfg.line_cap_max() + crate::lobby_chan::REQ_PREFIX + crate::lobby_chan::TAG_LEN).min(crate::lobby_chan::MAX_BODY)
}

/// SEC-2 (docs/v35/SEC-2_PROTOCOL.md): one connection = [KEYQ] [HS1] REQ,
/// each frame answered, inside one read deadline. A first byte `{` is a 3.1
/// app (plaintext JSON) when it is `{` or `"` (`"ListRooms"`): it gets the
/// refusal it can show, nothing else.
fn handle_conn(stream: TcpStream, lobby: Arc<Mutex<Lobby>>, cfg: &LobbyConfig, strikes: &Strikes, chan: &crate::lobby_chan::ServerChan) {
    use crate::lobby_chan as lc;
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_nodelay(true);
    let peer = stream
        .peer_addr()
        .map(|a| a.ip().to_canonical())
        .unwrap_or(IpAddr::from([127, 0, 0, 1]));
    let strike_if = |yes: bool| {
        if yes && !cfg.rate_exempt(peer) {
            strikes.strike(peer);
        }
    };
    let write = |b: &[u8]| {
        let mut s = &stream;
        let _ = s.write_all(b);
        let _ = s.flush();
    };
    let end = Instant::now() + Duration::from_millis(cfg.read_deadline_ms);
    let mut hdr = [0u8; lc::HDR_LEN];
    if let Err(timed_out) = read_exact_until(&stream, &mut hdr[..1], end) {
        strike_if(timed_out); // v3: a slow sender held a capped connection for the whole deadline
        return;
    }
    if crate::lobby_chan::is_legacy_first_byte(hdr[0]) {
        // a 3.1 app (s47: no plaintext service at all): the rest of its line, then the refusal card's reply
        let rest = match read_request_line_until(&stream, cfg.line_cap.saturating_sub(1), end) {
            Ok((b, _)) => b,
            Err(timed_out) => {
                strike_if(timed_out);
                return;
            }
        };
        let mut line = Vec::with_capacity(rest.len() + 1);
        line.push(hdr[0]);
        line.extend_from_slice(&rest);
        chan.note_legacy();
        let mode_s = if cfg.mode == mode::DEDICATED { "dedicated" } else { "lan" };
        let mut j = lc::legacy_refusal(&line, mode_s);
        j.push('\n');
        write(j.as_bytes());
        return;
    }
    let mut st = lc::ConnState::default();
    let mut first = true;
    loop {
        let from = if first { 1 } else { 0 };
        first = false;
        if let Err(timed_out) = read_exact_until(&stream, &mut hdr[from..], end) {
            strike_if(timed_out);
            return;
        }
        let Some((kind, len)) = lc::parse_header(&hdr) else {
            strike_if(true); // garbage: neither B2L/3 nor a 3.1 line
            return;
        };
        if len > max_client_body(cfg) {
            write(&lc::err_frame(lc::E_TOO_LARGE));
            strike_if(true);
            return;
        }
        let mut body = vec![0u8; len];
        if let Err(timed_out) = read_exact_until(&stream, &mut body, end) {
            strike_if(timed_out);
            return;
        }
        let now_us = strikes.clock.now_us();
        match chan.on_frame(&mut st, kind, &body, crate::util::limit_key(peer), now_us) {
            lc::FrameOut::Reply(f) => write(&f),
            lc::FrameOut::Request { sid, ctr, s2c, plain } => {
                let complete = plain.len() < cfg.line_cap_for(&plain);
                let (resp, strike) = process_request(&plain, complete, &lobby, cfg, peer, &sid);
                strike_if(strike);
                match lc::seal_response(&sid, ctr, &s2c, resp.as_bytes()) {
                    Some(f) => write(&f),
                    None => write(&lc::err_frame(lc::E_TOO_LARGE)),
                }
                return;
            }
            lc::FrameOut::Refuse { code, strike } => {
                write(&lc::err_frame(code));
                strike_if(strike);
                return;
            }
        }
    }
}

/// Accept loop (thread per connection, capped).
pub fn serve(listener: TcpListener, lobby: Arc<Mutex<Lobby>>) {
    let chan = channel_for(&lobby);
    serve_with(listener, lobby, chan)
}

/// SEC-2: the channel of a lobby: its configured keys, or a fresh key for this
/// run when none is set (LAN rooms, tests).
pub fn channel_for(lobby: &Arc<Mutex<Lobby>>) -> Arc<crate::lobby_chan::ServerChan> {
    let cfg = lobby.lock().map(|l| l.cfg.clone()).expect("lobby lock");
    let keys = if cfg.chan_keys.is_empty() { crate::lobby_chan::ServerKeys::random() } else { cfg.chan_keys.clone() };
    Arc::new(crate::lobby_chan::ServerChan::new(keys, cfg.chan_limits.clone()))
}

/// [`serve`] with a given channel (the caller knows its public key).
pub fn serve_with(listener: TcpListener, lobby: Arc<Mutex<Lobby>>, chan: Arc<crate::lobby_chan::ServerChan>) {
    let cfg = lobby.lock().map(|l| l.cfg.clone()).expect("lobby lock");
    let global = Arc::new(AtomicUsize::new(0));
    let per_ip: Arc<Mutex<HashMap<IpAddr, usize>>> = Arc::new(Mutex::new(HashMap::new()));
    // M8: per-IP request rate (one request per connection), fixed memory
    let mut rate = crate::util::RateTable::new(ABUSE_TABLE_SLOTS, cfg.req_burst, cfg.req_per_s);
    let clock = crate::util::Clock::new();
    // v3: strikes and temporary bans per source (garbage, oversized lines,
    // slow senders); a banned source is closed before a
    // thread, a read or a parse is spent on it
    let strikes = Strikes {
        table: Arc::new(Mutex::new(crate::util::StrikeTable::new(
            ABUSE_TABLE_SLOTS,
            cfg.strike_limit,
            cfg.strike_window_secs.saturating_mul(1_000_000),
            cfg.ban_secs.saturating_mul(1_000_000),
        ))),
        clock,
    };
    for stream in listener.incoming().flatten() {
        let ip = match stream.peer_addr() {
            // v3: an IPv4 client of a dual-stack ([::]) listener is the IPv4
            // address it is, for every per-IP table and the loopback exemption
            Ok(a) => a.ip().to_canonical(),
            Err(_) => continue,
        };
        // F6: the tables key on the source (an IPv6 address's /64); the
        // loopback exemption looks at the address itself
        let key = crate::util::limit_key(ip);
        if strikes.table.lock().map_or(false, |t| t.banned(clock.now_us(), key)) {
            continue; // banned: closed without an answer
        }
        if !cfg.rate_exempt(ip) && !rate.allow(clock.now_us(), key) {
            continue; // dropped: closes the connection without an answer
        }
        if global.load(Ordering::SeqCst) >= cfg.max_conns {
            continue;
        }
        {
            let mut m = per_ip.lock().unwrap();
            let c = m.entry(key).or_insert(0);
            if *c >= cfg.max_conns_per_ip {
                continue;
            }
            *c += 1;
        }
        global.fetch_add(1, Ordering::SeqCst);
        let guard = ConnGuard {
            global: global.clone(),
            per_ip: per_ip.clone(),
            ip: key,
        };
        let l = lobby.clone();
        let c = cfg.clone();
        let st = strikes.clone();
        let ch = chan.clone();
        let _ = thread::Builder::new().name("blt2-lobby-conn".into()).spawn(move || {
            let _g = guard;
            handle_conn(stream, l, &c, &st, &ch);
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ip() -> IpAddr {
        "192.168.1.20".parse().unwrap()
    }

    /// SEC-3 (SEC1-02): every seat gets its own voice key in its own answers only, never equal to its token; the
    /// voice directory carries the keys, not the tokens; a match end makes new keys.
    #[test]
    fn voice_keys_are_per_seat_per_match_and_never_the_token() {
        let (tx, rx) = std::sync::mpsc::channel();
        let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        l.set_voice(tx);
        let req = |l: &mut Lobby, r: ClientRequest| {
            let seat = voice_seat(&r);
            let x = l.handle(r, ip());
            let mut x = l.extend(x);
            l.extend_voice(&mut x, seat);
            x
        };
        let create = ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None };
        let (rid, t0, k0) = match req(&mut l, create) {
            ServerResponseExt::JoinedRoom { room, player_token, .. } => (room.room_id.clone(), player_token.unwrap(), room.voice_key.unwrap()),
            r => panic!("{:?}", r),
        };
        let join = ClientRequest::JoinRoom { room_id: rid.clone(), player_name: "Bob".into(), client_ip_override: None, client_build: None, net_proto: None };
        let (t1, k1) = match req(&mut l, join) {
            ServerResponseExt::JoinedRoom { room, player_token, .. } => (player_token.unwrap(), room.voice_key.unwrap()),
            r => panic!("{:?}", r),
        };
        assert_eq!(k0.len(), 32);
        assert!(k0 != k1 && k0 != t0 && k1 != t1);
        let poll = |l: &mut Lobby, slot: u8, tok: Option<String>| match req(l, ClientRequest::PollRoom { room_id: rid.clone(), slot, player_token: tok }) {
            ServerResponseExt::RoomState { room, .. } => room.voice_key,
            ServerResponseExt::Error { .. } => None,
            r => panic!("{:?}", r),
        };
        assert_eq!(poll(&mut l, 0, Some(t0.clone())), Some(k0.clone()));
        assert_eq!(poll(&mut l, 1, Some(t1.clone())), Some(k1.clone()));
        assert_eq!(poll(&mut l, 1, Some(t0.clone())), None, "another seat's token gets no key (refused)");
        let dir: Vec<VoiceCmd> = rx.try_iter().collect();
        let last = dir.iter().rev().find_map(|c| match c { VoiceCmd::Room { members, .. } => Some(members.clone()), _ => None }).unwrap();
        assert_eq!(last, vec![(0, k0.clone()), (1, k1.clone())], "the hub gets the voice keys, never the tokens");
        // a match ends: new keys for both seats (the tokens stay)
        {
            let r = l.rooms.get_mut(&rid).unwrap();
            r.in_game = true;
            r.relay_room = Some(9);
        }
        l.on_relay_event(&RelayEvent::RoomEmpty(9));
        let k0b = poll(&mut l, 0, Some(t0.clone())).unwrap();
        let k1b = poll(&mut l, 1, Some(t1.clone())).unwrap();
        assert!(k0b != k0 && k1b != k1 && k0b != k1b);
        let line = serde_json::to_string(&req(&mut l, ClientRequest::PollRoom { room_id: rid.clone(), slot: 0, player_token: Some(t0.clone()) })).unwrap();
        assert!(line.ends_with(&format!(r#""voice_key":"{}"}},"launch":null}}}}"#, k0b)), "{}", line);
    }

    /// CILA2 W1-F-PRUNESTAMP: a member that stops polling leaves with
    /// `why: timeout`, and the record carries the time of its last contact
    /// (here its join), not the time of the prune that noticed it.
    #[test]
    fn a_timeout_leave_is_stamped_with_the_last_contact() {
        let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
        c.stale_secs = 1;
        let mut l = Lobby::new(c, None);
        l.evlog = crate::evlog::LobbyLog::enabled();
        let create = ClientRequest::CreateRoom {
            room_name: "Oda".into(),
            player_name: "Ali".into(),
            client_ip_override: None,
            client_build: None,
            net_proto: None,
        };
        let (room_id, tok0) = match l.handle(create, ip()) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let join = ClientRequest::JoinRoom {
            room_id: room_id.clone(),
            player_name: "Veli".into(),
            client_ip_override: None,
            client_build: None,
            net_proto: None,
        };
        assert!(matches!(l.handle(join, ip()), ServerResponse::JoinedRoom { .. }));
        let joined = crate::util::unix_ms();
        // the host keeps polling, Veli does not
        for _ in 0..3 {
            std::thread::sleep(Duration::from_millis(500));
            let poll = ClientRequest::PollRoom { room_id: room_id.clone(), slot: 0, player_token: Some(tok0.clone()) };
            assert!(matches!(l.handle(poll, ip()), ServerResponse::RoomState { .. }));
            l.tick();
        }
        let noticed = crate::util::unix_ms();
        let (evs, _) = l.evlog.take();
        let leave: Vec<&crate::evlog::Ev> = evs.iter().filter(|e| e.ev == "leave").collect();
        assert_eq!(leave.len(), 1, "{:?}", evs);
        assert_eq!(leave[0].f[0], ("slot", 1.into()));
        assert_eq!(leave[0].f[1], ("why", "timeout".into()));
        let t = leave[0].t;
        assert!(t + 50 >= joined && t <= joined + 50, "stamped {} ms from the join", t as i64 - joined as i64);
        assert!(noticed >= t + 1_000, "the prune came >= stale_secs later");
    }

    #[test]
    fn create_join_start_tokens_and_host_launch() {
        let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        let r = l.handle(
            ClientRequest::CreateRoom {
                room_name: "Oda".into(),
                player_name: "Ali".into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
            ip(),
        );
        let (room_id, tok0) = match r {
            ServerResponse::JoinedRoom {
                room, player_token, ..
            } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let r = l.handle(
            ClientRequest::JoinRoom {
                room_id: room_id.clone(),
                player_name: "Veli".into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
            ip(),
        );
        let tok1 = match r {
            ServerResponse::JoinedRoom {
                assigned_slot,
                player_token,
                ..
            } => {
                assert_eq!(assigned_slot, 1);
                player_token.unwrap()
            }
            o => panic!("{:?}", o),
        };
        // wrong token refused
        let r = l.handle(
            ClientRequest::StartGame {
                room_id: room_id.clone(),
                slot: 0,
                player_token: Some(tok1.clone()),
            },
            ip(),
        );
        assert!(matches!(r, ServerResponse::Error { .. }));
        // host leaves before start: slot 1 becomes host and can start
        let r = l.handle(
            ClientRequest::LeaveRoom {
                room_id: room_id.clone(),
                slot: 0,
                player_token: Some(tok0),
            },
            ip(),
        );
        assert!(matches!(r, ServerResponse::LeftRoom));
        let r = l.handle(
            ClientRequest::StartGame {
                room_id: room_id.clone(),
                slot: 1,
                player_token: Some(tok1.clone()),
            },
            ip(),
        );
        match r {
            ServerResponse::RoomState { launch, .. } => {
                let li = launch.expect("launch for promoted host");
                assert_eq!(li.role.as_deref(), Some("parent"));
                assert_eq!(li.host_slot, Some(1));
                assert!(Ticket::parse(li.ticket.as_deref().unwrap()).is_some());
            }
            o => panic!("{:?}", o),
        }
    }

    // ------------------------------------------------------------ M8 (PLAN §4.4)

    fn create(l: &mut Lobby, from: IpAddr, name: &str) -> Result<(String, String), String> {
        match l.handle(
            ClientRequest::CreateRoom {
                room_name: name.into(),
                player_name: "Ali".into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
            from,
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => Ok((room.room_id, player_token.unwrap())),
            ServerResponse::Error { message } => Err(message),
            o => panic!("{:?}", o),
        }
    }

    fn join(l: &mut Lobby, from: IpAddr, room_id: &str) -> Result<(u8, String), String> {
        match l.handle(
            ClientRequest::JoinRoom {
                room_id: room_id.into(),
                player_name: "Veli".into(),
                client_ip_override: Some("6.6.6.6".into()),
                client_build: None,
                net_proto: None,
            },
            from,
        ) {
            ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => Ok((assigned_slot, player_token.unwrap())),
            ServerResponse::Error { message } => Err(message),
            o => panic!("{:?}", o),
        }
    }

    fn ded() -> Lobby {
        Lobby::new(LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into()), None)
    }

    // ------------------------------------------------- U3 (PLAN §8.1 ruling 37): per-member RTT

    /// A lobby whose relay stub answers OpenRoom with relay room 7.
    fn lobby_with_relay(mode_: u8) -> Lobby {
        let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
        thread::spawn(move || {
            for cmd in rx {
                if let RelayCmd::OpenRoom { reply, .. } = cmd {
                    let _ = reply.send(7);
                }
            }
        });
        Lobby::new(LobbyConfig::new(mode_, "10.0.0.1".into()), Some(tx))
    }

    fn poll(l: &mut Lobby, room_id: &str, slot: u8, tok: &str) -> RoomDetail {
        match l.handle(
            ClientRequest::PollRoom {
                room_id: room_id.into(),
                slot,
                player_token: Some(tok.into()),
            },
            ip(),
        ) {
            ServerResponse::RoomState { room, .. } => room,
            o => panic!("{:?}", o),
        }
    }

    fn start(l: &mut Lobby, room_id: &str, tok: &str) {
        match l.handle(
            ClientRequest::StartGame {
                room_id: room_id.into(),
                slot: 0,
                player_token: Some(tok.into()),
            },
            ip(),
        ) {
            ServerResponse::RoomState { room, .. } => assert!(room.in_game),
            o => panic!("{:?}", o),
        }
    }

    fn member(d: &RoomDetail, slot: u8) -> &LobbyPlayer {
        d.players.iter().find(|p| p.slot == slot).expect("member")
    }

    /// The 2.0 lobby room state carries each member's relay state and RTT (additive JSON, no PROTO_VERSION
    /// change): absent before a match, filled from the relay's MemberState events during one (the relay sends
    /// srtt once a second; 0 = no sample yet), gone again when the match ends.
    #[test]
    fn u3_room_state_carries_per_member_rtt() {
        let mut l = lobby_with_relay(mode::LAN);
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, t1) = join(&mut l, ip(), &rid).unwrap();
        // before the match: no relay view, the optional fields stay off the wire (the old shape)
        let d = poll(&mut l, &rid, 0, &t0);
        assert!(d.players.iter().all(|p| p.net_state.is_none() && p.rtt_ms.is_none()));
        let line = serde_json::to_string(&ServerResponse::RoomState { room: d, launch: None }).unwrap();
        assert!(!line.contains("rtt_ms") && !line.contains("net_state"), "{}", line);
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 12 });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "stalled", rtt_ms: 0 });
        let d = poll(&mut l, &rid, s1, &t1);
        assert_eq!(member(&d, 0).net_state.as_deref(), Some("connected"));
        assert_eq!(member(&d, 0).rtt_ms, Some(12));
        assert_eq!(member(&d, s1).net_state.as_deref(), Some("stalled"));
        assert_eq!(member(&d, s1).rtt_ms, Some(0));
        let line = serde_json::to_string(&ServerResponse::RoomState { room: d, launch: None }).unwrap();
        assert!(line.contains(r#""net_state":"connected","rtt_ms":12"#), "{}", line);
        // the latest sample wins; another relay room's events do not leak in
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 31 });
        l.on_relay_event(&RelayEvent::MemberState { room: 8, slot: 0, state: "connected", rtt_ms: 99 });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "gone", rtt_ms: 0 });
        let d = poll(&mut l, &rid, 0, &t0);
        assert_eq!(member(&d, 0).rtt_ms, Some(31));
        assert_eq!(member(&d, s1).net_state.as_deref(), Some("gone"));
        // the match ends: the relay view is cleared and the fields disappear again
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
        let d = poll(&mut l, &rid, 0, &t0);
        assert!(!d.in_game);
        assert!(d.players.iter().all(|p| p.net_state.is_none() && p.rtt_ms.is_none()));
    }

    /// Dedicated mode hides player IPs but still reports each member's RTT, and today's launcher (the frozen
    /// V1 protocol.rs shape, which has no such fields) keeps parsing the room state.
    #[test]
    fn u3_per_member_rtt_in_dedicated_mode_with_hidden_ips() {
        let mut l = lobby_with_relay(mode::DEDICATED);
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, t1) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "connected", rtt_ms: 48 });
        let d = poll(&mut l, &rid, s1, &t1);
        assert!(d.players.iter().all(|p| p.ip.is_empty()));
        assert_eq!(member(&d, s1).rtt_ms, Some(48));
        assert_eq!(member(&d, 0).rtt_ms, None);
        // a V1 reader ignores the extension (serde: unknown fields are skipped)
        let line = serde_json::to_string(&ServerResponse::RoomState { room: d, launch: None }).unwrap();
        let v: serde_json::Value = serde_json::from_str(&line).unwrap();
        let p = &v["RoomState"]["room"]["players"][1];
        assert_eq!(p["rtt_ms"], 48);
        #[derive(serde::Deserialize)]
        #[allow(dead_code)]
        struct V1Player {
            slot: u8,
            name: String,
            ip: String,
            game_udp_port: u16,
            ready: bool,
            is_host: bool,
        }
        let old: V1Player = serde_json::from_value(p.clone()).unwrap();
        assert_eq!(old.slot, s1);
    }

    #[test]
    fn m8_slot_is_authorised_by_its_token_only() {
        let mut l = ded();
        let (room, tok0) = create(&mut l, ip(), "Oda").unwrap();
        let other: IpAddr = "203.0.113.7".parse().unwrap();
        let (s1, tok1) = join(&mut l, other, &room).unwrap();
        assert_eq!(s1, 1);
        let poll = |l: &mut Lobby, slot: u8, tok: Option<String>| {
            l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: tok }, other)
        };
        // dedicated: no token -> refused, even for an existing slot
        assert!(matches!(poll(&mut l, 1, None), ServerResponse::Error { .. }));
        // slot 1's token naming slot 0 (impersonating the host) -> refused
        assert!(matches!(poll(&mut l, 0, Some(tok1.clone())), ServerResponse::Error { .. }));
        // garbage / empty / prefix of a real token -> refused
        assert!(matches!(poll(&mut l, 0, Some(String::new())), ServerResponse::Error { .. }));
        assert!(matches!(poll(&mut l, 0, Some(tok0[..16].to_string())), ServerResponse::Error { .. }));
        // own token -> ok
        assert!(matches!(poll(&mut l, 1, Some(tok1.clone())), ServerResponse::RoomState { .. }));
        // a child cannot start the match, kick the host or chat as the host
        let r = l.handle(ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(tok1.clone()) }, other);
        assert!(matches!(r, ServerResponse::Error { .. }));
        let r = l.handle(ClientRequest::LeaveRoom { room_id: room.clone(), slot: 0, player_token: Some(tok1.clone()) }, other);
        assert!(matches!(r, ServerResponse::Error { .. }));
        let r = l.handle(
            ClientRequest::SendChat { room_id: room.clone(), slot: 0, message: "fake".into(), player_token: Some(tok1.clone()) },
            other,
        );
        assert!(matches!(r, ServerResponse::Error { .. }));
        // a token of another room is useless here
        let (_room2, tok_b) = create(&mut l, other, "Oda2").unwrap();
        assert!(matches!(poll(&mut l, 0, Some(tok_b)), ServerResponse::Error { .. }));
        // unknown room / slot actions are refused
        let r = l.handle(ClientRequest::PollRoom { room_id: "ODA-999".into(), slot: 0, player_token: Some(tok0.clone()) }, ip());
        assert!(matches!(r, ServerResponse::Error { .. }));
        let r = l.handle(ClientRequest::SetReady { room_id: room.clone(), slot: 7, ready: true, player_token: Some(tok0.clone()) }, ip());
        assert!(matches!(r, ServerResponse::Error { .. }));
        // the host's own start works and only the caller's ticket is returned
        match l.handle(ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(tok0.clone()) }, ip()) {
            ServerResponse::RoomState { room: d, launch } => {
                let li = launch.unwrap();
                assert_eq!(li.assigned_slot, 0);
                assert_eq!(li.host_ip, "");
                assert_eq!(li.peers_csv, "");
                assert!(d.players.iter().all(|p| p.ip.is_empty()), "player IPs hidden");
            }
            o => panic!("{:?}", o),
        }
        match poll(&mut l, 1, Some(tok1)) {
            ServerResponse::RoomState { launch, .. } => {
                let li = launch.unwrap();
                assert_eq!(li.assigned_slot, 1);
                assert_eq!(li.role.as_deref(), Some("child"));
            }
            o => panic!("{:?}", o),
        }
    }

    /// SEC1-06 (3.5): the LAN lobby refuses token-less requests like the
    /// dedicated one (before, any device on the Wi-Fi could read a seat's
    /// ticket, kick it or start the match without a token).
    #[test]
    fn sec1_06_lan_mode_refuses_tokenless_requests() {
        let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        let (room, tok0) = create(&mut l, ip(), "Oda").unwrap();
        let (_s1, tok1) = join(&mut l, ip(), &room).unwrap();
        for req in [
            ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: None },
            ClientRequest::SetReady { room_id: room.clone(), slot: 1, ready: true, player_token: None },
            ClientRequest::SendChat { room_id: room.clone(), slot: 1, message: "x".into(), player_token: None },
            ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: None },
            ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: None },
        ] {
            let r = l.handle(req.clone(), ip());
            assert!(matches!(&r, ServerResponse::Error { message } if message.contains("Yetkisiz")), "{:?} -> {:?}", req, r);
        }
        assert_eq!(l.abuse.unauthorized, 5);
        // the seat is still there (the token-less leave did nothing)
        let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(tok1.clone()) }, ip());
        assert!(matches!(r, ServerResponse::RoomState { .. }));
        // a token must still be the slot's own
        let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(tok1) }, ip());
        assert!(matches!(r, ServerResponse::Error { .. }));
        let r = l.handle(ClientRequest::PollRoom { room_id: room, slot: 0, player_token: Some(tok0) }, ip());
        assert!(matches!(r, ServerResponse::RoomState { .. }));
    }

    /// SEC1-19: a name never starts with `[` (a chat line `Name: text` could
    /// not pose as a `[Sistem] ...` line) and SEC1-10: the room counter is u64.
    #[test]
    fn sec1_19_names_do_not_start_with_a_bracket() {
        assert_eq!(clean_name("[Sistem] A"), "Sistem] A");
        assert_eq!(clean_name("  [[x"), "x");
        assert_eq!(clean_name("["), "");
        assert_eq!(clean_name("Ali [TR]"), "Ali [TR]");
        let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        let r = l.handle(
            ClientRequest::CreateRoom {
                room_name: "Oda".into(),
                player_name: "[Sistem] A".into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
            ip(),
        );
        let ServerResponse::JoinedRoom { room, player_token, .. } = r else { panic!("{:?}", r) };
        assert_eq!(room.players[0].name, "Sistem] A");
        let tok = player_token.unwrap();
        let r = l.handle(ClientRequest::SendChat { room_id: room.room_id, slot: 0, message: "hi".into(), player_token: Some(tok) }, ip());
        let ServerResponse::RoomState { room, .. } = r else { panic!("{:?}", r) };
        assert!(room.chat.iter().filter(|c| c.starts_with("[Sistem] ")).all(|c| !c.contains("Sistem] A:")));
    }

    #[test]
    fn sec1_10_room_seq_is_u64_and_wraps_not_panics() {
        let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        l.room_seq = u32::MAX as u64 + 1;
        let (room, _) = create(&mut l, ip(), "Oda").unwrap();
        assert_eq!(room, "ODA-4294967296");
        l.room_seq = u64::MAX;
        let (a, _) = create(&mut l, ip(), "B").unwrap();
        let (b, _) = create(&mut l, ip(), "C").unwrap();
        assert_eq!((a.as_str(), b.as_str()), ("ODA-18446744073709551615", "ODA-000"));
    }

    #[test]
    fn m8_per_ip_room_and_player_caps_in_dedicated_mode() {
        let mut l = ded();
        let a: IpAddr = "198.51.100.1".parse().unwrap();
        for i in 0..4 {
            create(&mut l, a, &format!("R{}", i)).unwrap();
        }
        assert!(create(&mut l, a, "R4").is_err(), "5th room from one IP refused");
        let b: IpAddr = "198.51.100.2".parse().unwrap();
        let (room_b, _) = create(&mut l, b, "B").unwrap();
        // a already seats 4 players (the hosts); 12 more joins reach 16
        let mut seated = 4;
        let mut rooms = vec![room_b.clone()];
        for i in 0..3 {
            rooms.push(create(&mut l, "198.51.100.3".parse().unwrap(), &format!("C{}", i)).unwrap().0);
        }
        'outer: for r in &rooms {
            loop {
                match join(&mut l, a, r) {
                    Ok(_) => seated += 1,
                    Err(m) => {
                        if seated >= 16 {
                            assert!(m.contains("fazla"), "{}", m);
                            break 'outer;
                        }
                        break; // room full, next room
                    }
                }
            }
        }
        assert_eq!(seated, 16);
        // LAN mode has no per-IP caps
        let mut lan = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
        for i in 0..6 {
            create(&mut lan, a, &format!("L{}", i)).unwrap();
        }
    }

    #[test]
    fn m8_text_is_sanitised_and_responses_stay_bounded() {
        let mut l = ded();
        l.cfg.chat_burst = 0.0; // v3: the chat rate limit has its own test

        let long = "\u{1F4A3}".repeat(500); // 4-byte chars
        let (room, tok0) = match l.handle(
            ClientRequest::CreateRoom {
                room_name: format!("Oda\n\u{1b}[31m{}", long),
                player_name: format!("A\u{0}li\r\n{}", long),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => {
                assert!(!room.room_name.chars().any(|c| c.is_control()));
                assert!(room.room_name.chars().count() <= 32);
                assert!(room.players[0].name.chars().count() <= PLAYER_NAME_CAP);
                assert!(!room.players[0].name.chars().any(|c| c.is_control()));
                (room.room_id, player_token.unwrap())
            }
            o => panic!("{:?}", o),
        };
        for _ in 0..200 {
            let r = l.handle(
                ClientRequest::SendChat { room_id: room.clone(), slot: 0, message: format!("\u{7}{}", long), player_token: Some(tok0.clone()) },
                ip(),
            );
            assert!(matches!(r, ServerResponse::RoomState { .. }));
        }
        let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(tok0.clone()) }, ip());
        let ServerResponse::RoomState { room: d, .. } = &r else { panic!() };
        let chat_bytes: usize = d.chat.iter().map(|c| c.len()).sum();
        assert!(chat_bytes <= CHAT_BYTES_CAP, "{}", chat_bytes);
        assert!(d.chat.iter().all(|c| !c.chars().any(|ch| ch.is_control())));
        let j = serde_json::to_string(&r).unwrap();
        assert!(j.len() < 16 * 1024, "PollRoom response {} bytes", j.len());
        // ListRooms with the maximum number of rooms stays under resp_cap
        let mut l = Lobby::new(LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into()), None);
        for i in 0..64u32 {
            let from = IpAddr::from([198, 18, (i >> 8) as u8, i as u8]);
            l.handle(
                ClientRequest::CreateRoom {
                    room_name: long.clone(),
                    player_name: long.clone(),
                    client_ip_override: None,
                    client_build: None,
                    net_proto: None,
                },
                from,
            );
        }
        let j = serde_json::to_string(&l.handle(ClientRequest::ListRooms, ip())).unwrap();
        assert!(j.len() <= l.cfg.resp_cap, "ListRooms {} bytes", j.len());
        assert!(create(&mut l, "198.19.0.1".parse().unwrap(), "x").is_err(), "65th room refused");
    }

    // ---- TCP level: line cap, read deadline, connection caps, rate limit

    fn spawn_server(cfg: LobbyConfig) -> std::net::SocketAddr {
        let lst = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = lst.local_addr().unwrap();
        let lobby = Arc::new(Mutex::new(Lobby::new(cfg, None)));
        let chan = channel_for(&lobby);
        crate::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
        thread::spawn(move || serve_with(lst, lobby, chan));
        addr
    }

    /// SEC-2: one request line through the B2L/3 channel (one connection, as
    /// before): the response line, `ERR n` for a channel refusal, None when
    /// the server closed without an answer.
    fn roundtrip(addr: std::net::SocketAddr, line: &[u8]) -> Option<String> {
        crate::lobby_chan::line_roundtrip(addr, line, Duration::from_secs(3))
    }

    /// The bytes as they are, no channel (a 3.1 app, garbage).
    fn raw_roundtrip(addr: std::net::SocketAddr, line: &[u8]) -> Option<String> {
        let mut s = TcpStream::connect(addr).ok()?;
        s.set_read_timeout(Some(Duration::from_secs(3))).ok()?;
        let _ = s.write_all(line);
        let mut out = String::new();
        let _ = s.read_to_string(&mut out);
        if out.is_empty() {
            None
        } else {
            Some(out)
        }
    }

    #[test]
    fn m8_tcp_line_cap_garbage_and_deadline() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.read_deadline_ms = 400;
        let addr = spawn_server(cfg);
        // oversized line: refused with an error, server alive
        let big = vec![b'a'; 64 * 1024];
        let r = roundtrip(addr, &big).unwrap_or_default();
        assert!(r.contains("cok uzun") || r.is_empty(), "{}", r);
        // garbage and invalid UTF-8 (inside the channel)
        assert!(roundtrip(addr, b"\xff\xfe\x00garbage\n").unwrap().contains("Gecersiz"));
        assert!(roundtrip(addr, b"{\"PollRoom\":{\"room_id\":1}}\n").unwrap().contains("Gecersiz"));
        // SEC-2: outside the channel, garbage is closed without an answer and a 3.1 line gets the refusal
        assert!(raw_roundtrip(addr, b"\xff\xfe\x00garbage\n").is_none());
        assert!(raw_roundtrip(addr, b"{\"PollRoom\":{\"room_id\":1}}\n")
            .unwrap()
            .contains(crate::lobby_chan::LEGACY_ERROR));
        // a frame announcing more than a request line can be
        let mut huge = crate::lobby_chan::header(crate::lobby_chan::K_REQ, 65535).to_vec();
        huge.extend(vec![0u8; 65535]);
        let r = raw_roundtrip(addr, &huge).unwrap_or_default();
        assert!(r.is_empty() || r.as_bytes() == &crate::lobby_chan::err_frame(crate::lobby_chan::E_TOO_LARGE)[..], "{:?}", r);
        // slow sender: dropped at the deadline, not after cap x 5 s
        let mut s = TcpStream::connect(addr).unwrap();
        let t0 = Instant::now();
        s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
        let mut closed = false;
        for _ in 0..40 {
            if s.write_all(b"{").is_err() {
                closed = true;
                break;
            }
            thread::sleep(Duration::from_millis(50));
            let mut b = [0u8; 64];
            s.set_nonblocking(true).unwrap();
            let rr = s.read(&mut b);
            s.set_nonblocking(false).unwrap();
            if matches!(rr, Ok(0)) {
                closed = true;
                break;
            }
        }
        assert!(closed, "slow sender still connected after {:?}", t0.elapsed());
        assert!(t0.elapsed() < Duration::from_millis(1800), "{:?}", t0.elapsed());
        // still serving
        assert!(roundtrip(addr, b"\"ListRooms\"\n").unwrap().contains("RoomList"));
    }

    #[test]
    fn m8_tcp_connection_caps_and_rate_limit() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.max_conns_per_ip = 3;
        cfg.read_deadline_ms = 3000;
        let addr = spawn_server(cfg);
        // 3 idle connections hold the per-IP cap; the 4th is closed at once
        let idle: Vec<TcpStream> = (0..3).map(|_| TcpStream::connect(addr).unwrap()).collect();
        thread::sleep(Duration::from_millis(100));
        let t0 = Instant::now();
        assert!(roundtrip(addr, b"\"ListRooms\"\n").is_none(), "over the per-IP cap");
        assert!(t0.elapsed() < Duration::from_millis(1000));
        drop(idle);
        thread::sleep(Duration::from_millis(100));
        assert!(roundtrip(addr, b"\"ListRooms\"\n").is_some());

        // rate limit (loopback not exempt here): burst 5, 2/s
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.rate_exempt_loopback = false;
        cfg.req_burst = 5.0;
        cfg.req_per_s = 2.0;
        let addr = spawn_server(cfg);
        let ok = (0..20).filter(|_| roundtrip(addr, b"\"ListRooms\"\n").is_some()).count();
        assert!((5..=7).contains(&ok), "answered {} of 20", ok);
        thread::sleep(Duration::from_millis(1100));
        assert!(roundtrip(addr, b"\"ListRooms\"\n").is_some(), "refilled");
        // global cap
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.max_conns = 2;
        let addr = spawn_server(cfg);
        let idle: Vec<TcpStream> = (0..2).map(|_| TcpStream::connect(addr).unwrap()).collect();
        thread::sleep(Duration::from_millis(100));
        assert!(roundtrip(addr, b"\"ListRooms\"\n").is_none(), "over the global cap");
        drop(idle);
    }

    // ------------------------------------------------------------ v3 (ACIK_ISLER V3-PUB)

    fn chat(l: &mut Lobby, from: IpAddr, room: &str, slot: u8, tok: &str, msg: &str) -> Result<(), String> {
        match l.handle(
            ClientRequest::SendChat { room_id: room.into(), slot, message: msg.into(), player_token: Some(tok.into()) },
            from,
        ) {
            ServerResponse::RoomState { .. } => Ok(()),
            ServerResponse::Error { message } => Err(message),
            o => panic!("{:?}", o),
        }
    }

    #[test]
    fn v3_create_and_join_rates_per_ip() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.create_burst = 3.0;
        cfg.create_per_s = 0.0001;
        cfg.join_burst = 4.0;
        cfg.join_per_s = 0.0001;
        cfg.max_rooms_per_ip = 100;
        let mut l = Lobby::new(cfg, None);
        let a: IpAddr = "198.51.100.10".parse().unwrap();
        let b: IpAddr = "198.51.100.11".parse().unwrap();
        for i in 0..3 {
            create(&mut l, a, &format!("R{}", i)).unwrap();
        }
        assert_eq!(create(&mut l, a, "R3").unwrap_err(), ERR_CREATE_RATE);
        let (room_b, _) = create(&mut l, b, "B").unwrap();
        assert_eq!(l.abuse.create_limited, 1);
        for _ in 0..4 {
            join(&mut l, a, &room_b).unwrap();
        }
        assert_eq!(join(&mut l, a, &room_b).unwrap_err(), ERR_JOIN_RATE);
        assert_eq!(l.abuse.join_limited, 1);
        // loopback is exempt by default, and limited with rate_exempt_loopback off
        let lo: IpAddr = "127.0.0.1".parse().unwrap();
        for i in 0..10 {
            create(&mut l, lo, &format!("L{}", i)).unwrap();
        }
        l.cfg.rate_exempt_loopback = false;
        for i in 10..13 {
            create(&mut l, lo, &format!("L{}", i)).unwrap(); // its own bucket starts full (burst 3)
        }
        assert_eq!(create(&mut l, lo, "L13").unwrap_err(), ERR_CREATE_RATE);
        // burst 0 = off
        let mut cfg = LobbyConfig::new(mode::LAN, "10.0.0.1".into());
        cfg.create_burst = 0.0;
        let mut l = Lobby::new(cfg, None);
        for i in 0..30 {
            create(&mut l, a, &format!("O{}", i)).unwrap();
        }
    }

    #[test]
    fn v3_ipv6_sources_are_their_slash_64() {
        // F6 (round 2): a client with a /64 cannot step past the per-source limits by rotating addresses
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.create_burst = 3.0;
        cfg.create_per_s = 0.0001;
        cfg.max_rooms_per_ip = 100;
        let mut l = Lobby::new(cfg, None);
        let in64 = |i: u16| IpAddr::V6(std::net::Ipv6Addr::new(0x2001, 0xdb8, 0x10, 0x20, i, 0xbeef, i, 1));
        for i in 0..3 {
            create(&mut l, in64(i), &format!("R{}", i)).unwrap();
        }
        assert_eq!(create(&mut l, in64(77), "R3").unwrap_err(), ERR_CREATE_RATE, "another address, the same /64");
        let other64 = IpAddr::V6(std::net::Ipv6Addr::new(0x2001, 0xdb8, 0x10, 0x21, 0, 0, 0, 1));
        create(&mut l, other64, "Other").unwrap();
        // rooms per source count the whole /64 too
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.max_rooms_per_ip = 2;
        let mut l = Lobby::new(cfg, None);
        create(&mut l, in64(1), "A").unwrap();
        create(&mut l, in64(2), "B").unwrap();
        assert!(create(&mut l, in64(3), "C").is_err(), "the /64 hosts its 2 rooms already");
        create(&mut l, other64, "D").unwrap();
        // IPv4 (also as a dual-stack listener reports it) keeps its per-address key
        let v4: IpAddr = "198.51.100.30".parse().unwrap();
        let mapped: IpAddr = "::ffff:198.51.100.31".parse().unwrap();
        create(&mut l, v4, "E").unwrap();
        create(&mut l, mapped, "F").unwrap();
    }

    #[test]
    fn v3_chat_rate_per_player_and_wrong_token_count() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.chat_burst = 3.0;
        cfg.chat_per_s = 0.0001;
        let mut l = Lobby::new(cfg, None);
        let a: IpAddr = "198.51.100.20".parse().unwrap();
        let (room, tok0) = create(&mut l, a, "Oda").unwrap();
        let (s1, tok1) = join(&mut l, a, &room).unwrap();
        for i in 0..3 {
            chat(&mut l, a, &room, 0, &tok0, &format!("m{}", i)).unwrap();
        }
        assert_eq!(chat(&mut l, a, &room, 0, &tok0, "spam").unwrap_err(), ERR_CHAT_RATE);
        // another player of the same IP has its own bucket; empty lines cost nothing
        for _ in 0..5 {
            chat(&mut l, a, &room, s1, &tok1, "   ").unwrap();
        }
        chat(&mut l, a, &room, s1, &tok1, "selam").unwrap();
        let d = poll(&mut l, &room, 0, &tok0);
        assert!(!d.chat.iter().any(|c| c.contains("spam")), "the refused line is not in the chat");
        assert!(d.chat.iter().any(|c| c.ends_with("selam")));
        assert_eq!(l.abuse.chat_limited, 1);
        // a wrong token: refused and counted (not a strike, see `unauthorized`)
        assert!(chat(&mut l, a, &room, 0, &tok1, "x").is_err());
        assert_eq!(l.abuse.unauthorized, 1);
    }

    fn line(addr: std::net::SocketAddr, req: &ClientRequest) -> Option<String> {
        let mut j = serde_json::to_string(req).unwrap();
        j.push('\n');
        roundtrip(addr, j.as_bytes())
    }

    #[test]
    fn v3_tcp_strikes_ban_garbage_senders_then_expire() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.rate_exempt_loopback = false; // loopback is exempt from strikes by default
        cfg.strike_limit = 4;
        cfg.strike_window_secs = 60;
        cfg.ban_secs = 1;
        let addr = spawn_server(cfg);
        for _ in 0..3 {
            assert!(roundtrip(addr, b"garbage\n").unwrap().contains("Gecersiz"));
        }
        assert!(roundtrip(addr, &vec![b'a'; 8192]).is_some(), "an oversized line is the 4th strike");
        thread::sleep(Duration::from_millis(50));
        assert!(roundtrip(addr, b"\"ListRooms\"\n").is_none(), "banned: closed without an answer");
        thread::sleep(Duration::from_millis(1100));
        assert!(roundtrip(addr, b"\"ListRooms\"\n").unwrap().contains("RoomList"), "the ban expired");
        // strike_limit 0 = off; and loopback is exempt by default
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.rate_exempt_loopback = false;
        cfg.strike_limit = 0;
        let addr = spawn_server(cfg);
        for _ in 0..30 {
            assert!(roundtrip(addr, b"garbage\n").is_some());
        }
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.strike_limit = 2;
        let addr = spawn_server(cfg);
        for _ in 0..30 {
            assert!(roundtrip(addr, b"garbage\n").is_some());
        }
    }

    /// The friend group: 8 players behind one NAT (one source IP, rate limits
    /// on for it as on the public server) create a room, join, poll and chat
    /// at the app's pace, with every v3 default: nothing is refused.
    #[test]
    fn v3_eight_friends_behind_one_nat_pass_the_defaults() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        cfg.rate_exempt_loopback = false;
        let addr = spawn_server(cfg);
        let created = line(
            addr,
            &ClientRequest::CreateRoom {
                room_name: "Arkadaslar".into(),
                player_name: "Host".into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
        )
        .expect("create answered");
        let created: ServerResponse = serde_json::from_str(created.trim()).unwrap();
        let ServerResponse::JoinedRoom { room, player_token, .. } = created else { panic!("{:?}", created) };
        let room_id = room.room_id.clone();
        let mut seats = vec![(0u8, player_token.unwrap())];
        for i in 1..8 {
            let r = line(
                addr,
                &ClientRequest::JoinRoom {
                    room_id: room_id.clone(),
                    player_name: format!("P{}", i),
                    client_ip_override: None,
                    client_build: None,
                    net_proto: None,
                },
            )
            .expect("join answered");
            let r: ServerResponse = serde_json::from_str(r.trim()).unwrap();
            let ServerResponse::JoinedRoom { assigned_slot, player_token, .. } = r else { panic!("{:?}", r) };
            seats.push((assigned_slot, player_token.unwrap()));
        }
        // three app poll rounds (8 PollRoom + a ListRooms each, as the app
        // polls every ~1.2 s), and a chat line from everyone
        for round in 0..3 {
            for (slot, tok) in &seats {
                let r = line(addr, &ClientRequest::PollRoom { room_id: room_id.clone(), slot: *slot, player_token: Some(tok.clone()) })
                    .expect("poll answered");
                assert!(r.contains("RoomState"), "round {} slot {}: {}", round, slot, r);
                if round == 1 {
                    let r = line(
                        addr,
                        &ClientRequest::SendChat {
                            room_id: room_id.clone(),
                            slot: *slot,
                            message: "selam".into(),
                            player_token: Some(tok.clone()),
                        },
                    )
                    .expect("chat answered");
                    assert!(r.contains("RoomState"), "{}", r);
                }
            }
            assert!(line(addr, &ClientRequest::ListRooms).unwrap().contains("RoomList"));
            thread::sleep(Duration::from_millis(1200));
        }
    }

    // ------------------------------------------------- 3.6 A-BAGLANAMAYAN (H-110): a seat that cannot bind

    fn nb_poll_ext(l: &mut Lobby, rid: &str, slot: u8, tok: &str) -> RoomDetailExt {
        let r = ClientRequest::PollRoom { room_id: rid.into(), slot, player_token: Some(tok.into()) };
        let x = l.handle(r, ip());
        match l.extend(x) {
            ServerResponseExt::RoomState { room, .. } => room,
            o => panic!("{:?}", o),
        }
    }

    fn nb_age(l: &mut Lobby, rid: &str, secs: u64) {
        l.rooms.get_mut(rid).unwrap().started = Some(Instant::now() - Duration::from_secs(secs));
    }

    /// A child that has not bound when the bound passes is dropped from the starting match ("gone" + gone_why "nobind"), the
    /// others get a chat line, and the match goes on (the room stays in_game); at 39 s nothing has happened yet.
    #[test]
    fn a_child_that_never_binds_is_dropped_at_the_bound() {
        let mut l = lobby_with_relay(mode::LAN);
        l.evlog = crate::evlog::LobbyLog::enabled();
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, t1) = join(&mut l, ip(), &rid).unwrap();
        let (s2, t2) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 5 });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "connected", rtt_ms: 5 });
        nb_age(&mut l, &rid, 39);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(d.in_game && member_ext(&d, s2).p.net_state.is_none() && member_ext(&d, s2).gone_why.is_none(), "39 s: not yet");
        nb_age(&mut l, &rid, 41);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(d.in_game, "the match goes on for the others");
        assert_eq!(member_ext(&d, s2).p.net_state.as_deref(), Some("gone"));
        assert_eq!(member_ext(&d, s2).gone_why.as_deref(), Some("nobind"));
        assert_eq!(member_ext(&d, s1).p.net_state.as_deref(), Some("connected"));
        assert!(member_ext(&d, s1).gone_why.is_none() && member_ext(&d, 0).gone_why.is_none());
        assert_eq!(d.chat.iter().filter(|c| c.contains("oyuna bağlanamadı; oyun onsuz sürüyor")).count(), 1, "{:?}", d.chat);
        // its own app sees the same on its own poll (that is how the failed member learns why)
        let own = nb_poll_ext(&mut l, &rid, s2, &t2);
        assert_eq!(member_ext(&own, s2).gone_why.as_deref(), Some("nobind"));
        // the check runs once per match: more ticks add no second line
        l.tick();
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert_eq!(d.chat.iter().filter(|c| c.contains("oyuna bağlanamadı")).count(), 1);
        let _ = t1;
        let (evs, _) = l.evlog.take();
        let bt: Vec<_> = evs.iter().filter(|e| e.ev == "bind_timeout").collect();
        assert_eq!(bt.len(), 1, "{:?}", evs);
        assert_eq!(bt[0].f[0], ("slot", s2.into()));
        assert_eq!(bt[0].f[1], ("role", "child".into()));
        // a late bind (it was only slow) makes it a seat of the match again
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s2, state: "connected", rtt_ms: 9 });
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert_eq!(member_ext(&d, s2).p.net_state.as_deref(), Some("connected"));
        assert!(member_ext(&d, s2).gone_why.is_none());
        // the match ends: everything is cleared for the next
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
        assert!(l.rooms[&rid].nobind.is_empty() && !l.rooms[&rid].in_game);
    }

    /// The host's seat unbound while a child bound: the start is undone (room ready again, relay room closed, relay states
    /// forgotten), with one chat line that names the host; nothing about the children.
    #[test]
    fn a_host_that_never_binds_undoes_the_start() {
        let mut l = lobby_with_relay(mode::LAN);
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, _t1) = join(&mut l, ip(), &rid).unwrap();
        let (_s2, _t2) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "connected", rtt_ms: 5 });
        nb_age(&mut l, &rid, 41);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(!d.in_game, "the start was undone");
        assert!(d.players.iter().all(|p| p.p.net_state.is_none()));
        assert!(l.rooms[&rid].relay_room.is_none() && l.rooms[&rid].tickets.is_empty());
        assert_eq!(d.chat.iter().filter(|c| c.contains("(host); oyun iptal edildi")).count(), 1, "{:?}", d.chat);
        assert_eq!(d.chat.iter().filter(|c| c.contains("oyun onsuz suruyor")).count(), 0);
        // the room can start again
        start(&mut l, &rid, &t0);
    }

    /// Everybody bound: the check changes nothing. Nobody bound: the old 90 s rule stays (no early undo). `bind_secs` 0 = off.
    #[test]
    fn bound_rooms_and_the_old_rules_are_untouched() {
        let mut l = lobby_with_relay(mode::LAN);
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, _t1) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 5 });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s1, state: "connected", rtt_ms: 5 });
        nb_age(&mut l, &rid, 60);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(d.in_game && d.players.iter().all(|p| p.p.net_state.as_deref() == Some("connected")));
        assert!(!d.chat.iter().any(|c| c.contains("baglanamadi") || c.contains("bağlanamadı")));
        // nobody bound: 60 s is still waiting, 91 s is the old "kimse baglanmadi" undo
        let mut l = lobby_with_relay(mode::LAN);
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (_s1, _t1) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        nb_age(&mut l, &rid, 60);
        l.tick();
        assert!(l.rooms[&rid].in_game);
        nb_age(&mut l, &rid, 91);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(!d.in_game && d.chat.iter().any(|c| c.contains("kimse baglanmadi")));
        // off
        let mut c = LobbyConfig::new(mode::LAN, "10.0.0.1".into());
        c.bind_secs = 0;
        let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
        thread::spawn(move || {
            for cmd in rx {
                if let RelayCmd::OpenRoom { reply, .. } = cmd {
                    let _ = reply.send(7);
                }
            }
        });
        let mut l = Lobby::new(c, Some(tx));
        let (rid, t0) = create(&mut l, ip(), "Oda").unwrap();
        let (s1, _t1) = join(&mut l, ip(), &rid).unwrap();
        start(&mut l, &rid, &t0);
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 5 });
        nb_age(&mut l, &rid, 80);
        l.tick();
        let d = nb_poll_ext(&mut l, &rid, 0, &t0);
        assert!(d.in_game && member_ext(&d, s1).p.net_state.is_none(), "off: the lobby before it");
    }

    fn member_ext(d: &RoomDetailExt, slot: u8) -> &LobbyPlayerExt {
        d.players.iter().find(|p| p.p.slot == slot).expect("member")
    }
}
