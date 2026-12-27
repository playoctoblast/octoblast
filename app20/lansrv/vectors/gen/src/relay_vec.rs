//! Relay-level drift vectors (stage 5 commit 5, stage 2 review RC-2): transcripts of the Rust `Relay`
//! (`Relay::new_seeded`, public API only) driven by real B2W/2 `Client`s on an in-memory wire with a
//! deterministic clock, the harness of `net/blt2-net/tests/relay_scenarios.rs` / `party_relay.rs` (copied, not
//! linked: integration-test code is not part of the crate). Every datagram into the relay is written in full,
//! every datagram out as (destination, length, hash64), every relay event, the counters and the room snapshots;
//! the C++ relay core replays the inputs and must give the same outputs byte for byte (ctest lansrv_relay).
//!
//! The Rust relay keeps sessions and rooms in HashMaps (a random order per instance): outputs are written stably
//! sorted by destination and events as a sorted set, and every scenario is generated on three relay instances
//! whose transcripts must be identical (else the scenario depends on that order and is refused here).
//!
//! Loss is injected by the generator only (its own `Rng`): a dropped uplink datagram never reaches the relay and
//! is not written; a dropped downlink datagram is written (the relay sent it) and not delivered.
//!
//! Format (one scenario per file `relay_<name>.txt`):
//!   scenario <name>
//!   cfg <key>=<value> ...                       the RelayConfig (all fields the C++ relay honours)
//!   seed <u64>                                  Relay::new_seeded
//!   clock <first step us> <step us>             steps run at these times; the C++ side runs poll+flush at every
//!                                               step, expecting nothing at the steps not written
//!   O <now> <name> <ttl> <dev 0|1> <hostmig cfg|0|1> <slot>:<role>:<ticket text> ...   open_room -> id
//!   V <now> <room> <slot>:<owner>:<color>:<name hex> ...                               set_virtuals
//!   C <now> <room>                              close_room
//!   S <now>                                     one step: the `i` lines, then poll + flush, then compare
//!   i <ip:port> <hex>                           on_datagram
//!   o <ip:port> <len> <hash64 hex>              take_out, stably sorted by destination
//!   e <event>                                   take_events, sorted: room_empty R | member R S STATE RTT |
//!                                               host_statue R S | parent_lost R S | seat_map R A0,..,A7 (v3.1
//!                                               NAME-SEAT: the aid of slots 0..7, 255 = none)
//!   K <key>=<value> ...                         counters (serde names; party.* / hostmig.* when not zero)
//!   W <auto_l_why>                              counters.auto_l_why (at the end; also after a DS_OPEN in the
//!                                               auto-L scenarios: the explanation at that point)
//!   J <now> <n>                                 take_l_jobs(now) (the IO shell's background L, cfg async_l) after
//!                                               the step at `now`; the C++ side runs every step <= now first
//!   j <room> <at> <rows> <min> <max> <replay_rows_max> <series hash> <rtt hash> <span_ok> <members>
//!                                               one job of the J before (input as autol.txt's lcase hashes it)
//!   A <room> <l> <at> <why>                     set_l_result_why(room, l, at, 1.0, why): the worker's answer, Rust's
//!                                               compute_l_explained_max of that job (the C++ side computes its own
//!                                               and compares)
//!   B5 <now> <on 0|1>                           3.7 P-YEREL-LANSRV: replays_enable(true) -> replays_on()
//!   PS <now> <room> <sim8 hex> <ok 0|1>         set_spect_sim (REPLAY-SIMID)
//!   BC <now> <n> [<end>:<items>:<last_n>:<bytes>:<mac_overflow> ...]
//!                                               take_replay_captures() after the step at `now`: the count, then per capture
//!   BF <k> <created_unix> <file hex | refused:<why>>
//!                                               replay_store::build_file(capture k, created_unix): the stored file, byte for byte
//!   R <room snapshot>                           per room (see room_line)
//!   Q <session snapshot>                        per session (see session_line)
//!   end
//!
//! cfg lists every RelayConfig field the C++ relay honours; the R-1/R-1b/R-1c/R-1d bound fields (hist_bytes_max,
//! r_held_max, l_fill_max, l_replay_rows_max, l_job_rows_max, l_open_min_us), async_l, (v3.1 NAME-SEAT) seat_map
//! and (v3.1 L9) l_spike_filter only when they differ from RelayConfig::lan(), so the transcripts that do not set
//! them keep their earlier cfg line. (3.6 C-LAN-GEC) late_fill, late_margin_us, late_stale and late_rtt_k (its f64 bits)
//! only when late fill is on; the K line then has late_fill.* (relay_late_*.txt). (3.7 Y-LANESIT) slow_mark_subst=H,S
//! only when it differs from lan()'s 10,60 (relay_late_296.txt).

use std::collections::{BTreeMap, VecDeque};
use std::fmt::Write as _;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{compute_l_explained_max, LJob, LPolicy, Relay, RelayConfig, RelayEvent};
use blt2_net::rng::{hash64, Rng};
use blt2_net::spect_client::{SpectClient, SpectClientConfig};
use blt2_net::spect_wire::{srt, RejoinKeys, RejoinReady, SpectRecord, TakeReady, TAKE_AID};
use blt2_net::transport::{prio, OutItem};
use blt2_net::vstation::VirtualSpec;

use crate::hexs;

const SECRET: &[u8] = b"scenario secret";
const ROOM: &str = "SCN";
const SEED: u64 = 9;

fn addr(i: usize, g: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, i as u8 + 1)), 20000 + g)
}

fn client_t(ticket: Ticket, slot: u8, sid: u64, time: u64) -> Client {
    let mut c = ClientConfig::new(ticket, sid, time);
    c.mac = [0, 9, 0xBF, 0, 0, slot];
    Client::new(c)
}

fn client(slot: u8, sid: u64, time: u64) -> Client {
    client_t(Ticket::dev(SECRET, ROOM, slot), slot, sid, time)
}

fn ev_text(e: &RelayEvent) -> String {
    match e {
        RelayEvent::RoomEmpty(r) => format!("room_empty {}", r),
        RelayEvent::MemberState { room, slot, state, rtt_ms } => format!("member {} {} {} {}", room, slot, state, rtt_ms),
        RelayEvent::MemberLeft { room, slot } => format!("member_left {} {}", room, slot),   // 3.5 VI-1
        RelayEvent::HostStatue { room, slot } => format!("host_statue {} {}", room, slot),
        RelayEvent::ParentLost { room, slot } => format!("parent_lost {} {}", room, slot),
        RelayEvent::SeatMap { room, aids } => {
            format!("seat_map {} {}", room, aids.iter().map(|a| a.to_string()).collect::<Vec<_>>().join(","))
        }
        // 3.7 X-GIRIS: the lobby slots in the open DataSharing session (with seat_map on)
        RelayEvent::DsSlots { room, slots } => format!("ds_slots {} {}", room, slots),
        // v3.1 B9: the slow-player mark (only with slow_mark on: relay_slow_*.txt, 3.5 LANSRV-OZET)
        RelayEvent::SlowMark { room, marks } => {
            format!("slow_mark {} {}", room, marks.iter().map(|m| m.to_string()).collect::<Vec<_>>().join(","))
        }
        // v3.1 B10: only with match_summary on (relay_slow_*.txt, 3.5 LANSRV-OZET): the whole summary (the lobby adds the
        // names) and the members' round trips, every field the C++ core makes
        RelayEvent::MatchLcap { room, sum, rtt } => {
            let list = |v: Vec<String>| if v.is_empty() { "-".to_string() } else { v.join(",") };
            format!(
                "match_lcap {} secs={} slow_pct={} l_used={} l_max={} wanted_l={} rec_l={} cause={} slots={} late_fill={} rtt={}",
                room,
                sum.secs,
                sum.slow_pct,
                sum.l_used,
                sum.l_max,
                sum.wanted_l,
                sum.rec_l,
                sum.cause,
                list(sum.slots.iter().map(|s| s.to_string()).collect()),
                sum.late_fill as u8,
                list(rtt.iter().map(|r| format!("{}:{}:{}:{}:{}", r.slot, r.p50_ms, r.q_ms, r.hist_s, r.match_s)).collect())
            )
        }
        // SEY-5 spectators (3.5 LANSRV-PAR: a returning station's session in a LAN room, relay_rejoin_*.txt)
        RelayEvent::SpectState { room, spect, state } => format!("spect_state {} {} {}", room, spect, state),
        // 3.6 A-YERINE-GEC (H-120): a driving session's round trip
        RelayEvent::SpectRtt { room, spect, rtt_ms } => format!("spect_rtt {} {} {}", room, spect, rtt_ms),
    }
}

/// The relay under test, real clients, the transcript.
struct Net {
    relay: Relay,
    clients: Vec<Option<Client>>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    up_delay_us: u64,
    uplink: VecDeque<(u64, usize, Vec<u8>)>,
    /// generator-side loss (probability, rng) per direction
    loss: Option<(f64, Rng)>,
    /// relay -> station datagrams to these stations are written (the relay sent them) and not delivered (the
    /// station's uplink stays): relay_scenarios.rs down_blocked; a missing entry is false
    down_blocked: Vec<bool>,
    /// 3.5 LANSRV-OZET: per station a release grid (us; 0 = none): the station's datagrams reach the relay only at the
    /// next multiple of it, all at once (a Wi-Fi link that holds its frames and gives them back together, the case the
    /// tick rule counts as a stall). Non-empty puts the uplink queue in scan mode (a datagram due earlier is not held
    /// behind one due later)
    hold_us: Vec<u64>,
    t: String,
    relay_events: Vec<RelayEvent>,
    /// 3.5 LANSRV-PAR: returning stations (spectator clients of REJOIN-1) and their addresses; `None` = gone
    spects: Vec<(Option<SpectClient>, SocketAddr)>,
    /// U-lane items (REJOIN_KEYS) each returning station sends in its next step
    spect_up: Vec<Vec<OutItem>>,
    /// `i` lines of datagrams handed to the relay between two steps (a station's BYE): written with the next step
    pending_lines: String,
    /// 3.6 DURUM-LANSRV: the relay runs with seed on (the KD line at the end)
    cfg_seed: bool,
}

fn cfg_line(c: &RelayConfig) -> String {
    let l = match &c.l_policy {
        LPolicy::Fixed(n) => format!("fixed:{}", n),
        LPolicy::Auto { min, max, history_s } => format!("auto:{}:{}:{}", min, max, history_s),
    };
    format!(
        "cfg t_drop_us={} t_stall_us={} t_connect_us={} beacon_push_us={} stats_push_us={} max_violations={} \
         hello_burst={} hello_per_s={} path_retry_us={} path_max_tries={} tick_us={} max_sets_per_flush={} \
         set_redundancy={} set_fill={} ds_gap_kick_us={} ds_backoff_max_shift={} ds_kick_after_us={} \
         r_backlog_max={} r_backlog_max_bytes={} assoc_batch={} k1_statue={} k1_drop_us={} party={} host_statue={} \
         host_statue_min_live={} l={} l_session={} l_first_step={} strict={} mode={}",
        c.t_drop_us,
        c.t_stall_us,
        c.t_connect_us,
        c.beacon_push_us,
        c.stats_push_us,
        c.max_violations,
        c.hello_burst,
        c.hello_per_s,
        c.path_retry_us,
        c.path_max_tries,
        c.tick_us,
        c.max_sets_per_flush,
        c.set_redundancy,
        c.set_fill as u8,
        c.ds_gap_kick_us,
        c.ds_backoff_max_shift,
        c.ds_kick_after_us,
        c.r_backlog_max,
        c.r_backlog_max_bytes,
        c.assoc_batch,
        c.k1_statue as u8,
        c.k1_drop_us,
        c.party as u8,
        c.host_statue as u8,
        c.host_statue_min_live,
        l,
        c.l_session as u8,
        c.l_first_step,
        c.strict as u8,
        c.mode
    ) + &cfg_bounds(c)
}

/// The bound fields of the 2.2 relay hotfix ports (R-1 .. R-1d) and async_l, written only where they differ from
/// RelayConfig::lan() (see the header).
fn cfg_bounds(c: &RelayConfig) -> String {
    let d = RelayConfig::lan();
    let mut s = String::new();
    if c.hist_bytes_max != d.hist_bytes_max {
        let _ = write!(s, " hist_bytes_max={}", c.hist_bytes_max);
    }
    if c.r_held_max != d.r_held_max {
        let _ = write!(s, " r_held_max={}", c.r_held_max);
    }
    if c.l_fill_max != d.l_fill_max {
        let _ = write!(s, " l_fill_max={}", c.l_fill_max);
    }
    if c.l_replay_rows_max != d.l_replay_rows_max {
        let _ = write!(s, " l_replay_rows_max={}", c.l_replay_rows_max);
    }
    if c.l_job_rows_max != d.l_job_rows_max {
        let _ = write!(s, " l_job_rows_max={}", c.l_job_rows_max);
    }
    if c.l_open_min_us != d.l_open_min_us {
        let _ = write!(s, " l_open_min_us={}", c.l_open_min_us);
    }
    if c.async_l != d.async_l {
        let _ = write!(s, " async_l={}", c.async_l as u8);
    }
    if c.seat_map != d.seat_map {
        let _ = write!(s, " seat_map={}", c.seat_map as u8);
    }
    if c.l_spike_filter != d.l_spike_filter {
        let _ = write!(s, " l_spike_filter={}", c.l_spike_filter as u8);
    }
    if c.hello_future_ms != d.hello_future_ms {
        let _ = write!(s, " hello_future_ms={}", c.hello_future_ms);
    }
    // 3.5 LANSRV-OZET: the slow-player mark and the match summary (written only when on, as lan() has them off)
    // 3.5 LANSRV-PAR: the set store and the returning stations (written only when on, as lan() has them off)
    if c.spectate != d.spectate {
        let _ = write!(s, " spectate={}", c.spectate as u8);
    }
    if c.rejoin != d.rejoin {
        let _ = write!(s, " rejoin={}", c.rejoin as u8);
    }
    // 3.5 BOT-2: the takeover of a computer seat (written only when on, as lan() has it off)
    if c.takeover != d.takeover {
        let _ = write!(s, " takeover={}", c.takeover as u8);
    }
    // 3.6 DURUM-LANSRV: the round-start state (written only when on, as lan() has it off)
    if c.seed != d.seed {
        let _ = write!(s, " seed={}", c.seed as u8);
    }
    if c.slow_mark != d.slow_mark {
        let _ = write!(s, " slow_mark={}", c.slow_mark as u8);
    }
    if c.match_summary != d.match_summary {
        let _ = write!(s, " match_summary={}", c.match_summary as u8);
    }
    // 3.7 Y-LANESIT (NET-L B9-3, ruling 296): the slow mark's substitute counts (written only when not lan()'s 10,60)
    if c.slow_mark_subst != d.slow_mark_subst {
        let _ = write!(s, " slow_mark_subst={},{}", c.slow_mark_subst.0, c.slow_mark_subst.1);
    }
    // 3.6 C-LAN-GEC: B15 late fill (written only when on, as lan() has it off; then all four)
    if c.late_fill != d.late_fill {
        let _ = write!(
            s,
            " late_fill={} late_margin_us={} late_stale={} late_rtt_k={}",
            c.late_fill as u8,
            c.late_margin_us,
            c.late_stale,
            c.late_rtt_k.to_bits()
        );
    }
    // 3.7 N-GECIKME: the first game's steady bound (written only when not lan()'s; the vectors without late fill ignore it)
    if c.l_first_steady_ms != d.l_first_steady_ms {
        let _ = write!(s, " l_first_steady_ms={}", c.l_first_steady_ms);
    }
    s
}

impl Net {
    /// An empty relay with the transcript header; rooms are opened with `open`.
    fn bare(name: &str, cfg: RelayConfig) -> Net {
        assert!(!cfg.strict, "vectors run the LAN default strict=false (the C++ relay never panics, R-2)");
        let mut t = String::new();
        let _ = writeln!(t, "scenario {}", name);
        let _ = writeln!(t, "{}", cfg_line(&cfg));
        let _ = writeln!(t, "seed {}", SEED);
        let _ = writeln!(t, "clock 1000 1000");
        let seed_on = cfg.seed;
        Net {
            relay: Relay::new_seeded(cfg, SEED),
            clients: Vec::new(),
            addrs: Vec::new(),
            now: 1_000,
            events: Vec::new(),
            blocked: Vec::new(),
            up_delay_us: 0,
            uplink: VecDeque::new(),
            loss: None,
            down_blocked: Vec::new(),
            hold_us: Vec::new(),
            t,
            relay_events: Vec::new(),
            spects: Vec::new(),
            spect_up: Vec::new(),
            pending_lines: String::new(),
            cfg_seed: seed_on,
        }
    }

    fn open(&mut self, now: u64, name: &str, members: &[(Ticket, u8, u8)], ttl: u64, dev: bool, hostmig: Option<bool>) -> u32 {
        let id = match hostmig {
            Some(h) => self.relay.open_room_hostmig(now, name, members, ttl, dev, h),
            None => self.relay.open_room(now, name, members, ttl, dev),
        };
        let mut l = format!(
            "O {} {} {} {} {}",
            now,
            name,
            ttl,
            dev as u8,
            match hostmig {
                None => "cfg".to_string(),
                Some(h) => (h as u8).to_string(),
            }
        );
        for (t, s, r) in members {
            let _ = write!(l, " {}:{}:{}", s, r, t.encode());
        }
        let _ = writeln!(self.t, "{}", l);
        id
    }

    /// `n` stations (slot 0 parent) in room 1 "SCN", every client established after 50 ms.
    fn new(name: &str, n: usize, cfg: RelayConfig) -> Net {
        Self::new_room(name, n, cfg, None)
    }

    fn new_room(name: &str, n: usize, cfg: RelayConfig, hostmig: Option<bool>) -> Net {
        let mut net = Net::bare(name, cfg);
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, ROOM, s), s, if s == 0 { 0 } else { 1 })).collect();
        net.open(1, ROOM, &members, 600_000_000, true, hostmig);
        net.clients = (0..n as u8).map(|s| Some(client(s, 0x100 + s as u64, 10))).collect();
        net.addrs = (0..n).map(|i| addr(i, 0)).collect();
        net.events = vec![Vec::new(); n];
        net.blocked = vec![false; n];
        net.run(50_000);
        for c in net.clients.iter().flatten() {
            assert!(c.is_established());
        }
        net
    }

    fn drop_now(&mut self) -> bool {
        match self.loss.as_mut() {
            Some((p, r)) => r.chance(*p),
            None => false,
        }
    }

    fn step(&mut self) {
        let now = self.now;
        let mut lines = std::mem::take(&mut self.pending_lines);
        for i in 0..self.clients.len() {
            let blocked = self.blocked[i];
            let Some(c) = self.clients[i].as_mut() else {
                continue;
            };
            let ds = c.poll(now);
            for d in ds {
                if blocked {
                    continue;
                }
                let hold = self.hold_us.get(i).copied().unwrap_or(0);
                if self.up_delay_us == 0 && hold == 0 {
                    if self.drop_now() {
                        continue;
                    }
                    let _ = writeln!(lines, "i {} {}", self.addrs[i], hexs(&d));
                    self.relay.on_datagram(now, self.addrs[i], &d);
                } else {
                    let at = if hold > 0 { (now / hold + 1) * hold } else { now };
                    self.uplink.push_back((at + self.up_delay_us, i, d));
                }
            }
        }
        // 3.5 LANSRV-PAR: the returning stations' datagrams (never delayed, never lost)
        for k in 0..self.spects.len() {
            let addr = self.spects[k].1;
            let up = std::mem::take(&mut self.spect_up[k]);
            let Some(c) = self.spects[k].0.as_mut() else { continue };
            let mut ds = c.poll(now);
            if !up.is_empty() {
                ds.extend(c.link_mut().build(now, up, true, None).datagrams.into_iter().map(|d| d.bytes));
            }
            for d in ds {
                let _ = writeln!(lines, "i {} {}", addr, hexs(&d));
                self.relay.on_datagram(now, addr, &d);
            }
        }
        loop {
            let pos = if self.hold_us.is_empty() {
                self.uplink.front().map_or(false, |x| x.0 <= now).then_some(0)
            } else {
                self.uplink.iter().position(|x| x.0 <= now)
            };
            let Some(pos) = pos else { break };
            let (_, i, d) = self.uplink.remove(pos).unwrap();
            if self.blocked[i] || self.drop_now() {
                continue;
            }
            let _ = writeln!(lines, "i {} {}", self.addrs[i], hexs(&d));
            self.relay.on_datagram(now, self.addrs[i], &d);
        }
        self.relay.poll(now);
        self.relay.flush(now);
        let mut out = self.relay.take_out();
        out.sort_by_key(|o| o.dst);
        for o in &out {
            let _ = writeln!(lines, "o {} {} {:016x}", o.dst, o.bytes.len(), hash64(&o.bytes));
        }
        let ev = self.relay.take_events();
        let mut evs: Vec<String> = ev.iter().map(ev_text).collect();
        evs.sort();
        for e in &evs {
            let _ = writeln!(lines, "e {}", e);
        }
        self.relay_events.extend(ev);
        if !lines.is_empty() {
            let _ = writeln!(self.t, "S {}", now);
            self.t.push_str(&lines);
        }
        for o in out {
            if let Some(k) = self.spects.iter().position(|x| x.1 == o.dst) {
                if let Some(c) = self.spects[k].0.as_mut() {
                    c.on_datagram(now, &o.bytes);
                }
                continue;
            }
            let Some(i) = self.addrs.iter().position(|a| *a == o.dst) else {
                continue;
            };
            if self.blocked[i] || self.down_blocked.get(i).copied().unwrap_or(false) || self.drop_now() {
                continue;
            }
            if let Some(c) = self.clients[i].as_mut() {
                c.on_datagram(now, &o.bytes);
                let ev = c.take_events();
                self.events[i].extend(ev);
            }
        }
    }

    fn run(&mut self, us: u64) {
        let end = self.now + us;
        while self.now < end {
            self.step();
            self.now += 1_000;
        }
    }

    fn c(&mut self, i: usize) -> &mut Client {
        self.clients[i].as_mut().unwrap()
    }

    fn take(&mut self, i: usize) -> Vec<ClientEvent> {
        std::mem::take(&mut self.events[i])
    }

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        self.take(i)
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }

    fn take_relay_events(&mut self) -> Vec<RelayEvent> {
        std::mem::take(&mut self.relay_events)
    }

    /// The automatic-L explanation now (a W line in the middle of the transcript).
    fn why(&mut self) {
        let _ = writeln!(self.t, "W {}", self.relay.counters.auto_l_why);
    }

    /// The IO shell's background-L poll after the last step run: take_l_jobs (J and j lines).
    fn l_jobs(&mut self) -> Vec<LJob> {
        let now = self.now - 1_000;
        let jobs = self.relay.take_l_jobs(now);
        let _ = writeln!(self.t, "J {} {}", now, jobs.len());
        for j in &jobs {
            let rows: usize = j.input.series.iter().map(|s| s.len()).sum();
            let mi: Vec<String> =
                j.input.members.iter().map(|(s, a, u, sp)| format!("{}:{}:{}:{}", s, a, u, sp.to_bits())).collect();
            let _ = writeln!(
                self.t,
                "j {} {} {} {} {} {} {} {} {} {}",
                j.room,
                j.at_us,
                rows,
                j.min,
                j.max,
                j.replay_rows_max,
                crate::autol_vec::series_hash(&j.input.series),
                crate::autol_vec::f64s_hash(&j.input.all_rtt),
                j.input.span_ok as u8,
                if mi.is_empty() { "-".to_string() } else { mi.join(",") }
            );
        }
        jobs
    }

    /// The worker's answer to a job (A line): Rust's compute_l_explained_max of the job's input.
    fn l_answer(&mut self, j: &LJob) -> u32 {
        let (l, why) = compute_l_explained_max(&j.input, j.min, j.max, j.replay_rows_max);
        let _ = writeln!(self.t, "A {} {} {} {}", j.room, l, j.at_us, why);
        self.relay.set_l_result_why(j.room, l, j.at_us, 1.0, why);
        l
    }

    /// A second room `name` with `n` stations (slot 0 parent) at the next client indices; established after 50 ms.
    fn add_room(&mut self, name: &str, n: usize, sid0: u64) -> (u32, Vec<usize>) {
        let now = self.now;
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, name, s), s, if s == 0 { 0 } else { 1 })).collect();
        let id = self.open(now, name, &members, 600_000_000, true, None);
        let first = self.clients.len();
        for s in 0..n as u8 {
            let i = self.clients.len();
            self.clients.push(Some(client_t(Ticket::dev(SECRET, name, s), s, sid0 + s as u64, 10)));
            self.addrs.push(addr(i, 0));
            self.events.push(Vec::new());
            self.blocked.push(false);
        }
        self.run(50_000);
        let idx: Vec<usize> = (first..first + n).collect();
        for &i in &idx {
            assert!(self.c(i).is_established());
        }
        (id, idx)
    }

    /// start_parent for the parent at client index `i`.
    fn start_parent_at(&mut self, i: usize, bss: u32) {
        let st = ParentState {
            bss_epoch: bss,
            state: parent_state::STARTED,
            entry_open: true,
            max_entry: 7,
            parent_max: 512,
            child_max: 48,
            mac: [0; 6],
        };
        self.c(i).send_r(&Record::ParentState(st), true);
        self.run(5_000);
    }

    /// `frames` frames of the stations `live`, one every `period_us` (keeps them alive and builds L history).
    fn alive(&mut self, live: &[usize], frames: usize, period_us: u64) {
        for _ in 0..frames {
            for &i in live {
                self.c(i).frame();
            }
            self.run(period_us);
        }
    }

    fn start_parent(&mut self, bss: u32) {
        let st = ParentState {
            bss_epoch: bss,
            state: parent_state::STARTED,
            entry_open: true,
            max_entry: 7,
            parent_max: 512,
            child_max: 48,
            mac: [0; 6],
        };
        self.c(0).send_r(&Record::ParentState(st), true);
        self.run(5_000);
    }

    fn assoc_req(&mut self, i: usize, bss: u32, req_id: u16) {
        let a = AssocReq { bss_epoch: bss, assoc_epoch: 0, req_id, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 0, i as u8], ssid: [0; SSID_LEN] };
        self.c(i).send_r(&Record::AssocReq(a), true);
    }

    /// Parent answers every pending ASSOC_REQ with OK (aid = lowest free).
    fn parent_accept_all(&mut self, used: &mut Vec<u8>) -> Vec<AssocResp> {
        let reqs: Vec<AssocReq> = self
            .r_records(0)
            .into_iter()
            .filter_map(|r| match r {
                Record::AssocReq(a) => Some(a),
                _ => None,
            })
            .collect();
        let mut out = Vec::new();
        for a in reqs {
            let aid = (1..=7u8).find(|x| !used.contains(x)).unwrap();
            used.push(aid);
            let resp = AssocResp {
                bss_epoch: a.bss_epoch,
                assoc_epoch: a.assoc_epoch,
                req_id: a.req_id,
                child_slot: a.child_slot,
                result: assoc_result::OK,
                aid,
                parent_max: 512,
                child_max: 48,
            };
            self.c(0).send_r(&Record::AssocResp(resp.clone()), true);
            out.push(resp);
        }
        self.run(5_000);
        out
    }

    fn assoc_ok(&mut self, i: usize) -> Option<AssocResp> {
        self.r_records(i).into_iter().find_map(|r| match r {
            Record::AssocResp(a) if a.result == assoc_result::OK => Some(a),
            _ => None,
        })
    }

    /// The final state: counters, the auto-L explanation, room and session snapshots.
    fn finish(mut self) -> String {
        let c = serde_json::to_value(&self.relay.counters).expect("counters json");
        let mut kv: Vec<String> = Vec::new();
        if let serde_json::Value::Object(m) = &c {
            for (k, v) in m {
                match (k.as_str(), v) {
                    ("l_adapt" | "tick" | "auto_l_ms_last" | "auto_l_why", _) => {}
                    ("party" | "hostmig" | "mem" | "late_fill", serde_json::Value::Object(sub)) => {
                        for (k2, v2) in sub {
                            kv.push(format!("{}.{}={}", k, k2, v2));
                        }
                    }
                    (_, v) => kv.push(format!("{}={}", k, v)),
                }
            }
        }
        kv.sort();
        let _ = writeln!(self.t, "K {}", kv.join(" "));
        // 3.5 LANSRV-PAR: the spectator lane's counters (relay_spect.rs SpectCounters; only when the store ran)
        if !self.relay.spect_counters().is_zero() {
            let c = serde_json::to_value(self.relay.spect_counters()).expect("spect counters json");
            let mut kv: Vec<String> = Vec::new();
            if let serde_json::Value::Object(m) = &c {
                for (k, v) in m {
                    kv.push(format!("{}={}", k, v));
                }
            }
            kv.sort();
            let _ = writeln!(self.t, "KS {}", kv.join(" "));
        }
        // 3.6 DURUM-LANSRV: the seed counters (relay_seed.rs SeedCounters; only with seed on), refused as refused.<code>
        if self.cfg_seed {
            let c = serde_json::to_value(self.relay.seed_counters()).expect("seed counters json");
            let mut kv: Vec<String> = Vec::new();
            if let serde_json::Value::Object(m) = &c {
                for (k, v) in m {
                    match v {
                        serde_json::Value::Object(sub) => {
                            for (k2, v2) in sub {
                                kv.push(format!("{}.{}={}", k, k2, v2));
                            }
                        }
                        _ => kv.push(format!("{}={}", k, v)),
                    }
                }
            }
            kv.sort();
            let _ = writeln!(self.t, "KD {}", kv.join(" "));
        }
        let _ = writeln!(self.t, "W {}", self.relay.counters.auto_l_why);
        let snap = self.relay.snapshot();
        for r in &snap.per_room {
            let hs = match &r.host_statue {
                None => "-".to_string(),
                Some(h) => format!(
                    "{}/{}/{:02x}/{}/{}/{}/{}/{}",
                    h.slot,
                    h.why,
                    h.flag2,
                    h.lead.map_or("-".to_string(), |x| x.to_string()),
                    h.round,
                    h.flags,
                    h.phantom_rounds,
                    h.since_us
                ),
            };
            let st = r.ds_stats.as_ref().map_or("-".to_string(), |s| {
                format!(
                    "{}/{}/{}/{}/{}/{}/{}/{}",
                    s.sets_composed, s.statues, s.statue_records, s.party_records, s.late_joins, s.host_statues, s.host_statue_records, s.host_lead_changes
                )
            });
            let party: Vec<String> = r
                .party
                .iter()
                .map(|p| format!("{}:{}:{}:{}:{}", p.slot, p.owner_slot, p.state, p.aid.map_or("-".to_string(), |a| a.to_string()), p.mb_done as u8))
                .collect();
            let _ = writeln!(
                self.t,
                "R room={} name={} sessions={} bss={} associated={} ds={} l={} newest={} halted={} k1={:#x} k1_slots={:?} hostmig={} hs={} stats={} party={}",
                r.room,
                r.name,
                r.sessions,
                r.bss_epoch,
                r.associated,
                r.ds_epoch.map_or("-".to_string(), |x| x.to_string()),
                r.ds_l.map_or("-".to_string(), |x| x.to_string()),
                r.ds_newest.map_or("-".to_string(), |x| x.to_string()),
                r.ds_halted as u8,
                r.k1_statues,
                r.k1_statue_slots,
                r.hostmig as u8,
                hs,
                st,
                if party.is_empty() { "-".to_string() } else { party.join(",") }
            );
        }
        for s in &snap.per_session {
            let _ = writeln!(
                self.t,
                "Q room={} slot={} role={} id={} addr={} validated={} srtt={} backlog={}",
                s.room, s.slot, s.role, s.session_id, s.addr, s.validated as u8, s.srtt_us, s.r_backlog
            );
        }
        let _ = writeln!(self.t, "end");
        self.t
    }
}

fn associate(net: &mut Net, kids: &[usize], bss: u32, used: &mut Vec<u8>) -> Vec<(u8, u32)> {
    for &k in kids {
        net.assoc_req(k, bss, 1);
    }
    net.run(5_000);
    net.parent_accept_all(used);
    kids.iter()
        .map(|&k| {
            let a = net.assoc_ok(k).expect("assoc ok");
            (a.aid, a.assoc_epoch)
        })
        .collect()
}

fn base_cfg() -> RelayConfig {
    let mut c = RelayConfig::lan();
    c.strict = false;
    c.l_policy = LPolicy::Fixed(3);
    c
}

fn ds_open(net: &mut Net, epoch: u32, bss: u32, bitmap: u16) {
    let d = DsOpen { ds_epoch: epoch, bss_epoch: bss, port: 15, aid: 0, aid_bitmap: bitmap, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
    net.c(0).send_r(&Record::DsOpen(d), true);
    net.run(10_000);
}

fn parent_round(net: &mut Net, bss: u32, round: u32) {
    let rd = WmRound { bss_epoch: bss, assoc_epoch: 0, round, flags: 0, pkts: vec![] };
    assert!(net.c(0).send_r(&Record::WmRound(rd), false));
}

fn parent_reset(net: &mut Net, bss: u32) {
    let reset = ParentState { bss_epoch: bss, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(reset), true);
}

fn k1_rec(aid: u8, i: u64) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[8] = aid + 1;
    v[0x0A] = if aid == 0 && i % 7 == 0 { 0x0B } else { 0x09 };
    v[0x0B] = if aid == 0 { 0x07 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
    if v[0x0A] & 2 != 0 {
        for k in 0..16 {
            v[0x10 + k] = 0xC0 + k as u8;
        }
    }
    v
}

/// One frame of the live stations: take a set, push the next input (flag2 on the parent), frame().
fn hm_frame(net: &mut Net, live: &[usize], aids: &[u8], flag2: u8) {
    for (k, &i) in live.iter().enumerate() {
        if net.c(i).ds_take_set().is_some() {
            if let Some(ds) = net.c(i).ds.as_ref() {
                let n = ds.next_input();
                let mut rec = k1_rec(aids[k], n);
                if aids[k] == 0 {
                    rec[0x0B] = flag2;
                }
                net.c(i).ds_push_input(rec);
            }
        }
        net.c(i).frame();
    }
    net.run(17_000);
}

/// relay_scenarios.rs hm_net: K1 and hostmig on (min live 2), t_drop 1 s, K1/host drop 0.7 s, beacons every
/// 100 ms; the parent sends a beacon and rounds 100..102 before the match.
fn hm_cfg(f: impl FnOnce(&mut RelayConfig)) -> RelayConfig {
    let mut cfg = base_cfg();
    cfg.k1_statue = true;
    cfg.host_statue = true;
    cfg.host_statue_min_live = 2;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    cfg.beacon_push_us = 100_000;
    f(&mut cfg);
    cfg
}

fn hm_net(name: &str, n: usize, cfg: RelayConfig, hostmig: Option<bool>) -> (Net, Vec<u8>, Vec<u32>) {
    let mut net = Net::new_room(name, n, cfg, hostmig);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    let bitmap = ((1u32 << n) - 1) as u16;
    ds_open(&mut net, 1, 1, bitmap);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let aes: Vec<u32> = std::iter::once(0).chain(ids.iter().map(|x| x.1)).collect();
    for i in 0..n {
        let _ = net.take(i);
    }
    (net, aids, aes)
}

/// The children answer every round they got (WM_REPLY, empty).
fn kids_reply(net: &mut Net, kids: &[usize], aids: &[u8], aes: &[u32], bss: u32) {
    for &k in kids {
        let rounds: Vec<WmRound> = net.r_records(k).into_iter().filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None }).collect();
        for x in rounds {
            let rep = WmReply { bss_epoch: bss, assoc_epoch: aes[k], round: x.round, aid: aids[k], pkts: vec![] };
            net.c(k).send_r(&Record::WmReply(rep), false);
        }
    }
}

// ------------------------------------------------------------------ scenarios

/// HELLO/WELCOME and the session rules: path validation, a stale HELLO, a runner restart (Replaced), BUILD_MISMATCH,
/// an unknown ticket, an expired ticket (REJECT EXPIRED), rebinding, echo, BYE, a closed room's late HELLO.
fn sc_hello() -> String {
    let mut net = Net::new("hello", 3, base_cfg());
    net.start_parent(1);
    // keep everybody alive while things happen (one frame per 17 ms)
    let alive = |net: &mut Net, live: &[usize], frames: usize| {
        for _ in 0..frames {
            for &i in live {
                net.c(i).frame();
            }
            net.run(17_000);
        }
    };
    alive(&mut net, &[0, 1, 2], 3);
    // echo from slot 1
    net.c(1).send_u(&Record::Echo(Echo { nonce: 0xABCD, reply: false }));
    alive(&mut net, &[0, 1, 2], 2);
    // slot 2: an older client time is stale; then a newer one replaces the session
    net.clients[2] = Some(client(2, 0x9999, 5));
    alive(&mut net, &[0, 1, 2], 3);
    net.clients[2] = Some(client(2, 0xAAAA, 50));
    alive(&mut net, &[0, 1, 2], 4);
    // slot 1 rebinds to a new port: migration, challenge, validation
    net.addrs[1] = addr(1, 7);
    alive(&mut net, &[0, 1, 2], 20);
    // an unknown ticket (another room name) and a build mismatch on slot 2's ticket
    net.clients.push(Some(client_t(Ticket::dev(SECRET, "OTHER", 3), 3, 0x3333, 60)));
    net.addrs.push(addr(3, 0));
    net.events.push(Vec::new());
    net.blocked.push(false);
    alive(&mut net, &[0, 1, 2], 3);
    net.clients[3] = None;
    let mut bad = ClientConfig::new(Ticket::dev(SECRET, ROOM, 2), 0x7777, 99);
    bad.build_hash = *b"OTHERBLD";
    bad.mac = [0, 9, 0xBF, 0, 0, 2];
    net.clients[3] = Some(Client::new(bad));
    net.addrs[3] = addr(4, 0);
    alive(&mut net, &[0, 1, 2], 3);
    net.clients[3] = None;
    // a second room whose tickets expire after 100 ms; a HELLO after that gets REJECT EXPIRED
    let now = net.now;
    let t = Ticket::dev(SECRET, "EXP", 0);
    net.open(now, "EXP", &[(t.clone(), 0, 0)], 100_000, true, None);
    alive(&mut net, &[0, 1, 2], 8);
    net.clients[3] = Some(client_t(t, 0, 0x5151, 70));
    net.addrs[3] = addr(5, 0);
    alive(&mut net, &[0, 1, 2], 3);
    net.clients[3] = None;
    // slot 2 leaves with BYE
    net.c(2).send_u(&Record::Bye(Bye { reason: 0 }));
    alive(&mut net, &[0, 1], 3);
    net.clients[2] = None;
    alive(&mut net, &[0, 1], 3);
    // the room is closed by the lobby: BYE ROOM_CLOSED to the rest; a late HELLO finds no ticket
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(5_000);
    net.clients[2] = Some(client(2, 0xBBBB, 80));
    net.run(30_000);
    net.finish()
}

/// SEC1-15 + SEC1-12 (3.5): HELLOs that fail the tag check are charged to the ticket's own failed-tag budget (burst 20),
/// and no source address is exempt from it (SEC5-REV-3: the holder's own address is bounded too): slot 1's real client
/// reconnects (new session id, same address) after a forged flood on its ticket id and gets in once the budget refilled. A HELLO whose client
/// time is far ahead of the clock gets REJECT STALE_HELLO (and the seat stays free for the real holder).
fn sc_hello_sec() -> String {
    // SEC5-REV-1: the future-time bound is the dedicated server's (15 min); LAN has none (see sc_hello_lan_clock)
    let mut cfg = base_cfg();
    cfg.hello_future_ms = blt2_net::relay::HELLO_FUTURE_MS;
    let mut net = Net::new("hello_sec", 3, cfg);
    net.start_parent(1);
    net.run(100_000);
    let real1 = Ticket::dev(SECRET, ROOM, 1);
    let forged = Ticket { id: real1.id, secret: [0x42; 32] };
    // 30 forged HELLOs naming slot 1's ticket from 30 other addresses: 20 tag checks, then the budget holds the rest
    for k in 0..30usize {
        net.clients.push(Some(client_t(forged.clone(), 1, 0x4000 + k as u64, 7)));
        net.addrs.push(addr(10 + k, 0));
        net.events.push(Vec::new());
        net.blocked.push(false);
    }
    net.run(20_000);
    // the flood stops; slot 1's real client reconnects from its own address. SEC5-REV-3: its address is not exempt from
    // the failed-tag budget, so the first HELLO meets the empty budget and is refused before the tag check; a
    // retransmission after the budget refilled (10/s) gets in
    for i in 3..net.clients.len() {
        net.clients[i] = None;
    }
    net.clients[1] = Some(client(1, 0x9001, 500));
    net.run(200_000);
    // slot 2 sends a HELLO with a client time a century ahead: REJECT STALE_HELLO, the session stays the old one
    net.clients.push(Some(client_t(Ticket::dev(SECRET, ROOM, 2), 2, 0x9002, 9_999_999_999_999)));
    net.addrs.push(addr(2, 5));
    net.events.push(Vec::new());
    net.blocked.push(false);
    net.run(100_000);
    net.finish()
}

/// SEC5-REV-1: LAN mode (RelayConfig::lan(), hello_future_ms 0): a HELLO whose client time is a century ahead of the
/// host's clock is accepted like any other (a LAN host's own clock is often the wrong one): slot 2 connects.
fn sc_hello_lan_clock() -> String {
    let mut net = Net::new("hello_lan_clock", 3, base_cfg());
    net.start_parent(1);
    net.run(100_000);
    net.clients.push(Some(client_t(Ticket::dev(SECRET, ROOM, 2), 2, 0x9002, 9_999_999_999_999)));
    net.addrs.push(addr(2, 5));
    net.events.push(Vec::new());
    net.blocked.push(false);
    net.run(100_000);
    net.finish()
}

/// A whole room (party_relay.rs plain_room, party off): MB-like lobby rounds with replies, the children boot and
/// leave, the host ends the lobby; the match BSS with DataSharing, a K1 statue, the host's RESET (DS_CLOSE FINAL,
/// drains, DISASSOCs); then everybody says BYE (RoomEmpty).
fn sc_match() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::Fixed(2);
    cfg.k1_statue = true;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    cfg.party = false;
    let mut w = Net::new("match", 3, cfg);
    let ps = |bss: u32, state: u8, entry: bool, child_max: u16| ParentState {
        bss_epoch: bss,
        state,
        entry_open: entry,
        max_entry: 7,
        parent_max: 512,
        child_max,
        mac: [0, 9, 0xBF, 0, 1, 0],
    };
    w.c(0).send_r(&Record::ParentState(ps(1, parent_state::STARTED, true, 8)), true);
    w.c(0).send_u(&Record::Beacon(Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: pparam(true), ginfo: vec![1, 2, 3, 4] }));
    w.run(5_000);
    let mut aids = BTreeMap::new();
    for (k, i) in [1usize, 2].into_iter().enumerate() {
        let a = AssocReq { bss_epoch: 1, assoc_epoch: 0, req_id: 10 + k as u16, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 1, i as u8], ssid: [0; SSID_LEN] };
        w.c(i).send_r(&Record::AssocReq(a), true);
        w.run(4_000);
        for r in w.r_records(0) {
            if let Record::AssocReq(q) = r {
                let aid = k as u8 + 1;
                let resp = AssocResp { bss_epoch: 1, assoc_epoch: q.assoc_epoch, req_id: q.req_id, child_slot: q.child_slot, result: assoc_result::OK, aid, parent_max: 512, child_max: 8 };
                w.c(0).send_r(&Record::AssocResp(resp), true);
                aids.insert(i, (aid, q.assoc_epoch));
            }
        }
        w.run(4_000);
    }
    for n in 1..=30u32 {
        let t = if n < 10 { 1 } else if n < 20 { 3 } else { 4 };
        w.c(0).send_r(&Record::WmRound(round(1, n, 0x06, mp_frame(1, &[t, 0, 0, 0, 0, 0, 0, 0]))), false);
        w.run(3_000);
        for i in [1usize, 2] {
            let rounds: Vec<WmRound> = w.r_records(i).into_iter().filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None }).collect();
            for x in rounds {
                let (aid, ae) = aids[&i];
                let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: x.round, aid, pkts: vec![WmPacket { dest: 1, port: 0, prio: 0, data: mp_frame(1, &[10, 1, 2, 3, 4, 5, 6, 7]) }] };
                w.c(i).send_r(&Record::WmReply(rep), false);
            }
        }
        w.c(0).frame();
        w.c(1).frame();
        w.c(2).frame();
        w.run(14_000);
    }
    for i in [1usize, 2] {
        let (aid, ae) = aids[&i];
        let d = Disassoc { bss_epoch: 1, assoc_epoch: ae, aid, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
        w.c(i).send_r(&Record::Disassoc(d), true);
    }
    w.run(10_000);
    w.c(0).send_r(&Record::ParentState(ps(1, parent_state::ENDED, false, 8)), true);
    w.run(10_000);
    w.c(0).send_r(&Record::ParentState(ps(2, parent_state::STARTED, true, 48)), true);
    w.c(0).send_u(&Record::Beacon(Beacon { bss_epoch: 2, version: 1, flags: 3, pparam: pparam(false), ginfo: vec![] }));
    w.run(5_000);
    let mut aids = BTreeMap::new();
    for (k, i) in [1usize, 2].into_iter().enumerate() {
        let a = AssocReq { bss_epoch: 2, assoc_epoch: 0, req_id: 20 + k as u16, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 1, i as u8], ssid: [0; SSID_LEN] };
        w.c(i).send_r(&Record::AssocReq(a), true);
        w.run(4_000);
        for r in w.r_records(0) {
            if let Record::AssocReq(q) = r {
                let aid = k as u8 + 1;
                let resp = AssocResp { bss_epoch: 2, assoc_epoch: q.assoc_epoch, req_id: q.req_id, child_slot: q.child_slot, result: assoc_result::OK, aid, parent_max: 512, child_max: 48 };
                w.c(0).send_r(&Record::AssocResp(resp), true);
                aids.insert(i, (aid, q.assoc_epoch));
            }
        }
        w.run(4_000);
    }
    w.c(0).send_r(&Record::ParentState(ps(2, parent_state::MP_STARTED, true, 48)), true);
    let open = DsOpen { ds_epoch: 1, bss_epoch: 2, port: 15, aid: 0, aid_bitmap: 0x00FF, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
    w.c(0).send_r(&Record::DsOpen(open), true);
    w.run(10_000);
    let mut live = vec![0usize, 1, 2];
    for f in 0..90u32 {
        if f == 30 {
            w.blocked[2] = true;
            live = vec![0, 1];
        }
        w.c(0).send_r(&Record::WmRound(round(2, 100 + f, 0x06, mp_frame_seq(14, &[0, 0, 0, 0, 1, 0, 0, 0], 1 + f as u16))), false);
        for &i in &live {
            if w.c(i).ds_take_set().is_some() {
                if let Some(ds) = w.c(i).ds.as_ref() {
                    let n = ds.next_input();
                    let rec = if i == 0 { host_rec(n) } else { child_rec(i as u8, n, n) };
                    w.c(i).ds_push_input(rec);
                }
            }
            w.c(i).frame();
        }
        w.run(17_000);
        for &i in &live[1..] {
            let rounds: Vec<WmRound> = w.r_records(i).into_iter().filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None }).collect();
            for x in rounds {
                let (aid, ae) = aids[&i];
                let rep = WmReply { bss_epoch: 2, assoc_epoch: ae, round: x.round, aid, pkts: vec![] };
                w.c(i).send_r(&Record::WmReply(rep), false);
            }
        }
    }
    assert_eq!(w.relay.counters.k1_statues, 1);
    w.c(0).send_r(&Record::ParentState(ps(2, parent_state::RESET, false, 48)), true);
    for _ in 0..4 {
        for &i in &live {
            let _ = w.c(i).ds_take_set();
            w.c(i).frame();
        }
        w.run(17_000);
    }
    for &i in &live {
        w.c(i).send_u(&Record::Bye(Bye { reason: 0 }));
    }
    w.run(10_000);
    assert!(w.take_relay_events().contains(&RelayEvent::RoomEmpty(1)));
    w.finish()
}

/// K1: a silent child becomes a statue (relay_scenarios k1_silent_child_becomes_statue_and_sets_continue), its
/// rounds are answered for it, a late join into the running session, then the host's RESET removes the statue.
fn sc_k1() -> String {
    let mut cfg = base_cfg();
    cfg.k1_statue = true;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    let mut net = Net::new("k1", 4, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    let aids = [0u8, ids[0].0, ids[1].0];
    for _ in 0..20 {
        net.c(3).frame();
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    // late join of slot 3
    let ids3 = associate(&mut net, &[3], 1, &mut used);
    let aids4 = [0u8, ids[0].0, ids[1].0, ids3[0].0];
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2, 3], &aids4, 0x0F);
    }
    net.blocked[2] = true;
    for _ in 0..70 {
        hm_frame(&mut net, &[0, 1, 3], &[aids4[0], aids4[1], aids4[3]], 0x0F);
    }
    assert_eq!(net.relay.counters.k1_statues, 1);
    for r in 1..=5u32 {
        parent_round(&mut net, 1, 100 + r);
        net.c(1).frame();
        net.c(3).frame();
        net.run(3_000);
    }
    parent_reset(&mut net, 1);
    for _ in 0..6 {
        hm_frame(&mut net, &[0, 1, 3], &[aids4[0], aids4[1], aids4[3]], 0x0F);
    }
    net.finish()
}

/// F2: the silent parent becomes a host statue (synthetic rounds, the beacon kept), the lead quits (a K1 statue under
/// the host statue, the lead moves), another child quits, the last live child cannot be a statue: the native halt,
/// then the host statue ends as a parent loss (LOST, ParentLost); everybody leaves (RoomEmpty).
fn sc_hm_statue() -> String {
    let (mut net, aids, aes) = hm_net("hm_statue", 4, hm_cfg(|_| {}), None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2, 3], &aids, 0x0F);
        kids_reply(&mut net, &[1, 2, 3], &aids, &aes, 1);
    }
    net.blocked[0] = true;
    for _ in 0..50 {
        hm_frame(&mut net, &[1, 2, 3], &aids[1..], 0x0F);
        kids_reply(&mut net, &[1, 2, 3], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[1], aid: aids[1], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(3_000);
    for _ in 0..30 {
        hm_frame(&mut net, &[2, 3], &aids[2..], 0x0F);
        kids_reply(&mut net, &[2, 3], &aids, &aes, 1);
    }
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[2], aid: aids[2], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    for _ in 0..10 {
        hm_frame(&mut net, &[3], &aids[3..], 0x0F);
        net.c(1).frame();
        net.c(2).frame();
    }
    assert_eq!(net.relay.counters.k1_statues, 2);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[3], aid: aids[3], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(3).send_r(&Record::Disassoc(dis), true);
    net.run(10_000);
    assert_eq!(net.relay.counters.hostmig.ended, 1);
    for i in 1..4 {
        net.c(i).send_u(&Record::Bye(Bye { reason: 0 }));
    }
    net.run(10_000);
    assert!(net.take_relay_events().contains(&RelayEvent::RoomEmpty(1)));
    net.finish()
}

/// HM-E4 / plan finding 1: a RESET with DataSharing open (the in-game Quit) stays native (DS_CLOSE FINAL, drains,
/// DISASSOC, no statue); an ENDED after the RESET is native too.
fn sc_hm_reset() -> String {
    let (mut net, aids, _) = hm_net("hm_reset", 3, hm_cfg(|_| {}), None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    parent_reset(&mut net, 1);
    for _ in 0..3 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    let end = ParentState { bss_epoch: 1, state: parent_state::ENDED, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(end), true);
    for _ in 0..3 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    net.finish()
}

/// Plan finding 1: an ENDED that arrives with DataSharing open (no RESET before it) is the parent's drop: a host
/// statue (why "left"); the parent stays silent; synthetic rounds go on.
fn sc_hm_ended() -> String {
    let (mut net, aids, aes) = hm_net("hm_ended", 3, hm_cfg(|_| {}), None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    let end = ParentState { bss_epoch: 1, state: parent_state::ENDED, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(end), true);
    net.run(3_000);
    assert_eq!(net.relay.counters.hostmig.ended_ds_open, 1);
    net.blocked[0] = true;
    for _ in 0..30 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    net.finish()
}

/// The same ENDED in a 2-station room: the statue is refused (min live 2), the native path (ENDED forwarded,
/// DISASSOC, DS_CLOSE FINAL).
fn sc_hm_ended2() -> String {
    let (mut net, aids, _) = hm_net("hm_ended2", 2, hm_cfg(|_| {}), None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
    }
    let end = ParentState { bss_epoch: 1, state: parent_state::ENDED, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(end), true);
    for _ in 0..4 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    net.finish()
}

/// F2: the old host's runner comes back on its ticket after the statue: REJECT ROOM_CLOSED (never rebinds into the
/// statue's seat); an ASSOC_REQ under the statue is refused at once.
fn sc_hm_retired() -> String {
    let (mut net, aids, aes) = hm_net("hm_retired", 3, hm_cfg(|_| {}), None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    net.blocked[0] = true;
    for _ in 0..50 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    net.blocked[0] = false;
    net.clients[0] = Some(client(0, 0x9000, 500));
    net.addrs[0] = addr(0, 5);
    for _ in 0..3 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert!(net.relay.counters.hostmig.hello_retired >= 1);
    net.clients[0] = None;
    net.assoc_req(1, 1, 77);
    for _ in 0..3 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
    }
    assert_eq!(net.relay.counters.hostmig.assoc_refused, 1);
    net.finish()
}

/// HM: the parent lost before DataSharing opens takes today's path at T_drop (PARENT_STATE LOST); ParentLost.
fn sc_hm_before_ds() -> String {
    let cfg = hm_cfg(|c| c.beacon_push_us = 1_000_000);
    let mut net = Net::new("hm_before_ds", 3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1, 2], 1, &mut used);
    net.blocked[0] = true;
    for _ in 0..70 {
        net.c(1).frame();
        net.c(2).frame();
        net.run(17_000);
    }
    assert_eq!(net.relay.counters.hostmig.refused, 1);
    net.finish()
}

/// Flag on, room without hostmig (the lobby's per-room switch off): the host's loss in the match is native at
/// T_drop (DS halt, LOST), byte for byte the relay before stage 2; then a child quits.
fn sc_hm_off() -> String {
    let (mut net, aids, _) = hm_net("hm_off", 3, hm_cfg(|_| {}), Some(false));
    for _ in 0..20 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    parent_round(&mut net, 1, 50);
    for _ in 0..5 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    net.blocked[0] = true;
    for _ in 0..80 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
    }
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: 1, aid: 1, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    for _ in 0..20 {
        hm_frame(&mut net, &[2], &aids[2..], 0x07);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    net.finish()
}

/// A lossy wire (generator-side: 12 % of the datagrams in each direction, 3 ms uplink delay): R-lane
/// retransmissions, set resends (timer, echo, overdue), redundancy and fill, gap and arrival kicks.
fn sc_lossy() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::Fixed(4);
    let mut net = Net::new("lossy", 3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    let aids = [0u8, ids[0].0, ids[1].0];
    let aes = [0u32, ids[0].1, ids[1].1];
    ds_open(&mut net, 1, 1, 0x0007);
    net.loss = Some((0.12, Rng::new(77)));
    net.up_delay_us = 3_000;
    for f in 0..150u32 {
        parent_round(&mut net, 1, 200 + f);
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
        if f == 60 {
            // a 9-frame silence of the downlink to slot 1 (the uplink stays): fill / kick territory
            for _ in 0..9 {
                net.blocked[1] = true;
                hm_frame(&mut net, &[0, 2], &[aids[0], aids[2]], 0x07);
            }
            net.blocked[1] = false;
        }
    }
    net.loss = None;
    for _ in 0..20 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    net.finish()
}

/// Automatic L at DS_OPEN (the default policy, session rule, first-game step): 6.8 s of lobby history with a 6 ms
/// uplink delay (the replay rule), a second game in the same lobby room (match 2 of the session).
fn sc_auto_l() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::default_policy();
    let mut net = Net::new("auto_l", 3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    net.up_delay_us = 6_000;
    for _ in 0..400 {
        for i in 0..3 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x0007);
    let aids = [0u8, ids[0].0, ids[1].0];
    for _ in 0..30 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    parent_reset(&mut net, 1);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    // the next game: a new BSS, associate again, a second DS_OPEN
    // the broker's helpers expect a prompt uplink: no delay while associating (the queued datagrams drain first)
    net.up_delay_us = 0;
    net.run(10_000);
    net.start_parent(2);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 2, &mut used);
    net.up_delay_us = 6_000;
    // ds_epoch counts on in the parent's session (only a lost parent restarts it)
    ds_open(&mut net, 2, 2, 0x0007);
    let aids = [0u8, ids[0].0, ids[1].0];
    for _ in 0..20 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    net.finish()
}

/// v3.1 L9: the first game's spike filter at a real DS_OPEN (relay.rs choose_l / session_rule / l_input with
/// `spike`): a 7-s lobby on a 20-29 ms uplink with one 84-ms hold (4 frames held, released together); the relay
/// pushes STATS every 16 ms so every datagram carries a fresh echo (as the in-game lobby's MP traffic does). The
/// first DS_OPEN leaves the hold out of both rules (W line), the next game's DS_OPEN does not (match 2).
fn sc_auto_l_spike() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::auto(9);
    cfg.stats_push_us = 16_000;
    let mut net = Net::new("auto_l_spike", 2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    for f in 0..412usize {
        net.up_delay_us = if (200..204).contains(&f) { 84_000 } else { 20_000 + ((f * 7) % 10) as u64 * 1_000 };
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 20_000;
    ds_open(&mut net, 1, 1, 0x0003);
    net.why();
    let aids = [0u8, ids[0].0];
    for _ in 0..20 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
    }
    parent_reset(&mut net, 1);
    net.up_delay_us = 0;
    net.run(30_000);
    net.start_parent(2);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 2, &mut used);
    net.up_delay_us = 20_000;
    ds_open(&mut net, 2, 2, 0x0003);
    net.why();
    let aids = [0u8, ids[0].0];
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
    }
    net.finish()
}

// ------------------------------------------------------------------ 3.5 LANSRV-OZET: the slow-player mark and the match summary

/// The scenario's own expectations: a failure panics, except while LANSRV_GEN_DEBUG looks at a scenario being tuned.
macro_rules! chk {
    ($($t:tt)*) => {
        if std::env::var("LANSRV_GEN_DEBUG").is_err() {
            assert!($($t)*);
        }
    };
}
macro_rules! chk_eq {
    ($($t:tt)*) => {
        if std::env::var("LANSRV_GEN_DEBUG").is_err() {
            assert_eq!($($t)*);
        }
    };
}

/// An automatic-L relay (the summary needs a ceiling) with the slow-player mark and the match summary on or off.
fn slow_cfg(mark: bool, summary: bool) -> RelayConfig {
    let mut c = base_cfg();
    c.l_policy = LPolicy::default_policy();
    c.stats_push_us = 16_000;
    c.slow_mark = mark;
    c.match_summary = summary;
    c
}

/// A room of `n` stations: a 3.4-s lobby on a 6-ms uplink (the sessions' round-trip history), the DS_OPEN, then
/// `secs` seconds of lockstep frames in which `hold(t_ms, station)` is the release grid of a station's uplink (us), and
/// the parent's RESET: the session closes (the summary, the marks go to zero). Returns the transcript and the events.
fn slow_run(name: &str, n: usize, cfg: RelayConfig, secs: u64, hold: impl Fn(u64, usize) -> u64) -> (String, Vec<RelayEvent>) {
    let mut net = Net::new(name, n, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    net.up_delay_us = 6_000;
    for _ in 0..200 {
        for i in 0..n {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    let bitmap = ((1u32 << n) - 1) as u16;
    ds_open(&mut net, 1, 1, bitmap);
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let live: Vec<usize> = (0..n).collect();
    net.hold_us = vec![0; n];
    let t0 = net.now;
    while net.now - t0 < secs * 1_000_000 {
        let t_ms = (net.now - t0) / 1_000;
        for i in 0..n {
            net.hold_us[i] = hold(t_ms, i);
        }
        let before = net.relay.counters.ds_sets_composed;
        hm_frame(&mut net, &live, &aids, bitmap as u8);
        if std::env::var("LANSRV_GEN_DEBUG").is_ok() && t_ms >= 5_000 && t_ms < 6_000 {
            eprintln!("DEBUG t={} composed+{}", t_ms, net.relay.counters.ds_sets_composed - before);
        }
    }
    parent_reset(&mut net, 1);
    net.hold_us = vec![0; n];
    for _ in 0..10 {
        hm_frame(&mut net, &live, &aids, bitmap as u8);
    }
    let evs = net.relay_events.clone();
    if std::env::var("LANSRV_GEN_DEBUG").is_ok() {
        for e in evs.iter().filter(|e| matches!(e, RelayEvent::SlowMark { .. } | RelayEvent::MatchLcap { .. })) {
            eprintln!("DEBUG {} {}", name, ev_text(e));
        }
        eprintln!("DEBUG {} sets {:?} tick {}", name, net.relay.counters.ds_sets_composed, serde_json::to_string(&net.relay.counters.tick).unwrap());
    }
    (net.finish(), evs)
}

fn marks_of(evs: &[RelayEvent]) -> Vec<[u8; 8]> {
    evs.iter().filter_map(|e| if let RelayEvent::SlowMark { marks, .. } = e { Some(*marks) } else { None }).collect()
}

fn summary_of(evs: &[RelayEvent]) -> Vec<&RelayEvent> {
    evs.iter().filter(|e| matches!(e, RelayEvent::MatchLcap { .. })).collect()
}

/// A calm room (nobody late) on a server's defaults (summary on, mark off): the summary says "none", no mark event.
fn sc_slow_calm() -> String {
    let (t, evs) = slow_run("slow_calm", 2, slow_cfg(false, true), 32, |_, _| 0);
    chk!(marks_of(&evs).is_empty(), "a calm room marks nobody: {:?}", marks_of(&evs));
    let sm = summary_of(&evs);
    chk_eq!(sm.len(), 1);
    if let RelayEvent::MatchLcap { sum, .. } = sm[0] {
        chk_eq!(sum.cause, "none");
    }
    t
}

/// A station whose link holds its frames and gives them back every 100 ms, all match long (more than L covers): the
/// room waits for it in bursts, the mark goes 1 -> 2 on that station only, and the summary names the cause; the marks go
/// to zero when the session ends.
fn sc_slow_steady() -> String {
    let (t, evs) = slow_run("slow_steady", 3, slow_cfg(true, true), 32, |_, i| if i == 2 { 100_000 } else { 0 });
    let m = marks_of(&evs);
    chk!(m.iter().any(|x| x[2] == 2) && m.iter().all(|x| x[0] == 0 && x[1] == 0), "{:?}", m);
    chk_eq!(*m.last().unwrap(), [0u8; 8], "the marks go to zero at the end");
    chk_eq!(summary_of(&evs).len(), 1);
    t
}

/// A spiky station (the 6 Nov case): 2 s of every 6 s its link holds its frames for 150 ms; a mark that rises and falls.
fn sc_slow_spiky() -> String {
    let (t, evs) = slow_run("slow_spiky", 2, slow_cfg(true, true), 56, |t_ms, i| {
        if i == 1 && t_ms < 21_000 && (t_ms / 1000) % 6 < 2 {
            150_000   // a release every 150 ms
        } else {
            0
        }
    });
    let m = marks_of(&evs);
    chk!(m.iter().any(|x| x[1] > 0), "{:?}", m);
    chk!(m.len() >= 3, "a mark that rises and falls: {:?}", m);
    chk_eq!(summary_of(&evs).len(), 1);
    t
}

// ------------------------------------------------------------------ 3.6 C-LAN-GEC: B15 late fill (latefill.rs)

/// A counter of the transcript's K line (0 when absent).
fn k_of(t: &str, key: &str) -> u64 {
    let Some(k) = t.lines().find(|l| l.starts_with("K ")) else { return 0 };
    k.split(' ').find_map(|x| x.strip_prefix(key).and_then(|v| v.strip_prefix('='))).map_or(0, |v| v.parse().unwrap_or(0))
}

/// slow_run with the parent's records idle when `busy` is false (k1_rec's every-7th message bit cleared: a busy set is
/// never filled, so a stall behind one waits for the stalled station whatever the cap).
fn late_run(name: &str, n: usize, cfg: RelayConfig, secs: u64, busy: bool, hold: impl Fn(u64, usize) -> u64) -> String {
    let mut net = Net::new(name, n, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    net.up_delay_us = 6_000;
    for _ in 0..200 {
        for i in 0..n {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    let bitmap = ((1u32 << n) - 1) as u16;
    ds_open(&mut net, 1, 1, bitmap);
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    net.hold_us = vec![0; n];
    let t0 = net.now;
    let frame = |net: &mut Net| {
        for k in 0..n {
            if net.c(k).ds_take_set().is_some() {
                if let Some(ds) = net.c(k).ds.as_ref() {
                    let i = ds.next_input();
                    let mut rec = k1_rec(aids[k], i);
                    if aids[k] == 0 {
                        rec[0x0B] = bitmap as u8;
                        if !busy {
                            rec[0x0A] &= !0x02;
                        }
                    }
                    net.c(k).ds_push_input(rec);
                }
            }
            net.c(k).frame();
        }
        net.run(17_000);
    };
    while net.now - t0 < secs * 1_000_000 {
        let t_ms = (net.now - t0) / 1_000;
        for i in 0..n {
            net.hold_us[i] = hold(t_ms, i);
        }
        frame(&mut net);
    }
    parent_reset(&mut net, 1);
    net.hold_us = vec![0; n];
    for _ in 0..10 {
        frame(&mut net);
    }
    net.finish()
}

/// slow_cfg with late fill on (`--late-fill on`, default margin and rtt k) and staleness cap `stale`.
fn late_cfg(mark: bool, summary: bool, stale: u64) -> RelayConfig {
    let mut c = slow_cfg(mark, summary);
    c.late_fill = true;
    c.late_stale = stale;
    c
}

/// A station whose link holds its frames and gives them back every 100 ms (more than L covers), all match long: the
/// relay closes its sets at their deadlines with substitutes, its real inputs arrive late (the ack waits for them),
/// the slow-player mark counts the substitutes, the summary says late fill was on.
fn sc_late_fill() -> String {
    let (t, evs) = slow_run("late_fill", 3, late_cfg(true, true, 30), 34, |_, i| if i == 2 { 100_000 } else { 0 });
    let sm = summary_of(&evs);
    chk_eq!(sm.len(), 1);
    if let RelayEvent::MatchLcap { sum, .. } = sm[0] {
        chk!(sum.late_fill, "the summary says late fill was on");
    }
    chk!(k_of(&t, "late_fill.substituted") > 0 && k_of(&t, "late_fill.late_inputs") > 0, "late fill acted");
    t
}

/// 3.7 Y-LANESIT (LAN-KARAR296, H-403): sc_late_fill's room on ruling 296's settings, as the live unit, the desktop LAN
/// child and the device-hosted room run it (`--slow-mark-subst 60,300 --late-stale 60`): a station late on a 100-ms grid
/// for the whole match, then a 0.6-s silence (within the cap of 60 sets: substitutes, no wait). The substitutes are
/// counted against 60 / 300 per window.
fn sc_late_296() -> String {
    let mut c = late_cfg(true, true, 60);
    c.slow_mark_subst = (60, 300);
    let (t, evs) = slow_run("late_296", 3, c, 34, |t_ms, i| match (i, t_ms) {
        (2, 20_000..=20_600) => 600_000,
        (2, _) => 100_000,
        _ => 0,
    });
    chk_eq!(summary_of(&evs).len(), 1);
    chk!(k_of(&t, "late_fill.substituted") > 0 && k_of(&t, "late_fill.late_inputs") > 0, "late fill acted");
    t
}

/// 3.7 N-GECIKME: the first game of a late-fill lobby room (relay.rs first_steady): a 7-s lobby on `lobby(frame)`'s uplink,
/// the DS_OPEN and its W line, a short game; then the next game's DS_OPEN (match 2: no first-game rule).
fn first_run(name: &str, lobby: impl Fn(usize) -> u64) -> String {
    let mut cfg = late_cfg(false, false, 60);
    cfg.l_policy = LPolicy::auto(9);
    let mut net = Net::new(name, 2, cfg);
    let mut used;
    for game in 1..=2u32 {
        net.up_delay_us = 0;
        net.run(30_000);
        net.start_parent(game);
        used = vec![];
        let ids = associate(&mut net, &[1], game, &mut used);
        for f in 0..412usize {
            net.up_delay_us = lobby(f);
            for i in 0..2 {
                net.c(i).frame();
            }
            net.run(17_000);
        }
        ds_open(&mut net, game, game, 0x0003);
        net.why();
        let aids = [0u8, ids[0].0];
        for _ in 0..20 {
            hm_frame(&mut net, &[0, 1], &aids, 0x03);
        }
        parent_reset(&mut net, game);
    }
    net.finish()
}

/// The W lines of a transcript.
fn whys(t: &str) -> Vec<&str> {
    t.lines().filter(|l| l.starts_with("W ") && l.len() > 2).collect()
}

/// A steady 28-30-ms lobby: the first game takes the rule's own L, no step more.
fn sc_first_steady() -> String {
    let t = first_run("first_steady", |f| 28_000 + (f % 3) as u64 * 1_000);
    let w = whys(&t);
    chk!(w.len() == 2 && w[0].contains("first game, steady links: L=3") && !w[1].contains("first game"), "{:?}", w);
    t
}

/// An uneven lobby (every 9th frame 14 ms later): the first game keeps the step.
fn sc_first_uneven() -> String {
    let t = first_run("first_uneven", |f| if f % 9 == 0 { 42_000 } else { 28_000 });
    let w = whys(&t);
    chk!(w.len() == 2 && w[0].contains("first game +1") && !w[1].contains("first game"), "{:?}", w);
    t
}

/// 3.7 N-GECIKME (slowmark.rs shown) on ruling 296's settings: the guest is late on a 100-ms grid for 11 s, then the host for
/// 11 s: first the guest alone is shown, then both would be marked at once and nobody is; when the guest's mark has run out,
/// the host's is shown alone.
fn sc_late_both() -> String {
    let mut c = late_cfg(true, true, 60);
    c.slow_mark_subst = (60, 300);
    let (t, evs) = slow_run("late_both", 2, c, 52, |t_ms, i| if (i == 1 && t_ms < 11_000) || (i == 0 && (11_000..22_000).contains(&t_ms)) { 100_000 } else { 0 });
    let m: Vec<[bool; 2]> = marks_of(&evs).iter().map(|x| [x[0] > 0, x[1] > 0]).collect();
    chk_eq!(m, vec![[false, true], [false, false], [true, false], [false, false]]);
    t
}

/// A station that stalls behind an idle parent: up to 3 s of silence once (past the ring guard with the cap at its
/// maximum: the sets wait), later 150-ms bursts (substitutes again); no mark, no summary.
fn sc_late_stall() -> String {
    let t = late_run("late_stall", 2, late_cfg(false, false, 60), 14, false, |t_ms, i| {
        if i != 1 {
            0
        } else if (3_000..6_000).contains(&t_ms) {
            3_000_000
        } else if (8_000..11_000).contains(&t_ms) {
            150_000
        } else {
            0
        }
    });
    chk!(k_of(&t, "late_fill.waits_stale") > 0, "the stall made a set wait");
    chk!(k_of(&t, "late_fill.substituted") > 0, "late fill acted");
    t
}

/// Two stations late in turn on a fixed L (no automatic L, no mark, no summary): one on a 40-ms grid for 4 s, then the
/// other on a 70-ms grid, with the parent's busy records (every 7th: those sets wait, set_busy); then an idle parent
/// and a 0.5-s silence of station 2 past a staleness cap of 8 (the sets wait: stale).
fn sc_late_two() -> String {
    let mut c = base_cfg();
    c.late_fill = true;
    c.late_stale = 8;
    let hold = |t_ms: u64, i: usize| match (i, t_ms) {
        (1, 2_000..=6_000) => 40_000,
        (2, 6_001..=10_000) => 70_000,
        _ => 0,
    };
    let t = slow_run("late_two", 3, c.clone(), 12, hold).0;
    chk!(k_of(&t, "late_fill.waits_set_busy") > 0 && k_of(&t, "late_fill.substituted") > 0, "a busy set waited");
    t
}

/// sc_late_two's room with an idle parent and a 0.5-s silence of station 2 past a staleness cap of 8: the sets wait
/// (stale), then the station's inputs come back and fill them.
fn sc_late_stale() -> String {
    let mut c = base_cfg();
    c.late_fill = true;
    c.late_stale = 8;
    let t = late_run("late_stale", 3, c, 8, false, |t_ms, i| match (i, t_ms) {
        (2, 2_000..=2_600) => 500_000,
        (1, 4_000..=6_000) => 60_000,
        _ => 0,
    });
    chk!(k_of(&t, "late_fill.waits_stale") > 0 && k_of(&t, "late_fill.substituted") > 0, "a stale set waited");
    t
}

// ------------------------------------------------------------------ V22 party (party_relay.rs harness)

fn pparam(lobby: bool) -> Vec<u8> {
    let mut p = vec![0u8; 0x20];
    p[0x12] = lobby as u8;
    p
}

fn mp_frame(port: u8, body: &[u8]) -> Vec<u8> {
    let hdr: u16 = ((body.len() / 2) as u16 & 0xFF) | ((port as u16) << 8);
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(body);
    f
}

fn mp_frame_seq(port: u8, body: &[u8], seq: u16) -> Vec<u8> {
    let hdr: u16 = ((body.len() / 2) as u16 & 0xFF) | ((port as u16) << 8);
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(body);
    f.extend_from_slice(&seq.to_le_bytes());
    f
}

fn round(bss: u32, n: u32, dest: u16, frame: Vec<u8>) -> WmRound {
    WmRound { bss_epoch: bss, assoc_epoch: 0, round: n, flags: 0, pkts: vec![WmPacket { dest, port: 0, prio: 0, data: frame }] }
}

fn host_rec(i: u64) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[8] = 0x01;
    v[0x0A] = if i % 5 == 0 { 0x0B } else { 0x09 };
    v[0x0B] = 0x07;
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9) ^ 0x1234).to_le_bytes());
    if v[0x0A] & 2 != 0 {
        for k in 0..16 {
            v[0x10 + k] = 0xA0 + k as u8;
        }
    }
    v
}

fn child_rec(slot: u8, _i: u64, host_i: u64) -> Vec<u8> {
    let mut v = host_rec(host_i);
    v[8] = 0x10 + slot;
    v[0x0A] = 0x09 | (v[0x0A] & 0x06);
    v[0x0B] = 0;
    v
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Phase {
    Mb(u8),
    Begin,
    Plain,
}

#[derive(Default)]
struct Host {
    bss: u32,
    round: u32,
    aids: BTreeMap<u8, (u8, u32)>,
}

#[derive(Default, Clone)]
struct Kid {
    bss: u32,
    lobby: bool,
    want: bool,
    aid: Option<(u8, u32)>,
    booted: bool,
    leave_next: bool,
    req: u16,
    dead: bool,
}

struct Party {
    w: Net,
    host: Host,
    kids: Vec<Kid>,
    phase: Phase,
    owners: Vec<(usize, u8)>,
}

fn keys(v: u8, i: u64) -> u16 {
    (0x0100u16 << (v % 4)) | (i as u16 & 0x00FF)
}

fn party_ps(bss: u32, state: u8, entry: bool, child_max: u16) -> ParentState {
    ParentState { bss_epoch: bss, state, entry_open: entry, max_entry: 7, parent_max: 512, child_max, mac: [0, 9, 0xBF, 0, 1, 0] }
}

impl Party {
    fn new(name: &str, n: usize, cfg: RelayConfig, virtuals: &[VirtualSpec]) -> Party {
        let mut w = Net::new(name, n, cfg);
        let now = w.now;
        w.relay.set_virtuals(now, 1, virtuals);
        let mut l = format!("V {} 1", now);
        for s in virtuals {
            let _ = write!(l, " {}:{}:{}:{}", s.slot, s.owner_slot, s.color, hexs(s.name.as_bytes()));
        }
        let _ = writeln!(w.t, "{}", l);
        let mut owners: Vec<(usize, u8)> = Vec::new();
        for s in virtuals {
            if let Some(o) = owners.iter_mut().find(|o| o.0 == s.owner_slot as usize) {
                o.1 += 1;
            } else {
                owners.push((s.owner_slot as usize, 1));
            }
        }
        for (i, nv) in &owners {
            w.c(*i).set_party(*nv);
        }
        Party { w, host: Host::default(), kids: vec![Kid::default(); n], phase: Phase::Plain, owners }
    }

    fn parent_state(&mut self, bss: u32, state: u8, child_max: u16) {
        self.w.c(0).send_r(&Record::ParentState(party_ps(bss, state, state == parent_state::STARTED, child_max)), true);
        if state == parent_state::STARTED {
            self.host.bss = bss;
            self.host.aids.clear();
            let lobby = child_max <= 16;
            self.w.c(0).send_u(&Record::Beacon(Beacon { bss_epoch: bss, version: 1, flags: 3, pparam: pparam(lobby), ginfo: vec![] }));
        }
        if matches!(state, parent_state::RESET | parent_state::ENDED) {
            self.host.aids.clear();
        }
    }

    fn ds_open(&mut self, epoch: u32) {
        let open = DsOpen { ds_epoch: epoch, bss_epoch: self.host.bss, port: 15, aid: 0, aid_bitmap: 0x00FF, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
        self.w.c(0).send_r(&Record::DsOpen(open), true);
    }

    fn round_frame(&mut self) -> Vec<u8> {
        match self.phase {
            Phase::Mb(t) => mp_frame(1, &[t, 0, 0, 0, 0, 0, 0, 0]),
            Phase::Begin => mp_frame_seq(14, &[0, 0, 0, 0, 1, 0, 0, 0], 1),
            Phase::Plain => mp_frame(0, &[0, 0, 0, 0]),
        }
    }

    fn frame(&mut self) {
        let evs = std::mem::take(&mut self.w.events[0]);
        let mut recs = Vec::new();
        for e in evs {
            if let ClientEvent::R(r) = e {
                recs.push(r);
            }
        }
        for r in recs {
            match r {
                Record::AssocReq(q) => {
                    let used: Vec<u8> = self.host.aids.keys().copied().collect();
                    let aid = (1..=7u8).find(|a| !used.contains(a)).unwrap_or(0);
                    let ok = aid != 0 && q.bss_epoch == self.host.bss;
                    let resp = AssocResp {
                        bss_epoch: q.bss_epoch,
                        assoc_epoch: q.assoc_epoch,
                        req_id: q.req_id,
                        child_slot: q.child_slot,
                        result: if ok { assoc_result::OK } else { assoc_result::REFUSED },
                        aid: if ok { aid } else { 0 },
                        parent_max: 512,
                        child_max: 48,
                    };
                    if ok {
                        self.host.aids.insert(aid, (q.child_slot, q.assoc_epoch));
                    }
                    self.w.c(0).send_r(&Record::AssocResp(resp), true);
                }
                Record::Disassoc(d) => {
                    self.host.aids.remove(&d.aid);
                }
                _ => {}
            }
        }
        if !self.host.aids.is_empty() && self.host.bss != 0 {
            self.host.round += 1;
            let dest = self.host.aids.keys().fold(0u16, |b, a| b | (1 << a));
            let f = self.round_frame();
            let r = round(self.host.bss, self.host.round, dest, f);
            self.w.c(0).send_r(&Record::WmRound(r), false);
        }
        for i in 1..self.kids.len() {
            if self.kids[i].dead {
                continue;
            }
            let recs = self.w.r_records(i);
            for r in recs {
                let k = &mut self.kids[i];
                match r {
                    Record::ParentState(p) if p.state == parent_state::STARTED => {
                        k.bss = p.bss_epoch;
                        k.lobby = p.child_max <= 16;
                        k.aid = None;
                        k.want = k.lobby || k.booted;
                    }
                    Record::ParentState(p) if matches!(p.state, parent_state::ENDED | parent_state::RESET | parent_state::LOST) => {
                        if !k.lobby {
                            k.booted = false;
                        }
                        k.aid = None;
                    }
                    Record::AssocResp(a) if a.result == assoc_result::OK => k.aid = Some((a.aid, a.assoc_epoch)),
                    Record::AssocResp(_) => k.want = true,
                    Record::Disassoc(_) => k.aid = None,
                    Record::WmRound(x) => {
                        if let Some((aid, ae)) = k.aid {
                            let body = x.pkts.first().map(|p| p.data.clone()).unwrap_or_default();
                            let reply = if k.lobby { vec![WmPacket { dest: 1, port: 0, prio: 0, data: mp_frame(1, &[10, 0, 0, 0, 0, 0, 0, 0]) }] } else { vec![] };
                            let rp = WmReply { bss_epoch: k.bss, assoc_epoch: ae, round: x.round, aid, pkts: reply };
                            self.w.c(i).send_r(&Record::WmReply(rp), false);
                            let k = &mut self.kids[i];
                            if k.lobby && body.len() >= 3 && body[2] == 5 {
                                k.leave_next = true;
                            }
                        }
                    }
                    _ => {}
                }
            }
            let k = self.kids[i].clone();
            if k.leave_next {
                if let Some((aid, ae)) = k.aid {
                    let d = Disassoc { bss_epoch: k.bss, assoc_epoch: ae, aid, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
                    self.w.c(i).send_r(&Record::Disassoc(d), true);
                }
                let k = &mut self.kids[i];
                k.leave_next = false;
                k.aid = None;
                k.booted = true;
                k.want = false;
            } else if k.want && k.aid.is_none() && k.bss != 0 {
                let k = &mut self.kids[i];
                k.want = false;
                k.req += 1;
                let a = AssocReq { bss_epoch: k.bss, assoc_epoch: 0, req_id: k.req, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 1, i as u8], ssid: [0; SSID_LEN] };
                self.w.c(i).send_r(&Record::AssocReq(a), true);
            }
        }
        for i in 0..self.kids.len() {
            if self.kids[i].dead || self.w.c(i).ds.is_none() {
                continue;
            }
            if self.w.c(i).ds_take_set().is_some() {
                let n = self.w.c(i).ds.as_ref().unwrap().next_input();
                let rec = if i == 0 { host_rec(n) } else { child_rec(i as u8, n, n) };
                let nv = self.owners.iter().find(|o| o.0 == i).map_or(0, |o| o.1);
                let k: Vec<u16> = (0..nv).map(|v| keys(v, n)).collect();
                self.w.c(i).ds_push_input_keys(rec, &k);
            }
        }
        for i in 0..self.kids.len() {
            if !self.kids[i].dead {
                self.w.c(i).frame();
            }
        }
        self.w.run(17_000);
    }

    fn frames(&mut self, n: usize) {
        for _ in 0..n {
            self.frame();
        }
    }

    fn until(&mut self, max: usize, what: &str, f: impl Fn(&Party) -> bool) {
        for _ in 0..max {
            if f(self) {
                return;
            }
            self.frame();
        }
        assert!(f(self), "not reached in {} frames: {}", max, what);
    }

    fn lobby_and_match(&mut self, stations: usize) {
        self.parent_state(1, parent_state::STARTED, 8);
        self.phase = Phase::Mb(0);
        self.until(120, "everybody in the lobby", |p| p.host.aids.len() == stations - 1);
        for t in [1u8, 3, 4] {
            self.phase = Phase::Mb(t);
            self.frames(8);
        }
        self.phase = Phase::Mb(5);
        self.until(60, "everybody booted", |p| p.host.aids.is_empty());
        self.parent_state(1, parent_state::ENDED, 8);
        self.frames(3);
        self.parent_state(2, parent_state::STARTED, 48);
        self.w.c(0).send_r(&Record::ParentState(party_ps(2, parent_state::MP_STARTED, true, 48)), true);
        self.phase = Phase::Plain;
        self.ds_open(1);
        self.until(120, "everybody back in the match", |p| p.host.aids.len() == stations - 1);
    }
}

fn party_cfg() -> RelayConfig {
    let mut c = base_cfg();
    c.l_policy = LPolicy::Fixed(2);
    c.k1_statue = true;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    c.party = true;
    c
}

/// V22: an owner child with two virtual stations through the MB lobby (Y1 request pieces, boot), the match
/// (re-association, the port-14 ack), DataSharing driven by the owner's PARTY_INPUT keys; then the owner is lost in
/// the match: it and its virtual stations become statues together.
fn sc_party() -> String {
    let virt = [
        VirtualSpec { slot: 2, owner_slot: 1, name: "Ayse".into(), color: 2 },
        VirtualSpec { slot: 3, owner_slot: 1, name: "Can".into(), color: 3 },
    ];
    let mut p = Party::new("party", 2, party_cfg(), &virt);
    p.lobby_and_match(4);
    p.phase = Phase::Begin;
    p.frames(4);
    p.phase = Phase::Plain;
    p.frames(40);
    // the owner is lost in the match (blocked): K1 for the whole device
    p.kids[1].dead = true;
    p.w.blocked[1] = true;
    p.frames(60);
    assert!(p.w.relay.counters.party.statues >= 1, "{:?}", p.w.relay.counters.party);
    p.w.finish()
}

/// V22: the parent owns three virtual stations; the parent is lost in the match under hostmig: the host statue takes
/// its virtual stations along (party_relay.rs hm_host_owning_virtual_stations_under_a_host_statue shape).
fn sc_party_hm() -> String {
    let virt = [
        VirtualSpec { slot: 2, owner_slot: 0, name: "Bir".into(), color: 1 },
        VirtualSpec { slot: 3, owner_slot: 0, name: "Iki".into(), color: 2 },
    ];
    let mut cfg = party_cfg();
    cfg.host_statue = true;
    cfg.host_statue_min_live = 1;
    cfg.beacon_push_us = 100_000;
    let mut p = Party::new("party_hm", 2, cfg, &virt);
    p.lobby_and_match(4);
    p.frames(30);
    p.kids[0].dead = true;
    p.w.blocked[0] = true;
    for _ in 0..60 {
        // the child keeps playing; the host is silent
        let i = 1usize;
        if p.w.c(i).ds_take_set().is_some() {
            let n = p.w.c(i).ds.as_ref().unwrap().next_input();
            p.w.c(i).ds_push_input(child_rec(i as u8, n, n));
        }
        let rounds: Vec<WmRound> = p.w.r_records(i).into_iter().filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None }).collect();
        if let Some((aid, ae)) = p.kids[i].aid {
            for x in rounds {
                let rp = WmReply { bss_epoch: x.bss_epoch, assoc_epoch: ae, round: x.round, aid, pkts: vec![] };
                p.w.c(i).send_r(&Record::WmReply(rp), false);
            }
        }
        p.w.c(i).frame();
        p.w.run(17_000);
    }
    assert_eq!(p.w.relay.counters.hostmig.statues, 1, "{:?}", p.w.relay.counters.hostmig);
    p.w.finish()
}

/// QC-PARTY (3.5, ruling 161): the host-statue count is players: a desktop host and ONE child with three players (the
/// owner and two virtual stations, a Switch with P1..P3); the host is lost in the match with min live 2: the statue
/// forms (party_relay.rs qc_party_host_drop_with_one_three_player_device_continues shape).
fn sc_party_hm_players() -> String {
    let virt = [
        VirtualSpec { slot: 2, owner_slot: 1, name: "Bir".into(), color: 1 },
        VirtualSpec { slot: 3, owner_slot: 1, name: "Iki".into(), color: 2 },
    ];
    let mut cfg = party_cfg();
    cfg.host_statue = true;
    cfg.host_statue_min_live = 2;
    cfg.beacon_push_us = 100_000;
    let mut p = Party::new("party_hm_players", 2, cfg, &virt);
    p.lobby_and_match(4);
    p.frames(30);
    p.kids[0].dead = true;
    p.w.blocked[0] = true;
    for _ in 0..60 {
        // the child keeps playing; the host is silent
        let i = 1usize;
        if p.w.c(i).ds_take_set().is_some() {
            let n = p.w.c(i).ds.as_ref().unwrap().next_input();
            p.w.c(i).ds_push_input(child_rec(i as u8, n, n));
        }
        let rounds: Vec<WmRound> = p.w.r_records(i).into_iter().filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None }).collect();
        if let Some((aid, ae)) = p.kids[i].aid {
            for x in rounds {
                let rp = WmReply { bss_epoch: x.bss_epoch, assoc_epoch: ae, round: x.round, aid, pkts: vec![] };
                p.w.c(i).send_r(&Record::WmReply(rp), false);
            }
        }
        p.w.c(i).frame();
        p.w.run(17_000);
    }
    assert_eq!(p.w.relay.counters.hostmig.statues, 1, "{:?}", p.w.relay.counters.hostmig);
    p.w.finish()
}

/// QC-PARTY: one single-player child and min live 2: the host drop is refused, the native path (today's behaviour).
fn sc_party_hm_single() -> String {
    let mut cfg = party_cfg();
    cfg.host_statue = true;
    cfg.host_statue_min_live = 2;
    cfg.beacon_push_us = 100_000;
    let mut p = Party::new("party_hm_single", 2, cfg, &[]);
    p.lobby_and_match(2);
    p.frames(30);
    p.kids[0].dead = true;
    p.w.blocked[0] = true;
    p.frames(90);
    assert_eq!(p.w.relay.counters.hostmig.statues, 0, "{:?}", p.w.relay.counters.hostmig);
    assert!(p.w.relay.counters.hostmig.refused >= 1, "{:?}", p.w.relay.counters.hostmig);
    p.w.finish()
}

// ------------------------------------------------------------------ v3.1 NAME-SEAT

/// v3.1 NAME-SEAT: RelayEvent::SeatMap (cfg seat_map): the parent's slot is aid 0 from the open; the children associate
/// out of slot order (3, 1, 2: aids 1, 2, 3), a late joiner (slot 4: aid 4), slot 2 is lost in the match (a K1 statue
/// keeps its aid), the parent becomes a host statue (aid 0 stays), slot 4 leaves by itself under it, everybody leaves.
fn sc_seatmap() -> String {
    let mut net = Net::new_room("seatmap", 5, hm_cfg(|c| c.seat_map = true), None);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let i3 = associate(&mut net, &[3], 1, &mut used)[0];
    let i1 = associate(&mut net, &[1], 1, &mut used)[0];
    let i2 = associate(&mut net, &[2], 1, &mut used)[0];
    assert_eq!((i3.0, i1.0, i2.0), (1, 2, 3));
    ds_open(&mut net, 1, 1, 0x00FF);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8, i1.0, i2.0, i3.0];
    let mut aes = vec![0u32, i1.1, i2.1, i3.1];
    for i in 0..4 {
        let _ = net.take(i);
    }
    for _ in 0..10 {
        net.c(4).frame();
        hm_frame(&mut net, &[0, 1, 2, 3], &aids, 0x0F);
        kids_reply(&mut net, &[1, 2, 3], &aids, &aes, 1);
    }
    let i4 = associate(&mut net, &[4], 1, &mut used)[0];
    assert_eq!(i4.0, 4);
    aids.push(i4.0);
    aes.push(i4.1);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2, 3, 4], &aids, 0x1F);
        kids_reply(&mut net, &[1, 2, 3, 4], &aids, &aes, 1);
    }
    net.blocked[2] = true;
    for _ in 0..60 {
        hm_frame(&mut net, &[0, 1, 3, 4], &[aids[0], aids[1], aids[3], aids[4]], 0x1F);
        kids_reply(&mut net, &[1, 3, 4], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.k1_statues, 1);
    net.blocked[0] = true;
    for _ in 0..60 {
        hm_frame(&mut net, &[1, 3, 4], &[aids[1], aids[3], aids[4]], 0x1F);
        kids_reply(&mut net, &[1, 3, 4], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[4], aid: aids[4], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(4).send_r(&Record::Disassoc(dis), true);
    net.run(3_000);
    for _ in 0..20 {
        hm_frame(&mut net, &[1, 3], &[aids[1], aids[3]], 0x1F);
        kids_reply(&mut net, &[1, 3], &aids, &aes, 1);
        net.c(4).frame();
    }
    for i in [1usize, 3, 4] {
        net.c(i).send_u(&Record::Bye(Bye { reason: 0 }));
    }
    net.run(10_000);
    net.finish()
}

/// v3.1 NAME-SEAT: sc_party with the seat map: the owner (slot 1) and its two virtual stations (slots 2, 3) get their
/// aids through the MB lobby and the match re-association; the owner is lost in the match, the device's statues keep
/// their aids.
fn sc_seatmap_party() -> String {
    let virt = [
        VirtualSpec { slot: 2, owner_slot: 1, name: "Ayse".into(), color: 2 },
        VirtualSpec { slot: 3, owner_slot: 1, name: "Can".into(), color: 3 },
    ];
    let mut cfg = party_cfg();
    cfg.seat_map = true;
    let mut p = Party::new("seatmap_party", 2, cfg, &virt);
    p.lobby_and_match(4);
    p.phase = Phase::Begin;
    p.frames(4);
    p.phase = Phase::Plain;
    p.frames(40);
    p.kids[1].dead = true;
    p.w.blocked[1] = true;
    p.frames(60);
    assert!(p.w.relay.counters.party.statues >= 1, "{:?}", p.w.relay.counters.party);
    p.w.finish()
}

// ------------------------------------------------------------------ the 2.2 relay hotfix bounds (R-1b .. R-1d)
//
// docs/V3_S2.md §11, docs/V3_LANSRV.md §16: each bound acting in a transcript, the bounds set through RelayConfig
// (smaller than the defaults where a default cannot be reached in a short transcript; the code path is the same).

/// R-1c and R-1b at DS_OPEN: ~6 s of lobby history with a 6 ms uplink delay is more than l_replay_rows_max = 600
/// rows, so the choice takes the RTT-quantile rule instead of a replay (R-1c); DS_OPENs inside l_open_min_us = 3 s
/// reuse the room's previous choice (R-1b, the why says so); one after 3 s is chosen again.
fn sc_auto_l_bounds() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::default_policy();
    cfg.l_replay_rows_max = 600;
    cfg.l_open_min_us = 3_000_000;
    let mut net = Net::new("auto_l_bounds", 3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    net.up_delay_us = 6_000;
    net.alive(&[0, 1, 2], 360, 17_000);
    ds_open(&mut net, 1, 1, 0x0007);
    net.why();
    assert!(net.relay.counters.auto_l_why.contains("(R-1c, no replay)"), "{}", net.relay.counters.auto_l_why);
    assert_eq!(net.relay.counters.auto_l_runs, 1);
    let aids = [0u8, ids[0].0, ids[1].0];
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    // a DS_OPEN storm inside the interval: the first choice again, no replay
    for epoch in 2..=4u32 {
        ds_open(&mut net, epoch, 1, 0x0007);
        net.why();
        let why = net.relay.counters.auto_l_why.clone();
        assert!(why.contains("reused: one per 3 s, R-1b") && why.contains("(R-1c, no replay)"), "{}", why);
        net.alive(&[0, 1, 2], 5, 17_000);
    }
    assert_eq!(net.relay.counters.auto_l_runs, 1);
    // past 3 s since the first choice: chosen again
    net.alive(&[0, 1, 2], 170, 17_000);
    ds_open(&mut net, 5, 1, 0x0007);
    net.why();
    assert_eq!(net.relay.counters.auto_l_runs, 2, "{}", net.relay.counters.auto_l_why);
    assert!(!net.relay.counters.auto_l_why.contains("reused"), "{}", net.relay.counters.auto_l_why);
    net.alive(&[0, 1, 2], 10, 17_000);
    net.finish()
}

/// The rows bound of auto_l_jobs (see there): the first jobs of both rooms fit next to each other, room B's job
/// 10 s later does not fit next to room A's.
const JOBS_ROWS: usize = 100;

/// R-1c's background jobs (the IO shell's 1 s poll, cfg async_l): one job per room at a time (room A's job is not
/// answered for 10 s: no second job for it when it is due), the jobs out within l_job_rows_max rows (room B's
/// first job fits next to A's; 10 s later B's does not and is skipped, counting as asked), a job alone always fits
/// (A's second job is larger than the bound). Room A (3 stations) and room B (2 stations) start 1 s apart, so no
/// two rooms are due in the same poll (the Rust relay visits its rooms in HashMap order). A room's first job is due
/// at relay time 10 s (its last_l_job starts at 0): the rooms open after 9.9 s of an idle relay. From room B's start
/// on, 4 % of the datagrams each way are lost and l_fill_max = 3 (R-1's fill budget as config: the job inputs show
/// at most 3 filled rows per member).
fn sc_auto_l_jobs() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::default_policy();
    cfg.async_l = true;
    cfg.l_job_rows_max = JOBS_ROWS;
    cfg.l_fill_max = 3;
    let mut net = Net::bare("auto_l_jobs", cfg);
    net.run(9_900_000);
    let (a, aidx) = net.add_room(ROOM, 3, 0x100);
    let (b, bidx) = net.add_room("SCN2", 2, 0x200);
    assert_eq!((a, b), (1, 2));
    let all: Vec<usize> = (0..5).collect();
    let rows = |j: &LJob| -> usize { j.input.series.iter().map(|s| s.len()).sum() };
    // an uplink delay gives the history RTT samples (on the in-memory wire the RTT is 0 otherwise, and l_input
    // skips samples without one)
    net.up_delay_us = 3_000;
    net.start_parent_at(aidx[0], 1);
    net.alive(&all, 9, 100_000);
    // room A's first job (room B has no running BSS yet)
    let j = net.l_jobs();
    assert_eq!(j.iter().map(|x| x.room).collect::<Vec<_>>(), vec![1]);
    let ja = j.into_iter().next().unwrap();
    net.alive(&all, 5, 100_000);
    net.start_parent_at(bidx[0], 1);
    net.loss = Some((0.04, Rng::new(0x10B5)));
    net.alive(&all, 5, 100_000);
    // room B's first job fits next to A's (A's is not answered)
    let j = net.l_jobs();
    assert_eq!(j.iter().map(|x| x.room).collect::<Vec<_>>(), vec![b]);
    assert!(rows(&ja) + rows(&j[0]) <= JOBS_ROWS, "{} + {}", rows(&ja), rows(&j[0]));
    let jb = j.into_iter().next().unwrap();
    net.l_answer(&jb);
    // one job per room: A is due again 10 s after its job, but that job is still out
    for _ in 0..10 {
        net.alive(&all, 10, 100_000);
        let j = net.l_jobs();
        assert!(j.is_empty(), "{:?}", j.iter().map(|x| (x.room, rows(x))).collect::<Vec<_>>());
    }
    assert!(net.relay.counters.auto_l_runs == 1);
    // the last poll was room B's turn: skipped (A's job out, A + B over the bound); now A is answered
    net.alive(&all, 5, 100_000);
    net.l_answer(&ja);
    net.alive(&all, 5, 100_000);
    // A's next job: larger than the bound, but alone; B (skipped 1 s ago) is not due
    let j = net.l_jobs();
    assert_eq!(j.iter().map(|x| x.room).collect::<Vec<_>>(), vec![1]);
    assert!(rows(&j[0]) > JOBS_ROWS, "{}", rows(&j[0]));
    let ja2 = j.into_iter().next().unwrap();
    // R-1 as config: the lossy history has more gaps than the budget fills
    let filled: Vec<usize> = ja2.input.series.iter().map(|s| s.iter().filter(|x| x.1.is_none()).count()).collect();
    assert!(filled.iter().all(|&n| n <= 3) && filled.iter().any(|&n| n == 3), "{:?}", filled);
    net.alive(&all, 5, 100_000);
    net.l_answer(&ja2);
    net.alive(&all, 5, 100_000);
    let j = net.l_jobs();
    assert!(j.is_empty());
    assert_eq!(net.relay.counters.auto_l_runs, 3);
    net.finish()
}

/// R-1d's history bounds: all automatic-L histories within hist_bytes_max = 8 KiB (three seats' histories growing to
/// 256 entries would pass it: live histories keep their capacity and drop their oldest entry instead,
/// mem.hist_refused), and a seat parks only its newest leg, shrunk to fit: slot 2's runner restarts twice, so its
/// live session sees one parked leg, not two. The DS_OPEN explanation shows each member's history (used/all).
fn sc_mem_hist() -> String {
    let mut cfg = base_cfg();
    cfg.l_policy = LPolicy::default_policy();
    cfg.hist_bytes_max = 8 << 10;
    let mut net = Net::new("mem_hist", 3, cfg);
    net.start_parent(1);
    // an uplink delay gives the history RTT samples (see auto_l_jobs)
    net.up_delay_us = 3_000;
    net.alive(&[0, 1, 2], 30, 33_000);
    // slot 2's runner restarts (a newer client time): the old session is replaced, its history parked
    net.clients[2] = Some(client(2, 0x9001, 20));
    net.alive(&[0, 1, 2], 30, 33_000);
    // again: the session that replaced it parks [earlier leg, its own]; only the newest stays (R-1d, was 4)
    net.clients[2] = Some(client(2, 0x9002, 30));
    net.alive(&[0, 1, 2], 150, 33_000);
    // the broker's helpers expect a prompt uplink (the queued datagrams drain first)
    net.up_delay_us = 0;
    net.run(10_000);
    let mut used = vec![];
    let _ = associate(&mut net, &[1, 2], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x0007);
    net.why();
    assert!(net.relay.counters.mem.hist_refused > 0, "{:?}", net.relay.counters.mem);
    assert_eq!(net.relay.counters.sessions_replaced, 2);
    net.alive(&[0, 1, 2], 5, 17_000);
    net.finish()
}

/// R-1d's per-session backlog bound acting (r_backlog_max_bytes: 2 MiB by default, 4 KiB here): slot 2's downlink
/// is cut (its uplink stays) while the parent sends 8 rounds a frame; slot 2's link window (512 records) fills, the
/// relay-side backlog grows to the byte bound and slot 2 is dropped (QUEUE_CAP); slot 1 goes on.
fn sc_backlog_cap() -> String {
    let mut cfg = base_cfg();
    cfg.r_backlog_max_bytes = 4 << 10;
    let mut net = Net::new("backlog_cap", 3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    let aids = [0u8, ids[0].0, ids[1].0];
    let aes = [0u32, ids[0].1, ids[1].1];
    net.down_blocked = vec![false, false, true];
    let mut round = 100u32;
    while net.relay.counters.r_cap_violations == 0 {
        for _ in 0..8 {
            parent_round(&mut net, 1, round);
            round += 1;
        }
        for i in 0..3 {
            net.c(i).frame();
        }
        net.run(17_000);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
        assert!(round < 2_000, "no QUEUE_CAP");
    }
    assert!(round > 100 + 512, "the backlog starts behind the link window (round {})", round);
    assert_eq!((net.relay.counters.sessions_violation, net.relay.counters.mem.r_held_drops), (1, 0));
    net.down_blocked = Vec::new();
    for _ in 0..10 {
        parent_round(&mut net, 1, round);
        round += 1;
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    net.finish()
}

/// One round with a 48-byte packet for every child.
fn big_round(bss: u32, round: u32) -> WmRound {
    WmRound { bss_epoch: bss, assoc_epoch: 0, round, flags: 0, pkts: vec![WmPacket { dest: 0xFFFE, port: 15, prio: 0, data: vec![0x5A; 48] }] }
}

/// R-1d's global R-lane bound (r_held_max: 48 MiB by default, 24 KiB here), largest holder first: slot 1's downlink
/// is cut, slot 2's 40 rounds later, while the parent sends 2 rounds a frame with a 48-byte packet each. When all R
/// lanes together pass the bound, slot 1 (the most held) is dropped (QUEUE_CAP, mem.r_held_drops) and the rest is
/// within 3/4 of it, so slot 2 stays until its own lane passes the bound; slot 3 (answering) is never touched.
fn sc_mem_r_held() -> String {
    let mut cfg = base_cfg();
    cfg.r_held_max = 24 << 10;
    let mut net = Net::new("mem_r_held", 4, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2, 3], 1, &mut used);
    let aids = [0u8, ids[0].0, ids[1].0, ids[2].0];
    let aes = [0u32, ids[0].1, ids[1].1, ids[2].1];
    net.down_blocked = vec![false, true, false, false];
    let mut round = 100u32;
    let mut first_drop_round = 0u32;
    while net.relay.counters.mem.r_held_drops < 2 {
        if round == 140 {
            net.down_blocked[2] = true;
        }
        for _ in 0..2 {
            assert!(net.c(0).send_r(&Record::WmRound(big_round(1, round)), false));
            round += 1;
        }
        for i in 0..4 {
            net.c(i).frame();
        }
        net.run(17_000);
        kids_reply(&mut net, &[3], &aids, &aes, 1);
        if first_drop_round == 0 && net.relay.counters.mem.r_held_drops == 1 {
            first_drop_round = round;
            // the largest holder went first: slot 1; slot 2 is still there
            let slots: Vec<u8> = net.relay.snapshot().per_session.iter().map(|s| s.slot).collect();
            assert_eq!(slots, vec![0, 2, 3], "after the first drop");
        }
        assert!(round < 2_000, "no r_held drop: {:?}", net.relay.counters.mem);
    }
    assert!(first_drop_round > 0 && round > first_drop_round + 10, "{} {}", first_drop_round, round);
    let c = net.relay.counters.clone();
    assert_eq!((c.mem.r_held_drops, c.r_cap_violations, c.sessions_violation, c.mem.hist_refused), (2, 2, 2, 0));
    net.down_blocked = Vec::new();
    for _ in 0..10 {
        assert!(net.c(0).send_r(&Record::WmRound(big_round(1, round)), false));
        round += 1;
        net.c(0).frame();
        net.c(3).frame();
        net.run(17_000);
        kids_reply(&mut net, &[3], &aids, &aes, 1);
    }
    net.finish()
}

/// R-1d's global R-lane bound with V3-HOSTMIG F2 (relay_scenarios hm_parent_dropped_by_the_r_held_bound_becomes_a_
/// host_statue, v3/s2-net aa2d5de): the parent's downlink is cut while both children reply with 48-byte packets; the
/// parent's lane passes r_held_max = 16 KiB, the parent is dropped (QUEUE_CAP) and becomes a host statue; the match
/// goes on for the children under it.
fn sc_hm_r_held() -> String {
    let cfg = hm_cfg(|c| c.r_held_max = 16 << 10);
    let (mut net, aids, aes) = hm_net("hm_r_held", 3, cfg, None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
    }
    assert!(net.relay.counters.mem.r_held_drops == 0 && net.relay.counters.mem.hist_refused == 0);
    net.down_blocked = vec![true, false, false];
    let mut round = 200u32;
    while net.relay.counters.hostmig.statues == 0 {
        parent_round(&mut net, 1, round);
        net.run(1_000);
        for k in 1..3usize {
            let pkts = vec![WmPacket { dest: 1, port: 15, prio: 0, data: vec![0x5A; 48] }];
            let rep = WmReply { bss_epoch: 1, assoc_epoch: aes[k], round, aid: aids[k], pkts };
            assert!(net.c(k).send_r(&Record::WmReply(rep), false));
        }
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        round += 1;
        assert!(round < 400, "no statue: {:?} {:?}", net.relay.counters.mem, net.relay.counters.hostmig);
    }
    assert!(round > 205, "round {}", round);
    let c = net.relay.counters.clone();
    assert_eq!((c.mem.r_held_drops, c.r_cap_violations, c.sessions_violation, c.hostmig.statues), (1, 1, 1, 1));
    for _ in 0..30 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
    }
    assert_eq!(net.relay.snapshot().sessions, 2);
    net.finish()
}

/// 3.5 LANSRV-PAR, E12-2 (CILA-SRV, relay.rs on_hello): the host's HELLO decides the room's build. Room 1: a good child
/// and an odd child connect before the host (both admitted on a provisional pin), the host arrives and only the odd child
/// gets REJECT 4 on its own link (sessions_left, member gone); the odd child's retry is refused at the HELLO; a late good
/// child is admitted. Room 2: the host first, then an odd child: refused at the HELLO; the host's own later ticket with
/// another build is refused too.
fn e12_client(ticket: Ticket, slot: u8, sid: u64, time: u64, build: &[u8; 8]) -> Client {
    let mut c = ClientConfig::new(ticket, sid, time);
    c.mac = [0, 9, 0xBF, 0, 0, slot];
    c.build_hash = *build;
    Client::new(c)
}

fn sc_e12() -> String {
    let mut net = Net::bare("e12", base_cfg());
    let members: Vec<(Ticket, u8, u8)> =
        (0..4u8).map(|s| (Ticket::dev(SECRET, ROOM, s), s, if s == 0 { 0 } else { 1 })).collect();
    net.open(1, ROOM, &members, 600_000_000, true, None);
    let m2: Vec<(Ticket, u8, u8)> = (0..2u8).map(|s| (Ticket::dev(SECRET, "E2", s), s, if s == 0 { 0 } else { 1 })).collect();
    net.open(1, "E2", &m2, 600_000_000, true, None);
    let n = 7;
    net.clients = (0..n).map(|_| None).collect();
    net.addrs = (0..n).map(|i| addr(i, 0)).collect();
    net.events = vec![Vec::new(); n];
    net.blocked = vec![false; n];
    const HOST: &[u8; 8] = b"HOSTBLD0";
    const ODD: &[u8; 8] = b"ODDBLD00";
    let t = |s: u8| Ticket::dev(SECRET, ROOM, s);
    net.clients[1] = Some(e12_client(t(1), 1, 0x201, 10, HOST));
    net.run(20_000);
    net.clients[2] = Some(e12_client(t(2), 2, 0x202, 10, ODD));
    net.run(30_000);
    assert!(net.c(1).is_established() && net.c(2).is_established(), "children before the host are admitted");
    net.clients[0] = Some(e12_client(t(0), 0, 0x200, 10, HOST));
    net.run(60_000);
    assert!(net.c(0).is_established() && net.c(1).is_established());
    assert!(!net.c(2).is_established(), "the odd child is evicted with REJECT 4");
    // the odd child's retry is refused at its HELLO; a late child of the host's build is admitted
    net.clients[2] = Some(e12_client(t(2), 2, 0x2202, 20, ODD));
    net.run(40_000);
    assert!(!net.c(2).is_established());
    net.clients[2] = None;
    net.clients[3] = Some(e12_client(t(3), 3, 0x203, 10, HOST));
    net.run(40_000);
    assert!(net.c(3).is_established());
    // room 2: host first, then an odd child; then the host's ticket comes back with another build
    let t2 = |s: u8| Ticket::dev(SECRET, "E2", s);
    net.clients[4] = Some(e12_client(t2(0), 0, 0x300, 10, HOST));
    net.run(30_000);
    net.clients[5] = Some(e12_client(t2(1), 1, 0x301, 10, ODD));
    net.run(40_000);
    assert!(net.c(4).is_established() && !net.c(5).is_established());
    net.clients[5] = None;
    net.clients[6] = Some(e12_client(t2(0), 0, 0x3300, 30, ODD));
    net.run(40_000);
    assert!(!net.c(6).is_established());
    net.clients[6] = None;
    net.run(20_000);
    assert_eq!(net.relay.counters.sessions_left, 1, "the evicted child counts as left");
    net.finish()
}

// ------------------------------------------------------------------ 3.5 LANSRV-PAR: REJOIN-1 in a LAN room

/// A LAN relay with the match return (blt2-server `--mode lan --rejoin on`: the set store on for returning stations).
fn rj_cfg() -> RelayConfig {
    hm_cfg(|c| {
        c.spectate = true;
        c.rejoin = true;
    })
}

const RJ_W8: [u8; 8] = [0x8c, 0x1e, 0x55, 0x02, 0xa0, 0x37, 0x6b, 0xd4];

impl Net {
    /// relay.spect_seed (X line): deterministic spectator challenges
    fn spect_seed(&mut self) {
        self.relay.spect_seed(SEED);
        let _ = writeln!(self.t, "X {}", SEED);
    }
    /// relay.set_spect (P line): the lobby's SetSpect right after OpenRoom
    fn set_spect(&mut self, room: u32, w8: [u8; 8], engine: u8) {
        let ok = self.relay.set_spect(room, w8, engine);
        let _ = writeln!(self.t, "P {} {} {} {} {}", self.now, room, hexs(&w8), engine, ok as u8);
    }
    /// relay.add_rejoiner (Y line) and a returning station (spectator client) at its own address
    fn add_rejoiner(&mut self, room: u32, spect: u8, aid: u8, sid: u64, time_ms: u64, w8: [u8; 8]) -> usize {
        let t = Ticket::dev(SECRET, "RJ", 16 + spect + 8 * self.spects.len() as u8);
        let ok = self.relay.add_rejoiner(self.now, room, spect, t.clone(), aid);
        let _ = writeln!(self.t, "Y {} {} {} {} {} {}", self.now, room, spect, aid, t.encode(), ok as u8);
        let cfg = SpectClientConfig::new(t, sid, time_ms, w8, [0; 20]);
        self.spects.push((Some(SpectClient::new(cfg)), addr(20 + self.spects.len(), 3)));
        self.spect_up.push(Vec::new());
        self.spects.len() - 1
    }
    /// relay.remove_spectator (Z line)
    fn remove_spectator(&mut self, room: u32, spect: u8) {
        self.relay.remove_spectator(self.now, room, spect);
        let _ = writeln!(self.t, "Z {} {} {}", self.now, room, spect);
    }
    fn sc(&mut self, k: usize) -> &mut SpectClient {
        self.spects[k].0.as_mut().unwrap()
    }
    /// REJOIN_READY on the station's R lane (ds_epoch, n)
    fn rejoin_ready(&mut self, k: usize, epoch: u32, n: u32) {
        let b = RejoinReady { ds_epoch: epoch, n }.encode_body();
        assert!(self.sc(k).link_mut().queue_r_raw(srt::REJOIN_READY, &b, 0, 0).is_ok());
    }
    /// REJOIN_KEYS on the station's U lane in its next step
    fn rejoin_keys(&mut self, k: usize, epoch: u32, first_n: u32, keys: Vec<u16>) {
        let b = RejoinKeys { ds_epoch: epoch, first_n, keys }.encode_body();
        let mut bytes = vec![srt::REJOIN_KEYS];
        bytes.extend_from_slice(&(b.len() as u16).to_le_bytes());
        bytes.extend_from_slice(&b);
        self.spect_up[k].push(OutItem { bytes, prio: prio::U, key: 0, origin_us: 0 });
    }
    /// The station's BYE (it gave up / closed)
    fn spect_leave(&mut self, k: usize) {
        let now = self.now;
        let addr = self.spects[k].1;
        let ds = self.sc(k).leave(now);
        let mut lines = String::new();
        for d in ds {
            let _ = writeln!(lines, "i {} {}", addr, hexs(&d));
            self.relay.on_datagram(now, addr, &d);
        }
        self.spects[k].0 = None;
        // the datagrams go in with the next step (the C++ side reads `i` lines before a step's poll)
        self.pending_lines.push_str(&lines);
    }
    fn ds_epoch_of(&self, k: usize) -> u32 {
        self.spects[k].0.as_ref().and_then(|c| c.sessions.last()).and_then(|w| w.open.as_ref()).map_or(0, |o| o.ds_epoch)
    }
    fn spect_events(&self, k: usize) -> Vec<(u8, u8, u8, u32)> {
        self.spects[k].0.as_ref().map_or(Vec::new(), |c| {
            c.sessions.iter().flat_map(|w| w.events.iter().map(|e| (e.kind, e.aid, e.reason, e.n))).collect()
        })
    }
    fn newest(&self) -> u64 {
        self.relay.snapshot().per_room.first().and_then(|r| r.ds_newest).unwrap_or(0)
    }
}

/// rj_net: hm_net with the room's set store live before the DataSharing open (the lobby's SetSpect at StartGame).
fn rj_net(name: &str, n: usize, hostmig: Option<bool>) -> (Net, Vec<u8>, Vec<u32>) {
    let mut net = Net::new_room(name, n, rj_cfg(), hostmig);
    net.spect_seed();
    net.set_spect(1, RJ_W8, 0);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    let bitmap = ((1u32 << n) - 1) as u16;
    ds_open(&mut net, 1, 1, bitmap);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let aes: Vec<u32> = std::iter::once(0).chain(ids.iter().map(|x| x.1)).collect();
    for i in 0..n {
        let _ = net.take(i);
    }
    (net, aids, aes)
}

/// REJOIN-1 in a LAN room, a child seat: the child drops (K1 statue); its returning station catches up on the set
/// stream, says READY, gets REJOIN_LIVE and drives the seat with its keys (the party recipe) while the others play;
/// it leaves (BYE): the seat is a statue again. A second station first asks with a wrong epoch (REJOIN_REFUSED
/// NO_SESSION), then takes the seat again; the lobby removes it (BYE QUIT). A third one is on the lane when the room
/// closes (ROOM_END, then BYE ROOM_CLOSED). A ticket with a wrong watch identity is refused (BUILD_MISMATCH).
fn sc_rejoin_k1() -> String {
    let (mut net, aids, aes) = rj_net("rejoin_k1", 3, None);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    net.blocked[2] = true;
    for _ in 0..60 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.k1_statues, 1, "the dropped child is a K1 statue");
    // a station with another watch identity is refused at its HELLO
    let bad = net.add_rejoiner(1, 1, aids[2], 0x5E00, 90, [9; 8]);
    let k = net.add_rejoiner(1, 0, aids[2], 0x5E01, 100, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(matches!(net.spects[bad].0.as_ref().unwrap().state, blt2_net::spect_client::SpectClientState::Rejected(4)));
    net.spects[bad].0 = None;
    let epoch = net.ds_epoch_of(k);
    assert_eq!(epoch, 1, "the returning station has the session open");
    let n0 = net.newest() as u32 + 4;
    net.rejoin_ready(k, epoch, n0);
    for f in 0..40u32 {
        let first = net.newest() as u32 + 2;
        let keys: Vec<u16> = (0..4u32).map(|i| (0x0010 << ((first + i + f) % 4)) as u16 | if (first + i) % 9 == 0 { 0x0400 } else { 0 }).collect();
        net.rejoin_keys(k, epoch, first, keys);
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let evs = net.spect_events(k);
    assert!(evs.iter().any(|e| e.0 == 9 && e.1 == aids[2]), "REJOIN_LIVE: {:?}", evs);
    let c = net.relay.spect_counters().clone();
    assert!(c.rejoin_live == 1 && c.rejoin_keys_taken > 20, "{:?}", c);
    net.spect_leave(k);
    for _ in 0..12 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert_eq!(net.relay.spect_counters().rejoin_stops, 1);
    // a second station: a wrong epoch first, then the right one; the lobby removes it
    let k2 = net.add_rejoiner(1, 0, aids[2], 0x5E02, 200, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let n1 = net.newest() as u32 + 3;
    net.rejoin_ready(k2, epoch + 1, n1);
    for _ in 0..4 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
    }
    // REJOIN_REFUSED NO_SESSION names the asked epoch (the station files it as an event outside its session)
    assert_eq!(net.relay.spect_counters().rejoin_refused, 1, "REJOIN_REFUSED NO_SESSION");
    assert!(net.spects[k2].0.as_ref().unwrap().errors.iter().any(|e| e.contains("event 10")), "the refusal reached the station");
    let n2 = net.newest() as u32 + 3;
    net.rejoin_ready(k2, epoch, n2);
    for f in 0..10u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k2, epoch, first, vec![0x0001 << (f % 8), 0x0002, 0, 0x0100]);
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k2).iter().any(|e| e.0 == 9));
    net.remove_spectator(1, 0);
    for _ in 0..6 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
    }
    net.spects[k2].0 = None;
    assert_eq!(net.relay.spect_counters().rejoin_stops, 2);
    // a third station on the lane when the room closes
    let k3 = net.add_rejoiner(1, 2, aids[2], 0x5E03, 300, RJ_W8);
    for _ in 0..30 {
        hm_frame(&mut net, &[0, 1], &aids[..2], 0x07);
    }
    assert!(net.ds_epoch_of(k3) == epoch);
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(40_000);
    assert!(net.spects[k3].0.as_ref().unwrap().room_end, "ROOM_END reached the station");
    net.finish()
}

// ------------------------------------------------------------------ 3.7 P-YEREL-LANSRV: the LAN match recording

const B5_S8: [u8; 8] = [0x5e, 0x11, 0xa7, 0x03, 0x9c, 0x42, 0xd0, 0x6b];
const B5_CREATED: u64 = 1_800_000_000;

/// A setup block with three names, friend tokens, rule and seed (synthetic).
fn b5_block() -> Vec<u8> {
    let mut b = vec![0u8; 0x128];
    for (aid, name) in ["Ali", "Bea \"7\"", "Cem\u{e7}"].iter().enumerate() {
        for (i, u) in name.encode_utf16().take(10).enumerate() {
            b[0x24 * aid + 2 + 2 * i..0x24 * aid + 4 + 2 * i].copy_from_slice(&u.to_le_bytes());
        }
        for i in 0..12 {
            b[0x24 * aid + 0x18 + i] = 0xA0 + i as u8 + aid as u8;
        }
    }
    b[0x120] = 0x06;
    b[0x122] = 0x03;
    b[0x124..0x128].copy_from_slice(&0x1234_5678u32.to_le_bytes());
    b
}

/// tests/spectate.rs setup_frame: the block in a port-14 MP frame (type 1, flags 3, total 0x128)
fn b5_setup_frame(block: &[u8]) -> Vec<u8> {
    let len = 8 + block.len();
    let hdr: u16 = 0x8000 | 0x1000 | 0x0800 | (14 << 8) | (len / 2) as u16;
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(&1u16.to_le_bytes());
    f.extend_from_slice(&3u16.to_le_bytes());
    f.extend_from_slice(&(block.len() as u32).to_le_bytes());
    f.extend_from_slice(block);
    f.extend_from_slice(&7u16.to_le_bytes());
    f.extend_from_slice(&0x00FEu16.to_le_bytes());
    f
}

impl Net {
    fn replays_on(&mut self) {
        self.relay.replays_enable(true);
        let _ = writeln!(self.t, "B5 {} {}", self.now, self.relay.replays_on() as u8);
    }
    fn set_spect_sim(&mut self, room: u32, s8: [u8; 8]) {
        let ok = self.relay.set_spect_sim(room, s8);
        let _ = writeln!(self.t, "PS {} {} {} {}", self.now, room, hexs(&s8), ok as u8);
    }
    /// take_replay_captures (BC) and every capture's file (BF)
    fn b5_take(&mut self) -> usize {
        let caps = self.relay.take_replay_captures();
        let mut l = format!("BC {} {}", self.now, caps.len());
        for c in &caps {
            let _ = write!(l, " {}:{}:{}:{}:{}", c.end, c.records.len(), c.last_n.map_or("-".to_string(), |n| n.to_string()), c.bytes, self.relay.replay_mac_overflow());
        }
        let _ = writeln!(self.t, "{}", l);
        for (k, c) in caps.iter().enumerate() {
            match blt2_net::replay_store::build_file(c, B5_CREATED) {
                Ok(b) => {
                    let _ = writeln!(self.t, "BF {} {} {}", k, B5_CREATED, hexs(&b.bytes));
                }
                Err(e) => {
                    let why = format!("{:?}", e);
                    let why = why.split('(').next().unwrap_or("?").to_string();
                    let _ = writeln!(self.t, "BF {} {} refused:{}", k, B5_CREATED, why);
                }
            }
        }
        caps.len()
    }
}

/// 3.7 P-YEREL-LANSRV (net/blt2-net/tests/replays.rs play_lan_match on this harness): a LAN room with the return on records
/// (`--replays on`). Session 1: the parent's sim8 (REPLAY-SIMID), the setup block in a round, 700 frames of three stations,
/// the parent's DS_CLOSE: one capture (END_CLOSE) whose stored file the C++ writer must produce byte for byte (rev 2,
/// "sim8", the friend tokens zeroed, the stable virtual MACs). Session 2: a new epoch, 40 frames, the room closes while it
/// is open: the room-closing capture (END_ROOM_CLOSED), too short to store (refused as in Rust).
fn sc_b5_lan() -> String {
    let (mut net, aids, aes) = rj_net("b5_lan", 3, None);
    net.replays_on();
    net.set_spect_sim(1, B5_S8);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    let block = b5_block();
    let rd = WmRound { bss_epoch: 1, assoc_epoch: 0, round: 200, flags: 0, pkts: vec![WmPacket { dest: 0xFFFF, port: 0, prio: 1, data: b5_setup_frame(&block) }] };
    assert!(net.c(0).send_r(&Record::WmRound(rd), false));
    for _ in 0..700 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert!(net.newest() >= 680, "newest {}", net.newest());
    assert_eq!(net.b5_take(), 0, "nothing before the session ends");
    let close = DsClose { ds_epoch: 1, aid: 0, reason: 0, final_n: None };
    net.c(0).send_r(&Record::DsClose(close), true);
    net.run(30_000);
    assert_eq!(net.b5_take(), 1, "the session's CLOSE hands it over");
    for i in 0..3 {
        let _ = net.take(i);
    }
    let bitmap = 0x07u16;
    ds_open(&mut net, 2, 1, bitmap);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(20_000);
    net.b5_take();
    assert_eq!(net.relay.spect_counters().b5_captures, 2);
    net.finish()
}

/// REJOIN-1 in a LAN room with host migration, the host seat: the parent drops (host statue); its returning station
/// drives aid 0 (host_statue_record with its keys at +0x08) from the agreed set while the children play. A station
/// given a LIVE child's seat is refused (REJOIN_REFUSED NOT_STATUE). The station's session times out (no traffic):
/// the drive stops.
fn sc_rejoin_host() -> String {
    let (mut net, aids, aes) = rj_net("rejoin_host", 3, Some(true));
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    net.blocked[0] = true;
    for _ in 0..60 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1, "the dropped host is a host statue");
    let live = net.add_rejoiner(1, 1, aids[1], 0x6E01, 100, RJ_W8);
    let k = net.add_rejoiner(1, 0, 0, 0x6E00, 100, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    let epoch = net.ds_epoch_of(k);
    assert_eq!(epoch, 1);
    let n = net.newest() as u32 + 3;
    net.rejoin_ready(live, epoch, n);
    net.rejoin_ready(k, epoch, n);
    for f in 0..30u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0040 | (f as u16 & 3), 0x0080, 0x2000, 0x0001]);
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert!(net.spect_events(live).iter().any(|e| e.0 == 10 && e.2 == 1), "a live seat: NOT_STATUE");
    assert!(net.spect_events(k).iter().any(|e| e.0 == 9 && e.1 == 0), "REJOIN_LIVE for aid 0");
    // both stations go silent: their sessions time out (t_drop 1 s), the drive stops
    net.spects[k].0 = None;
    net.spects[live].0 = None;
    for _ in 0..80 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert_eq!(net.relay.spect_counters().rejoin_stops, 1);
    assert_eq!(net.relay.spect_counters().drop_timeout, 2);
    net.finish()
}

// ------------------------------------------------------------------ 3.5 BOT-2: BOT-1's takeover in a LAN room

impl Net {
    /// TAKE_READY on the newcomer's R lane (ds_epoch, n, com_mask)
    fn take_ready(&mut self, k: usize, epoch: u32, n: u32, com_mask: u8) {
        self.take_ready_free(k, epoch, n, com_mask, 0);
    }
    /// GEC-1: TAKE_READY with the empty seats (free_mask; 0 = BOT-1's record byte for byte)
    fn take_ready_free(&mut self, k: usize, epoch: u32, n: u32, com_mask: u8, free_mask: u8) {
        let b = TakeReady { ds_epoch: epoch, n, com_mask, free_mask }.encode_body();
        assert!(self.sc(k).link_mut().queue_r_raw(srt::TAKE_READY, &b, 0, 0).is_ok());
    }
}

/// A LAN relay with the match return and the takeover (blt2-server `--mode lan --rejoin on --takeover on`).
fn tk_cfg(takeover: bool) -> RelayConfig {
    hm_cfg(|c| {
        c.spectate = true;
        c.rejoin = true;
        c.takeover = takeover;
    })
}

/// tk_net: rj_net with the whole aid bitmap (aids n..7 are the game's computer seats: in the bitmap, never associated).
fn tk_net(name: &str, n: usize, hostmig: Option<bool>, takeover: bool) -> (Net, Vec<u8>, Vec<u32>) {
    let mut net = Net::new_room(name, n, tk_cfg(takeover), hostmig);
    net.spect_seed();
    net.set_spect(1, RJ_W8, 0);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    ds_open(&mut net, 1, 1, 0xFF);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let aes: Vec<u32> = std::iter::once(0).chain(ids.iter().map(|x| x.1)).collect();
    for i in 0..n {
        let _ = net.take(i);
    }
    (net, aids, aes)
}

/// BOT-1 in a LAN room: two players (aids 0, 1) and the game's computer seats 2..7. A newcomer (TAKE_AID ticket) catches
/// up, asks with a wrong epoch (REJOIN_REFUSED NO_SESSION), then with its game's computer seats (REJOIN_LIVE aid 2 from
/// S): its keys drive seat 2, whose records carry the mark (+0x0B = 0xB1) until the parent's flag2 names the seat
/// (SpectState "taken2"), then for the tail, then the plain drive. A second newcomer gets seat 3; a third asks for a
/// mask whose seats are all members (NO_SEAT); a returning station's session sending TAKE_READY is a protocol error
/// (BYE). The first newcomer leaves (BYE): seat 2 stands as a statue; the second is removed by the lobby; the room closes.
fn sc_take() -> String {
    let (mut net, aids, aes) = tk_net("take", 2, None, true);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let k = net.add_rejoiner(1, 0, TAKE_AID, 0x7E01, 100, RJ_W8);
    let k2 = net.add_rejoiner(1, 1, TAKE_AID, 0x7E02, 110, RJ_W8);
    // a returning-station ticket of a live child seat (its TAKE_READY is a protocol error)
    let r = net.add_rejoiner(1, 2, aids[1], 0x7E03, 120, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let epoch = net.ds_epoch_of(k);
    assert_eq!(epoch, 1, "the newcomer has the session open");
    let n0 = net.newest() as u32 + 4;
    net.take_ready(k, epoch + 1, n0, 0xFC);
    net.take_ready(r, epoch, n0, 0xFC);
    for _ in 0..4 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k).is_empty() || net.spects[k].0.as_ref().unwrap().errors.iter().any(|e| e.contains("event 10")));
    assert_eq!(net.relay.spect_counters().drop_protocol, 1, "TAKE_READY from a returning station's session");
    net.spects[r].0 = None;
    let n1 = net.newest() as u32 + 4;
    net.take_ready(k, epoch, n1, 0xFC);
    for f in 0..20u32 {
        let first = net.newest() as u32 + 2;
        let keys: Vec<u16> = (0..4u32).map(|i| (0x0010 << ((first + i + f) % 4)) as u16).collect();
        net.rejoin_keys(k, epoch, first, keys);
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let evs = net.spect_events(k);
    assert!(evs.iter().any(|e| e.0 == 9 && e.1 == 2), "REJOIN_LIVE seat 2: {:?}", evs);
    // the second newcomer: seat 3; a third mask with members only: NO_SEAT
    let n2 = net.newest() as u32 + 4;
    net.take_ready(k2, epoch, n2, 0x0C);
    for f in 0..10u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0001 << (f % 8), 0x0002, 0, 0x0100]);
        net.rejoin_keys(k2, epoch, first, vec![0x0004, 0x0008, 0x0400, 0]);
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k2).iter().any(|e| e.0 == 9 && e.1 == 3), "REJOIN_LIVE seat 3: {:?}", net.spect_events(k2));
    let k3 = net.add_rejoiner(1, 3, TAKE_AID, 0x7E04, 130, RJ_W8);
    for _ in 0..30 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let n3 = net.newest() as u32 + 4;
    net.take_ready(k3, epoch, n3, 0x0E);
    // the parent's game names seat 2 (its round start): the mark stays for the tail, then the plain drive
    for f in 0..30u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0020, 0x0040 | (f as u16 & 1), 0x0080, 0]);
        hm_frame(&mut net, &[0, 1], &aids, 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k3).iter().any(|e| e.0 == 10 && e.2 == 5), "NO_SEAT: {:?}", net.spect_events(k3));
    let c = net.relay.spect_counters().clone();
    assert!(c.take_live == 2 && c.take_refused == 2 && c.take_done == 1, "{:?}", c);
    assert!(net.relay_events.iter().any(|e| matches!(e, RelayEvent::SpectState { state, .. } if *state == "taken2")), "taken2");
    net.spect_leave(k);
    for _ in 0..12 {
        hm_frame(&mut net, &[0, 1], &aids, 0x07);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    net.remove_spectator(1, 1);
    for _ in 0..6 {
        hm_frame(&mut net, &[0, 1], &aids, 0x07);
    }
    net.spects[k2].0 = None;
    assert_eq!(net.relay.spect_counters().rejoin_stops, 2);
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(40_000);
    net.finish()
}

/// GEC-1 (`docs/v35/GEC-1.md`): a newcomer joins an EMPTY seat. Two players (aids 0, 1), the game's computer seats 2, 3
/// and empty seats 4..7 (all in the aid bitmap). The first newcomer asks with both masks: it gets empty seat 4 (an empty
/// seat first), marked until the parent's flag2 names it ("taken4"); the second asks with empty seat 4 (a member now)
/// and the computer seats: it gets computer seat 2; the third asks for empty seat 4 alone: NO_SEAT; a TAKE_READY whose
/// empty and computer masks overlap is a protocol error (BYE). The room closes.
fn sc_take_free() -> String {
    let (mut net, aids, aes) = tk_net("take_free", 2, None, true);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let k = net.add_rejoiner(1, 0, TAKE_AID, 0x7F01, 100, RJ_W8);
    let k2 = net.add_rejoiner(1, 1, TAKE_AID, 0x7F02, 110, RJ_W8);
    let k3 = net.add_rejoiner(1, 2, TAKE_AID, 0x7F03, 120, RJ_W8);
    let k4 = net.add_rejoiner(1, 3, TAKE_AID, 0x7F04, 130, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let epoch = net.ds_epoch_of(k);
    assert_eq!(epoch, 1, "the newcomer has the session open");
    let n1 = net.newest() as u32 + 4;
    net.take_ready_free(k, epoch, n1, 0x0C, 0xF0);
    for f in 0..12u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0010 << (f % 4), 0x0001, 0, 0x0200]);
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k).iter().any(|e| e.0 == 9 && e.1 == 4), "REJOIN_LIVE empty seat 4: {:?}", net.spect_events(k));
    let n2 = net.newest() as u32 + 4;
    net.take_ready_free(k2, epoch, n2, 0x0C, 0x10);
    for f in 0..10u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0002, 0x0001 << (f % 8), 0, 0]);
        net.rejoin_keys(k2, epoch, first, vec![0x0008, 0x0004, 0, 0x0400]);
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k2).iter().any(|e| e.0 == 9 && e.1 == 2), "REJOIN_LIVE computer seat 2: {:?}", net.spect_events(k2));
    let n3 = net.newest() as u32 + 4;
    net.take_ready_free(k3, epoch, n3, 0x00, 0x10);
    net.take_ready_free(k4, epoch, n3, 0x0C, 0x0C);
    // the parent's game names seat 4 (its round start), then seat 2
    for f in 0..30u32 {
        let first = net.newest() as u32 + 2;
        net.rejoin_keys(k, epoch, first, vec![0x0020, 0x0040 | (f as u16 & 1), 0x0080, 0]);
        hm_frame(&mut net, &[0, 1], &aids, if f < 15 { 0x13 } else { 0x17 });
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert!(net.spect_events(k3).iter().any(|e| e.0 == 10 && e.2 == 5), "NO_SEAT: {:?}", net.spect_events(k3));
    let c = net.relay.spect_counters().clone();
    assert!(c.take_live == 2 && c.take_refused == 1 && c.take_done == 2, "{:?}", c);
    assert_eq!(c.drop_protocol, 1, "overlapping masks");
    for st in ["taken4", "taken2"] {
        assert!(net.relay_events.iter().any(|e| matches!(e, RelayEvent::SpectState { state, .. } if *state == st)), "{}", st);
    }
    net.spects[k4].0 = None;
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(40_000);
    net.finish()
}

/// BOT-1 with host migration: the parent drops (host statue): a newcomer's TAKE_READY is refused (HOST_GONE).
fn sc_take_host() -> String {
    let (mut net, aids, aes) = tk_net("take_host", 3, Some(true), true);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    let k = net.add_rejoiner(1, 0, TAKE_AID, 0x8E01, 100, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    net.blocked[0] = true;
    for _ in 0..60 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1, "the dropped host is a host statue");
    let epoch = net.ds_epoch_of(k);
    let n = net.newest() as u32 + 3;
    net.take_ready(k, epoch, n, 0xF8);
    for _ in 0..10 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07);
        kids_reply(&mut net, &[1, 2], &aids, &aes, 1);
    }
    assert!(net.spect_events(k).iter().any(|e| e.0 == 10 && e.2 == 6), "HOST_GONE: {:?}", net.spect_events(k));
    net.finish()
}

/// BOT-1 off (`--rejoin on` without `--takeover`): a TAKE_AID ticket is refused; a returning station's TAKE_READY is a
/// protocol error.
fn sc_take_off() -> String {
    let (mut net, aids, aes) = tk_net("take_off", 2, None, false);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let _ = net.add_rejoiner(1, 0, TAKE_AID, 0x9E01, 100, RJ_W8);
    net.spects[0].0 = None;
    let r = net.add_rejoiner(1, 1, aids[1], 0x9E02, 110, RJ_W8);
    for _ in 0..40 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    let epoch = net.ds_epoch_of(r);
    let n = net.newest() as u32 + 3;
    net.take_ready(r, epoch, n, 0xFC);
    for _ in 0..6 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03);
        kids_reply(&mut net, &[1], &aids, &aes, 1);
    }
    assert_eq!(net.relay.spect_counters().drop_protocol, 1);
    assert_eq!(net.relay.spect_counters().take_tickets, 0);
    // the room closes (the transcript ends on a step with output: the C++ replay runs every step up to it)
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(40_000);
    net.finish()
}

// ------------------------------------------------------------------ 3.6 DURUM-LANSRV: the round-start state (SPEC_SEED)
//
// The cases of net/blt2-net/tests/seed.rs on the LAN harness (the C++ LAN server's relay): extra lines
//   AS <now> <room> <spect> <ticket> <ok>      relay.add_spectator (the match parent's uploader / a plain spectator)
//   G <now> <room> <spect> <role> <ok>         relay.seed_role
//   N <now> <room> <spect> <accept 0|1> <ok>   relay.seed_answer
//   M <now> <room max> <relay max>             relay.seed_caps (0 = the constants)
//   KD <key>=<value> ...                       relay.seed_counters() at the end (seed on only; refused.<code>)
// and cfg `seed=1`. The containers are small (the uploads are written in full).

use blt2_net::seed_wire::{box_kind, point, seed_role, status as sst, SeedOpen, SeedRec, SEED_DATA_MAX, SEED_FULL_MAX, SEED_UPLOAD_IDLE_US, SYNC_CAP_US};
use blt2_net::spect_wire::{req_flags, SpecReq, SERVER_FLAG_SEED, SERVER_FLAG_SPECTATE};

const SD_W8: [u8; 8] = RJ_W8;

fn sd_cfg(seed: bool) -> RelayConfig {
    hm_cfg(|c| {
        c.spectate = true;
        c.rejoin = true;
        c.takeover = true;
        c.seed = seed;
    })
}

/// A B2DZ v1 container of `size` bytes (seed.rs boxc: the room's ROM is the all-zero SHA-1).
fn sd_box(kind: u8, pt: u8, key: (u32, u32), base: (u32, u32), size: usize, fill: u8) -> Vec<u8> {
    let game = "0".repeat(40);
    let mut b = vec![0u8; 112];
    b[..4].copy_from_slice(b"B2DZ");
    b[4..6].copy_from_slice(&1u16.to_le_bytes());
    b[6..8].copy_from_slice(&((112 + 8 + 40) as u16).to_le_bytes());
    b[8] = kind;
    b[9] = pt;
    b[12..16].copy_from_slice(&key.0.to_le_bytes());
    b[16..20].copy_from_slice(&key.1.to_le_bytes());
    b[56..60].copy_from_slice(&base.0.to_le_bytes());
    b[60..64].copy_from_slice(&base.1.to_le_bytes());
    b[104] = 4;
    b[105] = 4;
    b[106] = 40;
    b.extend_from_slice(b"st01cl01");
    b.extend_from_slice(game.as_bytes());
    let mut x = fill as u32 | 1;
    while b.len() < size {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b.push(x as u8);
    }
    b.truncate(size);
    let t = size as u32;
    b[108..112].copy_from_slice(&t.to_le_bytes());
    b
}

/// A delta names its base's state SHA-256 (container offset 64..96 = the base's 24..56)
fn sd_delta(key: (u32, u32), base: &[u8], base_key: (u32, u32), size: usize, fill: u8) -> Vec<u8> {
    let mut d = sd_box(box_kind::DELTA, point::J, key, base_key, size, fill);
    d[64..96].copy_from_slice(&base[24..56]);
    d
}

fn sd_open(data: &[u8], kind: u8, pt: u8, key: (u32, u32), base: (u32, u32), xfer: u32) -> SeedOpen {
    SeedOpen {
        box_kind: kind,
        point: pt,
        xfer,
        ds_epoch: key.0,
        n: key.1,
        size: data.len() as u32,
        sha256: blt2_net::lobby_chan::sha256(&[data]),
        base_epoch: base.0,
        base_n: base.1,
        watch8: SD_W8,
    }
}

fn sd_recs(open: &SeedOpen, data: &[u8]) -> Vec<SeedRec> {
    let mut recs = vec![SeedRec::Open(open.clone())];
    for (k, c) in data.chunks(SEED_DATA_MAX).enumerate() {
        recs.push(SeedRec::Data { xfer: open.xfer, offset: (k * SEED_DATA_MAX) as u32, data: c.to_vec() });
    }
    recs.push(SeedRec::End { xfer: open.xfer, size: data.len() as u32 });
    recs
}

/// The complete containers a client received (OPEN..END) and its STATUS codes, in order (seed.rs received).
fn sd_received(c: &SpectClient) -> (Vec<(SeedOpen, Vec<u8>)>, Vec<u8>) {
    let mut out = Vec::new();
    let mut st = Vec::new();
    let mut cur: Option<(SeedOpen, Vec<u8>)> = None;
    for r in &c.seeds {
        match r {
            SeedRec::Open(o) => cur = Some((o.clone(), Vec::new())),
            SeedRec::Data { data, .. } => {
                if let Some((_, b)) = cur.as_mut() {
                    b.extend_from_slice(data);
                }
            }
            SeedRec::End { .. } => {
                if let Some(x) = cur.take() {
                    out.push(x);
                }
            }
            SeedRec::Status { code, .. } => st.push(*code),
            SeedRec::Ready { .. } => panic!("READY from the relay"),
        }
    }
    (out, st)
}

/// The running match the seed scenarios use: the live stations, their aids and assoc epochs
struct SdM {
    live: Vec<usize>,
    aids: Vec<u8>,
    aes: Vec<u32>,
    flag2: u8,
}

impl Net {
    /// relay.add_spectator (AS line) and a spectator client (no_req: the uploader, which sends no SPEC_REQ)
    fn add_spectator_c(&mut self, room: u32, spect: u8, sid: u64, time_ms: u64, no_req: bool) -> usize {
        let t = Ticket::dev(SECRET, "SD", 64 + spect + 8 * self.spects.len() as u8);
        let ok = self.relay.add_spectator(self.now, room, spect, t.clone());
        let _ = writeln!(self.t, "AS {} {} {} {} {}", self.now, room, spect, t.encode(), ok as u8);
        let mut cfg = SpectClientConfig::new(t, sid, time_ms, SD_W8, [0; 20]);
        cfg.no_req = no_req;
        self.spects.push((Some(SpectClient::new(cfg)), addr(20 + self.spects.len(), 3)));
        self.spect_up.push(Vec::new());
        self.spects.len() - 1
    }
    /// relay.add_rejoiner (Y line) with a newcomer's ticket whose client never acks (no_ack: a stuck transfer)
    fn add_rejoiner_cfg(&mut self, room: u32, spect: u8, aid: u8, sid: u64, time_ms: u64, no_ack: bool) -> usize {
        let t = Ticket::dev(SECRET, "RJ", 16 + spect + 8 * self.spects.len() as u8);
        let ok = self.relay.add_rejoiner(self.now, room, spect, t.clone(), aid);
        let _ = writeln!(self.t, "Y {} {} {} {} {} {}", self.now, room, spect, aid, t.encode(), ok as u8);
        let mut cfg = SpectClientConfig::new(t, sid, time_ms, SD_W8, [0; 20]);
        cfg.no_ack = no_ack;
        cfg.req = SpecReq { flags: req_flags::NEXT_SESSION, codecs: 1, resume_epoch: 0, resume_n: 0 };
        self.spects.push((Some(SpectClient::new(cfg)), addr(20 + self.spects.len(), 3)));
        self.spect_up.push(Vec::new());
        self.spects.len() - 1
    }
    /// 3.6 SEED-KUYRUK: relay.add_spectator (AS line) and an uploader's client that never acks (a flood of refusals)
    fn add_spectator_no_ack(&mut self, room: u32, spect: u8, sid: u64, time_ms: u64) -> usize {
        let k = self.add_spectator_c(room, spect, sid, time_ms, true);
        let t = self.spects[k].0.as_ref().unwrap().cfg.ticket.clone();
        let mut cfg = SpectClientConfig::new(t, sid, time_ms, SD_W8, [0; 20]);
        cfg.no_req = true;
        cfg.no_ack = true;
        self.spects[k].0 = Some(SpectClient::new(cfg));
        k
    }
    fn seed_role(&mut self, room: u32, spect: u8, r: u8) -> bool {
        let ok = self.relay.seed_role(self.now, room, spect, r);
        let _ = writeln!(self.t, "G {} {} {} {} {}", self.now, room, spect, r, ok as u8);
        ok
    }
    fn seed_answer(&mut self, room: u32, spect: u8, accept: bool) -> bool {
        let ok = self.relay.seed_answer(self.now, room, spect, accept);
        let _ = writeln!(self.t, "N {} {} {} {} {}", self.now, room, spect, accept as u8, ok as u8);
        ok
    }
    fn seed_caps(&mut self, room: usize, relay: usize) {
        self.relay.seed_caps(room, relay);
        let _ = writeln!(self.t, "M {} {} {}", self.now, room, relay);
    }
    fn seed_epoch(&self) -> u32 {
        self.relay.seed_ds_epoch(1).expect("the match runs")
    }
}

/// One frame of the running match (the members keep playing while the seed traffic flows)
fn sd_frame(net: &mut Net, m: &SdM) {
    if m.live.is_empty() {
        net.run(17_000);
        return;
    }
    let aids: Vec<u8> = m.live.iter().map(|&i| m.aids[i]).collect();
    hm_frame(net, &m.live, &aids, m.flag2);
    let kids: Vec<usize> = m.live.iter().copied().filter(|&i| i != 0).collect();
    kids_reply(net, &kids, &m.aids, &m.aes, 1);
}

/// Send `recs` from spectator client `k` as fast as its R window allows; then (wait) the relay's STATUS for that xfer
fn sd_send(net: &mut Net, m: &SdM, k: usize, recs: &[SeedRec], wait: Option<u32>) -> u8 {
    let mut i = 0;
    for _ in 0..600 {
        while i < recs.len() && net.sc(k).send_seed(&recs[i]) {
            i += 1;
        }
        sd_frame(net, m);
        if i == recs.len() {
            let Some(x) = wait else { return 0 };
            let got = net.sc(k).seeds.iter().rev().find_map(|r| match r {
                SeedRec::Status { code, xfer, .. } if *xfer == x => Some(*code),
                _ => None,
            });
            if let Some(c) = got {
                return c;
            }
        }
    }
    panic!("no STATUS for xfer {:?} ({} of {} records sent)", wait, i, recs.len());
}

fn sd_box_send(net: &mut Net, m: &SdM, k: usize, open: &SeedOpen, data: &[u8]) -> u8 {
    let recs = sd_recs(open, data);
    sd_send(net, m, k, &recs, Some(open.xfer))
}

fn sd_ready(net: &mut Net, m: &SdM, k: usize, key: (u32, u32)) {
    assert!(net.sc(k).send_seed(&SeedRec::Ready { ds_epoch: key.0, n: key.1 }));
    for _ in 0..6 {
        sd_frame(net, m);
    }
}

fn sd_until(net: &mut Net, m: &SdM, k: usize, boxes: usize) {
    for _ in 0..400 {
        if sd_received(net.spects[k].0.as_ref().unwrap()).0.len() >= boxes {
            return;
        }
        sd_frame(net, m);
    }
    panic!("{} containers by now", boxes);
}

/// The LAN room of the seed scenarios: tk_net (n stations, the match runs) with the parent's uploader at index 0
fn sd_net(name: &str, n: usize, hostmig: Option<bool>, on: bool) -> (Net, SdM, usize) {
    let mut net = Net::new_room(name, n, sd_cfg(on), hostmig);
    net.spect_seed();
    net.set_spect(1, SD_W8, 0);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    ds_open(&mut net, 1, 1, 0xFF);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let aes: Vec<u32> = std::iter::once(0).chain(ids.iter().map(|x| x.1)).collect();
    for i in 0..n {
        let _ = net.take(i);
    }
    let m = SdM { live: (0..n).collect(), aids, aes, flag2: ((1u32 << n) - 1) as u8 };
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    let up = net.add_spectator_c(1, 0, 0x5D00, 90, true);
    assert_eq!(net.seed_role(1, 0, seed_role::HOST), on);
    for _ in 0..20 {
        sd_frame(&mut net, &m);
    }
    assert!(net.sc(up).welcome.is_some(), "the uploader is bound");
    (net, m, up)
}

fn sd_close(mut net: Net) -> String {
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(40_000);
    net.finish()
}

/// seed.rs a_granted_newcomer_gets_base_and_j_then_ready_and_done (+ roles_need_their_kind_of_ticket): the uploader's
/// WELCOME carries SEED; a plain spectator's does not and it never sees SPEC_SEED; an asked newcomer gets nothing before
/// the yes; then GRANTED and the base, the J's delta, READY for a wrong key (READY_BAD), its own (READY_OK), the next R
/// (done). Roles on the wrong kind of ticket are refused.
fn sc_seed_flow() -> String {
    let (mut net, m, up) = sd_net("seed_flow", 2, None, true);
    let ep = net.seed_epoch();
    assert_eq!(net.sc(up).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
    let obs = net.add_spectator_c(1, 2, 0x5D02, 92, false);
    assert!(!net.seed_role(1, 2, seed_role::ASKED), "a newcomer's role on a plain ticket");
    let r1 = (ep, 100);
    let base = sd_box(box_kind::FULL, point::R, r1, (0, 0), 6_000, 1);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), sst::STORED);
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D01, 91, false);
    assert!(!net.seed_role(1, 1, seed_role::HOST), "the uploader's role on a take ticket");
    assert!(net.seed_role(1, 1, seed_role::ASKED));
    assert!(!net.seed_role(1, 5, seed_role::OWN), "no ticket");
    for _ in 0..30 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.sc(nc).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
    assert!(net.sc(nc).seeds.is_empty());
    assert_eq!(net.relay.seed_joiner(1, 1), Some("asked"));
    assert!(net.seed_answer(1, 1, true));
    assert!(!net.seed_answer(1, 1, true), "answered once");
    sd_until(&mut net, &m, nc, 1);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("waiting"));
    let j1 = (ep, 1500);
    let delta = sd_delta(j1, &base, r1, 2_500, 2);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&delta, box_kind::DELTA, point::J, j1, r1, 2), &delta), sst::STORED);
    sd_until(&mut net, &m, nc, 2);
    for _ in 0..4 {
        sd_frame(&mut net, &m);
    }
    let (got, st) = sd_received(net.spects[nc].0.as_ref().unwrap());
    assert_eq!((got[0].1.clone(), got[1].1.clone()), (base.clone(), delta.clone()));
    assert_eq!(st, vec![sst::GRANTED]);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("sent"));
    sd_ready(&mut net, &m, nc, (ep, 7));
    assert_eq!(net.relay.seed_joiner(1, 1), Some("sent"));
    sd_ready(&mut net, &m, nc, j1);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("ready"));
    let r2 = (ep, 1800);
    let base2 = sd_box(box_kind::FULL, point::R, r2, (0, 0), 5_000, 3);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&base2, box_kind::FULL, point::R, r2, (0, 0), 3), &base2), sst::STORED);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("done"));
    let (_, st) = sd_received(net.spects[nc].0.as_ref().unwrap());
    assert_eq!(st, vec![sst::GRANTED, sst::READY_BAD, sst::READY_OK]);
    let o = net.spects[obs].0.as_ref().unwrap();
    assert_eq!(o.welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE);
    assert!(o.seeds.is_empty());
    let c = net.relay.seed_counters().clone();
    assert_eq!((c.stored_r, c.stored_j, c.granted, c.ready, c.done), (2, 1, 1, 1, 1));
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    sd_close(net)
}

/// seed.rs bad_containers_are_refused_and_the_room_goes_on: every refusal is a STATUS to the uploader (NO_BASE,
/// TOO_LARGE, BAD_SHA, IDENTITY twice, HEADER twice, NO_SESSION, BAD_DATA, FULL, TIMEOUT), then a good one is stored, a
/// delta against another capture of its base is NO_BASE; a newcomer's session that uploads is the protocol error.
fn sc_seed_refuse() -> String {
    let (mut net, m, up) = sd_net("seed_refuse", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let good = sd_box(box_kind::FULL, point::R, r1, (0, 0), 6_000, 1);
    let mut x = 10;
    let mut try_box = |net: &mut Net, o: SeedOpen, data: &[u8]| -> u8 {
        x += 1;
        let mut o = o;
        o.xfer = x;
        sd_box_send(net, &m, up, &o, data)
    };
    let d = sd_delta((ep, 200), &good, r1, 2_000, 2);
    assert_eq!(try_box(&mut net, sd_open(&d, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d), sst::NO_BASE);
    let mut o = sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 0);
    o.size = (SEED_FULL_MAX + 1) as u32;
    o.xfer = 100;
    assert_eq!(sd_send(&mut net, &m, up, &[SeedRec::Open(o)], Some(100)), sst::TOO_LARGE);
    let mut bad = good.clone();
    bad[5000] ^= 0x40;
    assert_eq!(try_box(&mut net, sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &bad), sst::BAD_SHA);
    let mut o = sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 0);
    o.watch8 = *b"OTHER\0\0\0";
    assert_eq!(try_box(&mut net, o, &good), sst::IDENTITY);
    let mut g = good.clone();
    g[120] = b'1';
    assert_eq!(try_box(&mut net, sd_open(&g, box_kind::FULL, point::R, r1, (0, 0), 0), &g), sst::IDENTITY);
    let h = sd_box(box_kind::FULL, point::R, (ep, 101), (0, 0), 6_000, 1);
    assert_eq!(try_box(&mut net, sd_open(&h, box_kind::FULL, point::R, r1, (0, 0), 0), &h), sst::HEADER);
    let mut z = good.clone();
    z[0] = b'X';
    assert_eq!(try_box(&mut net, sd_open(&z, box_kind::FULL, point::R, r1, (0, 0), 0), &z), sst::HEADER);
    assert_eq!(try_box(&mut net, sd_open(&good, box_kind::FULL, point::R, (ep + 1, 100), (0, 0), 0), &good), sst::NO_SESSION);
    let o = sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 101);
    let recs = vec![SeedRec::Open(o), SeedRec::Data { xfer: 101, offset: 7, data: good[7..100].to_vec() }];
    assert_eq!(sd_send(&mut net, &m, up, &recs, Some(101)), sst::BAD_DATA);
    net.seed_caps(5_000, 0);
    assert_eq!(try_box(&mut net, sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &good), sst::FULL);
    net.seed_caps(0, 0);
    assert_eq!(net.relay.seed_bytes(None), 0, "nothing held after the refusals");
    // a stalled upload: TIMEOUT after the idle limit (the room keeps playing)
    let o = sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 102);
    sd_send(&mut net, &m, up, &[SeedRec::Open(o), SeedRec::Data { xfer: 102, offset: 0, data: good[..1000].to_vec() }], None);
    let frames = (SEED_UPLOAD_IDLE_US / 17_000) as usize + 30;
    for _ in 0..frames {
        sd_frame(&mut net, &m);
    }
    assert!(net.sc(up).seeds.iter().any(|r| matches!(r, SeedRec::Status { code: sst::TIMEOUT, xfer: 102, .. })));
    assert_eq!(net.relay.seed_bytes(None), 0);
    assert_eq!(try_box(&mut net, sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &good), sst::STORED);
    let mut d2 = sd_delta((ep, 200), &good, r1, 2_000, 2);
    d2[64] ^= 1;
    assert_eq!(try_box(&mut net, sd_open(&d2, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d2), sst::NO_BASE);
    assert_eq!(try_box(&mut net, sd_open(&d, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d), sst::STORED);
    // the newcomer side may not upload: the protocol error of the lane
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D11, 95, false);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    for _ in 0..30 {
        sd_frame(&mut net, &m);
    }
    let before = net.relay.spect_counters().drop_protocol;
    sd_send(&mut net, &m, nc, &[SeedRec::Open(sd_open(&good, box_kind::FULL, point::R, r1, (0, 0), 1))], None);
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.relay.spect_counters().drop_protocol, before + 1);
    sd_close(net)
}

/// seed.rs a_slow_newcomer_moves_to_the_next_round: past the one-minute cap without READY = MISSED (a READY for the
/// missed J is READY_BAD); the next R and J reach it; an R before READY is a miss too; the third miss = FAILED, nothing
/// more is sent. The match idles during the minute (keepalives only).
fn sc_seed_slow() -> String {
    let (mut net, m, up) = sd_net("seed_slow", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let b1 = sd_box(box_kind::FULL, point::R, r1, (0, 0), 4_000, 1);
    sd_box_send(&mut net, &m, up, &sd_open(&b1, box_kind::FULL, point::R, r1, (0, 0), 1), &b1);
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D21, 96, false);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    let j1 = (ep, 900);
    let d1 = sd_delta(j1, &b1, r1, 1_500, 2);
    sd_box_send(&mut net, &m, up, &sd_open(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1);
    sd_until(&mut net, &m, nc, 2);
    // the minute: the match idles (no rounds), the links stay up
    let idle = SdM { live: vec![], aids: m.aids.clone(), aes: m.aes.clone(), flag2: m.flag2 };
    net.run(SYNC_CAP_US + 1_000_000);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("waiting"));
    assert_eq!(sd_received(net.spects[nc].0.as_ref().unwrap()).1.last(), Some(&sst::MISSED));
    sd_ready(&mut net, &idle, nc, j1);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("waiting"));
    let r2 = (ep, 1000);
    let b2 = sd_box(box_kind::FULL, point::R, r2, (0, 0), 4_000, 3);
    sd_box_send(&mut net, &idle, up, &sd_open(&b2, box_kind::FULL, point::R, r2, (0, 0), 3), &b2);
    let j2 = (ep, 1900);
    let d2 = sd_delta(j2, &b2, r2, 1_500, 4);
    sd_box_send(&mut net, &idle, up, &sd_open(&d2, box_kind::DELTA, point::J, j2, r2, 4), &d2);
    sd_until(&mut net, &idle, nc, 4);
    let (got, _) = sd_received(net.spects[nc].0.as_ref().unwrap());
    assert_eq!((got[2].0.key(), got[3].0.key()), (r2, j2));
    let r3 = (ep, 2000);
    let b3 = sd_box(box_kind::FULL, point::R, r3, (0, 0), 4_000, 5);
    sd_box_send(&mut net, &idle, up, &sd_open(&b3, box_kind::FULL, point::R, r3, (0, 0), 5), &b3);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("waiting"));
    let j3 = (ep, 2900);
    let d3 = sd_delta(j3, &b3, r3, 1_500, 6);
    sd_box_send(&mut net, &idle, up, &sd_open(&d3, box_kind::DELTA, point::J, j3, r3, 6), &d3);
    let r4 = (ep, 3000);
    let b4 = sd_box(box_kind::FULL, point::R, r4, (0, 0), 4_000, 7);
    sd_box_send(&mut net, &idle, up, &sd_open(&b4, box_kind::FULL, point::R, r4, (0, 0), 7), &b4);
    assert_eq!(net.relay.seed_joiner(1, 1), Some("failed"));
    let n = sd_received(net.spects[nc].0.as_ref().unwrap()).0.len();
    let j4 = (ep, 3900);
    let d4 = sd_delta(j4, &b4, r4, 1_500, 8);
    sd_box_send(&mut net, &idle, up, &sd_open(&d4, box_kind::DELTA, point::J, j4, r4, 8), &d4);
    for _ in 0..20 {
        sd_frame(&mut net, &idle);
    }
    assert_eq!(sd_received(net.spects[nc].0.as_ref().unwrap()).0.len(), n, "nothing after FAILED");
    assert_eq!(sd_received(net.spects[nc].0.as_ref().unwrap()).1.last(), Some(&sst::FAILED));
    let c = net.relay.seed_counters();
    assert_eq!((c.missed, c.failed), (3, 1));
    sd_close(net)
}

/// seed.rs the_host_answers_and_an_own_seat_return_is_not_asked: a no ends it (REFUSED, nothing sent); a returning
/// player is granted at once and the J of these Results is its target; RemoveSpectator forgets it.
fn sc_seed_answer() -> String {
    let (mut net, m, up) = sd_net("seed_answer", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let b1 = sd_box(box_kind::FULL, point::R, r1, (0, 0), 4_000, 1);
    sd_box_send(&mut net, &m, up, &sd_open(&b1, box_kind::FULL, point::R, r1, (0, 0), 1), &b1);
    let j1 = (ep, 900);
    let d1 = sd_delta(j1, &b1, r1, 1_500, 2);
    sd_box_send(&mut net, &m, up, &sd_open(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1);
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D31, 97, false);
    assert!(net.seed_role(1, 1, seed_role::ASKED));
    for _ in 0..20 {
        sd_frame(&mut net, &m);
    }
    assert!(net.seed_answer(1, 1, false));
    for _ in 0..20 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.relay.seed_joiner(1, 1), Some("refused"));
    let (got, st) = sd_received(net.spects[nc].0.as_ref().unwrap());
    assert!(got.is_empty());
    assert_eq!(st, vec![sst::REFUSED]);
    let own = net.add_rejoiner_cfg(1, 3, TAKE_AID, 0x5D33, 98, false);
    assert!(net.seed_role(1, 3, seed_role::OWN));
    sd_until(&mut net, &m, own, 2);
    let (got, st) = sd_received(net.spects[own].0.as_ref().unwrap());
    assert_eq!(st[0], sst::GRANTED);
    assert_eq!((got[0].0.key(), got[1].0.key()), (r1, j1));
    net.remove_spectator(1, 3);
    assert_eq!(net.relay.seed_joiner(1, 3), None);
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    sd_close(net)
}

/// seed.rs host_leaving_mid_transfer_ends_it_cleanly: the newcomer never acks (its transfer stops at the in-flight cap);
/// the parent drops: the host statue ends the transfer with HOST_GONE and frees the store.
fn sc_seed_host_gone() -> String {
    let (mut net, m, up) = sd_net("seed_host_gone", 3, Some(true), true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let base = sd_box(box_kind::FULL, point::R, r1, (0, 0), 150_000, 1);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), sst::STORED);
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D41, 99, true);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    for _ in 0..30 {
        sd_frame(&mut net, &m);
    }
    assert!(net.sc(nc).seeds.is_empty(), "no_ack: nothing delivered");
    assert!(net.relay.seed_counters().records_out > 3, "it had started");
    net.blocked[0] = true;
    let rest = SdM { live: vec![1, 2], aids: m.aids.clone(), aes: m.aes.clone(), flag2: m.flag2 };
    for _ in 0..90 {
        sd_frame(&mut net, &rest);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1, "the dropped host is a host statue");
    assert_eq!(net.relay.seed_joiner(1, 1), Some("cancelled"));
    assert_eq!(net.relay.seed_bytes(None), 0);
    assert_eq!(net.relay.seed_stored(1), (None, None));
    // 3.7 N-HOSTDONUS (H-430; seed.rs nobody_waits_for_a_state_once_the_host_is_gone): a return and a question while the host is
    // a statue: HOST_GONE at once
    let own = net.add_rejoiner_cfg(1, 3, TAKE_AID, 0x5D43, 101, false);
    assert!(net.seed_role(1, 3, seed_role::OWN));
    let asked = net.add_rejoiner_cfg(1, 4, TAKE_AID, 0x5D44, 102, false);
    assert!(net.seed_role(1, 4, seed_role::ASKED));
    for _ in 0..30 {
        sd_frame(&mut net, &rest);
    }
    for (k, i) in [(own, 3), (asked, 4)] {
        assert_eq!(net.relay.seed_joiner(1, i), Some("cancelled"));
        assert_eq!(sd_received(net.sc(k)), (Vec::new(), vec![sst::HOST_GONE]));
    }
    net.finish()
}

/// 3.7 N-CILA (KI-2; seed.rs nobody_waits_without_end_for_an_uploader_that_is_gone): the uploader's registration goes while a granted and
/// an asked newcomer wait. Back within the grace (another registration): nothing ends. Gone for good: HOST_GONE to both.
fn sc_seed_up_gone() -> String {
    let (mut net, m, up) = sd_net("seed_up_gone", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let b1 = sd_box(box_kind::FULL, point::R, r1, (0, 0), 4_000, 1);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&b1, box_kind::FULL, point::R, r1, (0, 0), 1), &b1), sst::STORED);
    let own = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D81, 104, false);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    let asked = net.add_rejoiner_cfg(1, 3, TAKE_AID, 0x5D83, 105, false);
    assert!(net.seed_role(1, 3, seed_role::ASKED));
    let secs = |net: &mut Net, s: u64| {
        let end = net.now + s * 1_000_000;
        while net.now < end {
            sd_frame(net, &m);
        }
    };
    net.remove_spectator(1, 0);
    secs(&mut net, 11);
    let up2 = net.add_spectator_c(1, 4, 0x5D84, 106, true);
    assert!(net.seed_role(1, 4, seed_role::HOST));
    secs(&mut net, 6);
    assert!(net.sc(up2).welcome.is_some());
    assert_eq!((net.relay.seed_joiner(1, 1), net.relay.seed_joiner(1, 3)), (Some("waiting"), Some("asked")));
    net.remove_spectator(1, 4);
    secs(&mut net, 14);
    assert_eq!((net.relay.seed_joiner(1, 1), net.relay.seed_joiner(1, 3)), (Some("waiting"), Some("asked")));
    secs(&mut net, 2);
    assert_eq!((net.relay.seed_joiner(1, 1), net.relay.seed_joiner(1, 3)), (Some("cancelled"), Some("cancelled")));
    assert_eq!(sd_received(net.sc(own)).1, vec![sst::GRANTED, sst::HOST_GONE]);
    assert_eq!(sd_received(net.sc(asked)).1, vec![sst::HOST_GONE]);
    assert_eq!(net.seed_epoch(), ep, "the match goes on");
    sd_close(net)
}

/// seed.rs match_end_mid_transfer_ends_it_cleanly: an upload in flight and a stuck transfer when the room closes:
/// MATCH_END to both, everything freed.
fn sc_seed_match_end() -> String {
    let (mut net, m, up) = sd_net("seed_match_end", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let base = sd_box(box_kind::FULL, point::R, r1, (0, 0), 150_000, 1);
    sd_box_send(&mut net, &m, up, &sd_open(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base);
    let _nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D51, 100, true);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    for _ in 0..20 {
        sd_frame(&mut net, &m);
    }
    let b2 = sd_box(box_kind::FULL, point::R, (ep, 200), (0, 0), 150_000, 2);
    let o = sd_open(&b2, box_kind::FULL, point::R, (ep, 200), (0, 0), 9);
    sd_send(&mut net, &m, up, &[SeedRec::Open(o), SeedRec::Data { xfer: 9, offset: 0, data: b2[..1000].to_vec() }], None);
    assert!(net.relay.seed_bytes(None) > base.len());
    let now = net.now;
    net.relay.close_room(now, 1);
    let _ = writeln!(net.t, "C {} 1", now);
    net.run(60_000);
    assert!(net.sc(up).seeds.iter().any(|r| matches!(r, SeedRec::Status { code: sst::MATCH_END, xfer: 9, .. })));
    assert_eq!(net.relay.seed_bytes(None), 0);
    net.finish()
}

/// seed.rs seed_off_is_the_relay_before_it: no role can be set, the uploader's WELCOME is SPECTATE only, a seed record
/// is the protocol error it was.
/// 3.6 SEED-KUYRUK (H-304): the floods. A granted newcomer's stray READY gets READY_BAD once; a second one before its
/// state moves on is a protocol error (BYE PROTOCOL). An uploader that floods refused OPENs and never acks fills its
/// link's R window (512 STATUS records) and then its seed queue (SEED_QUEUE_MAX = 256): BYE QUEUE_CAP. The room goes on.
fn sc_seed_flood() -> String {
    let (mut net, m, up) = sd_net("seed_flood", 2, None, true);
    let ep = net.seed_epoch();
    let r1 = (ep, 100);
    let b1 = sd_box(box_kind::FULL, point::R, r1, (0, 0), 4_000, 1);
    assert_eq!(sd_box_send(&mut net, &m, up, &sd_open(&b1, box_kind::FULL, point::R, r1, (0, 0), 1), &b1), sst::STORED);
    let nc = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D71, 102, false);
    assert!(net.seed_role(1, 1, seed_role::OWN));
    sd_until(&mut net, &m, nc, 1);
    let p0 = net.relay.spect_counters().drop_protocol;
    sd_ready(&mut net, &m, nc, (ep, 7));
    assert_eq!(sd_received(net.spects[nc].0.as_ref().unwrap()).1.last(), Some(&sst::READY_BAD));
    assert_eq!(net.relay.spect_counters().drop_protocol, p0, "one stray READY is answered");
    for k in 0..40u32 {
        assert!(net.sc(nc).send_seed(&SeedRec::Ready { ds_epoch: ep, n: 1000 + k }));
    }
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.relay.spect_counters().drop_protocol, p0 + 1, "the second stray READY is a protocol error");
    assert!(matches!(net.sc(nc).state, blt2_net::spect_client::SpectClientState::Closed(bye_reason::PROTOCOL)));
    // the uploader's registration moves to a client that floods refused OPENs (wrong epoch) and never acks
    let fl = net.add_spectator_no_ack(1, 3, 0x5D72, 103);
    assert!(net.seed_role(1, 3, seed_role::HOST));
    for _ in 0..20 {
        sd_frame(&mut net, &m);
    }
    assert!(net.sc(fl).welcome.is_some(), "the flooding uploader is bound");
    let q0 = net.relay.spect_counters().drop_queue_cap;
    let mut sent = 0u32;
    for _ in 0..200 {
        while sent < 2_000 && net.sc(fl).send_seed(&SeedRec::Open(sd_open(&b1, box_kind::FULL, point::R, (ep + 1, 100), (0, 0), sent))) {
            sent += 1;
        }
        sd_frame(&mut net, &m);
        if net.relay.spect_counters().drop_queue_cap > q0 {
            break;
        }
    }
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.relay.spect_counters().drop_queue_cap, q0 + 1, "the queue cap ends the flood");
    assert!(matches!(net.sc(fl).state, blt2_net::spect_client::SpectClientState::Closed(bye_reason::QUEUE_CAP)));
    assert_eq!(net.seed_epoch(), ep, "the match goes on");
    sd_close(net)
}

fn sc_seed_off() -> String {
    let (mut net, m, up) = sd_net("seed_off", 2, None, false);
    assert_eq!(net.sc(up).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE);
    let ep = net.seed_epoch();
    let base = sd_box(box_kind::FULL, point::R, (ep, 1), (0, 0), 4_000, 1);
    let before = net.relay.spect_counters().drop_protocol;
    sd_send(&mut net, &m, up, &[SeedRec::Open(sd_open(&base, box_kind::FULL, point::R, (ep, 1), (0, 0), 1))], None);
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    assert_eq!(net.relay.spect_counters().drop_protocol, before + 1);
    let _ = net.add_rejoiner_cfg(1, 1, TAKE_AID, 0x5D61, 101, false);
    assert!(!net.seed_role(1, 1, seed_role::ASKED));
    assert_eq!(net.relay.seed_counters(), &Default::default());
    for _ in 0..10 {
        sd_frame(&mut net, &m);
    }
    sd_close(net)
}

// ------------------------------------------------------------------ driver

// ---- 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): the round points of a recorded LAN session in the C++ relay
// (relay_b5.rs PointTrack, relay_seed.rs G-SUNUCU-NOKTA, replay_points.rs Stream / build)

/// A round start (header point R, full) whose state SHA-256 (offset 24..56) is `state` repeated
fn np_r(key: (u32, u32), size: usize, state: u8) -> Vec<u8> {
    let mut b = sd_box(box_kind::FULL, point::R, key, (0, 0), size, state);
    b[24..56].copy_from_slice(&[state; 32]);
    b
}

/// A replay point: the same round start as a delta (header point R) against `base` (its key and state SHA-256)
fn np_p(key: (u32, u32), base: &[u8], base_key: (u32, u32), size: usize, state: u8) -> Vec<u8> {
    let mut b = sd_box(box_kind::DELTA, point::R, key, base_key, size, state ^ 0x55);
    b[24..56].copy_from_slice(&[state; 32]);
    b[64..96].copy_from_slice(&base[24..56]);
    b
}

impl Net {
    /// replay_points_enable(true) -> replay_points_on() (BQ)
    fn points_on(&mut self) {
        self.relay.replay_points_enable(true);
        let _ = writeln!(self.t, "BQ {} {}", self.now, self.relay.replay_points_on() as u8);
    }
    /// take_replay_points and replay_points_counts (PT now count sent dropped rooms waiting), one PM line per message
    /// (room P ds_epoch n bytes sha256 | room A); the points of every room appended to `kept` as the writer's stream would
    /// (an abort drops the room's)
    fn points_take(&mut self, kept: &mut BTreeMap<u32, Vec<blt2_net::replay_points::PointBox>>) {
        let msgs = self.relay.take_replay_points();
        let (s, d, r, w) = self.relay.replay_points_counts();
        let _ = writeln!(self.t, "PT {} {} {} {} {} {}", self.now, msgs.len(), s, d, r, w);
        for m in msgs {
            match m {
                blt2_net::replay_store::PointMsg::Point { room, point } => {
                    let sha = blt2_net::lobby_chan::sha256(&[&point.data[..]]);
                    let _ = writeln!(self.t, "PM {} P {} {} {} {}", room, point.ds_epoch, point.n, point.data.len(), hexs(&sha));
                    kept.entry(room).or_default().push(point);
                }
                blt2_net::replay_store::PointMsg::Abort { room } => {
                    let _ = writeln!(self.t, "PM {} A", room);
                    kept.remove(&room);
                }
            }
        }
    }
}

/// G-SUNUCU-NOKTA + 3.7 R-TEKRAR on the LAN harness with the recording and its points on (the desktop child's
/// `--replays on --replay-points on`, Y-LANESIT; the C++ relay must keep the same points and write the same `.b5p`):
/// the first round start goes out full at once; the next waits for its replay point (a P with a wrong base and a P for a
/// round start that does not wait are NO_BASE); a round start whose P never came goes out full when the next arrives;
/// a full point at least every FULL_EVERY points; the waiting round start goes out full with the session's capture (BR:
/// the capture names the room's stream). BP: the `.b5p` the writer makes of the points (replay_points::build with the
/// capture's match id), byte for byte.
fn sc_seed_points() -> String {
    let (mut net, m, up) = sd_net("seed_points", 2, None, true);
    net.replays_on();
    net.points_on();
    let ep = net.seed_epoch();
    let mut kept: BTreeMap<u32, Vec<blt2_net::replay_points::PointBox>> = BTreeMap::new();
    let mut xfer = 1u32;
    let mut send = |net: &mut Net, data: &[u8], kind: u8, pt: u8, key: (u32, u32), base: (u32, u32)| -> u8 {
        xfer += 1;
        sd_box_send(net, &m, up, &sd_open(data, kind, pt, key, base, xfer), data)
    };
    // R1: the stream's first point, full at once
    let r1 = (ep, 100);
    let b1 = np_r(r1, 3_000, 1);
    assert_eq!(send(&mut net, &b1, box_kind::FULL, point::R, r1, (0, 0)), sst::STORED);
    net.points_take(&mut kept);
    // R2 waits; a P with a wrong base is refused at OPEN; its own P goes out as a delta
    let r2 = (ep, 900);
    let b2 = np_r(r2, 3_200, 2);
    assert_eq!(send(&mut net, &b2, box_kind::FULL, point::R, r2, (0, 0)), sst::STORED);
    let wrong = np_p(r2, &b1, (ep, 50), 700, 2);
    assert_eq!(send(&mut net, &wrong, box_kind::DELTA, point::P, r2, (ep, 50)), sst::NO_BASE);
    let p2 = np_p(r2, &b1, r1, 800, 2);
    assert_eq!(send(&mut net, &p2, box_kind::DELTA, point::P, r2, r1), sst::STORED);
    net.points_take(&mut kept);
    // R3 without its P: R4 flushes it full; a late P3 is refused (R4 waits); P4 is a delta against R3
    let r3 = (ep, 1800);
    let b3 = np_r(r3, 2_900, 3);
    assert_eq!(send(&mut net, &b3, box_kind::FULL, point::R, r3, (0, 0)), sst::STORED);
    let r4 = (ep, 2700);
    let b4 = np_r(r4, 3_100, 4);
    assert_eq!(send(&mut net, &b4, box_kind::FULL, point::R, r4, (0, 0)), sst::STORED);
    let p3 = np_p(r3, &b2, r2, 600, 3);
    assert_eq!(send(&mut net, &p3, box_kind::DELTA, point::P, r3, r2), sst::NO_BASE);
    let p4 = np_p(r4, &b3, r3, 900, 4);
    assert_eq!(send(&mut net, &p4, box_kind::DELTA, point::P, r4, r3), sst::STORED);
    net.points_take(&mut kept);
    // seven more pairs: six deltas, then the seventh's round start goes out full (FULL_EVERY)
    let mut prev = (b4.clone(), r4);
    for k in 5..12u32 {
        let rk = (ep, 900 * k);
        let bk = np_r(rk, 2_000 + 50 * k as usize, k as u8);
        assert_eq!(send(&mut net, &bk, box_kind::FULL, point::R, rk, (0, 0)), sst::STORED);
        let pk = np_p(rk, &prev.0, prev.1, 500 + 20 * k as usize, k as u8);
        assert_eq!(send(&mut net, &pk, box_kind::DELTA, point::P, rk, prev.1), sst::STORED);
        prev = (pk, rk);
    }
    net.points_take(&mut kept);
    // R12 waits; the session's close hands it over full with the capture
    let r12 = (ep, 900 * 12);
    let b12 = np_r(r12, 2_500, 12);
    assert_eq!(send(&mut net, &b12, box_kind::FULL, point::R, r12, (0, 0)), sst::STORED);
    for _ in 0..6 {
        sd_frame(&mut net, &m);
    }
    let close = DsClose { ds_epoch: ep, aid: 0, reason: 0, final_n: None };
    net.c(0).send_r(&Record::DsClose(close), true);
    net.run(30_000);
    net.points_take(&mut kept);
    let caps = net.relay.take_replay_captures();
    let mut l = format!("BC {} {}", net.now, caps.len());
    for c in &caps {
        let _ = write!(l, " {}:{}:{}:{}:{}", c.end, c.records.len(), c.last_n.map_or("-".to_string(), |n| n.to_string()), c.bytes, net.relay.replay_mac_overflow());
    }
    let _ = writeln!(net.t, "{}", l);
    assert_eq!(caps.len(), 1, "the session's CLOSE hands it over");
    let room = caps[0].points_room;
    let _ = writeln!(net.t, "BR 0 {}", room.map_or("-".to_string(), |r| r.to_string()));
    assert_eq!(room, Some(1), "the capture names the room's stream");
    let id = match blt2_net::replay_store::build_file(&caps[0], B5_CREATED) {
        Ok(b) => b.id,
        Err(_) => [0x5Au8; 32],
    };
    let pts = kept.remove(&1).unwrap_or_default();
    let (file, dropped) = blt2_net::replay_points::build(&id, &pts);
    let file = file.expect("a .b5p");
    assert_eq!(dropped, 0);
    let parsed = blt2_net::replay_points::parse(&file).expect("the .b5p parses");
    let kinds: Vec<u8> = parsed.entries.iter().map(|e| e.kind).collect();
    // R1 F, P2 D, R3 F, P4 D, P5..P10 D, R11 F, R12 F
    assert_eq!(kinds, vec![1, 2, 1, 2, 2, 2, 2, 2, 2, 2, 1, 1]);
    let _ = writeln!(net.t, "BP 1 {} {} {}", hexs(&id), dropped, hexs(&file));
    let c = net.relay.seed_counters().clone();
    assert_eq!(c.stored_p, 9);
    for _ in 0..6 {
        sd_frame(&mut net, &m);
    }
    sd_close(net)
}

pub const SCENARIOS: &[(&str, fn() -> String)] = &[
    ("hello", sc_hello),
    ("hello_sec", sc_hello_sec),
    ("hello_lan_clock", sc_hello_lan_clock),
    ("match", sc_match),
    ("k1", sc_k1),
    ("hm_statue", sc_hm_statue),
    ("hm_reset", sc_hm_reset),
    ("hm_ended", sc_hm_ended),
    ("hm_ended2", sc_hm_ended2),
    ("hm_retired", sc_hm_retired),
    ("hm_before_ds", sc_hm_before_ds),
    ("hm_off", sc_hm_off),
    ("lossy", sc_lossy),
    ("auto_l", sc_auto_l),
    ("party", sc_party),
    ("party_hm", sc_party_hm),
    // QC-PARTY (3.5): host migration counts players
    ("party_hm_players", sc_party_hm_players),
    ("party_hm_single", sc_party_hm_single),
    ("auto_l_bounds", sc_auto_l_bounds),
    ("auto_l_jobs", sc_auto_l_jobs),
    ("mem_hist", sc_mem_hist),
    ("backlog_cap", sc_backlog_cap),
    ("mem_r_held", sc_mem_r_held),
    ("hm_r_held", sc_hm_r_held),
    // v3.1 NAME-SEAT (RelayEvent::SeatMap)
    ("seatmap", sc_seatmap),
    ("seatmap_party", sc_seatmap_party),
    // v3.1 L9 (the first game's spike filter)
    ("auto_l_spike", sc_auto_l_spike),
    // 3.5 LANSRV-OZET: the slow-player mark (B9) and the match summary (B10) in the C++ relay
    ("slow_calm", sc_slow_calm),
    ("slow_steady", sc_slow_steady),
    ("slow_spiky", sc_slow_spiky),
    // 3.5 LANSRV-PAR: E12-2, the room's build pinned by the host (CILA-SRV)
    ("e12", sc_e12),
    // 3.5 LANSRV-PAR: REJOIN-1 in a LAN room (the set store, the spectator lane of a returning station, the drive)
    ("rejoin_k1", sc_rejoin_k1),
    ("rejoin_host", sc_rejoin_host),
    // 3.7 P-YEREL-LANSRV: the LAN match recording (relay_b5.rs + replay_store.rs build_file) in the C++ relay
    ("b5_lan", sc_b5_lan),
    // 3.5 BOT-2: BOT-1's takeover of a computer seat in a LAN room (take_seat, the mark, TAKE_READY, taken<aid>)
    ("take", sc_take),
    ("take_host", sc_take_host),
    ("take_off", sc_take_off),
    // 3.5 GEC-1: an empty seat first (TAKE_READY free_mask)
    ("take_free", sc_take_free),
    // 3.6 C-LAN-GEC: B15 late fill in the C++ relay
    ("late_fill", sc_late_fill),
    ("late_stall", sc_late_stall),
    ("late_two", sc_late_two),
    ("late_stale", sc_late_stale),
    // 3.7 Y-LANESIT: ruling 296's settings (slow_mark_subst 60,300, late_stale 60)
    ("late_296", sc_late_296),
    // 3.7 N-GECIKME
    ("first_steady", sc_first_steady),
    ("first_uneven", sc_first_uneven),
    ("late_both", sc_late_both),
    // 3.6 DURUM-LANSRV: the round-start state (SPEC_SEED) in the C++ relay (net/blt2-net/tests/seed.rs on the LAN harness)
    ("seed_flow", sc_seed_flow),
    ("seed_refuse", sc_seed_refuse),
    ("seed_slow", sc_seed_slow),
    ("seed_answer", sc_seed_answer),
    ("seed_host_gone", sc_seed_host_gone),
    // 3.7 N-CILA (KI-2): the uploader is gone, the host plays on
    ("seed_up_gone", sc_seed_up_gone),
    ("seed_match_end", sc_seed_match_end),
    ("seed_off", sc_seed_off),
    // 3.6 SEED-KUYRUK (H-304): the stray-READY and refused-OPEN floods end the session
    ("seed_flood", sc_seed_flood),
    // 3.7 Y-NOKTA (H-410): the round points of a recorded LAN session (relay_b5.rs PointTrack, replay_points.rs .b5p)
    ("seed_points", sc_seed_points),
];

/// Generate every scenario three times (three relay instances: three HashMap orders) and write
/// `relay_<name>.txt`; a scenario whose transcript depends on the order is an error.
pub fn gen_all(dir: &std::path::Path, only: Option<&str>) {
    for (name, f) in SCENARIOS {
        if only.map_or(false, |o| o != *name) {
            continue;
        }
        let a = f();
        for k in 1..3 {
            let b = f();
            if a != b {
                let (la, lb): (Vec<&str>, Vec<&str>) = (a.lines().collect(), b.lines().collect());
                let at = la.iter().zip(lb.iter()).position(|(x, y)| x != y).unwrap_or(la.len().min(lb.len()));
                eprintln!(
                    "relay_{}: transcript differs between relay instances (run 0 vs {}) at line {}:\n  {}\n  {}",
                    name,
                    k,
                    at + 1,
                    la.get(at).unwrap_or(&"<end>"),
                    lb.get(at).unwrap_or(&"<end>")
                );
                // 3.5: keep both transcripts next to the output for the diff (written on failure only)
                let _ = std::fs::write(dir.join(format!("relay_{}.differs_a.txt", name)), &a);
                let _ = std::fs::write(dir.join(format!("relay_{}.differs_b.txt", name)), &b);
                std::process::exit(1);
            }
        }
        let mut text = String::new();
        let _ = writeln!(text, "# relay_{}.txt -- relay transcript (stage 5 commit 5): datagrams in, datagrams out, events, final state", name);
        let _ = writeln!(text, "# Generated by app20/lansrv/vectors/gen (relay_vec.rs) from the Rust crate net/blt2-net (Relay::new_seeded, public API only).");
        let _ = writeln!(text, "# Do not edit: regenerate (docs/V3_LANSRV.md \"Vectors\"). Format: relay_vec.rs header.");
        text.push_str(&a);
        let path = dir.join(format!("relay_{}.txt", name));
        std::fs::write(&path, &text).expect("write relay vectors");
        let ins = a.lines().filter(|l| l.starts_with("i ")).count();
        let outs = a.lines().filter(|l| l.starts_with("o ")).count();
        let steps = a.lines().filter(|l| l.starts_with("S ")).count();
        println!("{}: {} steps, {} in, {} out, {} bytes", path.display(), steps, ins, outs, text.len());
    }
}
