//! blt2-server: lobby (TCP) + relay (UDP B2W/2) + LAN discovery on one port.
//!
//! ```text
//! blt2-server [PORT] [--mode lan|dedicated] [--bind IP] [--port N]
//!             [--no-lobby] [--dev-room NAME]... [--dev-secret TEXT]
//!             [--t-drop-ms N] [--l 2|auto|N] [--l-max 5] [--sim SPEC]
//!             [--stats-json PATH] [--stats-log PATH] [--stats-interval SECS] [--run-secs S]
//!             [--advertise-ip IP] [--strict] [--log] [--hold-assoc N]
//!             [--idle-exit-secs S] [--pidfile PATH] [--version]
//! `--hold-assoc N` (tests only): the first ASSOC_REQs of a BSS are held
//! until N children have one pending, then forwarded together in slot order.
//! ```
//! A bare first argument is the port (today's launcher spawns
//! `bomberman-lobby-server 26700`). `--mode dedicated` disables LAN
//! discovery, hides player IPs and requires player tokens.
//!
//! Input delay: without `--l` every mode uses `LPolicy::default_policy()`,
//! the automatic rule (PLAN §8 Q2 / §3.6): L in [2, --l-max] from every
//! room member's history. `--l-max` defaults to 5 (83 ms,
//! `dsseq::L_AUTO_MAX_DEFAULT`, PLAN §8.1 ruling 92; above it the game
//! waits briefly); `--l-max` and a fixed `--l N` (tests) are limited to 9
//! (150 ms, the protocol bound `dsseq::L_MAX`).
//! M8 close-out ruling 2 (F3): with the automatic rule, L is re-chosen at
//! every DS_OPEN as max(the M5 replay of the last 60 s, the session rule:
//! the time-weighted p99.5 RTT of each member over the lobby room's whole
//! session -- in-game lobby plus every earlier match -- with a wider margin
//! while that history is short). `--l-policy legacy` keeps only the M5 rule
//! (A/B). `--rtt-trace PATH` (operator opt-in, off in the unit) appends one
//! CSV line per accepted datagram (relay clock, room, slot, seq, RTT, in
//! DataSharing; no addresses) up to `--rtt-trace-max-mb` (64).
//! U3I-7 (PLAN §8.1 ruling 53, "measure, do not act"; `relay::ladapt`):
//! the relay measures every running DataSharing session's tick ratio and
//! writes it to the event log (`tick_ratio` per 10-s window, `tick_round`
//! per round boundary, `tick_match` at the DS_CLOSE; `--tick-log off`
//! stops it). L changes inside a session only with `--l-adapt round`
//! (at a round boundary, one step, up after a round below
//! `--l-adapt-up` (0.95) with bursts, down after a calm round at or above
//! `--l-adapt-calm` (0.995) with at most `--l-adapt-calm-bursts` (0)
//! bursts, L = 2..--l-max) or `--l-adapt live` (the 21 Oct raise inside the
//! match); default `off`. `--l-raise on|off` is the old spelling of
//! `--l-adapt live|off`. The first game of a lobby room picks
//! `--l-first-step` (1) step(s) more when its rule asks for more than the
//! native L = 2 (0 = off). v3.1 L9: in that first game a member's RTT spike
//! that only one second of its lobby history reached (one DS frame above
//! every other second) is left out of both rules (`relay::SPIKE_ISOLATED_US`);
//! `--l-spike-filter off` is the 3.0 rule.
//! `--strict` is test-only (an I1-I3 violation panics the relay); launch
//! configurations never pass it (PLAN §8.1, M5 close ruling 5).
//!
//! M8 (DS_SET recovery after a relay -> station silence, PLAN §8.1 M5
//! close item): by default every datagram that carries a new set also
//! carries the station's other unacked sets that fit (fill), a datagram
//! from a station after >= 50 ms of silence makes its unacked sets due at
//! once, and the set resend timer backs off at most 2x. `--ds-recovery
//! legacy` (A/B tests) restores the earlier rules: only the
//! `--set-redundancy` newest sets, no gap resend, backoff up to 8x.
//!
//! K1 (2.0 ruling 29, `blt2-2.0/docs/WP4_K1.md`): `--k1 on|off` (or the
//! environment `BLT2_K1=1|0`; the flag wins) switches the statue for a
//! client lost during a running match; the default is on in TEST builds and
//! off in a `live-release` build (`relay::K1_DEFAULT`). `--k1-drop-ms N`
//! (default 4500) is the silence after which such a client is declared gone.
//!
//! V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2, §4; stage 2):
//! `--hostmig on|off` (or `BLT2_HOSTMIG=1|0`; the flag wins) switches host
//! migration for the relay and the lobby together: a parent lost in a
//! running match becomes a host statue (the relay plays aid 0, the match
//! goes on) and the room owner is re-elected at any time; the default is on
//! in TEST builds and off in a `live-release` build
//! (`relay::HOSTMIG_DEFAULT`). It applies per room: only rooms whose creator
//! sends `caps.hostmig` use it (plan finding 2), so rooms of older apps
//! behave exactly as before; dev rooms (`--dev-room`) follow the flag.
//! `--hostmig-min-live N` (default 2) live real children are needed for a
//! statue (a 2-station room ends natively). LAN rooms with host migration
//! close with `ROOM_MOVED` after the server's own loop paused >= 5 s.
//!
//! V22 online party (`blt2-2.0/docs/V22_PARTY_NET.md`): `--party on|off` (or
//! `BLT2_PARTY=1|0`; the flag wins) lets a device add its local players to a
//! room (lobby SetLocalPlayers, relay virtual stations driven by the owner's
//! PARTY_INPUT); default as K1 (on in TEST builds, off in `live-release`).
//! Off: SetLocalPlayers is refused and the relay is byte-identical to the
//! relay before V22.
//!
//! v3.1 NAME-SEAT: `--seat-map on|off` (default on) lets the relay tell the
//! lobby which DS aid (bomber colour, HUD seat) each slot plays, and the
//! lobby lists it as the players' `aid` while a match runs, so the apps put
//! each name on its own bomber. Events and one optional lobby field only:
//! no datagram changes; apps before 3.1 ignore the field.
//!
//! v3.1 B13 Oluler Bahsi: `--bets on|off` (default on) lets the lobby take a
//! dead player's pick of the round's winner (request SetBet) and list the
//! picks while a match runs (`RoomDetailExt.bets`) so the apps can show how
//! many picked each player. The server only stores them; nothing real is at
//! stake. Apps before 3.1 ignore the field.
//!
//! v3.1 B9: `--slow-mark on|off` (default off) lets the relay tell the lobby
//! which member slows the room (judged from the SLOWLOG windows: who leaves the
//! sets late, not the ping; with `--late-fill on`: whose keys are replaced);
//! the lobby lists it as the players' `slow` (1 or 2) while a match runs and
//! the apps mark that player for everybody. Needs `--tick-log on` (default).
//! Events and one optional lobby field only: no datagram changes.
//!
//! M6 (launcher LAN mode, PLAN §4.3): the launcher spawns this server with
//! `--idle-exit-secs` and `--pidfile`, so the server's lifetime follows the
//! room, not the launcher UI: it exits once it has had no lobby room and no
//! relay session for that many seconds (a match keeps running when the
//! host quits the launcher). The pidfile (removed at exit) lets the next
//! launcher find an orphan that still holds the port.
//!
//! v2.1 event log (PLAN §8.1 ruling 44, `blt2-2.0/docs/SERVER_EVLOG.md`):
//! one JSON line per room event (who dropped when, statue or halt, which L
//! and why, rematch). `--evlog off|stdout` (default stdout with `--mode
//! dedicated`, off with `--mode lan`: the app's LAN relay child appends
//! stdout to a log file nobody rotates); `--event-log PATH` adds a file
//! rotated at `--event-log-max-mb` (16) keeping `--event-log-keep` (4)
//! files. Read it with `blt2-evlog`.
//!
//! V3-VOICE (PLAN §8.1 rulings 54 and 60; `blt2-2.0/docs/V3_VOICE.md`):
//! `--voice on|off` (or `BLT2_VOICE=1|0`; the flag wins; default on)
//! forwards the room members' voice frames (B2V/1, same UDP port, own
//! thread; no mixing, no recording). Caps: `--voice-member-kbps` (64)
//! and 60 datagrams/s per member, `--voice-speakers` (7; 3.6 H-095, was 4) members heard at
//! once per room (v3.1 VOICE8: also `--voice-talkers`, which wins; 1..8;
//! 7 = everyone heard in a room of 8), `--voice-room-kbps` (3584 at the 7
//! default talkers; without the flag 512 per talker above 4, never below 2048) and `--voice-global-kbps`
//! (32768) forwarded. `--voice-stats-json PATH` writes the voice counters
//! and the voice thread's CPU time every `--stats-interval`. Off: voice
//! datagrams are dropped unread and the server sends none.
//!
//! B15 late fill (PLAN §8.1 ruling 103; `blt2-2.0/docs/v31/w1_B15_design.md`):
//! `--late-fill on|off` (default off; no environment variable) closes a
//! DataSharing set at its deadline with substitutes for the late members
//! instead of waiting for them (`relay::latefill`). `--late-margin-ms N`
//! (-5) is the deadline's margin, `--late-stale N` (30) the inputs a silent
//! member is replaced for before the set waits, `--late-rtt-k K` (2) the
//! rttvar factor of the RTT estimate (srtt + K rttvar). Off: the startup lines and
//! the event log's boot record are unchanged; on: one more startup line and
//! a `late_fill` field in the boot record.
//!
//! v3 server30 (PLAN §8.1 ruling 86; `blt2-2.0/docs/V3_SERVER30.md`):
//! `--abuse on|off` (default on; no environment variable: an explicit
//! switch only) is the one switch for the public-server abuse protection.
//! `off` (the live unit on 26700 from 3.0 on) makes every abuse limit
//! permissive in one place (`blt2_net::abuse::permissive`, applied after the
//! individual limit flags, which it overrides and names on stderr):
//! strikes and bans never trigger, the request/create/join/chat rates are
//! unlimited, and the per-source HELLO tables of the relay and the voice hub
//! never refuse. 3.5 (SEC-5, ruling 166 s43): the per-source SIZE caps stay
//! (8 lobby connections, 4 rooms, 16 seats) and a lobby request line must
//! complete within 2 s. The global caps, malformed-input handling, the
//! relay's per-ticket HELLO buckets, the R-1..R-1d bounds and the voice
//! bandwidth caps stay. The startup line ends
//! with `abuse=on|off`; with `off` the limits line names what is kept and the
//! event log's boot record carries `"abuse": "off"`.
//!
//! 3.1 (CILA2 TS2-8): before `abuse=` the startup line names `tick_log`,
//! `bets`, `seat_map`, `slow_mark`, `lcap`, `l_max`, `late_fill` and
//! `match_summary`; B9 marks and the B10 summary read
//! `off(needs --tick-log)` when their flag is on but `--tick-log off`. The
//! boot record carries `bets`, `seat_map`, `lcap`, `l_max` and
//! `match_summary` (in effect) too.
//!
//! 3.5 SEC-2 (`docs/v35/SEC-2_PROTOCOL.md`): the lobby speaks only B2L/3
//! (Noise NK: X25519, HKDF-SHA256, ChaCha20-Poly1305). `--lobby-key FILE`
//! (up to two: the current key first, a key being retired second) holds the
//! server's static secret; without it the server makes a fresh key for this
//! run (LAN rooms, tests). `--gen-lobby-key FILE` writes a new key file (mode
//! 0600, never overwrites) and prints its public key and fingerprint;
//! `--print-lobby-key FILE` prints them for an existing file. One more
//! startup line names the fingerprints: `[blt2-server] lobby_key=...`. A 3.1
//! app (plaintext JSON) gets the refusal it can show and nothing else.

use std::net::{SocketAddr, TcpListener};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use blt2_net::abuse;
use blt2_net::discovery::detect_local_ip;
use blt2_net::evlog::{self, Ev, LobbyLog, RotFile, Sink};
use blt2_net::impair::ImpairConfig;
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::DEFAULT_LOBBY_PORT;
use blt2_net::proto::wire::{mode, role};
use blt2_net::dsseq::L_AUTO_MAX_DEFAULT;
use blt2_net::relay::{parse_l_policy, LAdapt, RelayConfig};
use blt2_net::server::{spawn_relay, RelayOptions};
use blt2_net::util::Args;
use blt2_net::voice::hub::HubConfig;

fn usage() -> ! {
    eprintln!(
        "usage: blt2-server [PORT] [--mode lan|dedicated] [--bind IP] [--port N] [--no-lobby]\n\
         \x20      [--dev-room NAME]... [--dev-secret TEXT] [--dev-stations N] [--t-drop-ms N]\n\
         \x20      [--l 2|auto|N<=9] [--l-max 2..9 (5)] [--sim SPEC] [--stats-json PATH] [--stats-log PATH] [--stats-interval S]\n\
         \x20      [--run-secs S] [--advertise-ip IP] [--strict] [--log] [--idle-exit-secs S] [--pidfile PATH]\n\
         \x20      [--set-redundancy 1..4] [--ds-recovery fast|legacy] [--l-policy session|legacy]\n\
         \x20      [--l-adapt off|round|live] [--l-adapt-up R (0.95)] [--l-adapt-calm R (0.995)] [--l-adapt-calm-bursts N (0)]\n\
         \x20      [--l-first-step 0..3 (1)] [--l-first-steady-ms N (12; 0 = every first game; with --late-fill on)] [--l-spike-filter on|off (on)] [--tick-log on|off]\n\
         \x20      [--seat-map on|off (on)] [--bets on|off (on)] [--slow-mark on|off (off)] [--lcap on|off (on)] [--match-summary on|off (on)]\n\
         \x20      [--rtt-trace PATH] [--rtt-trace-max-mb N (64)] [--k1 on|off] [--k1-drop-ms N]\n\
         \x20      [--evlog off|stdout] [--event-log PATH] [--event-log-max-mb N (16)] [--event-log-keep N (4)]\n\
         \x20      [--party on|off] [--hostmig on|off] [--hostmig-min-live N (2)] [--version]\n\
         \x20      [--late-fill on|off (off)] [--late-margin-ms N (-5)] [--late-stale N (30)] [--late-rtt-k K (2)]\n\
         \x20      NET-L (3.5, all off by default): [--late-log v1|v2 (v1)] [--slow-mark-subst HOT,SEVERE (10,60)] [--l-bg-cap on|off (off)]\n\
         \x20      LCAP-KURAL (3.5, off by default): [--l-normal on|off (off; with --late-fill on and a room ceiling <= 83 ms the L follows the normal members)]\n\
         \x20      [--speed-gate on|off (HIZ-KAPI: refuse CreateRoom/JoinRoom whose app did not send speed=true; on in --mode dedicated, inert in --mode lan)]\n\
         \x20      [--spectate on|off (on in --mode dedicated, else off)] [--rejoin on|off (follows --spectate; on needs --spectate on; --mode lan: alone)]\n\
         \x20      [--bind-secs N (40; 3.6 A-BAGLANAMAYAN: a started match drops a seat whose relay session is not up after N s; 0 = off)]\n\
         \x20      [--takeover on|off (off; BOT-1: a newcomer takes a computer player's seat at a round start; needs --rejoin on)]\n\
         \x20      [--seed on|off (= --rejoin; 3.6 DURUM-ROLE: the round-start state from the match parent to a newcomer; needs --rejoin on)]\n\
         \x20      [--lan-cast on|off (= --spectate in --mode dedicated; 3.7 P-LANCAST: LAN rooms watched over the internet; needs --spectate on)]\n\
         \x20      [--host-leave-closes on|off (off; 3.5 ODA-KAPAT, --mode lan only: the room closes when the server device's own member leaves)]\n\
         \x20      [--owner-ops on|off (3.5 ODA-YETKI: the room owner's CloseRoom / TransferHost; on in --mode dedicated, inert in --mode lan)]\n\
         \x20      [--latest-version TEXT --latest-build N [--latest-download TEXT] (3.5 SURUM-BILDIRIM: the newest release in the room list; --mode dedicated; or BLT2_LATEST_*)]\n\
         \x20      replays (B5-1, needs --mode dedicated --spectate on): [--replays on|off (off)] [--replay-dir PATH]\n\
         \x20      [--replay-days N (90)] [--replay-max-mb N (2048)] [--replay-max-files N (10000)]\n\
         \x20      [--replay-points on|off (off; 3.6 DURUM-TEKRAR / G-SUNUCU-NOKTA: round points beside each file, <id>.b5p, at most 100 MiB per match)]\n\
         \x20      [--replay-upload on|off (off; 3.7 P-YEREL: LAN hosts upload their matches; needs --replays on)] [--replay-upload-max-mb N (512)] [--replay-upload-max-files N (2000)]\n\
         \x20      [--spiker 127.0.0.1:PORT|off (off; 3.7 Z-SUNUCU: the commentator's program; needs --replays on)] [--spiker-token FILE (64 hex)]\n\
         \x20      (3.7 P-YEREL: --mode lan --rejoin on --replays on --replay-dir PATH records the LAN matches for the host's own upload)\n\
         \x20      events (EVT-SRV, needs --mode dedicated): [--events on|off (off)] [--events-dir PATH] [--events-max N (64)]\n\
         \x20      stats (3.7 W-LIDER leaderboard, needs --mode dedicated): [--stats on|off (off)] [--stats-dir PATH] [--stats-max-rows N (20000)] [--stats-days N (365)]\n\
         \x20      list (3.7 X-MASTER, needs --mode dedicated; off = not listed): [--list-on HOST[:PORT (26701)] --list-name TEXT [--list-key HEX] [--list-host IP]]\n\
         \x20      [--server-password-file FILE (3.7 X-MASTER: the whole server asks for a password; needs --mode dedicated)]\n\
         \x20      blt2-server --mode master [--bind IP] [--port N (26701)] [--lobby-key FILE]... [--master-max N (500)] [--master-private on|off (off)]\n\
         \x20      logs (3.6 H-GUNLUK-YUKLE, needs --mode dedicated): [--logs on|off (off)] [--log-dir PATH] [--log-days N (90)] [--log-max-mb N (256)] [--log-max-files N (2000)]\n\
         \x20      voice: [--voice on|off] [--voice-member-kbps N] [--voice-talkers|--voice-speakers N (7, 1..8)]\n\
         \x20      [--voice-room-kbps N] [--voice-global-kbps N] [--voice-stats-json PATH]\n\
         \x20      v3 abuse limits (defaults in brackets): [--max-conns N (64)] [--max-conns-per-ip N (8)]\n\
         \x20      [--req-burst F (40)] [--req-rate F/s (20)] [--max-rooms N (64)] [--max-rooms-per-ip N (4)]\n\
         \x20      [--max-players-per-ip N (16)] [--create-burst F (6)] [--create-rate F/s (0.1)] [--join-burst F (16)]\n\
         \x20      [--join-rate F/s (0.5)] [--chat-burst F (6)] [--chat-rate F/s (1)] [--strike-limit N (20, 0 = off)]\n\
         \x20      [--strike-window-secs S (60)] [--ban-secs S (60)] [--hello-burst F (20)] [--hello-rate F/s (10)]\n\
         \x20      [--rate-limit-loopback] [--abuse on|off (on; off = every rate and the bans permissive; per source 8 conns,\n\
         \x20      4 rooms, 16 seats and a 2 s request deadline stay, as do --max-conns, --max-rooms and the per-ticket HELLO\n\
         \x20      buckets; rulings 86, 166)]\n\
         \x20      lobby channel (SEC-2): [--lobby-key FILE]... (up to 2; none = a key per run)\n\
         \x20      blt2-server --gen-lobby-key FILE | --print-lobby-key FILE"
    );
    std::process::exit(2)
}

/// 3.5 SURUM-BILDIRIM (docs/v35/SURUM-BILDIRIM.md, ruling 265): `--latest-version TEXT --latest-build N [--latest-download TEXT]`
/// (or the environment `BLT2_LATEST_VERSION`, `BLT2_LATEST_BUILD`, `BLT2_LATEST_DOWNLOAD`; a flag wins over its variable; an
/// empty value counts as unset). Version and build go together; none of the three = the feature off (every line as before).
/// A bad value stops the server at start (exit 2) rather than announcing something else than the operator typed. In LAN mode
/// the values are ignored (only the internet server knows the newest version).
fn latest_flags(args: &Args, m: u8) -> Option<blt2_net::proto::lobby::LatestVersion> {
    let pick = |flag: &str, var: &str| args.get(flag).or_else(|| std::env::var(var).ok()).filter(|v| !v.trim().is_empty());
    let v = pick("--latest-version", "BLT2_LATEST_VERSION");
    let b = pick("--latest-build", "BLT2_LATEST_BUILD");
    let d = pick("--latest-download", "BLT2_LATEST_DOWNLOAD");
    let (v, b) = match (v, b) {
        (None, None) => {
            if d.is_some() {
                eprintln!("[blt2-server] --latest-download needs --latest-version and --latest-build");
                std::process::exit(2);
            }
            return None;
        }
        (Some(v), Some(b)) => (v, b),
        _ => {
            eprintln!("[blt2-server] --latest-version and --latest-build go together");
            std::process::exit(2);
        }
    };
    let Ok(n) = b.trim().parse::<u64>() else {
        eprintln!("[blt2-server] --latest-build: not a number");
        std::process::exit(2);
    };
    match blt2_net::proto::lobby::LatestVersion::checked(&v, n, d.as_deref()) {
        Ok(l) => {
            if m != mode::DEDICATED {
                eprintln!("[blt2-server] latest version ignored: LAN servers do not announce it");
                return None;
            }
            eprintln!(
                "[blt2-server] latest version {} (build {}){}",
                l.version,
                l.build,
                if l.download.is_some() { " with a download line" } else { "" }
            );
            Some(l)
        }
        Err(e) => {
            eprintln!("[blt2-server] latest version: {}", e);
            std::process::exit(2);
        }
    }
}

/// W1-F-SHUTDOWN (CILA-SRV): set by the SIGTERM handler (`systemctl stop`, the launcher stopping a LAN server); the main
/// loop then leaves through the same path as `--run-secs` and `--idle-exit-secs`: pidfile removed, the event log's
/// `shutdown` record, the voice and relay summaries. A watchdog ends the process after 5 s if that path ever hangs.
static TERM: AtomicBool = AtomicBool::new(false);

#[cfg(unix)]
extern "C" fn on_sigterm(_: libc::c_int) {
    TERM.store(true, Ordering::SeqCst);
}

/// SIGTERM sets [`TERM`] (the dedicated / LAN loop and the master's, 3.7 X-MASTER).
fn install_sigterm() {
    #[cfg(unix)]
    // SAFETY: `signal` is given a valid `extern "C"` handler; `on_sigterm` only does one atomic store, which is
    // async-signal-safe. Nothing else is shared with the handler.
    unsafe {
        libc::signal(libc::SIGTERM, on_sigterm as extern "C" fn(libc::c_int) as libc::sighandler_t);
    }
}

fn main() {
    let args = Args::from_env();
    if args.has("--help") || args.has("-h") {
        usage();
    }
    // release 2.2: the program version (Cargo.toml), also written in the event log's boot line
    if args.has("--version") || args.has("-V") {
        println!("blt2-server {}", env!("CARGO_PKG_VERSION"));
        return;
    }
    // SEC-2: key file tools (the kit runs them on the server; the secret never leaves it)
    if let Some(path) = args.get("--gen-lobby-key") {
        match blt2_net::lobby_chan::generate_key_file(&path) {
            Ok(p) => {
                println!("lobby_pub={}", blt2_net::util::hex(&p));
                println!("lobby_fingerprint={}", blt2_net::lobby_chan::fingerprint(&p));
                return;
            }
            Err(e) => {
                eprintln!("[blt2-server] --gen-lobby-key: {}", e);
                std::process::exit(1);
            }
        }
    }
    if let Some(path) = args.get("--print-lobby-key") {
        match blt2_net::lobby_chan::read_key_file(&path) {
            Ok(s) => {
                let p = blt2_net::lobby_chan::public_of(&s);
                println!("lobby_pub={}", blt2_net::util::hex(&p));
                println!("lobby_fingerprint={}", blt2_net::lobby_chan::fingerprint(&p));
                return;
            }
            Err(e) => {
                eprintln!("[blt2-server] --print-lobby-key: {}", e);
                std::process::exit(1);
            }
        }
    }
    let lobby_key_files = args.get_all("--lobby-key");
    // v3 server30 (ruling 86): the one abuse switch (applied after limit_flags)
    let abuse_on = abuse::parse_switch(args.get("--abuse").as_deref()).unwrap_or_else(|| usage());
    let mode_s = args.get("--mode").unwrap_or_else(|| "lan".into());
    if mode_s == "master" {
        // 3.7 X-MASTER: the server list only (src/master.rs): no relay, no rooms
        install_sigterm();
        let rc = blt2_net::master::run_master(&args, &TERM);
        if rc == 2 {
            usage();
        }
        std::process::exit(rc);
    }
    let m = match mode_s.as_str() {
        "lan" => mode::LAN,
        "dedicated" => mode::DEDICATED,
        _ => usage(),
    };
    let mut rc = if m == mode::LAN {
        RelayConfig::lan()
    } else {
        RelayConfig::dedicated()
    };
    rc.t_drop_us = args.parse("--t-drop-ms", rc.t_drop_us / 1000) * 1000;
    rc.strict = args.has("--strict");
    rc.set_redundancy = args.parse("--set-redundancy", rc.set_redundancy).clamp(1, 4);
    // M8: faster DS_SET recovery after a downlink silence (fill, gap resend,
    // short timer backoff); `--ds-recovery legacy` restores the M5/M6
    // behaviour for A/B tests
    match args.get("--ds-recovery").as_deref() {
        None | Some("fast") => {}
        Some("legacy") => {
            rc.set_fill = false;
            rc.ds_gap_kick_us = 0;
            rc.ds_backoff_max_shift = 3;
        }
        Some(_) => usage(),
    }
    rc.log = args.has("--log");
    // K1: statue for a client lost in a running match (env, then the flag)
    match std::env::var("BLT2_K1").ok().as_deref() {
        Some("1") | Some("on") => rc.k1_statue = true,
        Some("0") | Some("off") => rc.k1_statue = false,
        _ => {}
    }
    match args.get("--k1").as_deref() {
        None => {}
        Some("on") => rc.k1_statue = true,
        Some("off") => rc.k1_statue = false,
        Some(_) => usage(),
    }
    rc.k1_drop_us = args.parse("--k1-drop-ms", rc.k1_drop_us / 1000).clamp(500, 60_000) * 1000;
    // V3-HOSTMIG F2: host statue + owner election (env, then the flag)
    match std::env::var("BLT2_HOSTMIG").ok().as_deref() {
        Some("1") | Some("on") => rc.host_statue = true,
        Some("0") | Some("off") => rc.host_statue = false,
        _ => {}
    }
    match args.get("--hostmig").as_deref() {
        None => {}
        Some("on") => rc.host_statue = true,
        Some("off") => rc.host_statue = false,
        Some(_) => usage(),
    }
    rc.host_statue_min_live = args.parse("--hostmig-min-live", rc.host_statue_min_live).clamp(1, 7);
    // v3.1 NAME-SEAT: the slot -> aid map for the lobby (default on)
    rc.seat_map = true;
    match args.get("--seat-map").as_deref() {
        None | Some("on") => {}
        Some("off") => rc.seat_map = false,
        Some(_) => usage(),
    }
    // v3.1 B9: the "this player slows the room" marks for the lobby (default off)
    match args.get("--slow-mark").as_deref() {
        None | Some("off") => {}
        Some("on") => rc.slow_mark = true,
        Some(_) => usage(),
    }
    // v3.1 B10: the summary of every finished match for the lobby (default on)
    rc.match_summary = true;
    match args.get("--match-summary").as_deref() {
        None | Some("on") => {}
        Some("off") => rc.match_summary = false,
        Some(_) => usage(),
    }
    // v3.1 LCAP: rooms created with l_max get their own ceiling (default on)
    let lcap_on = match args.get("--lcap").as_deref() {
        None | Some("on") => true,
        Some("off") => false,
        Some(_) => usage(),
    };
    // v3.1 B13: the dead players' bets in the lobby (default on)
    let bets_on = match args.get("--bets").as_deref() {
        None | Some("on") => true,
        Some("off") => false,
        Some(_) => usage(),
    };
    // V22 online party (env, then the flag)
    match std::env::var("BLT2_PARTY").ok().as_deref() {
        Some("1") | Some("on") => rc.party = true,
        Some("0") | Some("off") => rc.party = false,
        _ => {}
    }
    match args.get("--party").as_deref() {
        None => {}
        Some("on") => rc.party = true,
        Some("off") => rc.party = false,
        Some(_) => usage(),
    }
    // B15 late fill (the flag only; default off)
    match args.get("--late-fill").as_deref() {
        None | Some("off") => rc.late_fill = false,
        Some("on") => rc.late_fill = true,
        Some(_) => usage(),
    }
    rc.late_margin_us = args.parse("--late-margin-ms", rc.late_margin_us / 1000).clamp(-50, 50) * 1000;
    rc.late_stale = args.parse("--late-stale", rc.late_stale).clamp(1, 60);
    rc.late_rtt_k = args.parse("--late-rtt-k", rc.late_rtt_k).clamp(0.0, 4.0);
    // NET-L (3.5): the late-fill records v2 (L26-3 / O8 + O9; default v1 = as before)
    match args.get("--late-log").as_deref() {
        None | Some("v1") => {}
        Some("v2") => rc.late_log_v2 = true,
        Some(_) => usage(),
    }
    // NET-L (3.5, B9-3): the "replaced" rule's hot / severe substitutes per window (default 10,60 = as before)
    if let Some(v) = args.get("--slow-mark-subst") {
        let p: Vec<u64> = v.split(',').filter_map(|x| x.trim().parse().ok()).collect();
        match p.as_slice() {
            [h, sv] if *h >= 1 && sv >= h && *sv <= 600 => rc.slow_mark_subst = (*h, *sv),
            _ => usage(),
        }
    }
    // NET-L (3.5, EQ-3 + L9-COMPUTE): a capacity-full lobby history counts for the background L (default off)
    match args.get("--l-bg-cap").as_deref() {
        None | Some("off") => {}
        Some("on") => rc.l_bg_cap = true,
        Some(_) => usage(),
    }
    // LCAP-KURAL (3.5, ruling 219): the automatic L of a late-fill room from its normal members (default off)
    match args.get("--l-normal").as_deref() {
        None | Some("off") => {}
        Some("on") => rc.l_normal = true,
        Some(_) => usage(),
    }
    // SEY-5 spectators (dedicated rooms only, ruling 140 item 10). 3.5 SEY-9 (owner, 17 Nov: spectating is open for everyone):
    // the DEFAULT is on in dedicated mode and off in every other mode; `--spectate off` switches it off (comparison tests).
    match args.get("--spectate").as_deref() {
        None => rc.spectate = m == mode::DEDICATED,
        Some("off") => rc.spectate = false,
        Some("on") => rc.spectate = true,
        Some(_) => usage(),
    }
    // REJOIN-1 (docs/v35/REJOIN-1.md): a dropped player returns to the running match. 3.5 SEY-9 (REJ1-10: a return works only
    // in spectate-open rooms): the DEFAULT follows `--spectate` (on exactly when spectating is on); `--rejoin off` switches
    // it off, `--rejoin on` needs `--spectate on`.
    match args.get("--rejoin").as_deref() {
        None => rc.rejoin = rc.spectate,
        Some("off") => rc.rejoin = false,
        Some("on") => rc.rejoin = true,
        Some(_) => usage(),
    }
    // REJOIN-LAN: a LAN server (the desktop app's child process) takes `--rejoin on` alone: the set store and the returning
    // stations' tickets are switched on for return keys only; the LAN room is never watchable (spectators stay dedicated only,
    // ruling 140 item 10: the lobby's SpectateRoom answers SPECT_OFF there)
    if rc.rejoin && !rc.spectate && m == mode::LAN {
        rc.spectate = true;
    } else if rc.rejoin && !rc.spectate {
        eprintln!("--rejoin needs --spectate on");
        std::process::exit(2);
    }
    // BOT-1 (docs/v35/BOT-1.md): a newcomer takes a computer player's seat at the next round start. Off by default (the
    // owner turns it on); it rides on the returning stations' machinery, so it needs `--rejoin on` (LAN: the set store).
    match args.get("--takeover").as_deref() {
        None | Some("off") => rc.takeover = false,
        Some("on") => rc.takeover = true,
        Some(_) => usage(),
    }
    if rc.takeover && !rc.rejoin {
        eprintln!("--takeover needs --rejoin on");
        std::process::exit(2);
    }
    // 3.6 DURUM-ROLE (docs/v36/DURUM-ROLE.md): the round-start state on the spectator lane. Off by default; its tickets are
    // the returning stations' / newcomers' (REJOIN-1, BOT-1), so it needs `--rejoin on`.
    // DURUM-YOLLAR (ruling 288: on by default): the default follows `--rejoin` (on exactly when the return is on)
    match args.get("--seed").as_deref() {
        None => rc.seed = rc.rejoin,
        Some("off") => rc.seed = false,
        Some("on") => rc.seed = true,
        Some(_) => usage(),
    }
    if rc.seed && !rc.rejoin {
        eprintln!("--seed needs --rejoin on");
        std::process::exit(2);
    }
    // 3.7 P-LANCAST (docs/v37/P-LANCAST.md; ruling 314: on in the 3.7 kit): a LAN host's app streams its match into a watch-only
    // cast room here; its watchers are spectators, so it follows (and needs) `--spectate on`, dedicated mode only
    match args.get("--lan-cast").as_deref() {
        None => rc.lan_cast = rc.spectate && m == mode::DEDICATED,
        Some("off") => rc.lan_cast = false,
        Some("on") => rc.lan_cast = true,
        Some(_) => usage(),
    }
    if rc.lan_cast && (!rc.spectate || m != mode::DEDICATED) {
        eprintln!("--lan-cast needs --mode dedicated and --spectate on");
        std::process::exit(2);
    }
    if rc.spectate && m != mode::DEDICATED && !(m == mode::LAN && rc.rejoin) {
        eprintln!("--spectate is for --mode dedicated only (a LAN server takes --rejoin on alone)");
        std::process::exit(2);
    }
    // V3-VOICE (env, then the flag; default on)
    let mut voice_on = true;
    match std::env::var("BLT2_VOICE").ok().as_deref() {
        Some("1") | Some("on") => voice_on = true,
        Some("0") | Some("off") => voice_on = false,
        _ => {}
    }
    match args.get("--voice").as_deref() {
        None => {}
        Some("on") => voice_on = true,
        Some("off") => voice_on = false,
        Some(_) => usage(),
    }
    let mut vcfg = HubConfig::server_default();   // [3.6 H-095] 7 talkers unless a flag says otherwise
    // SEC1-12 / SEC5-REV-1: the future-time bound on HELLOs only on the dedicated server
    vcfg.hello_future_ms = rc.hello_future_ms;
    vcfg.member_kbps = args.parse("--voice-member-kbps", vcfg.member_kbps).clamp(16, 512);
    vcfg.max_speakers = args.parse("--voice-speakers", vcfg.max_speakers).clamp(1, 8);
    // v3.1 VOICE8: `--voice-talkers` is the same cap under the 3.1 name (it wins); without `--voice-room-kbps`
    // the room's egress cap follows it (hub::room_kbps_for_speakers: 2048 up to 4 talkers, 512 per talker above)
    vcfg.max_speakers = args.parse("--voice-talkers", vcfg.max_speakers).clamp(1, 8);
    vcfg.room_kbps = blt2_net::voice::hub::room_kbps_for_speakers(vcfg.max_speakers);
    vcfg.room_kbps = args.parse("--voice-room-kbps", vcfg.room_kbps).clamp(64, 1 << 20);
    vcfg.global_kbps = args.parse("--voice-global-kbps", vcfg.global_kbps).clamp(64, 1 << 24);
    let voice_stats_json = args.get("--voice-stats-json").map(std::path::PathBuf::from);
    rc.assoc_batch = args.parse("--hold-assoc", 0usize).min(7);
    match parse_l_policy(args.get("--l"), args.parse("--l-max", L_AUTO_MAX_DEFAULT)) {
        Ok(p) => rc.l_policy = p,
        Err(e) => {
            eprintln!("{}", e);
            std::process::exit(2);
        }
    }
    // M8 close-out ruling 2 (F3): automatic L re-chosen at every DS_OPEN
    // from the lobby room's whole session (default); `legacy` = the M5 rule
    // on the last 60 s only, for A/B
    match args.get("--l-policy").as_deref() {
        None | Some("session") => rc.l_session = true,
        Some("legacy") => rc.l_session = false,
        Some(_) => usage(),
    }
    // U3I-7 (ruling 53): L changes inside a running DataSharing session,
    // off by default; `--l-raise on|off` is the old spelling of live|off
    match args.get("--l-raise").as_deref() {
        None => {}
        Some("on") => rc.l_adapt = LAdapt::Live,
        Some("off") => rc.l_adapt = LAdapt::Off,
        Some(_) => usage(),
    }
    if let Some(m) = args.get("--l-adapt") {
        rc.l_adapt = LAdapt::parse(&m).unwrap_or_else(|| usage());
    }
    rc.l_adapt_up = args.parse("--l-adapt-up", rc.l_adapt_up).clamp(0.5, 1.0);
    rc.l_adapt_calm = args.parse("--l-adapt-calm", rc.l_adapt_calm).clamp(0.5, 1.0);
    rc.l_adapt_calm_bursts = args.parse("--l-adapt-calm-bursts", rc.l_adapt_calm_bursts);
    if rc.l_adapt_calm < rc.l_adapt_up {
        eprintln!("--l-adapt-calm must be >= --l-adapt-up");
        std::process::exit(2);
    }
    rc.l_first_step = args.parse("--l-first-step", rc.l_first_step).min(3);
    rc.l_first_steady_ms = args.parse("--l-first-steady-ms", rc.l_first_steady_ms).clamp(0.0, 100.0);
    // v3.1 L9: the first game's spike filter (default on)
    match args.get("--l-spike-filter").as_deref() {
        None | Some("on") => rc.l_spike_filter = true,
        Some("off") => rc.l_spike_filter = false,
        Some(_) => usage(),
    }
    match args.get("--tick-log").as_deref() {
        None | Some("on") => rc.tick_log = true,
        Some("off") => rc.tick_log = false,
        Some(_) => usage(),
    }
    // v2.1 event log: stdout by default only on the dedicated server
    let evlog_stdout = match args.get("--evlog").as_deref() {
        None => m == mode::DEDICATED,
        Some("stdout") => true,
        Some("off") => false,
        Some(_) => usage(),
    };
    let event_log = args.get("--event-log").map(std::path::PathBuf::from);
    let event_log_max_mb: u64 = args.parse("--event-log-max-mb", 16u64).clamp(1, 4096);
    let event_log_keep: usize = args.parse("--event-log-keep", 4usize).clamp(1, 64);
    rc.evlog = evlog_stdout || event_log.is_some();
    let rtt_trace = args.get("--rtt-trace").map(std::path::PathBuf::from);
    let rtt_trace_max_mb: u64 = args.parse("--rtt-trace-max-mb", 64u64).clamp(1, 4096);
    let bind_ip = args.get("--bind").unwrap_or_else(|| "0.0.0.0".into());
    let port_flag: Option<u16> = args.get("--port").and_then(|p| p.parse().ok());
    let no_lobby = args.has("--no-lobby");
    let dev_rooms = args.get_all("--dev-room");
    let dev_secret = args.get("--dev-secret");
    let dev_stations: usize = args.parse("--dev-stations", 8);
    let sim = args.get("--sim").map(|s| {
        ImpairConfig::parse(&s).unwrap_or_else(|e| {
            eprintln!("--sim: {}", e);
            std::process::exit(2)
        })
    });
    let stats_json = args.get("--stats-json").map(std::path::PathBuf::from);
    let stats_log = args.get("--stats-log").map(std::path::PathBuf::from);
    let stats_interval: f64 = args.parse("--stats-interval", 5.0);
    let run_secs: Option<f64> = args.get("--run-secs").and_then(|s| s.parse().ok());
    let idle_exit: Option<f64> = args
        .get("--idle-exit-secs")
        .and_then(|s| s.parse().ok())
        .filter(|v: &f64| *v > 0.0);
    let pidfile = args.get("--pidfile").map(std::path::PathBuf::from);
    let advertise = args
        .get("--advertise-ip")
        .or_else(detect_local_ip)
        .unwrap_or_else(|| "127.0.0.1".into());
    // v3 (V3-PUB): the public-server abuse limits, all with safe defaults
    // (LobbyConfig::new / RelayConfig); see `limit_flags`
    let mut lcfg = LobbyConfig::new(m, advertise.clone());
    lcfg.party = rc.party;
    lcfg.hostmig = rc.host_statue;
    lcfg.bets = bets_on;
    lcfg.spectate = rc.spectate; // 3.5 SEY-7: the lobby's spectator verbs follow the relay's flag
    lcfg.takeover = rc.takeover; // BOT-1: the lobby's takeover registrations follow the relay's flag
    lcfg.seed = rc.seed; // 3.6 DURUM-ROLE: the lobby's SeedHost / JoinAnswer follow the relay's flag
    lcfg.lan_cast = rc.lan_cast; // 3.7 P-LANCAST: the lobby's cast rooms follow the relay's flag
    // 3.5 ODA-KAPAT (ruling 210): the desktop app's own LAN server child closes its room when the app's own member leaves
    // (the C++ LAN server's --host-leave-closes); a dedicated server ignores it, so the internet rooms keep host migration
    lcfg.host_leave_closes = match args.get("--host-leave-closes").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(_) => usage(),
    };
    lcfg.bind_secs = args.parse("--bind-secs", lcfg.bind_secs).min(600); // 3.6 A-BAGLANAMAYAN (H-110)
    lcfg.rejoin = rc.rejoin; // 3.5 REJOIN-1: the lobby's RejoinRoom and the players' return keys follow the relay's flag
    // v3.1 LCAP: a room's ceiling never exceeds this server's --l-max; a fixed --l has none
    match rc.l_policy {
        blt2_net::relay::LPolicy::Auto { max, .. } => {
            lcfg.lcap = lcap_on;
            lcfg.l_max_bound = max;
        }
        blt2_net::relay::LPolicy::Fixed(_) => lcfg.lcap = false,
    }
    // 3.5 HIZ-KAPI: the speed gate of dedicated-server rooms (default on there; a LAN server never gates, whatever the flag says)
    lcfg.speed_gate = match args.get("--speed-gate").as_deref() {
        None => m == mode::DEDICATED,
        Some("on") => true,
        Some("off") => false,
        Some(_) => usage(),
    };
    // 3.5 ODA-YETKI (rulings 213 and 214): the owner's "Odayi kapat" and "Sahipligi devret" (CloseRoom / TransferHost) in
    // dedicated rooms. Default on in dedicated mode (new requests that no older app sends; a 3.5 app sends them only to a room
    // whose state carries `owner_ops`); a LAN server never takes them, whatever the flag says (ruling 210)
    lcfg.owner_ops = match args.get("--owner-ops").as_deref() {
        None => m == mode::DEDICATED,
        Some("on") => true,
        Some("off") => false,
        Some(_) => usage(),
    };
    // 3.5 SURUM-BILDIRIM (ruling 265): the newest released version the room list announces (dedicated mode; unset = off)
    lcfg.latest = latest_flags(&args, m);
    limit_flags(&args, &mut lcfg, &mut rc);
    // v3 integration: the voice HELLO path of the same port obeys the same per-source HELLO limit
    vcfg.hello_burst = rc.hello_burst;
    vcfg.hello_per_s = rc.hello_per_s;
    // v3 server30 (ruling 86): `--abuse off` overrides every abuse limit, in one place
    if !abuse_on {
        // (a bare flag through `has`: `get` would also take the next argument)
        let given: Vec<&str> = abuse::OVERRIDDEN_FLAGS
            .iter()
            .copied()
            .filter(|f| if *f == "--rate-limit-loopback" { args.has(f) } else { args.get(f).is_some() })
            .collect();
        if !given.is_empty() {
            eprintln!("[blt2-server] --abuse off overrides {}", given.join(" "));
        }
        abuse::permissive(&mut lcfg, &mut rc, &mut vcfg);
    }
    // B5-1 (3.5, docs/v35/B5-1.md): the server's own match replays; off by default
    // 3.7 P-YEREL: a LAN server with the set store (`--rejoin on`, the desktop host's child) may record into the host's folder
    let replay_cfg = blt2_net::replay_store::flags(&args, m == mode::DEDICATED || (m == mode::LAN && rc.rejoin), rc.spectate);
    // 3.7 P-YEREL: uploads of LAN matches into the store (dedicated only); off by default
    let upload_cfg = blt2_net::replay_upload::flags(&args, replay_cfg.as_ref(), m == mode::DEDICATED);
    // 3.7 Z-SUNUCU (docs/v37/Z-SUNUCU.md): the commentator's lines, written by a separate program (dedicated only); off by default
    let spiker_cfg = blt2_net::spiker::flags(&args, replay_cfg.is_some(), m == mode::DEDICATED);
    // EVT-SRV (3.5, docs/v35/EVT-SRV.md): the event calendar; off by default
    let events_cfg = blt2_net::event_store::flags(&args, m == mode::DEDICATED);
    // 3.6 H-GUNLUK-YUKLE (docs/v36/H-GUNLUK-YUKLE.md): the players' log uploads; off by default
    let logs_cfg = blt2_net::log_store::flags(&args, m == mode::DEDICATED);
    // 3.7 W-LIDER (docs/v37/W-LIDER.md): the leaderboard; off by default
    let stats_cfg = blt2_net::stats_store::flags(&args, m == mode::DEDICATED);
    // 3.7 X-MASTER (docs/v37/X-MASTER.md): opt-in listing with a master, and the whole-server password; both off by default
    let list_on = blt2_net::master::list_flags(&args, m == mode::DEDICATED);
    let server_pw = blt2_net::srv_password::flags(&args, m == mode::DEDICATED);
    let positional: Vec<String> = args.unused().into_iter().filter(|a| !a.starts_with("--")).collect();
    let rest: Vec<String> = args.unused().into_iter().filter(|a| a.starts_with("--")).collect();
    if !rest.is_empty() {
        eprintln!("unknown arguments: {:?}", rest);
        usage();
    }
    let port = port_flag
        .or_else(|| positional.first().and_then(|p| p.parse().ok()))
        .unwrap_or(DEFAULT_LOBBY_PORT);
    let bind: SocketAddr = format!("{}:{}", bind_ip, port).parse().unwrap_or_else(|_| usage());

    let mut ro = RelayOptions::new(rc.clone());
    ro.discovery = m == mode::LAN;
    ro.advertise_ip = advertise.clone();
    ro.stats_json = stats_json;
    ro.stats_log = stats_log;
    ro.stats_interval = Duration::from_secs_f64(stats_interval);
    ro.sim = sim;
    ro.rtt_trace = rtt_trace;
    ro.rtt_trace_max_bytes = rtt_trace_max_mb << 20;
    ro.voice = if voice_on { Some(vcfg.clone()) } else { None };
    ro.voice_stats_json = voice_stats_json;
    let replay_points_on = replay_cfg.as_ref().is_some_and(|c| c.points);
    ro.replay_points = replay_points_on; // DURUM-TEKRAR
    let replay_store = replay_cfg.map(|c| {
        blt2_net::replay_store::Store::open(c).unwrap_or_else(|e| {
            eprintln!("[blt2-server] --replay-dir acilamadi: {}", e);
            std::process::exit(1);
        })
    });
    ro.replays = replay_store.as_ref().map(|s| blt2_net::replay_store::spawn_writer(s.clone(), true));
    let (k1_on, k1_drop_ms) = (rc.k1_statue, rc.k1_drop_us / 1000);
    let relay = match spawn_relay(bind, ro) {
        Ok(h) => h,
        Err(e) => {
            eprintln!("[blt2-server] UDP {} acilamadi: {}", bind, e);
            std::process::exit(1);
        }
    };
    let limits = if abuse_on { lcfg.limits_line() } else { abuse::off_line(&lcfg, &rc, &vcfg) };
    // CILA2 TS2-8: the 3.1 switches for the startup line and the boot record
    let lcap_eff = lcfg.lcap;
    let l_max_bound = match rc.l_policy {
        blt2_net::relay::LPolicy::Auto { max, .. } => Some(max),
        blt2_net::relay::LPolicy::Fixed(_) => None,
    };
    // SEC-2: the lobby channel's keys (files, or one for this run)
    let mut lcfg = lcfg;
    let key_source = if lobby_key_files.is_empty() {
        lcfg.chan_keys = blt2_net::lobby_chan::ServerKeys::random();
        "per-run"
    } else {
        if lobby_key_files.len() > blt2_net::lobby_chan::MAX_SERVER_KEYS {
            eprintln!("[blt2-server] --lobby-key: at most {} files", blt2_net::lobby_chan::MAX_SERVER_KEYS);
            std::process::exit(2);
        }
        let mut secrets = Vec::new();
        for f in &lobby_key_files {
            match blt2_net::lobby_chan::read_key_file(f) {
                Ok(s) => secrets.push(s),
                Err(e) => {
                    eprintln!("[blt2-server] --lobby-key {}", e);
                    std::process::exit(1);
                }
            }
        }
        lcfg.chan_keys = blt2_net::lobby_chan::ServerKeys::from_secrets(&secrets);
        "file"
    };
    let key_line = format!(
        "[blt2-server] lobby_key={} ({}) proto=B2L/3 legacy=refused",
        lcfg.chan_keys.publics().iter().map(blt2_net::lobby_chan::fingerprint).collect::<Vec<_>>().join(","),
        key_source
    );
    // B5-1: ListReplays / GetReplay (3.7 P-YEREL: a LAN server records for its host only, its lobby lists nothing)
    lcfg.replays = if m == mode::DEDICATED { replay_store.clone() } else { None };
    // 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA): a LAN server that records with `--replay-points on` asks the match parent for its
    // replay points too (SeedHost `points`), so the host's uploaded LAN match carries its round points (`<id>.b5p`)
    lcfg.replay_points = replay_points_on;
    lcfg.replay_uploads = match (upload_cfg, replay_store.as_ref()) {
        (Some(mut c), Some(s)) if m == mode::DEDICATED => {
            c.points = replay_points_on; // 3.7 Y-LANESIT: uploads carry round points where the server keeps its own
            Some(blt2_net::replay_upload::Uploads::new(s.clone(), c))
        }
        _ => None,
    };
    let replay_uploads = lcfg.replay_uploads.clone();
    lcfg.spiker = match (spiker_cfg, replay_store.as_ref()) {
        (Some(c), Some(s)) => Some(blt2_net::spiker::Spiker::new(s.clone(), c)),
        _ => None,
    };
    let spiker = lcfg.spiker.clone();
    if let Some(sp) = spiker.as_ref() {
        blt2_net::spiker::spawn(sp.clone());
    }
    let event_store = events_cfg.map(|c| {
        blt2_net::event_store::EventStore::open(c).unwrap_or_else(|e| {
            eprintln!("[blt2-server] --events-dir acilamadi: {}", e);
            std::process::exit(1);
        })
    });
    if let Some(s) = event_store.as_ref() {
        blt2_net::event_store::spawn_maintenance(s.clone(), true);
    }
    lcfg.events = event_store.clone(); // EVT-SRV: ListEvents / CreateEvent / EditEvent / DeleteEvent / AnswerEvent
    let stats_store = stats_cfg.map(|c| {
        blt2_net::stats_store::StatsStore::open(c).unwrap_or_else(|e| {
            eprintln!("[blt2-server] --stats-dir acilamadi: {}", e);
            std::process::exit(1);
        })
    });
    if let Some(s) = stats_store.as_ref() {
        blt2_net::stats_store::spawn_maintenance(s.clone(), true);
    }
    lcfg.stats = stats_store.clone(); // W-LIDER: StatsReport / StatsList / StatsMine
    lcfg.list_on = list_on.clone(); // X-MASTER: the master's ListVerify
    lcfg.server_pw = server_pw.clone(); // X-MASTER: PwChallenge / PwProve, the lock
    let log_store = logs_cfg.map(|c| {
        blt2_net::log_store::LogStore::open(c).unwrap_or_else(|e| {
            eprintln!("[blt2-server] --log-dir acilamadi: {}", e);
            std::process::exit(1);
        })
    });
    if let Some(s) = log_store.as_ref() {
        blt2_net::log_store::spawn_maintenance(s.clone(), true);
    }
    lcfg.logs = log_store.clone(); // H-GUNLUK-YUKLE: LogBegin / LogPart
    let lobby = Arc::new(Mutex::new(Lobby::new(lcfg, Some(relay.cmd.clone()))));
    if let (Some(v), Ok(mut l)) = (relay.voice.as_ref(), lobby.lock()) {
        l.set_voice(v.cmd.clone());
    }
    let mut sink: Option<Sink> = None;
    if rc.evlog {
        if let Ok(mut l) = lobby.lock() {
            l.evlog = LobbyLog::enabled();
        }
        let file = event_log.as_ref().and_then(|p| match RotFile::open(p, event_log_max_mb << 20, event_log_keep) {
            Ok(f) => Some(f),
            Err(e) => {
                eprintln!("[blt2-server] event log {} acilamadi: {}", p.display(), e);
                None
            }
        });
        let out: Option<Box<dyn std::io::Write + Send>> =
            if evlog_stdout { Some(Box::new(std::io::stdout())) } else { None };
        sink = Some(Sink::new(evlog::new_run_id(), out, file));
    }
    if !no_lobby {
        match TcpListener::bind(bind) {
            Ok(l) => {
                let lb = lobby.clone();
                thread::Builder::new()
                    .name("blt2-lobby".into())
                    .spawn(move || lobby::serve(l, lb))
                    .expect("spawn lobby");
                // 3.7 X-MASTER: the listing thread (the lobby key the master will check: the first, the one the apps pin)
                if let (Some(lo), Some(pk)) = (list_on.clone(), lobby.lock().ok().and_then(|l| l.cfg.chan_keys.publics().first().copied())) {
                    eprintln!("[blt2-server] list: on, master {} name {:?}", lo.master, lo.name);
                    blt2_net::master::spawn_lister(lo, port, pk, Arc::new(std::sync::atomic::AtomicBool::new(false)));
                }
            }
            Err(e) => {
                eprintln!("[blt2-server] TCP {} acilamadi: {}", bind, e);
                std::process::exit(1);
            }
        }
    }
    for name in &dev_rooms {
        let Some(sec) = dev_secret.as_ref() else {
            eprintln!("--dev-room needs --dev-secret");
            std::process::exit(2);
        };
        let members: Vec<(Ticket, u8, u8)> = (0..dev_stations.min(8) as u8)
            .map(|s| {
                (
                    Ticket::dev(sec.as_bytes(), name, s),
                    s,
                    if s == 0 { role::PARENT } else { role::CHILD },
                )
            })
            .collect();
        match relay.open_room(name, members, u64::MAX / 4, true) {
            Some(id) => eprintln!("[blt2-server] dev room '{}' -> relay room {}", name, id),
            None => eprintln!("[blt2-server] dev room '{}' failed", name),
        }
    }
    if let Some(pf) = pidfile.as_ref() {
        if let Err(e) = std::fs::write(pf, format!("{}\n", std::process::id())) {
            eprintln!("[blt2-server] pidfile {} yazilamadi: {}", pf.display(), e);
        }
    }
    // CILA2 TS2-8 / RV-MRGLCAP-3: the 3.1 switches (before `abuse=`, which
    // stays last). B9 marks and the B10 summary are made from the tick
    // windows: without --tick-log they are off whatever their flag says.
    let on_off = |b: bool| if b { "on" } else { "off" };
    let needs_tick = |want: bool| match (want, rc.tick_log) {
        (true, true) => "on",
        (true, false) => "off(needs --tick-log)",
        (false, _) => "off",
    };
    let switches = format!(
        "tick_log={} bets={} seat_map={} slow_mark={} lcap={} l_max={} late_fill={} match_summary={}",
        on_off(rc.tick_log),
        on_off(bets_on),
        on_off(rc.seat_map),
        needs_tick(rc.slow_mark),
        on_off(lcap_eff),
        l_max_bound.map_or("-".to_string(), |m| m.to_string()),
        on_off(rc.late_fill),
        needs_tick(rc.match_summary)
    );
    println!(
        "[blt2-server] mode={} lobby={} relay=udp {} advertise={} t_drop={}ms L={:?} k1={} k1_drop={}ms party={} hostmig={} voice={} {} abuse={}",
        mode_s,
        if no_lobby { "off".to_string() } else { format!("tcp {}", bind) },
        relay.addr,
        advertise,
        rc.t_drop_us / 1000,
        rc.l_policy,
        if k1_on { "on" } else { "off" },
        k1_drop_ms,
        if rc.party { "on" } else { "off" },
        if rc.host_statue { format!("on(min live {})", rc.host_statue_min_live) } else { "off".to_string() },
        if voice_on {
            format!("on(member {} kbps, {} speakers, room {} kbps)", vcfg.member_kbps, vcfg.max_speakers, vcfg.room_kbps)
        } else {
            "off".to_string()
        },
        switches,
        if abuse_on { "on" } else { "off" }
    );
    println!("{}", key_line);
    if rc.late_fill {
        println!(
            "[blt2-server] late_fill=on margin={}ms stale={} rtt=srtt+{}*rttvar (B15: sets close at their deadline)",
            rc.late_margin_us / 1000,
            rc.late_stale,
            rc.late_rtt_k
        );
    }
    let netl_default = !rc.late_log_v2
        && rc.slow_mark_subst == (blt2_net::relay::slowmark::SUBST_HOT, blt2_net::relay::slowmark::SUBST_SEVERE)
        && !rc.l_bg_cap;
    if !netl_default {
        println!(
            "[blt2-server] NET-L late_log={} slow_mark_subst={},{} l_bg_cap={}",
            if rc.late_log_v2 { "v2" } else { "v1" },
            rc.slow_mark_subst.0,
            rc.slow_mark_subst.1,
            on_off(rc.l_bg_cap)
        );
    }
    if rc.l_normal {
        println!(
            "[blt2-server] LCAP-KURAL l_normal=on late_fill={} (ceiling <= 83 ms: L from the normal members; above: everyone)",
            on_off(rc.late_fill)
        );
    }
    if rc.spectate {
        println!(
            "[blt2-server] spectate=on per_room={} per_server={} batch={}ms store={}+{}MiB (SEY-5)",
            blt2_net::spect_wire::SPECT_PER_ROOM,
            blt2_net::spect_wire::SPECT_PER_SERVER,
            blt2_net::spect_wire::BATCH_MS,
            blt2_net::spect_wire::STORE_ROOM_MAX >> 20,
            blt2_net::spect_wire::STORE_RELAY_MAX >> 20
        );
    }
    if rc.rejoin {
        eprintln!("[blt2-server] rejoin=on (REJOIN-1: a dropped player may return to the running match)");
    }
    if rc.takeover {
        eprintln!("[blt2-server] takeover=on (BOT-1: a newcomer may take a computer player's seat at a round start)");
    }
    if rc.lan_cast {
        eprintln!("[blt2-server] lan_cast=on (P-LANCAST: LAN rooms watched over the internet; their watchers share the spectator caps)");
    }
    if rc.seed {
        eprintln!(
            "[blt2-server] seed=on (DURUM-ROLE: the round-start state to newcomers; room {} MiB, relay {} MiB, sync cap {} s)",
            blt2_net::seed_wire::SEED_ROOM_MAX >> 20,
            blt2_net::seed_wire::SEED_RELAY_MAX >> 20,
            blt2_net::seed_wire::SYNC_CAP_US / 1_000_000
        );
    }
    if let Some(s) = replay_store.as_ref() {
        println!(
            "[blt2-server] replays=on days={} max={}MiB files<={} file<={}MiB ({}) (B5-1)",
            s.cfg.max_age_days,
            s.cfg.max_bytes >> 20,
            s.cfg.max_files,
            s.cfg.file_max >> 20,
            s.counters_line()
        );
        if let Some(u) = replay_uploads.as_ref() {
            let (n, b) = s.upload_usage();
            println!(
                "[blt2-server] replay_upload=on max={}MiB files<={} one<={}MiB per-source={}/h all={}/h (uploaded files={} bytes={}) (3.7 P-YEREL)",
                u.cfg.max_bytes >> 20,
                u.cfg.max_files,
                u.cfg.max_one >> 20,
                u.cfg.src_burst,
                u.cfg.global_burst,
                n,
                b
            );
        }
        if let Some(sp) = spiker.as_ref() {
            println!("[blt2-server] {} (3.7 Z-SUNUCU)", sp.line()); // the kit's verify reads this line
        }
        if s.cfg.points {
            // G-SUNUCU-NOKTA (ruling 291): the kit's verify reads this line
            println!(
                "[blt2-server] replay_points=on (round points beside each file as deltas, streamed to disk; at most {} MiB per match, a full point every {})",
                blt2_net::replay_points::MATCH_MAX >> 20,
                blt2_net::replay_points::FULL_EVERY
            );
        }
    }
    if let Some(s) = event_store.as_ref() {
        println!(
            "[blt2-server] events=on max={} per-source(day={} live={}) answers<={} ahead<={}d ({}) (EVT-SRV)",
            s.cfg.max_events,
            s.cfg.creates_per_day,
            s.cfg.active_per_source,
            s.cfg.answers_max,
            blt2_net::event_store::AHEAD_SECS / 86_400,
            s.counters_line()
        );
    }
    if let Some(s) = stats_store.as_ref() {
        let (rows, hidden, games) = s.sizes();
        println!(
            "[blt2-server] stats=on rows={} hidden={} games={} max-rows={} days={} ({}) (W-LIDER)",
            rows,
            hidden,
            games,
            s.cfg.max_rows,
            s.cfg.keep_days,
            s.counters_line()
        );
    }
    if let Some(s) = log_store.as_ref() {
        // the kit's verify reads this line
        println!(
            "[blt2-server] logs=on days={} max={}MiB files<={} upload<={}MiB per-source={}/h per-device={}/h ({}) (H-GUNLUK-YUKLE)",
            s.cfg.max_age_days,
            s.cfg.max_bytes >> 20,
            s.cfg.max_files,
            s.cfg.max_one >> 20,
            s.cfg.src_burst,
            s.cfg.dev_burst,
            s.counters_line()
        );
    }
    if abuse_on {
        println!(
            "[blt2-server] limits: {} hello={}+{}/s dgram<={}B",
            limits,
            rc.hello_burst,
            rc.hello_per_s,
            blt2_net::proto::wire::MAX_DATAGRAM
        );
    } else {
        println!("[blt2-server] limits: {} dgram<={}B", limits, blt2_net::proto::wire::MAX_DATAGRAM);
    }
    if let Some(s) = sink.as_mut() {
        s.write(&Ev::new(
            blt2_net::util::unix_ms(),
            None,
            None,
            "boot",
            vec![
                ("mode", mode_s.clone().into()),
                ("k1", k1_on.into()),
                ("k1_drop_ms", k1_drop_ms.into()),
                ("t_drop_ms", (rc.t_drop_us / 1000).into()),
                ("l", format!("{:?}", rc.l_policy).into()),
                ("l_session", rc.l_session.into()),
                ("l_adapt", rc.l_adapt.name().into()),
                ("l_first_step", rc.l_first_step.into()),
                ("tick_log", rc.tick_log.into()),
                ("lobby", (!no_lobby).into()),
                ("limits", limits.clone().into()),
                ("voice", voice_on.into()),
                ("version", env!("CARGO_PKG_VERSION").into()),
                // CILA2 TS2-8: the 3.1 switches of the startup line (`slow_mark` and
                // `late_fill` stay below, written only when on, as before)
                ("bets", bets_on.into()),
                ("seat_map", rc.seat_map.into()),
                ("lcap", lcap_eff.into()),
                ("l_max", l_max_bound.into()),
                ("match_summary", (rc.match_summary && rc.tick_log).into()),
            ]
            .into_iter()
            // V3-HOSTMIG: only when on (the boot record is unchanged with it off)
            .chain(rc.host_statue.then(|| ("hostmig", serde_json::Value::from(rc.host_statue_min_live))))
            // v3 server30: only when off (the default boot record is unchanged)
            .chain((!abuse_on).then(|| ("abuse", serde_json::Value::from("off"))))
            // B9: only when on (the default boot record is unchanged)
            .chain(rc.slow_mark.then(|| ("slow_mark", serde_json::Value::from(true))))
            // L9: only when off (the default boot record is unchanged)
            .chain((!rc.l_spike_filter).then(|| ("l_spike_filter", serde_json::Value::from(false))))
            // B15: only when on (the default boot record is unchanged)
            .chain(rc.late_fill.then(|| {
                ("late_fill", serde_json::json!({"margin_ms": rc.late_margin_us / 1000, "stale": rc.late_stale, "rtt_k": rc.late_rtt_k}))
            }))
            // NET-L (3.5): only when not the default (the default boot record is unchanged)
            .chain(
                (!netl_default).then(|| {
                    (
                        "netl",
                        serde_json::json!({"late_log": if rc.late_log_v2 { "v2" } else { "v1" },
                            "slow_mark_subst": [rc.slow_mark_subst.0, rc.slow_mark_subst.1], "l_bg_cap": rc.l_bg_cap}),
                    )
                }),
            )
            // LCAP-KURAL (3.5): only when on (the default boot record is unchanged)
            .chain(rc.l_normal.then(|| ("l_normal", serde_json::Value::from(true))))
            .collect(),
        ));
        s.flush();
    }
    install_sigterm();
    let start = Instant::now();
    let mut idle_since = Instant::now();
    let mut last_idle_check = Instant::now();
    loop {
        // relay -> lobby feedback (liveness, in_game reset)
        while let Ok(ev) = relay.events.try_recv() {
            if let Ok(mut l) = lobby.lock() {
                l.on_relay_event(&ev);
            }
        }
        // V3-HOSTMIG F2: the loop is alive (a long gap = this server was
        // suspended: its LAN rooms with host migration move)
        if rc.host_statue {
            if let Ok(mut l) = lobby.lock() {
                l.heartbeat();
            }
        }
        if let Some(s) = sink.as_mut() {
            drain_evlog(s, &relay, &lobby, log_store.as_ref());
        }
        if TERM.load(Ordering::SeqCst) {
            println!("[blt2-server] SIGTERM: shutting down");
            // W-LIDER: the leaderboard's last changes (the maintenance thread writes every few seconds)
            if let Some(s) = stats_store.as_ref() {
                s.flush();
            }
            thread::spawn(|| {
                thread::sleep(Duration::from_secs(5));
                eprintln!("[blt2-server] shutdown took over 5 s: exiting");
                std::process::exit(0);
            });
            break;
        }
        if let Some(rs) = run_secs {
            if start.elapsed().as_secs_f64() >= rs {
                break;
            }
        }
        // M6: the server's lifetime follows the room (no room and no relay
        // session for idle_exit seconds -> exit).
        if let Some(limit) = idle_exit {
            if last_idle_check.elapsed() >= Duration::from_millis(1000) {
                last_idle_check = Instant::now();
                let rooms = lobby
                    .lock()
                    .map(|mut l| {
                        l.tick();
                        l.room_count()
                    })
                    .unwrap_or(0);
                let sessions = relay.snapshot().map(|s| s.sessions).unwrap_or(0);
                if rooms > 0 || sessions > 0 {
                    idle_since = Instant::now();
                } else if idle_since.elapsed().as_secs_f64() >= limit {
                    println!("[blt2-server] idle for {:.0} s (no room, no session): exiting", limit);
                    break;
                }
            }
        }
        thread::sleep(Duration::from_millis(20));
    }
    if let Some(pf) = pidfile.as_ref() {
        // remove only our own pidfile (a newer server may have replaced it)
        if std::fs::read_to_string(pf).ok().map(|t| t.trim().to_string())
            == Some(std::process::id().to_string())
        {
            let _ = std::fs::remove_file(pf);
        }
    }
    if let Some(s) = sink.as_mut() {
        drain_evlog(s, &relay, &lobby, log_store.as_ref());
        let t = blt2_net::util::unix_ms();
        s.finish(t);
        let no_room = lobby.lock().map(|l| l.evlog.no_room_rejects).unwrap_or(0);
        let f = vec![
            ("lines", s.lines.into()),
            ("uptime_s", start.elapsed().as_secs().into()),
            ("no_room_rejects", no_room.into()),
        ];
        s.write(&Ev::new(t, None, None, "shutdown", f));
        s.flush();
    }
    if let Some(vs) = relay.voice.as_ref().and_then(|v| v.snapshot()) {
        println!(
            "[blt2-server] voice: sessions_created={} frames_in={} frames_fwd={} drops member={} speaker={} room={} queue={} bad_tag={} cpu_ms={:.1}",
            vs.counters.sessions_created,
            vs.counters.frames_in,
            vs.counters.frames_fwd,
            vs.counters.drop_member_cap,
            vs.counters.drop_speaker_cap,
            vs.counters.drop_room_cap,
            vs.counters.drop_queue_full,
            vs.counters.drop_bad_tag,
            vs.proc_ns_total as f64 / 1e6
        );
    }
    if let Some(snap) = relay.shutdown() {
        println!(
            "[blt2-server] done: sessions_created={} rx={} tx={} bad_tag={} replayed={} added_latency_us p50={} p99={} max={}",
            snap.counters.sessions_created,
            snap.counters.rx_dgrams,
            snap.counters.tx_dgrams,
            snap.counters.bad_tag,
            snap.counters.replayed,
            snap.added_latency_us.p50,
            snap.added_latency_us.p99,
            snap.added_latency_us.max
        );
    }
}

/// Event log: drain the relay's channel and the lobby's buffer into the
/// sink, in time order.
fn drain_evlog(sink: &mut Sink, relay: &blt2_net::server::RelayHandle, lobby: &Arc<Mutex<Lobby>>, logs: Option<&Arc<blt2_net::log_store::LogStore>>) {
    let mut batch: Vec<Ev> = Vec::new();
    if let Some(rx) = relay.evlog.as_ref() {
        while let Ok(e) = rx.try_recv() {
            batch.push(e);
        }
    }
    if let Ok(mut l) = lobby.lock() {
        let (recs, lost) = l.evlog.take();
        batch.extend(recs);
        if lost > 0 {
            batch.push(evlog::suppressed(blt2_net::util::unix_ms(), None, "lobby_buffer", lost));
        }
    }
    // H-GUNLUK-YUKLE: one `log_upload` record per stored upload (room, player name, size, short id: no address)
    if let Some(l) = logs {
        for e in l.take_events() {
            batch.push(Ev::new(
                e.t_ms,
                (!e.room.is_empty()).then(|| e.room.clone()),
                None,
                "log_upload",
                vec![
                    ("name", serde_json::Value::from(e.player)),
                    ("id", serde_json::Value::from(e.id)),
                    ("bytes", serde_json::Value::from(e.bytes)),
                    ("os", serde_json::Value::from(e.os)),
                ],
            ));
        }
    }
    if batch.is_empty() {
        return;
    }
    batch.sort_by_key(|e| e.t);
    for e in &batch {
        sink.write(e);
    }
    sink.flush();
}

/// v3 (ACIK_ISLER V3-PUB): the public-server abuse limits from the command
/// line. Every limit has a safe default that 8 friends behind one NAT never
/// reach (LobbyConfig::new, RelayConfig); a burst of 0 switches a rate
/// limit off, `--strike-limit 0` the bans. Per-IP room/player caps apply in
/// dedicated mode only. `--rate-limit-loopback` makes 127.0.0.1 / ::1
/// subject to the rate limits too (the local flood test; loopback is exempt
/// by default so many local instances can share one server).
fn limit_flags(args: &Args, l: &mut LobbyConfig, rc: &mut RelayConfig) {
    let rate = |key: &str, d: f64| -> f64 {
        let v: f64 = args.parse(key, d);
        if !v.is_finite() || v < 0.0 {
            eprintln!("bad value for {}: {}", key, v);
            std::process::exit(2);
        }
        v
    };
    l.max_conns = args.parse("--max-conns", l.max_conns).clamp(1, 65_536);
    l.max_conns_per_ip = args.parse("--max-conns-per-ip", l.max_conns_per_ip).clamp(1, 65_536);
    l.req_burst = rate("--req-burst", l.req_burst);
    l.req_per_s = rate("--req-rate", l.req_per_s);
    l.max_rooms = args.parse("--max-rooms", l.max_rooms).clamp(1, 4096);
    l.max_rooms_per_ip = args.parse("--max-rooms-per-ip", l.max_rooms_per_ip).clamp(1, 4096);
    l.max_players_per_ip = args.parse("--max-players-per-ip", l.max_players_per_ip).clamp(1, 32_768);
    l.create_burst = rate("--create-burst", l.create_burst);
    l.create_per_s = rate("--create-rate", l.create_per_s);
    l.join_burst = rate("--join-burst", l.join_burst);
    l.join_per_s = rate("--join-rate", l.join_per_s);
    l.chat_burst = rate("--chat-burst", l.chat_burst);
    l.chat_per_s = rate("--chat-rate", l.chat_per_s);
    l.strike_limit = args.parse("--strike-limit", l.strike_limit);
    l.strike_window_secs = args.parse("--strike-window-secs", l.strike_window_secs).clamp(1, 86_400);
    l.ban_secs = args.parse("--ban-secs", l.ban_secs).clamp(1, 86_400);
    if args.has("--rate-limit-loopback") {
        l.rate_exempt_loopback = false;
    }
    if l.req_burst <= 0.0 {
        // the accept loop's table has no "off": a huge burst is the same
        l.req_burst = 1e12;
        l.req_per_s = 1e12;
    }
    rc.hello_burst = rate("--hello-burst", rc.hello_burst).max(1.0);
    rc.hello_per_s = rate("--hello-rate", rc.hello_per_s);
}
