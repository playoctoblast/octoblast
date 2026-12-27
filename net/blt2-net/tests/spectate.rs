//! SEY-5: the relay's spectator core (frozen protocol SEY_PROTOCOL.md on
//! `w9/sey4`; `docs/v35/SEY-5.md`).
//!
//! - the players' datagram streams are byte-identical with spectators off,
//!   on with 0 spectators and on with 8 (K1 statue and host statue runs);
//! - spectators get every official set (same set hashes as the players),
//!   SPEC_OPEN, SPEC_ASSOC, SPEC_SETUP, the events, in the lane's order;
//! - the host leaving mid-match (host migration) keeps the stream going
//!   (owner s09);
//! - caps (8 per room, 32 per server), REJECT FULL, the watch8 / ROM check,
//!   no answer before a member bound, flag mismatches, LAN rooms never
//!   watchable, ROOM_END then BYE, resume from a chunk, NO_HISTORY, the
//!   queue cap of a spectator that does not ack;
//! - with spectate off a spectator HELLO is malformed exactly as before.

use std::collections::BTreeMap;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::fuzzing_spect::{SpectNet, PROBE_WATCH8};
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig, RelayEvent};
use blt2_net::relay::spect::find_setup_block;
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

fn rc(spectate: bool) -> RelayConfig {
    let mut c = RelayConfig::dedicated();
    c.spectate = spectate;
    c
}

fn probe(seed: u64, secs: f64, kill: Option<(u8, f64)>) -> ProbeConfig {
    ProbeConfig {
        stations: 8,
        lobby_secs: 2.0,
        run_secs: secs,
        seed,
        kill_slot: kill.map(|k| k.0),
        kill_secs: kill.map_or(0.0, |k| k.1),
        ..Default::default()
    }
}

/// One run: (member streams, probe failures, the net for spectator checks).
fn run(cfg: &ProbeConfig, spectate: bool, plan: &[(f64, u8, SpecReq)], total_s: f64) -> SpectNet {
    let mut net = SpectNet::new(cfg, rc(spectate), spectate);
    let start = net.start_us();
    let mut plan: Vec<(f64, u8, SpecReq)> = plan.to_vec();
    plan.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap());
    for (t, i, q) in plan {
        net.run_until(start + (t * 1e6) as u64);
        assert!(net.add_spectator(i, q), "ticket {}", i);
    }
    net.run_until(start + (total_s * 1e6) as u64);
    net
}

fn next_session() -> SpecReq {
    SpecReq { flags: req_flags::NEXT_SESSION, codecs: 1, resume_epoch: 0, resume_n: 0 }
}

fn eight_spectators() -> Vec<(f64, u8, SpecReq)> {
    let f = SpectNet::from_start();
    vec![
        (0.0, 0, f.clone()),
        (0.0, 1, f.clone()),
        (0.5, 2, f.clone()),
        (1.0, 3, f.clone()),
        (4.0, 4, f.clone()),
        (6.0, 5, f.clone()),
        (7.0, 6, next_session()),
        (9.0, 7, f),
    ]
}

/// Every spectator streamed the session without a protocol error, and each
/// set it decoded hashes as the players' copy of that set.
fn check_spectators(net: &SpectNet, expect_sets: bool) -> u64 {
    let mut total = 0u64;
    let truth: BTreeMap<u64, u64> = {
        let mut t = BTreeMap::new();
        for s in &net.stations {
            for (n, h) in &s.set_hashes {
                t.entry(*n).or_insert(*h);
            }
        }
        t
    };
    for (i, c) in net.specs.iter().enumerate() {
        let Some(c) = c else { continue };
        assert!(c.errors.is_empty(), "spectator {}: {:?}", i, &c.errors[..c.errors.len().min(5)]);
        assert_eq!(c.state, SpectClientState::Established, "spectator {}", i);
        for w in &c.sessions {
            for (n, h) in &w.set_hashes {
                if let Some(t) = truth.get(n) {
                    assert_eq!(t, h, "spectator {} set {}", i, n);
                    total += 1;
                }
            }
        }
        if expect_sets && c.cfg.req.flags == req_flags::FROM_START {
            let w = c.sessions.first().expect("a session");
            assert!(w.open.as_ref().unwrap().first_n == 0 && w.set_hashes.contains_key(&0), "spectator {} from set 0", i);
            assert!(!w.assoc.is_empty(), "spectator {} SPEC_ASSOC", i);
        }
    }
    total
}

#[test]
fn players_streams_identical_with_0_and_8_spectators_k1() {
    // a K1 statue at 9 s; 8 spectators joining before, at and after the open
    let cfg = probe(11, 14.0, Some((5, 9.0)));
    let total = 15.0;
    let a = run(&cfg, false, &[], total);
    let b = run(&cfg, true, &[], total);
    let c = run(&cfg, true, &eight_spectators(), total);
    let a2 = run(&cfg, false, &[], total);
    assert_eq!(a.member_streams(), a2.member_streams(), "the harness is deterministic");
    assert!(a.member_tx_bytes() > 1_000_000, "a real match: {} bytes", a.member_tx_bytes());
    for (name, x) in [("on, 0 spectators", &b), ("on, 8 spectators", &c)] {
        assert_eq!(a.member_streams().len(), x.member_streams().len());
        for (s, (p, q)) in a.member_streams().iter().zip(x.member_streams()).enumerate() {
            let first = p.iter().zip(q.iter()).position(|(u, v)| u != v);
            assert!(p == q, "{}: station {} differs at datagram {:?} ({} vs {})", name, s, first, p.len(), q.len());
        }
    }
    let mut a = a;
    let mut c = c;
    let ra = a.evaluate();
    let rcx = c.evaluate();
    assert_eq!(ra.checks.failures(), 0, "{:?}", ra.checks);
    assert_eq!(rcx.checks.failures(), 0, "{:?}", rcx.checks);
    assert_eq!(rcx.set_hash_mismatches, 0);
    let n = check_spectators(&c, true);
    assert!(n > 7 * 400, "spectators checked {} sets", n);
    let k = c.relay.spect_counters().clone();
    assert_eq!(k.hello_ok, 8, "{:?}", k);
    assert!(c.relay.spect_live_n(c.room).unwrap() > 400);
    assert!(k.catchup_records > 0 && k.live_records > 0, "{:?}", k);
    // K1 reached the spectators as an event at its set
    let w = &c.specs[0].as_ref().unwrap().sessions[0];
    assert!(w.events.iter().any(|e| e.kind == ev::K1 && e.aid >= 1), "{:?}", w.events);
    // the NEXT_SESSION spectator got nothing of the running session
    assert!(c.specs[6].as_ref().unwrap().sessions.is_empty());
    assert!(c.relay.spect_counters().drop_queue_cap == 0 && c.relay.spect_counters().drop_timeout == 0);
}

#[test]
fn host_leaving_mid_match_spectators_keep_watching() {
    // owner s09: the host leaves, host migration keeps the match; spectators keep watching
    let cfg = probe(12, 16.0, Some((0, 6.0)));
    let total = 17.0;
    let plan = vec![(0.0, 0, SpectNet::from_start()), (5.0, 1, SpectNet::from_start()), (10.0, 2, SpectNet::from_start())];
    let a = run(&cfg, false, &[], total);
    let c = run(&cfg, true, &plan, total);
    assert!(a.member_streams() == c.member_streams(), "players' streams identical with spectators");
    let mut c = c;
    let rep = c.evaluate();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert!(c.relay.snapshot().per_room[0].host_statue.is_some(), "a host statue stands");
    check_spectators(&c, true);
    for i in 0..3 {
        let w = &c.specs[i].as_ref().unwrap().sessions[0];
        let hs = w.events.iter().find(|e| e.kind == ev::HOST_STATUE).unwrap_or_else(|| panic!("spectator {}: {:?}", i, w.events));
        assert_eq!(hs.aid, 0);
        let after = w.set_hashes.range(hs.n as u64 + 1..).count();
        assert!(after > 300, "spectator {} kept watching after the host left: {} sets", i, after);
        assert!(!w.closed, "the session goes on");
    }
}

#[test]
fn queue_cap_drops_a_spectator_that_never_acks_players_unchanged() {
    // SEY-6: SPLR batches are a little smaller than the stand-in's, so the
    // silent spectator needs ~40 s (not ~32) of the probe's dense input to
    // pass SPECT_QUEUE_CAP
    let cfg = probe(13, 48.0, None);
    let total = 49.0;
    let a = run(&cfg, true, &[], total);
    let mut net = SpectNet::new(&cfg, rc(true), true);
    let start = net.start_us();
    net.run_until(start + 3_000_000);
    net.add_spectator(0, SpectNet::from_start());
    net.spec(0).cfg.no_ack = true;
    net.add_spectator(1, SpectNet::from_start());
    net.run_until(start + (total * 1e6) as u64);
    assert!(a.member_streams() == net.member_streams());
    let k = net.relay.spect_counters().clone();
    assert_eq!(k.drop_queue_cap, 1, "{:?}", k);
    assert_eq!(net.spec(0).state, SpectClientState::Closed(bye_reason::QUEUE_CAP));
    assert_eq!(net.spec(1).state, SpectClientState::Established, "the other spectator is unaffected");
    check_spectators_partial(&net, 1);
}

fn check_spectators_partial(net: &SpectNet, i: usize) {
    let c = net.specs[i].as_ref().unwrap();
    assert!(c.errors.is_empty(), "{:?}", c.errors);
    assert!(c.sessions[0].set_hashes.len() > 1000);
}

#[test]
fn resume_from_a_chunk_and_no_history_for_the_next() {
    let cfg = probe(14, 20.0, None);
    let mut net = SpectNet::new(&cfg, rc(true), true);
    let start = net.start_us();
    net.add_spectator(0, SpectNet::from_start());
    net.run_until(start + 17_000_000);
    let epoch = net.spec(0).sessions[0].open.as_ref().unwrap().ds_epoch;
    let q = SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: epoch, resume_n: 700 };
    net.add_spectator(1, q);
    // a resume for a session that does not exist is a plain FROM_START
    let q2 = SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: epoch + 9, resume_n: 5 };
    net.add_spectator(2, q2);
    net.run_until(start + 19_000_000);
    let w = &net.spec(1).sessions[0];
    let o = w.open.as_ref().unwrap();
    assert_eq!((o.first_n, o.spec_flags), (600, open_flags::RESUME));
    assert_eq!(*w.set_hashes.keys().next().unwrap(), 600);
    assert!(!w.assoc.is_empty(), "the association table comes again on a resume");
    assert_eq!(net.spec(2).sessions[0].open.as_ref().unwrap().first_n, 0);
    assert!(net.relay.spect_counters().resumes == 1);
    check_spectators(&net, false);
}

#[test]
fn store_cap_prunes_and_from_start_gets_no_history() {
    let cfg = probe(15, 25.0, None);
    let mut net = SpectNet::new(&cfg, rc(true), true);
    // the cap logic with a 256 KiB room cap (the stand-in codec stores about 16 KB/s here)
    net.relay.spect_store_caps(256 << 10, 1 << 20);
    let start = net.start_us();
    net.run_until(start + 26_000_000);
    let room = net.room;
    assert!(net.relay.spect_store_bytes(Some(room)) <= 256 << 10, "{}", net.relay.spect_store_bytes(Some(room)));
    assert!(net.relay.spect_counters().chunks_pruned > 0, "{:?}", net.relay.spect_counters());
    net.add_spectator(0, SpectNet::from_start());
    net.run_until(start + 27_500_000);
    assert_eq!(net.spec(0).no_history, 1);
    assert!(net.spec(0).sessions.is_empty(), "no history: wait for the next session");
    assert!(net.spec(0).errors.is_empty());
}

#[test]
fn spectate_off_and_lan_rooms_are_never_watchable() {
    let cfg = probe(16, 3.0, None);
    let mut net = SpectNet::new(&cfg, rc(false), true);
    let room = net.room;
    assert!(!net.relay.set_spect(room, PROBE_WATCH8, 0));
    assert!(!net.relay.add_spectator(1, room, 0, SpectNet::spect_ticket(0)));
    // a spectator HELLO is a malformed HELLO exactly as before SEY-5
    let before = net.relay.counters.malformed;
    let mut c = SpectClient::new(SpectClientConfig::new(SpectNet::spect_ticket(0), 77, 1, PROBE_WATCH8, [0; 20]));
    for d in c.poll(5) {
        net.relay.on_datagram(5, SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), 9), &d);
    }
    assert_eq!(net.relay.counters.malformed, before + 1);
    assert!(net.relay.spect_counters().is_zero());
    let snap = serde_json::to_value(net.relay.snapshot()).unwrap();
    assert!(snap.get("spect").is_none(), "no new snapshot field with spectate off");
    // LAN mode: never watchable even with the flag
    let mut lc = RelayConfig::lan();
    lc.spectate = true;
    let mut r = Relay::new_seeded(lc, 1);
    let id = r.open_room(1, "L", &[(Ticket::dev(b"x", "L", 0), 0, 0)], 1_000_000, true);
    assert!(!r.set_spect(id, PROBE_WATCH8, 0));
    // REJOIN-LAN: with the return switch a LAN relay keeps the store (the lobby adds no plain spectator there)
    let mut lc = RelayConfig::lan();
    lc.spectate = true;
    lc.rejoin = true;
    let mut r = Relay::new_seeded(lc, 1);
    let id = r.open_room(1, "L", &[(Ticket::dev(b"x", "L", 0), 0, 0)], 1_000_000, true);
    assert!(r.set_spect(id, PROBE_WATCH8, 0));
}

// ---------------------------------------------------------------- manual net

const SECRET: &[u8] = b"spectate scenario secret";

fn maddr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 7, 0, i as u8 + 1)), 21000)
}
fn saddr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 8, 0, i as u8 + 1)), 22000)
}

struct Net {
    relay: Relay,
    room: u32,
    clients: Vec<Client>,
    events: Vec<Vec<ClientEvent>>,
    specs: Vec<SpectClient>,
    now: u64,
    relay_events: Vec<RelayEvent>,
}

const WATCH: [u8; 8] = *b"WATCH-08";
const ROM: [u8; 20] = [0x5A; 20];

impl Net {
    fn new(n: usize) -> Net {
        let mut c = RelayConfig::dedicated();
        c.spectate = true;
        c.l_policy = LPolicy::Fixed(3);
        let mut relay = Relay::new_seeded(c, 3);
        relay.spect_seed(4);
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 })).collect();
        let room = relay.open_room(1, "SCN", &members, 600_000_000, true);
        assert!(relay.set_spect(room, WATCH, host_engine::INTERP));
        let clients = (0..n as u8)
            .map(|s| {
                let mut cc = ClientConfig::new(Ticket::dev(SECRET, "SCN", s), 0x100 + s as u64, 10);
                cc.mac = [0, 9, 0xBF, 0, 0, s];
                cc.build_hash = [0x77; 8];
                cc.rom_sha1 = ROM;
                Client::new(cc)
            })
            .collect();
        let mut net = Net { relay, room, clients, events: vec![Vec::new(); n], specs: Vec::new(), now: 1_000, relay_events: Vec::new() };
        net.run(50_000);
        net
    }

    fn spect(&mut self, i: u8, watch8: [u8; 8], rom: [u8; 20]) -> usize {
        let t = Ticket::dev(SECRET, "SPECTATOR", i);
        self.relay.add_spectator(self.now, self.room, i, t.clone());
        self.specs.push(SpectClient::new(SpectClientConfig::new(t, 0x9000 + i as u64, 20 + i as u64, watch8, rom)));
        self.specs.len() - 1
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            for d in self.clients[i].poll(now) {
                self.relay.on_datagram(now, maddr(i), &d);
            }
        }
        for i in 0..self.specs.len() {
            for d in self.specs[i].poll(now) {
                self.relay.on_datagram(now, saddr(i), &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = (0..self.clients.len()).find(|i| maddr(*i) == o.dst) {
                self.clients[i].on_datagram(now, &o.bytes);
                let ev = self.clients[i].take_events();
                self.events[i].extend(ev);
            } else if let Some(i) = (0..self.specs.len()).find(|i| saddr(*i) == o.dst) {
                self.specs[i].on_datagram(now, &o.bytes);
            }
        }
        self.relay_events.extend(self.relay.take_events());
    }

    fn run(&mut self, us: u64) {
        let end = self.now + us;
        while self.now < end {
            self.step();
            self.now += 1_000;
        }
    }

    fn parent_state(&mut self, bss: u32, state: u8, mac: [u8; 6]) {
        let st = ParentState { bss_epoch: bss, state, entry_open: true, max_entry: 7, parent_max: 512, child_max: 48, mac };
        self.clients[0].send_r(&Record::ParentState(st), true);
        self.run(5_000);
    }

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        std::mem::take(&mut self.events[i])
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }

    /// child `k` asks, the parent accepts with `aid`
    fn associate(&mut self, k: usize, bss: u32, aid: u8, ssid_tag: u8) {
        let a = AssocReq { bss_epoch: bss, assoc_epoch: 0, req_id: aid as u16, child_slot: NO_SLOT, mac: [2, 0, 0, 0, bss as u8, k as u8], ssid: [ssid_tag; SSID_LEN] };
        self.clients[k].send_r(&Record::AssocReq(a), true);
        self.run(5_000);
        let reqs: Vec<AssocReq> = self.r_records(0).into_iter().filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None }).collect();
        for a in reqs {
            let resp = AssocResp { bss_epoch: a.bss_epoch, assoc_epoch: a.assoc_epoch, req_id: a.req_id, child_slot: a.child_slot, result: assoc_result::OK, aid, parent_max: 512, child_max: 48 };
            self.clients[0].send_r(&Record::AssocResp(resp), true);
        }
        self.run(5_000);
    }

    /// one round from the parent with `frames` (each an MP frame) and the
    /// children's replies (`reply` per child index)
    fn round(&mut self, bss: u32, round: u32, frames: Vec<Vec<u8>>, replies: &[(usize, u8, Vec<u8>)]) {
        let pkts = frames.into_iter().map(|f| WmPacket { dest: 0xFFFF, port: 0, prio: 1, data: f }).collect();
        self.clients[0].send_r(&Record::WmRound(WmRound { bss_epoch: bss, assoc_epoch: 0, round, flags: 0, pkts }), false);
        self.run(5_000);
        for (k, aid, f) in replies {
            let ae = self.r_records(*k).into_iter().rev().find_map(|r| if let Record::WmRound(w) = r { Some(w.assoc_epoch) } else { None });
            let Some(ae) = ae else { continue };
            let pk = if f.is_empty() { vec![] } else { vec![WmPacket { dest: 1, port: 0, prio: 0, data: f.clone() }] };
            self.clients[*k].send_r(&Record::WmReply(WmReply { bss_epoch: bss, assoc_epoch: ae, round, aid: *aid, pkts: pk }), false);
        }
        self.run(5_000);
    }

    fn play(&mut self, frames: usize) {
        for _ in 0..frames {
            for i in 0..self.clients.len() {
                if self.clients[i].ds.is_some() {
                    if let Some(set) = self.clients[i].ds_take_set() {
                        let mut v = vec![i as u8; 32];
                        v[1..9].copy_from_slice(&(set.n as u64).to_le_bytes());
                        self.clients[i].ds_push_input(v);
                    }
                }
                self.clients[i].frame();
            }
            self.run(17_000);
        }
    }
}

fn mb_frame(piece: u8, six: [u8; 6]) -> Vec<u8> {
    let mut f = 0x8104u16.to_le_bytes().to_vec();
    f.push(7);
    f.push(piece);
    f.extend_from_slice(&six);
    f
}

fn setup_frame(block: &[u8]) -> Vec<u8> {
    let len = 8 + block.len();
    let hdr: u16 = 0x8000 | 0x1000 | 0x0800 | (14 << 8) | (len / 2) as u16;
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(&1u16.to_le_bytes());
    f.extend_from_slice(&3u16.to_le_bytes());
    f.extend_from_slice(&(SETUP_BYTES as u32).to_le_bytes());
    f.extend_from_slice(block);
    f.extend_from_slice(&7u16.to_le_bytes());
    f.extend_from_slice(&0x00FEu16.to_le_bytes());
    f
}

/// Lobby BSS 1 (two children at aids 1 and 2, their MB request data), then
/// the match BSS 2 with the two children's aids swapped (R-a run 1), the
/// setup block, the open: the spectator gets SPEC_OPEN, SPEC_ASSOC with
/// both tables (MATCH: MACs + SSIDs, LOBBY: MACs + request data), SPEC_SETS,
/// SPEC_SETUP, JOIN/LEFT events, CLOSE, then ROOM_END and BYE ROOM_CLOSED.
#[test]
fn association_tables_setup_block_events_and_room_end() {
    let mut net = Net::new(4);
    let si = net.spect(0, WATCH, ROM);
    net.run(300_000);
    assert_eq!(net.specs[si].state, SpectClientState::Established, "bound after the members");
    assert!(net.relay_events.iter().any(|e| matches!(e, RelayEvent::SpectState { spect: 0, state: "bound", .. })));
    // lobby BSS 1
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    let req1: [u8; 30] = core::array::from_fn(|i| 0x40 + i as u8);
    let req2: [u8; 30] = core::array::from_fn(|i| 0x80 + i as u8);
    for (r, piece) in (0..5u8).enumerate() {
        let p = piece as usize;
        let f1 = mb_frame(piece, req1[6 * p..6 * p + 6].try_into().unwrap());
        let f2 = mb_frame(piece, req2[6 * p..6 * p + 6].try_into().unwrap());
        net.round(1, 1 + r as u32, vec![vec![0x04, 0x81, 1, 0, 0, 0, 0, 0, 0, 0]], &[(1, 1, f1), (2, 2, f2)]);
    }
    // match BSS 2: the children swap aids
    let st = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.clients[0].send_r(&Record::ParentState(st), true);
    net.run(20_000);
    net.parent_state(2, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(2, 2, 1, 0x22);
    net.associate(1, 2, 2, 0x21);
    let block: Vec<u8> = (0..SETUP_BYTES).map(|i| (i * 5 + 1) as u8).collect();
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 7, bss_epoch: 2, port: 15, aid: 0, aid_bitmap: 0x0F, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.play(20);
    net.round(2, 10, vec![setup_frame(&block)], &[]);
    net.play(20);
    // a late child joins, then leaves natively (K1 needs a statue-able loss; a DISASSOC of its own is LEFT... with K1
    // on it becomes a statue: K1 event)
    net.associate(3, 2, 3, 0x23);
    net.play(10);
    let d = Disassoc { bss_epoch: 2, assoc_epoch: 0, aid: 3, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
    net.clients[3].send_r(&Record::Disassoc(d), true);
    net.play(10);
    // the parent's own close
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 7, aid: 0, reason: 0, final_n: None }), true);
    net.play(5);
    let s = &net.specs[si];
    assert!(s.errors.is_empty(), "{:?}", s.errors);
    assert_eq!(s.sessions.len(), 1);
    let w = &s.sessions[0];
    let o = w.open.as_ref().unwrap();
    assert_eq!((o.ds_epoch, o.bss_epoch, o.port, o.l, o.aid_bitmap, o.data_len, o.ds_flags), (7, 2, 15, 3, 0x0F, 32, 1));
    assert_eq!(o.host_engine, host_engine::INTERP, "the engine from SetSpect");
    let a = &w.assoc[0];
    assert_eq!(a.tables.len(), 2, "MATCH and LOBBY tables");
    let (m, l) = (&a.tables[0], &a.tables[1]);
    assert_eq!((m.bss_epoch, m.kind, m.aid_mask), (2, table_kind::MATCH, 0x07));
    assert_eq!((l.bss_epoch, l.kind, l.aid_mask), (1, table_kind::LOBBY, 0x07));
    assert_eq!(m.entries[0].0, [0xA0, 1, 2, 3, 4, 5], "the parent's MAC");
    assert_eq!(m.entries[1].0, [2, 0, 0, 0, 2, 2], "match aid 1 = child 2");
    assert_eq!(&m.entries[1].1[..SSID_LEN], &[0x22; SSID_LEN]);
    assert_eq!(&m.entries[1].1[SSID_LEN..], &[0; 6]);
    assert_eq!(l.entries[1].0, [2, 0, 0, 0, 1, 1], "lobby aid 1 = child 1");
    assert_eq!(l.entries[1].1, req1, "lobby request data of aid 1");
    assert_eq!(l.entries[2].1, req2);
    assert_eq!(w.setups.len(), 1);
    assert_eq!(w.setups[0].block, block);
    // a later association in the match BSS: the table again with aid 3
    assert!(w.assoc.iter().any(|a| a.tables[0].aid_mask & 0x08 != 0), "{:?}", w.assoc.len());
    let kinds: Vec<u8> = w.events.iter().map(|e| e.kind).collect();
    assert!(kinds.contains(&ev::JOIN), "{:?}", kinds);
    assert!(kinds.contains(&ev::K1) || kinds.contains(&ev::LEFT), "{:?}", kinds);
    assert_eq!(*kinds.last().unwrap(), ev::CLOSE);
    assert!(w.closed);
    assert!(w.set_hashes.len() > 40, "sets reached the spectator: {}", w.set_hashes.len());
    // ROOM_END, then BYE ROOM_CLOSED
    let room = net.room;
    net.relay.close_room(net.now, room);
    net.run(200_000);
    assert!(net.specs[si].room_end);
    assert_eq!(net.specs[si].state, SpectClientState::Closed(bye_reason::ROOM_CLOSED));
    assert_eq!(net.relay.spect_session_count(), 0);
    assert_eq!(net.relay.spect_store_bytes(None), 0, "the store goes with the room");
}

#[test]
fn admission_watch8_rom_caps_and_no_answer_before_a_member() {
    // no member bound: no answer
    let mut c = RelayConfig::dedicated();
    c.spectate = true;
    let mut relay = Relay::new_seeded(c, 1);
    let rooms: Vec<u32> = (0..5)
        .map(|r| relay.open_room(1, &format!("R{}", r), &[(Ticket::dev(SECRET, &format!("R{}", r), 0), 0, 0)], 600_000_000, true))
        .collect();
    for &r in &rooms {
        assert!(relay.set_spect(r, WATCH, 0));
    }
    let mut specs: Vec<(SocketAddr, SpectClient)> = Vec::new();
    for (ri, &r) in rooms.iter().enumerate() {
        for i in 0..8u8 {
            let t = Ticket::dev(SECRET, &format!("S{}-{}", ri, i), i);
            assert!(relay.add_spectator(1, r, i, t.clone()));
            let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, ri as u8, i + 1)), 23000);
            specs.push((a, SpectClient::new(SpectClientConfig::new(t, 0xA000 + (ri * 8 + i as usize) as u64, 5, WATCH, ROM))));
        }
    }
    let mut parents: Vec<(SocketAddr, Client)> = Vec::new();
    let mut now = 1_000u64;
    let step = |relay: &mut Relay, specs: &mut Vec<(SocketAddr, SpectClient)>, parents: &mut Vec<(SocketAddr, Client)>, now: u64| {
        for (a, s) in specs.iter_mut() {
            for d in s.poll(now) {
                relay.on_datagram(now, *a, &d);
            }
        }
        for (a, p) in parents.iter_mut() {
            for d in p.poll(now) {
                relay.on_datagram(now, *a, &d);
            }
        }
        relay.poll(now);
        relay.flush(now);
        for o in relay.take_out() {
            if let Some((_, s)) = specs.iter_mut().find(|(a, _)| *a == o.dst) {
                s.on_datagram(now, &o.bytes);
            } else if let Some((_, p)) = parents.iter_mut().find(|(a, _)| *a == o.dst) {
                p.on_datagram(now, &o.bytes);
            }
        }
    };
    for _ in 0..600 {
        step(&mut relay, &mut specs, &mut parents, now);
        now += 1_000;
    }
    assert!(specs.iter().all(|(_, s)| s.state == SpectClientState::Hello), "no answer before a member bound");
    assert!(relay.spect_counters().hello_no_build > 0);
    // members bind (build = [0x77; 8], the ROM)
    for (ri, _) in rooms.iter().enumerate() {
        let mut cc = ClientConfig::new(Ticket::dev(SECRET, &format!("R{}", ri), 0), 0x50 + ri as u64, 10);
        cc.build_hash = [0x77; 8];
        cc.rom_sha1 = ROM;
        parents.push((SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 10, ri as u8, 1)), 24000), Client::new(cc)));
    }
    for _ in 0..1_000 {
        step(&mut relay, &mut specs, &mut parents, now);
        now += 1_000;
    }
    let ok = specs.iter().filter(|(_, s)| s.state == SpectClientState::Established).count();
    let full = specs.iter().filter(|(_, s)| s.state == SpectClientState::Rejected(REJECT_FULL)).count();
    assert_eq!((ok, full), (SPECT_PER_SERVER, 40 - SPECT_PER_SERVER), "32 per server, then REJECT FULL");
    assert_eq!(relay.spect_session_count(), SPECT_PER_SERVER);
    // the players' rooms never count spectators
    let snap = relay.snapshot();
    assert!(snap.per_room.iter().all(|r| r.sessions == 1));
    assert_eq!(snap.sessions, 5);
    assert_eq!(snap.spect.reject_full, 8);
    // wrong watch8 / wrong ROM: REJECT BUILD_MISMATCH; the flag on a member ticket: dropped, counted
    let r0 = rooms[0];
    relay.remove_spectator(now, r0, 0);
    let t = Ticket::dev(SECRET, "W", 0);
    relay.add_spectator(now, r0, 0, t.clone());
    let mut bad = SpectClient::new(SpectClientConfig::new(t.clone(), 0xB001, 6, [1; 8], ROM));
    let mut bad_rom = SpectClient::new(SpectClientConfig::new(t, 0xB002, 7, WATCH, [1; 20]));
    let mut member_flag = SpectClient::new(SpectClientConfig::new(Ticket::dev(SECRET, "R0", 0), 0xB003, 8, WATCH, ROM));
    let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 11, 0, 1)), 25000);
    let before = relay.spect_counters().hello_flag_mismatch;
    for s in [&mut bad, &mut bad_rom, &mut member_flag] {
        for d in s.poll(now) {
            relay.on_datagram(now, a, &d);
        }
        relay.flush(now);
        for o in relay.take_out() {
            s.on_datagram(now, &o.bytes);
        }
        now += 1_000;
    }
    assert_eq!(bad.state, SpectClientState::Rejected(reject_reason::BUILD_MISMATCH));
    assert_eq!(bad_rom.state, SpectClientState::Rejected(reject_reason::BUILD_MISMATCH));
    assert_eq!(member_flag.state, SpectClientState::Hello, "no answer");
    assert_eq!(relay.spect_counters().hello_flag_mismatch, before + 1);
}

#[test]
fn setup_block_finder_on_a_real_round_shape() {
    let block: Vec<u8> = (0..SETUP_BYTES).map(|i| i as u8).collect();
    assert_eq!(find_setup_block(&setup_frame(&block)), Some(block));
}
