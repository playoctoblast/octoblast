//! v3 server30 (PLAN §8.1 ruling 86; `blt2-2.0/docs/V3_SERVER30.md`): the
//! one switch for the public-server abuse protection of `blt2-server`.
//!
//! `--abuse on` (the default) keeps every abuse limit as configured: the
//! defaults of [`LobbyConfig::new`], [`RelayConfig`] and [`HubConfig`] and the
//! individual flags (`--max-conns-per-ip` ... `--hello-rate`).
//!
//! `--abuse off` (the live unit on port 26700 from 3.0 on: "Kapalı") makes
//! all of them permissive here, in one place, after the individual flags:
//!   - strikes and temporary bans never trigger (`strike_limit` 0);
//!   - per source IP (an IPv6 source is its /64): the request rate, the
//!     CreateRoom / JoinRoom rates and the SendChat rate are open; the
//!     per-source SIZE caps stay as the 3.5 floors (SEC1-07, SEC1-08;
//!     ruling 166 s43): [`OFF_CONNS_PER_IP`] lobby connections,
//!     [`OFF_ROOMS_PER_IP`] hosted rooms and [`OFF_PLAYERS_PER_IP`] seated
//!     players (the defaults; 8 friends behind one NAT stay far below);
//!   - rates: lobby requests (= connections) per source, CreateRoom and
//!     JoinRoom per source, SendChat per seated player;
//!   - HELLO per source: the relay's per-IP table and the voice hub's.
//!
//! 3.5 (SEC1-07): the lobby's request line must also complete within
//! [`OFF_READ_DEADLINE_MS`] (was the 10 s default), so one source cannot park
//! its 8 connections for long; strikes stay off.
//!
//! Unchanged by `--abuse off` (resource bounds and malformed-input handling,
//! not abuse limits; see [`kept_line`]):
//!   - the global caps: lobby connections (`max_conns`, 64: one thread
//!     each) and rooms (`max_rooms`, 64), so seats stay <= 512 server-wide;
//!   - malformed input: the request line cap, the read deadline, the
//!     response cap, name/chat lengths; a garbage or oversized line still
//!     gets its error answer (it only no longer counts as a strike); relay
//!     protocol violations still disconnect (`max_violations`); malformed
//!     datagrams are still dropped and counted;
//!   - the relay's per-ticket HELLO bucket (key derivations per seat, as in
//!     2.2; an unknown ticket costs one hash lookup before any limit);
//!   - the R-1..R-1d bounds: `l_fill_max`, `l_replay_rows_max`,
//!     `l_job_rows_max`, `l_open_min_us`, `r_backlog_max`,
//!     `r_backlog_max_bytes`, `hist_bytes_max`, `r_held_max` (they are sized
//!     for the global caps, not per source);
//!   - the voice hub's bandwidth and session caps (per member kbit/s and
//!     datagrams/s, speakers, per room, global, sessions).

use crate::lobby::LobbyConfig;
use crate::relay::RelayConfig;
use crate::voice::hub::HubConfig;

/// A token-bucket rate that never runs dry (burst and refill per second);
/// used where a table has no "off" of its own (the accept loop's request
/// table, the voice hub's HELLO table).
pub const OPEN_RATE: f64 = 1e12;

/// SEC1-07 / SEC1-08 (3.5, ruling 166 s43): what `--abuse off` keeps per
/// source IP. A lobby connection is one request, so 8 is far above 8 friends
/// polling every 1.2 s from one NAT; 4 rooms and 16 seats per source are the
/// `--abuse on` defaults.
pub const OFF_CONNS_PER_IP: usize = 8;
pub const OFF_ROOMS_PER_IP: usize = 4;
pub const OFF_PLAYERS_PER_IP: usize = 16;
/// SEC1-07: the whole request line within 2 s (a line is at most 4 KiB; the
/// app sends it with the connect). `--abuse on` keeps its 10 s default.
pub const OFF_READ_DEADLINE_MS: u64 = 2_000;

/// The individual abuse flags that `--abuse off` overrides (the binary
/// names the ones given on stderr). `--max-conns`, `--max-rooms` (global
/// caps) and `--hello-burst` / `--hello-rate` (still the relay's per-ticket
/// bucket) keep their effect.
pub const OVERRIDDEN_FLAGS: &[&str] = &[
    "--max-conns-per-ip",
    "--req-burst",
    "--req-rate",
    "--max-rooms-per-ip",
    "--max-players-per-ip",
    "--create-burst",
    "--create-rate",
    "--join-burst",
    "--join-rate",
    "--chat-burst",
    "--chat-rate",
    "--strike-limit",
    "--strike-window-secs",
    "--ban-secs",
    "--rate-limit-loopback",
];

/// `--abuse on|off` -> Some(true = protection on); `None` = bad value.
/// A missing flag is "on".
pub fn parse_switch(v: Option<&str>) -> Option<bool> {
    match v {
        None | Some("on") => Some(true),
        Some("off") => Some(false),
        Some(_) => None,
    }
}

/// `--abuse off`: every abuse limit permissive, the rest untouched (module
/// doc). Idempotent.
pub fn permissive(l: &mut LobbyConfig, rc: &mut RelayConfig, v: &mut HubConfig) {
    // strikes and bans: StrikeTable treats limit 0 as off (never bans)
    l.strike_limit = 0;
    // per-source size caps: the 3.5 floors hold even with the ban system off
    // (SEC1-07: one host could hold all 64 connections; SEC1-08: seats, rooms)
    l.max_conns_per_ip = OFF_CONNS_PER_IP;
    l.max_rooms_per_ip = OFF_ROOMS_PER_IP;
    l.max_players_per_ip = OFF_PLAYERS_PER_IP;
    l.read_deadline_ms = OFF_READ_DEADLINE_MS;
    // lobby request rate per source: the accept loop's table has no "off"
    l.req_burst = OPEN_RATE;
    l.req_per_s = OPEN_RATE;
    // CreateRoom / JoinRoom per source, SendChat per player: burst <= 0 = off
    l.create_burst = 0.0;
    l.join_burst = 0.0;
    l.chat_burst = 0.0;
    // HELLO per source: the relay skips its per-IP table (the per-ticket
    // bucket stays), the voice hub's table never runs dry
    rc.hello_per_ip = false;
    v.hello_burst = OPEN_RATE;
    v.hello_per_s = OPEN_RATE;
}

/// True when `permissive` has been applied to these configs (tests, the
/// boot line).
pub fn is_permissive(l: &LobbyConfig, rc: &RelayConfig, v: &HubConfig) -> bool {
    l.strike_limit == 0
        && l.max_conns_per_ip == OFF_CONNS_PER_IP
        && l.max_rooms_per_ip == OFF_ROOMS_PER_IP
        && l.max_players_per_ip == OFF_PLAYERS_PER_IP
        && l.read_deadline_ms == OFF_READ_DEADLINE_MS
        && l.req_burst >= OPEN_RATE
        && l.req_per_s >= OPEN_RATE
        && l.create_burst <= 0.0
        && l.join_burst <= 0.0
        && l.chat_burst <= 0.0
        && !rc.hello_per_ip
        && v.hello_burst >= OPEN_RATE
        && v.hello_per_s >= OPEN_RATE
}

/// One line for the boot log with `--abuse off`: what is off and the bounds
/// that stay.
pub fn off_line(l: &LobbyConfig, rc: &RelayConfig, v: &HubConfig) -> String {
    format!(
        "abuse=off (ruling 86): strikes/bans off, request/create/join/chat rates off, per-IP HELLO off (relay, voice); \
         per-IP floors (3.5): conns={} rooms={} players={}; kept: {}",
        l.max_conns_per_ip,
        l.max_rooms_per_ip,
        l.max_players_per_ip,
        kept_line(l, rc, v)
    )
}

/// The bounds `--abuse off` leaves in place (module doc).
pub fn kept_line(l: &LobbyConfig, rc: &RelayConfig, v: &HubConfig) -> String {
    format!(
        "conns={} rooms={} line={}B deadline={}ms resp={}B hello/ticket={}+{}/s violations={} \
         R-1..R-1d: fill={} replay_rows={} job_rows={} open_min={}ms backlog={}/{}B hist={}B held={}B \
         voice: member={}kbps/{}pps speakers={} room={}kbps global={}kbps sessions={}",
        l.max_conns,
        l.max_rooms,
        l.line_cap,
        l.read_deadline_ms,
        l.resp_cap,
        rc.hello_burst,
        rc.hello_per_s,
        rc.max_violations,
        rc.l_fill_max,
        rc.l_replay_rows_max,
        rc.l_job_rows_max,
        rc.l_open_min_us / 1000,
        rc.r_backlog_max,
        rc.r_backlog_max_bytes,
        rc.hist_bytes_max,
        rc.r_held_max,
        v.member_kbps,
        v.member_pps,
        v.max_speakers,
        v.room_kbps,
        v.global_kbps,
        v.max_sessions
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proto::wire::mode;

    fn cfgs() -> (LobbyConfig, RelayConfig, HubConfig) {
        (LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into()), RelayConfig::dedicated(), HubConfig::default())
    }

    /// The fields that are resource bounds or malformed-input handling (the
    /// read deadline is the one SEC1-07 shortens, so it is not in this list).
    fn kept(l: &LobbyConfig, rc: &RelayConfig, v: &HubConfig) -> String {
        format!(
            "{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
            l.max_conns,
            l.max_rooms,
            l.line_cap,
            l.resp_cap,
            l.chat_cap,
            l.room_name_cap,
            l.ticket_ttl_us,
            l.stale_secs,
            rc.hello_burst,
            rc.hello_per_s,
            rc.max_violations,
            rc.l_fill_max,
            rc.l_replay_rows_max,
            rc.l_job_rows_max,
            rc.l_open_min_us,
            rc.r_backlog_max,
            rc.r_backlog_max_bytes,
            rc.hist_bytes_max,
            rc.r_held_max,
            v.member_kbps,
            v.member_pps,
            v.max_speakers,
            v.room_kbps,
            v.global_kbps,
            v.max_sessions,
            v.session_timeout_us,
            v.speaker_hold_us
        )
    }

    #[test]
    fn switch_parses_and_defaults_on() {
        assert_eq!(parse_switch(None), Some(true));
        assert_eq!(parse_switch(Some("on")), Some(true));
        assert_eq!(parse_switch(Some("off")), Some(false));
        assert_eq!(parse_switch(Some("0")), None);
        assert_eq!(parse_switch(Some("Off")), None);
    }

    #[test]
    fn defaults_are_not_permissive() {
        let (l, rc, v) = cfgs();
        assert!(!is_permissive(&l, &rc, &v));
        assert!(rc.hello_per_ip, "the relay's per-IP HELLO table is on by default");
        for rc in [RelayConfig::lan(), RelayConfig::dedicated()] {
            assert!(rc.hello_per_ip);
        }
    }

    #[test]
    fn permissive_turns_off_every_abuse_limit_and_nothing_else() {
        let (mut l, mut rc, mut v) = cfgs();
        let before = kept(&l, &rc, &v);
        let (party, hostmig, mode_, k1, ladapt) = (l.party, l.hostmig, l.mode, rc.k1_statue, rc.l_adapt);
        permissive(&mut l, &mut rc, &mut v);
        assert!(is_permissive(&l, &rc, &v));
        assert_eq!(
            (l.max_conns_per_ip, l.max_rooms_per_ip, l.max_players_per_ip, l.read_deadline_ms),
            (8, 4, 16, 2_000),
            "SEC1-07/08: the per-IP size floors and the short request deadline"
        );
        assert_eq!(kept(&l, &rc, &v), before, "resource bounds and malformed-input handling unchanged");
        assert_eq!((l.party, l.hostmig, l.mode, rc.k1_statue, rc.l_adapt), (party, hostmig, mode_, k1, ladapt));
        // the R-1..R-1d constants are still the defaults
        let d = RelayConfig::dedicated();
        assert_eq!(
            (rc.l_fill_max, rc.l_replay_rows_max, rc.l_job_rows_max, rc.l_open_min_us),
            (d.l_fill_max, d.l_replay_rows_max, d.l_job_rows_max, d.l_open_min_us)
        );
        assert_eq!((rc.r_backlog_max_bytes, rc.hist_bytes_max, rc.r_held_max), (2 << 20, 64 << 20, 48 << 20));
        // idempotent
        let once = format!("{:?} {:?} {:?}", l, rc, v);
        permissive(&mut l, &mut rc, &mut v);
        assert_eq!(format!("{:?} {:?} {:?}", l, rc, v), once);
    }

    #[test]
    fn off_line_names_what_is_off_and_kept() {
        let (mut l, mut rc, mut v) = cfgs();
        permissive(&mut l, &mut rc, &mut v);
        let s = off_line(&l, &rc, &v);
        assert!(s.starts_with("abuse=off"), "{}", s);
        for want in ["strikes/bans off", "conns=64", "rooms=64", "hello/ticket=20+10/s", "hist=67108864B", "held=50331648B"] {
            assert!(s.contains(want), "{} missing in {}", want, s);
        }
    }
}
