//! 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`): a LAN room watched over the internet.
//!
//! One deterministic in-memory run: a LAN relay with 8 probe stations playing a match (the LAN room), the LAN host's
//! local spectator session (FROM_START) whose records go through the forwarder ([`blt2_net::cast_fwd`]) onto a cast
//! source session of a second, dedicated relay (the internet server) with `lan_cast` on, and internet watchers there.
//!
//! - the watchers get every official set of the LAN match: the same set hashes as the players (ruling 133 at the data
//!   level: what a watcher rebuilds from is what the players played), a late watcher from set 0 too;
//! - the players' datagram streams are byte-identical with no cast, with the cast, and with the uplink blocked for a
//!   while (the LAN match never waits for the cast); a short block delays the watchers and they catch up without a gap;
//! - a long block loses the source session: the internet relay keeps what it got, the next session starts cleanly;
//! - the source is no spectator (not in the 8 / 32 caps), it may not ask (SPEC_REQ), a watcher may not send cast records,
//!   cast records are refused with `lan_cast` off, and a gap ends the session (CLOSE) instead of being stored.

use std::collections::{BTreeMap, VecDeque};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::cast_fwd::CastFwd;
use blt2_net::fuzzing_spect::{SpectNet, PROBE_WATCH8};
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{Relay, RelayConfig};
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

const CAST_SECRET: &[u8] = b"p-lancast test secret";

fn lan_rc() -> RelayConfig {
    // the LAN host's relay as a LAN room runs it: LAN mode, the store for returns (REJOIN-LAN), which the host's own
    // spectator session reads
    let mut c = RelayConfig::lan();
    c.spectate = true;
    c.rejoin = true;
    c
}

fn srv_rc(lan_cast: bool) -> RelayConfig {
    let mut c = RelayConfig::dedicated();
    c.spectate = true;
    c.lan_cast = lan_cast;
    c
}

fn probe(seed: u64, secs: f64) -> ProbeConfig {
    ProbeConfig { stations: 8, lobby_secs: 2.0, run_secs: secs, seed, ..Default::default() }
}

fn addr(i: u8) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, i + 1)), 43000)
}

/// The internet side: the dedicated relay, its cast room, the source and the watchers.
struct Inet {
    relay: Relay,
    room: u32,
    src: SpectClient,
    watchers: Vec<Option<SpectClient>>,
    fwd: CastFwd,
    up: VecDeque<(u64, SocketAddr, Vec<u8>)>,
    down: VecDeque<(u64, SocketAddr, Vec<u8>)>,
    delay_us: u64,
    /// the uplink (source <-> relay) carries nothing while set
    blocked: bool,
    taken: usize,
}

impl Inet {
    fn new(now: u64, lan_cast: bool) -> Self {
        let mut relay = Relay::new_seeded(srv_rc(lan_cast), 77);
        relay.spect_seed(78);
        let room = relay.open_room(now, "CAST", &[], 600_000_000, false);
        let t = Ticket::dev(CAST_SECRET, "CAST-SRC", 0);
        relay.cast_source(now, room, PROBE_WATCH8, host_engine::JIT_A64, t.clone());
        let mut c = SpectClientConfig::new(t, 0x5100_0001, blt2_net::util::unix_ms(), PROBE_WATCH8, [0; 20]);
        c.no_req = true;
        Inet {
            relay,
            room,
            src: SpectClient::new(c),
            watchers: Vec::new(),
            fwd: CastFwd::new(),
            up: VecDeque::new(),
            down: VecDeque::new(),
            delay_us: 12_000,
            blocked: false,
            taken: 0,
        }
    }

    fn add_watcher(&mut self, now: u64, i: u8) -> bool {
        let t = Ticket::dev(CAST_SECRET, "CAST-W", i);
        let ok = self.relay.add_spectator(now, self.room, i, t.clone());
        let c = SpectClientConfig::new(t, 0x5200_0001 + i as u64, blt2_net::util::unix_ms() + i as u64, PROBE_WATCH8, [0; 20]);
        while self.watchers.len() <= i as usize {
            self.watchers.push(None);
        }
        self.watchers[i as usize] = Some(SpectClient::new(c));
        ok
    }

    /// One 1 ms step: the forwarder takes the local spectator's new records, then the uplink and the watchers run.
    fn step(&mut self, now: u64, local: &SpectClient) {
        if let Some(log) = local.log.as_ref() {
            for r in &log[self.taken..] {
                self.fwd.push(r);
            }
            self.taken = log.len();
        }
        if self.src.state == SpectClientState::Established {
            self.fwd.pump(self.src.link_mut(), now);
        }
        let src_addr = addr(200);
        for d in self.src.poll(now) {
            if !self.blocked {
                self.up.push_back((now + self.delay_us, src_addr, d));
            }
        }
        for (i, w) in self.watchers.iter_mut().enumerate() {
            if let Some(w) = w.as_mut() {
                for d in w.poll(now) {
                    self.up.push_back((now + self.delay_us, addr(i as u8), d));
                }
            }
        }
        while self.up.front().map_or(false, |x| x.0 <= now) {
            let (_, a, d) = self.up.pop_front().unwrap();
            self.relay.on_datagram(now, a, &d);
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if o.dst == src_addr && self.blocked {
                continue;
            }
            self.down.push_back((now + self.delay_us, o.dst, o.bytes));
        }
        while self.down.front().map_or(false, |x| x.0 <= now) {
            let (_, a, d) = self.down.pop_front().unwrap();
            if a == src_addr {
                if !self.blocked {
                    self.src.on_datagram(now, &d);
                }
            } else if let Some(i) = (0..self.watchers.len()).find(|i| addr(*i as u8) == a) {
                if let Some(w) = self.watchers[i].as_mut() {
                    w.on_datagram(now, &d);
                }
            }
        }
    }
}

/// The LAN room (SpectNet: 8 stations on the LAN relay) with the host's local spectator (index 0, FROM_START, logged).
fn lan(seed: u64, secs: f64, with_local: bool) -> SpectNet {
    let mut net = SpectNet::new(&probe(seed, secs), lan_rc(), true);
    if with_local {
        assert!(net.add_spectator(0, SpectNet::from_start()), "the LAN relay takes the host's local spectator");
        net.spec(0).log = Some(Vec::new());
    }
    net
}

/// Run the LAN room alone (no cast at all) for `total` seconds.
fn lan_alone(seed: u64, secs: f64, total: f64) -> SpectNet {
    let mut net = lan(seed, secs, false);
    let end = net.start_us() + (total * 1e6) as u64;
    net.run_until(end);
    net
}

/// Run LAN + cast; `plan` = (second, action): 'w'+index adds watcher index, 'b' blocks the uplink, 'u' unblocks it.
fn run_cast(seed: u64, secs: f64, total: f64, plan: &[(f64, &str)]) -> (SpectNet, Inet) {
    let mut net = lan(seed, secs, true);
    let mut inet = Inet::new(net.now, true);
    let start = net.start_us();
    let mut plan: Vec<(f64, String)> = plan.iter().map(|(t, a)| (*t, a.to_string())).collect();
    plan.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap());
    let mut pi = 0;
    let end = start + (total * 1e6) as u64;
    while net.now < end {
        while pi < plan.len() && net.now >= start + (plan[pi].0 * 1e6) as u64 {
            let a = &plan[pi].1;
            if let Some(i) = a.strip_prefix('w') {
                let i: u8 = i.parse().unwrap();
                assert!(inet.add_watcher(net.now, i), "watcher {} ticket", i);
            } else if a == "b" {
                inet.blocked = true;
            } else if a == "u" {
                inet.blocked = false;
            }
            pi += 1;
        }
        let t = net.now + 1_000;
        net.run_until(t);
        let now = net.now;
        let local = net.specs[0].as_ref().unwrap();
        inet.step(now, local);
    }
    (net, inet)
}

/// The players' set hashes (one copy per set n).
fn truth(net: &SpectNet) -> BTreeMap<u64, u64> {
    let mut t = BTreeMap::new();
    for s in &net.stations {
        for (n, h) in &s.set_hashes {
            t.entry(*n).or_insert(*h);
        }
    }
    t
}

/// Every set a watcher decoded hashes as the players' copy; returns how many sets it decoded (from set 0).
fn check_watcher(net: &SpectNet, inet: &Inet, i: usize) -> usize {
    let t = truth(net);
    let w = inet.watchers[i].as_ref().unwrap();
    assert!(w.errors.is_empty(), "watcher {}: {:?}", i, &w.errors[..w.errors.len().min(5)]);
    assert_eq!(w.state, SpectClientState::Established, "watcher {}", i);
    let s = w.sessions.first().unwrap_or_else(|| panic!("watcher {} got no session", i));
    assert_eq!(s.open.as_ref().unwrap().first_n, 0, "watcher {} from set 0", i);
    assert!(!s.assoc.is_empty(), "watcher {} SPEC_ASSOC", i);
    // the players' own record of the sets stops a little before the relay's newest (the probe stations stop counting at
    // the run's end): every set both have must be the same; the watcher's sets are consecutive from 0
    let mut matched = 0;
    for (k, h) in &s.set_hashes {
        if let Some(p) = t.get(k) {
            assert_eq!(p, h, "watcher {} set {}", i, k);
            matched += 1;
        }
    }
    let n = s.set_hashes.len();
    assert_eq!(s.set_hashes.keys().next().copied(), Some(0));
    assert_eq!(*s.set_hashes.keys().last().unwrap() as usize + 1, n, "watcher {}: no gap", i);
    assert!(matched + 60 >= n.min(t.len()), "watcher {}: {} of {} sets compared", i, matched, n);
    n
}

fn same_streams(a: &SpectNet, b: &SpectNet, what: &str) {
    assert_eq!(a.member_streams().len(), b.member_streams().len());
    for (s, (p, q)) in a.member_streams().iter().zip(b.member_streams()).enumerate() {
        let first = p.iter().zip(q.iter()).position(|(u, v)| u != v);
        assert!(p == q, "{}: station {} differs at datagram {:?} ({} vs {})", what, s, first, p.len(), q.len());
    }
}

#[test]
fn watchers_get_the_lan_match_and_players_are_unchanged() {
    let (secs, total) = (12.0, 13.5);
    let a = lan_alone(21, secs, total);
    let (mut net, inet) = run_cast(21, secs, total, &[(0.0, "w0"), (1.0, "w1"), (8.0, "w2")]);
    // the cast never changes the LAN match: the players' datagrams byte for byte as without it
    same_streams(&a, &net, "cast on");
    assert!(a.member_tx_bytes() > 1_000_000, "a real match: {} bytes", a.member_tx_bytes());
    let rep = net.evaluate();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    let players = truth(&net).len();
    assert!(players > 400, "the match ran: {} sets", players);
    for i in 0..3 {
        let n = check_watcher(&net, &inet, i);
        // the watchers trail the live edge by the uplink delay and one batch at most
        assert!(n + 30 >= players, "watcher {} decoded {} of {} sets", i, n, players);
    }
    let k = inet.relay.cast_counters().clone();
    assert_eq!(k.sources_bound, 1, "{:?}", k);
    assert_eq!((k.gaps, k.rate_drops, k.protocol_drops, k.opens_skipped), (0, 0, 0, 0), "{:?}", k);
    assert!(k.batches > 50 && k.opens == 1, "{:?}", k);
    let sk = inet.relay.spect_counters().clone();
    assert_eq!(sk.hello_ok, 4, "the source and three watchers bound: {:?}", sk);
    assert!(sk.catchup_records > 0 && sk.live_records > 0, "the late watcher caught up: {:?}", sk);
    assert_eq!(inet.fwd.counters.overflows, 0);
    // upload: the cast's record bytes per second of match
    let kbit = k.record_bytes as f64 * 8.0 / 1000.0 / secs;
    eprintln!("cast uplink: {} records, {} bytes, {:.1} kbit/s over {} s of match", k.records, k.record_bytes, kbit, secs);
    assert!(kbit < 400.0, "upload bounded: {:.1} kbit/s", kbit);
}

#[test]
fn a_blocked_uplink_never_slows_the_players_and_watchers_catch_up() {
    let (secs, total) = (12.0, 16.0);
    let a = lan_alone(22, secs, total);
    let (net, inet) = run_cast(22, secs, total, &[(0.0, "w0"), (5.0, "b"), (7.5, "u")]);
    same_streams(&a, &net, "uplink blocked 2.5 s");
    let players = truth(&net).len();
    let n = check_watcher(&net, &inet, 0);
    assert!(n + 30 >= players, "watcher caught up after the block: {} of {}", n, players);
    let k = inet.relay.cast_counters().clone();
    assert_eq!(k.gaps, 0, "{:?}", k);
}

#[test]
fn a_long_block_loses_the_source_players_unchanged() {
    let (secs, total) = (12.0, 15.0);
    let a = lan_alone(23, secs, total);
    let (net, inet) = run_cast(23, secs, total, &[(0.0, "w0"), (4.0, "b")]);
    same_streams(&a, &net, "uplink lost");
    // the internet relay dropped the silent source (T_drop) and kept what it had: the watcher holds a gap-free prefix
    let sk = inet.relay.spect_counters().clone();
    assert!(sk.drop_timeout >= 1, "{:?}", sk);
    let n = check_watcher(&net, &inet, 0);
    assert!(n > 60 && n < truth(&net).len(), "a prefix: {}", n);
}

#[test]
fn caps_roles_and_the_switch() {
    let now = 1_000_000;
    // the source is not counted: 8 watchers and the source all bind
    let mut net = lan(24, 6.0, true);
    let mut inet = Inet::new(net.now, true);
    for i in 0..8 {
        assert!(inet.add_watcher(net.now, i));
    }
    let end = net.start_us() + 7_000_000;
    while net.now < end {
        let t = net.now + 1_000;
        net.run_until(t);
        let now = net.now;
        let local = net.specs[0].as_ref().unwrap();
        inet.step(now, local);
    }
    assert_eq!(inet.src.state, SpectClientState::Established);
    for i in 0..8 {
        assert_eq!(inet.watchers[i].as_ref().unwrap().state, SpectClientState::Established, "watcher {}", i);
    }
    assert_eq!(inet.relay.spect_counters().reject_full, 0);
    // a watcher that sends a cast record is dropped (BYE PROTOCOL)
    let rec = SpectRecord::Event(SpecEvent { ds_epoch: 1, n: 0, kind: ev::K1, aid: 1, reason: 0, arg: 0 });
    let w = inet.watchers[3].as_mut().unwrap();
    let _ = w.link_mut().queue_r_raw(srt::SPEC_EVENT, &rec.encode_body(), 0, net.now);
    for _ in 0..200 {
        let t = net.now + 1_000;
        net.run_until(t);
        let now = net.now;
        let local = net.specs[0].as_ref().unwrap();
        inet.step(now, local);
    }
    assert_eq!(inet.watchers[3].as_ref().unwrap().state, SpectClientState::Closed(bye_reason::PROTOCOL));
    // the source may not ask
    let q = SpectRecord::Req(SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: 0, resume_n: 0 });
    let _ = inet.src.link_mut().queue_r_raw(srt::SPEC_REQ, &q.encode_body(), 0, net.now);
    for _ in 0..200 {
        let t = net.now + 1_000;
        net.run_until(t);
        let now = net.now;
        let local = net.specs[0].as_ref().unwrap();
        inet.step(now, local);
    }
    assert_eq!(inet.src.state, SpectClientState::Closed(bye_reason::PROTOCOL));

    // lan_cast off (or a LAN relay): no source ticket
    let mut off = Relay::new_seeded(srv_rc(false), 5);
    let room = off.open_room(now, "X", &[], 1_000_000, false);
    assert!(!off.cast_source(now, room, PROBE_WATCH8, host_engine::JIT_A64, Ticket::dev(CAST_SECRET, "X", 1)));
    let mut lanr = Relay::new_seeded(lan_rc(), 5);
    let room = lanr.open_room(now, "X", &[], 1_000_000, false);
    let mut c = lan_rc();
    c.lan_cast = true;
    let mut lanr2 = Relay::new_seeded(c, 5);
    let room2 = lanr2.open_room(now, "X", &[], 1_000_000, false);
    assert!(!lanr.cast_source(now, room, PROBE_WATCH8, host_engine::JIT_A64, Ticket::dev(CAST_SECRET, "X", 2)));
    assert!(!lanr2.cast_source(now, room2, PROBE_WATCH8, host_engine::JIT_A64, Ticket::dev(CAST_SECRET, "X", 3)), "dedicated only");
}

#[test]
fn a_gap_ends_the_session_and_a_resumed_open_is_skipped() {
    let mut relay = Relay::new_seeded(srv_rc(true), 9);
    relay.spect_seed(10);
    let now = 1_000_000;
    let room = relay.open_room(now, "G", &[], 600_000_000, false);
    let t = Ticket::dev(CAST_SECRET, "G-SRC", 0);
    assert!(relay.cast_source(now, room, PROBE_WATCH8, host_engine::JIT_A64, t.clone()));
    let mut c = SpectClientConfig::new(t, 0x5300_0001, blt2_net::util::unix_ms(), PROBE_WATCH8, [0; 20]);
    c.no_req = true;
    let mut src = SpectClient::new(c);
    let a = addr(9);
    let tick = |relay: &mut Relay, src: &mut SpectClient, now: u64| {
        for d in src.poll(now) {
            relay.on_datagram(now, a, &d);
        }
        relay.poll(now);
        relay.flush(now);
        for o in relay.take_out() {
            if o.dst == a {
                src.on_datagram(now, &o.bytes);
            }
        }
    };
    let mut now = now;
    for _ in 0..50 {
        now += 1_000;
        tick(&mut relay, &mut src, now);
    }
    assert_eq!(src.state, SpectClientState::Established, "rx {} errors {:?}", src.dgrams_rx, src.errors);
    let open = |e: u32, first: u32| SpecOpen {
        ds_epoch: e, bss_epoch: 1, port: 15, l: 2, aid_bitmap: 0b11, data_len: 32, ds_flags: 0, host_engine: 0,
        spec_flags: if first > 0 { open_flags::RESUME } else { 0 }, codec: CODEC_SPLR1, first_n: first, live_n: first.saturating_sub(1),
    };
    let sets = |e: u32, first: u32, count: u16| SpecSets { ds_epoch: e, first_n: first, count, flags: 0, codec: CODEC_SPLR1, t_us: 0, live_n: first + count as u32 - 1, data: vec![1, 2, 3] };
    let recs = vec![
        SpectRecord::Open(open(1, 0)),
        SpectRecord::Sets(sets(1, 0, 4)),
        SpectRecord::Sets(sets(1, 4, 4)),
        SpectRecord::Sets(sets(1, 10, 4)), // gap: 8..9 missing
        SpectRecord::Sets(sets(1, 14, 4)), // skipped with its session
        SpectRecord::Open(open(2, 600)),   // a resumed OPEN: skipped
        SpectRecord::Sets(sets(2, 600, 4)),
        SpectRecord::Open(open(1, 0)),     // an epoch already stored: skipped
        SpectRecord::Open(open(3, 0)),
        SpectRecord::Sets(sets(3, 0, 2)),
        SpectRecord::Event(SpecEvent { ds_epoch: 0, n: 1, kind: ev::ROOM_END, aid: ev::NO_AID, reason: 0, arg: 0 }), // dropped
        SpectRecord::Event(SpecEvent { ds_epoch: 3, n: 1, kind: ev::CLOSE, aid: ev::NO_AID, reason: 1, arg: 0 }),
    ];
    for r in &recs {
        assert!(src.link_mut().queue_r_raw(r.rtype(), &r.encode_body(), 0, now).is_ok());
    }
    for _ in 0..300 {
        now += 1_000;
        tick(&mut relay, &mut src, now);
    }
    assert_eq!(src.state, SpectClientState::Established, "every record was well-formed");
    let k = relay.cast_counters().clone();
    assert_eq!(k.gaps, 1, "{:?}", k);
    assert_eq!(k.opens, 4, "{:?}", k);
    assert_eq!(k.opens_skipped, 2, "{:?}", k);
    assert_eq!(k.batches, 3, "two of session 1, one of session 3: {:?}", k);
    assert_eq!(k.events_dropped, 1, "{:?}", k);
    assert!(relay.spect_live_n(room).is_none(), "session 3 was closed by its CLOSE");
}

/// The byte-exact lobby lines the C++ app's wire code checks (tests/golden/lobby_cast.txt; BLT2_GOLDEN_REGEN=1 writes it):
/// every new request as serde writes it, and the new answers (CastState with and without the source's ticket, CastList,
/// the CAST_* refusals, a RoomList's `cast_rooms`).
#[test]
fn golden_lobby_cast_lines() {
    use blt2_net::proto::lobby::*;
    const W: &str = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
    let reqs = vec![
        ClientRequest::CastHost { room_id: "ODA-001".into(), slot: 0, player_token: Some("0a1b2c3d4e5f60718293a4b5c6d7e8f9".into()), watch: W.into(), on: true },
        ClientRequest::CastHost { room_id: "ODA-001".into(), slot: 0, player_token: Some("0a1b2c3d4e5f60718293a4b5c6d7e8f9".into()), watch: W.into(), on: false },
        ClientRequest::CastOpen {
            room_name: "Cuma \"aksami\"".into(),
            host_name: "Ali".into(),
            players: vec!["Ali".into(), "Veli".into(), "Ayşe".into()],
            watch: W.into(),
            engine: "jit-a64".into(),
        },
        ClientRequest::CastPoll {
            room_id: "ODA-012".into(),
            cast_token: "ffeeddccbbaa99887766554433221100".into(),
            players: vec!["Ali".into(), "Veli".into()],
            in_game: true,
            match_n: 3,
            watch: Some(W.into()),
            engine: Some("interp".into()),
        },
        ClientRequest::CastPoll {
            room_id: "ODA-012".into(),
            cast_token: "ffeeddccbbaa99887766554433221100".into(),
            players: vec![],
            in_game: false,
            match_n: 3,
            watch: None,
            engine: None,
        },
        ClientRequest::CastClose { room_id: "ODA-012".into(), cast_token: "ffeeddccbbaa99887766554433221100".into() },
        ClientRequest::ListCasts,
    ];
    let launch = SpectLaunch { relay_addr: None, ticket: "b2t1.00112233445566778899aabbccddeeff.0011223344556677889900aabbccddeeff00112233445566778899aabbccddeeff".into(), relay_room: 41 };
    let resps: Vec<ServerResponseExt> = vec![
        ServerResponse::CastState { room_id: "ODA-012".into(), cast_token: "ffeeddccbbaa99887766554433221100".into(), in_game: false, watchers: 0, launch: None }.into(),
        ServerResponse::CastState { room_id: "ODA-012".into(), cast_token: "ffeeddccbbaa99887766554433221100".into(), in_game: true, watchers: 3, launch: Some(launch) }.into(),
        ServerResponse::CastList {
            rooms: vec![CastSummary {
                room_id: "ODA-012".into(),
                room_name: "Cuma \"aksami\"".into(),
                host_name: "Ali".into(),
                players: vec!["Ali".into(), "Veli".into(), "Ayşe".into()],
                in_game: true,
                watch: W[..16].into(),
                spectators: 3,
                spectators_max: 8,
                match_age_s: Some(75),
            }],
        }
        .into(),
        ServerResponse::CastList { rooms: vec![] }.into(),
        ServerResponseExt::RoomList { rooms: vec![], latest: None, cast_rooms: Some(2) },
    ];
    let mut lines = Vec::new();
    for r in &reqs {
        lines.push(format!("REQ {}", serde_json::to_string(r).unwrap()));
    }
    for r in &resps {
        lines.push(format!("RESP {}", serde_json::to_string(r).unwrap()));
    }
    // the refusals with their codes, as the lobby writes them
    for m in [
        blt2_net::lobby::lobby_spect::lobby_cast::ERR_CAST_OFF,
        blt2_net::lobby::lobby_spect::lobby_cast::ERR_CAST_FULL,
        blt2_net::lobby::lobby_spect::lobby_cast::ERR_CAST_BAD,
        blt2_net::lobby::lobby_spect::lobby_cast::ERR_CAST_NOT_FOUND,
        blt2_net::lobby::lobby_spect::lobby_cast::ERR_CAST_NOT_HOST,
    ] {
        let code = blt2_net::lobby::lobby_spect::lobby_cast::cast_code(m).map(|c| c.to_string());
        let x = ServerResponseExt::Error { message: m.to_string(), code };
        lines.push(format!("RESP {}", serde_json::to_string(&x).unwrap()));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_cast.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
