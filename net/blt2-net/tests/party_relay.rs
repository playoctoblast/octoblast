//! V22 online party (docs/V22_PARTY_NET.md), relay side: virtual stations
//! driven by an owner's pads, against a scripted fake host that speaks the
//! game's WM traffic (MB lobby on port 1, match re-association, the port-14
//! begin/ack, DataSharing records). The expected virtual-station bytes are
//! the ones `app20/session/party.cpp` (Y1) produces.

use std::collections::BTreeMap;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use sha2::{Digest, Sha256};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig};

const SECRET: &[u8] = b"party secret";
const ROOM: &str = "PTY";

fn addr(i: usize, g: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 1, i as u8 + 1)), 21000 + g)
}

fn client(slot: u8, sid: u64) -> Client {
    let mut c = ClientConfig::new(Ticket::dev(SECRET, ROOM, slot), sid, 10);
    c.mac = [0, 9, 0xBF, 0, 1, slot];
    Client::new(c)
}

/// Real stations (`Client`s in slots 0..n) on a lossless in-memory wire,
/// 1 ms steps; every relay -> station datagram is also hashed per station.
struct World {
    relay: Relay,
    clients: Vec<Option<Client>>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    digest: BTreeMap<usize, Sha256>,
    out_count: usize,
}

impl World {
    fn new(n: usize, cfg: RelayConfig) -> World {
        let mut relay = Relay::new_seeded(cfg, 7);
        let members: Vec<(Ticket, u8, u8)> = (0..n as u8)
            .map(|s| (Ticket::dev(SECRET, ROOM, s), s, if s == 0 { role::PARENT } else { role::CHILD }))
            .collect();
        relay.open_room(1, ROOM, &members, 600_000_000, true);
        let mut w = World {
            relay,
            clients: (0..n as u8).map(|s| Some(client(s, 0x200 + s as u64))).collect(),
            addrs: (0..n).map(|i| addr(i, 0)).collect(),
            now: 1_000,
            events: vec![Vec::new(); n],
            blocked: vec![false; n],
            digest: BTreeMap::new(),
            out_count: 0,
        };
        w.run(50_000);
        for c in w.clients.iter().flatten() {
            assert!(c.is_established());
        }
        w
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            let blocked = self.blocked[i];
            if let Some(c) = self.clients[i].as_mut() {
                for d in c.poll(now) {
                    if !blocked {
                        self.relay.on_datagram(now, self.addrs[i], &d);
                    }
                }
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            let Some(i) = self.addrs.iter().position(|a| *a == o.dst) else {
                continue;
            };
            self.out_count += 1;
            // SEC-3 (B2W/3): the digest is over the records the station receives (the opened payload), which are
            // what V22 / K1-RACE promise to keep; header and tag bytes change with the wire version
            let plain = self.clients[i].as_ref().and_then(|c| c.link().rx_key().open_datagram(&o.bytes));
            self.digest.entry(i).or_insert_with(Sha256::new).update(plain.as_deref().map_or(&o.bytes[..], payload_of));
            if self.blocked[i] {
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

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        std::mem::take(&mut self.events[i])
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }

    /// One digest line per station: "<station>:<sha256 hex>".
    fn fingerprint(&self) -> String {
        let mut v = Vec::new();
        for (i, h) in &self.digest {
            let d = h.clone().finalize();
            let hex: String = d.iter().map(|b| format!("{:02x}", b)).collect();
            v.push(format!("{}:{}", i, &hex[..16]));
        }
        v.join(" ")
    }
}

fn cfg() -> RelayConfig {
    let mut c = RelayConfig::lan();
    c.strict = true;
    c.l_policy = LPolicy::Fixed(2);
    c.k1_statue = true;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    c.party = false;
    c
}

// ------------------------------------------------------------------ the fake host's WM traffic

/// WMParentParam bytes of a beacon: multiBootFlag (u16 at 0x12) = lobby.
fn pparam(lobby: bool) -> Vec<u8> {
    let mut p = vec![0u8; 0x20];
    p[0x12] = lobby as u8;
    p
}

fn parent_state(bss: u32, state: u8, entry: bool, child_max: u16) -> ParentState {
    ParentState {
        bss_epoch: bss,
        state,
        entry_open: entry,
        max_entry: 7,
        parent_max: 512,
        child_max,
        mac: [0, 9, 0xBF, 0, 1, 0],
    }
}

/// An MP frame of the parent ([wmHeader][body], wm_hle.cpp make_port_packet)
/// with one non-sequential packet on `port` (ports 0..7) to every child.
fn mp_frame(port: u8, body: &[u8]) -> Vec<u8> {
    assert!(body.len() % 2 == 0 && port < 8);
    let hdr: u16 = ((body.len() / 2) as u16 & 0xFF) | ((port as u16) << 8);
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(body);
    f
}

/// A sequential packet (ports 8..15: the header's bit 11) with its seqNo.
fn mp_frame_seq(port: u8, body: &[u8], seq: u16) -> Vec<u8> {
    assert!(body.len() % 2 == 0 && port >= 8);
    let hdr: u16 = ((body.len() / 2) as u16 & 0xFF) | ((port as u16) << 8);
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(body);
    f.extend_from_slice(&seq.to_le_bytes());
    f
}

fn round(bss: u32, n: u32, dest: u16, frame: Vec<u8>) -> WmRound {
    WmRound {
        bss_epoch: bss,
        assoc_epoch: 0,
        round: n,
        flags: 0,
        pkts: vec![WmPacket { dest, port: 0, prio: 0, data: frame }],
    }
}

/// A BLT2-like 32-byte host record for set input `i`: TP idle, keys, flag
/// 0x09 (bit1 + message every 5th input), flag2, the RNG word.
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

/// A real child's record (lockstep: the RNG word is the host's of the same set).
fn child_rec(slot: u8, i: u64, host_i: u64) -> Vec<u8> {
    let mut v = host_rec(host_i);
    v[8] = 0x10 + slot;
    v[0x0A] = 0x09 | (v[0x0A] & 0x06);
    v[0x0B] = 0;
    let _ = i;
    v
}

// ------------------------------------------------------------------ flag off: byte-identical

/// A whole room without party: MB-like lobby rounds, the match BSS with
/// DataSharing, a K1 statue, the host's RESET. Run on the relay with the
/// party flag off, every relay -> station datagram is hashed per station.
fn plain_room(cfg: RelayConfig) -> (String, usize) {
    let mut w = World::new(3, cfg);
    // lobby BSS 1
    w.c(0).send_r(&Record::ParentState(parent_state(1, parent_state::STARTED, true, 8)), true);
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
    // the children boot and leave; the host ends the lobby
    for i in [1usize, 2] {
        let (aid, ae) = aids[&i];
        let d = Disassoc { bss_epoch: 1, assoc_epoch: ae, aid, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
        w.c(i).send_r(&Record::Disassoc(d), true);
    }
    w.run(10_000);
    w.c(0).send_r(&Record::ParentState(parent_state(1, parent_state::ENDED, false, 8)), true);
    w.run(10_000);
    // match BSS 2
    w.c(0).send_r(&Record::ParentState(parent_state(2, parent_state::STARTED, true, 48)), true);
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
    w.c(0).send_r(&Record::ParentState(parent_state(2, parent_state::MP_STARTED, true, 48)), true);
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
            if let Some(set) = w.c(i).ds_take_set() {
                let _ = set;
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
    w.c(0).send_r(&Record::ParentState(parent_state(2, parent_state::RESET, false, 48)), true);
    w.run(30_000);
    (w.fingerprint(), w.out_count)
}

/// The party flag off leaves the relay byte-identical to the relay before
/// V22: the digests below were recorded on the pre-V22 tree (main at
/// 7e6422a) with this same scenario.
/// K1-RACE (v2.2 polish 1) changed station 0 (the host) on purpose: its
/// statue (slot 2, blocked at frame 30) now answers its 32 newest unanswered
/// rounds at once (relay K1_CATCHUP_ROUNDS). Pre-V22 / pre-K1-RACE digest of
/// station 0: b2cf5ddd2316bebc; with K1_CATCHUP_ROUNDS = 0 the tree gives it
/// again (checked when the constant was introduced).
#[test]
fn party_off_relay_is_byte_identical_to_pre_v22() {
    let (a, na) = plain_room(cfg());
    let (b, nb) = plain_room(cfg());
    assert_eq!((a.clone(), na), (b, nb), "the scenario is deterministic");
    println!("plain room: {} datagrams, {}", na, a);
    assert_eq!(a, PRE_V22_DIGESTS);
    assert_eq!(na, PRE_V22_DATAGRAMS);
}

/// SEC-3 (B2W/3): digests over the opened payloads. Checked against v35/int (B2W/2, the digest over the clear
/// payloads): every station's payload sequence is byte-identical except WELCOME's proto field (2 -> 3); the
/// datagram count is unchanged. The B2W/2 whole-datagram digests were 0:1476a3cae6acf945 1:cec936bb99cd1f0a
/// 2:4fd8562357980584.
const PRE_V22_DIGESTS: &str = "0:e834b39caad2e099 1:94c91d07431e3243 2:a7e9a2c7101b0ff4";
const PRE_V22_DATAGRAMS: usize = 550;

// ------------------------------------------------------------------ V22 scenarios

use blt2_net::dsseq::{k1_statue_record, party_record};
use blt2_net::vstation::{vstation_mac, VirtualSpec};

/// What the fake host's game does in a phase (the round it sends).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Phase {
    /// MB lobby: this message type to every child each frame.
    Mb(u8),
    /// match: the port-14 "begin" each frame (sequential, seqNo grows).
    Begin,
    /// match: plain rounds (port 0).
    Plain,
}

#[derive(Default)]
struct Host {
    bss: u32,
    round: u32,
    /// aid -> (slot, assoc_epoch, mac, ssid)
    aids: BTreeMap<u8, (u8, u32, [u8; 6], [u8; SSID_LEN])>,
    reqs: Vec<AssocReq>,
    replies: Vec<WmReply>,
    disassocs: Vec<Disassoc>,
    events: Vec<MemberEvent>,
    ds: bool,
    refuse: bool,
}

/// A real child's own game (scripted): associates on STARTED (the match
/// only after it booted), answers every round, leaves after BOOTREQ.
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
    w: World,
    host: Host,
    kids: Vec<Kid>,
    phase: Phase,
    /// (station, set) the stations took
    sets: Vec<(usize, DsSet)>,
    /// virtual keys of real owner i: keys(i, v, input) below
    owners: Vec<(usize, u8)>,
    frames: u64,
    stats0: Vec<Stats>,
}

fn keys(v: u8, i: u64) -> u16 {
    (0x0100u16 << (v % 4)) | (i as u16 & 0x00FF)
}

fn pcfg() -> RelayConfig {
    let mut c = cfg();
    c.party = true;
    c
}

fn spec(slot: u8, owner: u8, name: &str) -> VirtualSpec {
    VirtualSpec { slot, owner_slot: owner, name: name.into(), color: slot }
}

impl Party {
    /// `n` real stations (slot 0 = the host), `virtuals` (slot, owner, name).
    fn new(n: usize, cfg: RelayConfig, virtuals: &[VirtualSpec]) -> Party {
        let mut w = World::new(n, cfg);
        let now = w.now;
        w.relay.set_virtuals(now, 1, virtuals);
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
        Party { w, host: Host::default(), kids: vec![Kid::default(); n], phase: Phase::Plain, sets: Vec::new(), owners, frames: 0, stats0: Vec::new() }
    }

    fn parent_state(&mut self, bss: u32, state: u8, child_max: u16) {
        self.w.c(0).send_r(&Record::ParentState(parent_state(bss, state, state == parent_state::STARTED, child_max)), true);
        if state == parent_state::STARTED {
            self.host.bss = bss;
            self.host.aids.clear();
            let lobby = child_max <= 16;
            self.w.c(0).send_u(&Record::Beacon(Beacon { bss_epoch: bss, version: 1, flags: 3, pparam: pparam(lobby), ginfo: vec![] }));
        }
        if matches!(state, parent_state::RESET | parent_state::ENDED) {
            self.host.aids.clear();
            self.host.ds = false;
        }
    }

    fn ds_open(&mut self, epoch: u32) {
        let open = DsOpen { ds_epoch: epoch, bss_epoch: self.host.bss, port: 15, aid: 0, aid_bitmap: 0x00FF, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
        self.w.c(0).send_r(&Record::DsOpen(open), true);
        self.host.ds = true;
    }

    fn round_frame(&mut self) -> Vec<u8> {
        match self.phase {
            Phase::Mb(t) => mp_frame(1, &[t, 0, 0, 0, 0, 0, 0, 0]),
            // the same packet (seqNo 1) until the phase ends, as a host
            // repeats an unacknowledged sequential packet
            Phase::Begin => mp_frame_seq(14, &[0, 0, 0, 0, 1, 0, 0, 0], 1),
            Phase::Plain => mp_frame(0, &[0, 0, 0, 0]),
        }
    }

    /// One frame of everybody: the host's records and round, each real
    /// child's game, DataSharing.
    fn frame(&mut self) {
        self.frames += 1;
        // the host's game reads its records
        let evs = std::mem::take(&mut self.w.events[0]);
        let mut recs = Vec::new();
        for e in evs {
            match e {
                ClientEvent::R(r) => recs.push(r),
                ClientEvent::Stats(s) => self.stats0.push(s),
                _ => {}
            }
        }
        for r in recs {
            match r {
                Record::AssocReq(q) => {
                    self.host.reqs.push(q.clone());
                    let used: Vec<u8> = self.host.aids.keys().copied().collect();
                    let aid = (1..=7u8).find(|a| !used.contains(a)).unwrap_or(0);
                    let ok = !self.host.refuse && aid != 0 && q.bss_epoch == self.host.bss;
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
                        self.host.aids.insert(aid, (q.child_slot, q.assoc_epoch, q.mac, q.ssid));
                    }
                    self.w.c(0).send_r(&Record::AssocResp(resp), true);
                }
                Record::Disassoc(d) => {
                    self.host.aids.remove(&d.aid);
                    self.host.disassocs.push(d);
                }
                Record::WmReply(rp) => self.host.replies.push(rp),
                Record::MemberEvent(m) => self.host.events.push(m),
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
        // the real children's games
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
        // DataSharing: each live station takes a set, then pushes its input
        for i in 0..self.kids.len() {
            if self.kids[i].dead || self.w.c(i).ds.is_none() {
                continue;
            }
            if let Some(set) = self.w.c(i).ds_take_set() {
                self.sets.push((i, set));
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

    fn assoc_slots(&self) -> Vec<u8> {
        let mut v: Vec<u8> = self.host.aids.values().map(|x| x.0).collect();
        v.sort();
        v
    }

    fn aid_of(&self, slot: u8) -> Option<u8> {
        self.host.aids.iter().find(|(_, x)| x.0 == slot).map(|(a, _)| *a)
    }

    /// The MB lobby until every station booted, then the match BSS with
    /// every station back, MP started.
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
        self.w.c(0).send_r(&Record::ParentState(parent_state(2, parent_state::MP_STARTED, true, 48)), true);
        self.phase = Phase::Plain;
        self.ds_open(1);
        self.until(120, "everybody back in the match", |p| p.host.aids.len() == stations - 1);
    }

    /// Replies of the virtual station in `slot` (its aid at the host).
    fn replies_of(&self, aid: u8) -> Vec<&WmReply> {
        self.host.replies.iter().filter(|r| r.aid == aid).collect()
    }
}

fn mb_reply(m: [u8; 8]) -> Vec<u8> {
    let mut f = 0x8104u16.to_le_bytes().to_vec();
    f.extend_from_slice(&m);
    f
}

/// The MB request data party.cpp builds for a name and color.
fn y1_req(name: &str, color: u8) -> [u8; 30] {
    let mut r = [0u8; 30];
    r[1] = 0x07;
    r[4] = (color & 0x0F) | 0x10;
    r[5] = name.len() as u8;
    for (i, ch) in name.bytes().enumerate() {
        r[6 + 2 * i] = ch;
    }
    r[26] = 1;
    r
}

/// Checks the lobby replies of a virtual station against the Y1 sequence:
/// zeros until "send your request", request pieces 1,2,3,4,0,.. then 8, 10,
/// 11 with the previous message's bytes 1..7.
fn check_mb_sequence(replies: &[&WmReply], req: [u8; 30]) {
    let mut piece = 1usize;
    let mut last = [0u8; 8];
    let mut saw = [false; 4];
    for r in replies {
        assert_eq!(r.pkts.len(), 1, "one MB packet per reply");
        let p = &r.pkts[0];
        assert_eq!((p.dest, p.port, p.prio), (1, 0, 0));
        let m: [u8; 8] = p.data[2..10].try_into().unwrap();
        assert_eq!(&p.data[0..2], &[0x04, 0x81]);
        match m[0] {
            0 => assert_eq!(m, [0; 8]),
            7 => {
                let mut want = [7u8, piece as u8, 0, 0, 0, 0, 0, 0];
                want[2..8].copy_from_slice(&req[6 * piece..6 * piece + 6]);
                assert_eq!(m, want, "request piece {}", piece);
                piece = (piece + 1) % 5;
                saw[0] = true;
            }
            8 | 10 | 11 => {
                let mut want = last;
                want[0] = m[0];
                assert_eq!(m, want);
                saw[match m[0] { 8 => 1, 10 => 2, _ => 3 }] = true;
            }
            x => panic!("MB type {}", x),
        }
        assert_eq!(p.data, mb_reply(m));
        last = m;
    }
    assert_eq!(saw, [true; 4], "request, 8, 10 and 11 seen");
}

/// Every set the host took from `from` on: each virtual aid's slot is the
/// Y1 record from the host record of the same set with its owner's keys.
fn check_party_sets(p: &Party, from: u64, virt: &[(u8, usize, u8)]) -> usize {
    let mut n = 0;
    for (_, set) in p.sets.iter().filter(|(i, s)| *i == 0 && s.n as u64 >= from) {
        let Some(host) = set.slot(0).map(|x| x.to_vec()) else {
            continue; // the L empty start sets
        };
        for &(aid, owner, idx) in virt {
            let Some(rec) = set.slot(aid) else { continue };
            // the owner's input that lands in this set
            let oaid = if owner == 0 { 0 } else { p.aid_of(owner as u8).unwrap() };
            let _ = oaid;
            let k = u16::from_le_bytes([rec[8], rec[9]]);
            assert_eq!(rec, party_record(&host, k).as_slice(), "set {} aid {}", set.n, aid);
            if k != 0 {
                assert_eq!(k & 0xFF00, 0x0100u16 << (idx % 4), "key order: set {} aid {}", set.n, aid);
            }
            n += 1;
        }
    }
    n
}

#[test]
fn owner_child_plus_two_virtual_stations() {
    let virt = [spec(2, 1, "Ayse"), spec(3, 1, "Can")];
    let mut p = Party::new(2, pcfg(), &virt);
    // WELCOME tells every runner the relay takes PARTY_INPUT
    assert!(p.w.c(1).party_active());
    assert_eq!(p.w.c(0).welcome.as_ref().unwrap().server_flags, server_flags::PARTY);
    p.lobby_and_match(4);
    // lobby: the owner first, its virtual stations after it, one per frame,
    // with the Y1 MAC and SSID; the match: the same, SSID[12] = 2
    let lobby: Vec<&AssocReq> = p.host.reqs.iter().filter(|q| q.bss_epoch == 1).collect();
    assert_eq!(lobby.iter().map(|q| q.child_slot).collect::<Vec<_>>(), vec![1, 2, 3]);
    assert_eq!(lobby[1].mac, vstation_mac(2));
    assert_eq!(lobby[1].mac, [0x02, 0xB1, 0x2F, 0x5A, 0x00, 2]);
    assert_eq!(lobby[1].ssid, [0; SSID_LEN]);
    let mtch: Vec<&AssocReq> = p.host.reqs.iter().filter(|q| q.bss_epoch == 2).collect();
    assert_eq!(mtch.iter().map(|q| q.child_slot).collect::<Vec<_>>(), vec![1, 2, 3]);
    let mut ssid = [0u8; SSID_LEN];
    ssid[12] = 2;
    assert_eq!(mtch[2].ssid, ssid);
    assert_eq!(mtch[2].mac, vstation_mac(3));
    // the lobby replies: the Y1 MB sequence with MBUserInfo {color, playerNo 1, name}
    let mb2: Vec<&WmReply> = p.host.replies.iter().filter(|r| r.bss_epoch == 1 && r.aid == 2).collect();
    check_mb_sequence(&mb2, y1_req("Ayse", 2));
    let mb3: Vec<&WmReply> = p.host.replies.iter().filter(|r| r.bss_epoch == 1 && r.aid == 3).collect();
    check_mb_sequence(&mb3, y1_req("Can", 3));
    // the virtual stations left the lobby after their 11, as booted children
    let vd: Vec<&Disassoc> = p.host.disassocs.iter().filter(|d| d.bss_epoch == 1 && (d.aid == 2 || d.aid == 3)).collect();
    assert_eq!(vd.len(), 2);
    assert!(vd.iter().all(|d| d.origin == disassoc_origin::CHILD && d.reason == 3));
    // port 14: "begin" answered once with the ack (Y1 bytes), then empty replies
    p.phase = Phase::Begin;
    p.frames(4);
    p.phase = Phase::Plain;
    p.frames(60);
    for slot in [2u8, 3] {
        let aid = p.aid_of(slot).unwrap();
        let reps: Vec<&WmReply> = p.replies_of(aid).into_iter().filter(|r| r.bss_epoch == 2).collect();
        let acks: Vec<&WmReply> = reps.iter().copied().filter(|r| !r.pkts.is_empty()).collect();
        assert_eq!(acks.len(), 1, "one ack (slot {})", slot);
        assert_eq!(acks[0].pkts[0].data, vec![0x04, 0x8E, 0, 0, 3, 0, 1, 0, 0, 0, 1, 0]);
        assert!(reps.len() > 50, "every round answered ({})", reps.len());
    }
    // DataSharing: the virtual stations joined late, driven by the owner's keys
    let snap = p.w.relay.snapshot();
    let st = snap.per_room[0].ds_stats.clone().unwrap();
    assert!(st.party_records > 80, "{:?}", st);
    assert_eq!(st.party_keys_missing, 0);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i2_asserts + snap.counters.i3_asserts, 0);
    let a2 = p.aid_of(2).unwrap();
    let a3 = p.aid_of(3).unwrap();
    let checked = check_party_sets(&p, 0, &[(a2, 1, 0), (a3, 1, 1)]);
    assert!(checked > 80, "{}", checked);
    // keys really flow: the last set's virtual records carry the owner's keys
    let last = p.sets.iter().rev().find(|(i, _)| *i == 0).unwrap().1.clone();
    assert_eq!(last.recv_bitmap.count_ones(), 4);
    assert_ne!(u16::from_le_bytes([last.slot(a2).unwrap()[8], last.slot(a2).unwrap()[9]]) & 0xFF00, 0);
    // STATS: the virtual stations' entries mirror the owner
    let s = p.stats0.last().expect("a STATS record");
    let e2 = s.entries.iter().find(|e| e.slot == 2).expect("slot 2 in STATS");
    let e1 = s.entries.iter().find(|e| e.slot == 1).unwrap();
    assert_eq!((e2.aid, e2.flags, e2.rtt_us), (a2, e1.flags, e1.rtt_us));
    // the room snapshot names them
    let ps = &snap.per_room[0].party;
    assert_eq!(ps.iter().map(|x| (x.slot, x.owner_slot, x.state.as_str())).collect::<Vec<_>>(), vec![(2, 1, "assoc"), (3, 1, "assoc")]);
    assert_eq!(snap.counters.party.nv_mismatch, 0);
}

#[test]
fn owner_parent_plus_three_virtual_stations() {
    let virt = [spec(1, 0, "Bir"), spec(2, 0, "Iki"), spec(3, 0, "Uc")];
    let mut p = Party::new(1, pcfg(), &virt);
    p.parent_state(1, parent_state::STARTED, 8);
    p.phase = Phase::Mb(0);
    // Y1 timing: 20 frames after the entry opens, one per frame
    p.frames(15);
    assert!(p.host.reqs.is_empty(), "not before 20 frames: {:?}", p.host.reqs);
    p.until(30, "three in the lobby", |p| p.host.aids.len() == 3);
    for t in [1u8, 3, 4] {
        p.phase = Phase::Mb(t);
        p.frames(8);
    }
    p.phase = Phase::Mb(5);
    p.until(30, "booted", |p| p.host.aids.is_empty());
    p.parent_state(1, parent_state::ENDED, 8);
    p.frames(2);
    p.parent_state(2, parent_state::STARTED, 48);
    p.ds_open(1);
    p.phase = Phase::Plain;
    // Y1: 10 frames after the match STARTED
    p.frames(6);
    assert!(p.host.reqs.iter().all(|q| q.bss_epoch == 1));
    p.until(30, "three back", |p| p.host.aids.len() == 3);
    p.frames(60);
    let virt: Vec<(u8, usize, u8)> = (1..=3u8).map(|s| (p.aid_of(s).unwrap(), 0usize, s - 1)).collect();
    assert!(check_party_sets(&p, 0, &virt) > 120);
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].ds_stats.as_ref().unwrap().party_keys_missing, 0);
    assert_eq!(snap.counters.ds_halted, 0);
}

#[test]
fn two_one_one_mixed_room() {
    // the host's device with one more player, and two single devices
    let virt = [spec(3, 0, "Ikinci")];
    let mut p = Party::new(3, pcfg(), &virt);
    p.lobby_and_match(4);
    p.phase = Phase::Begin;
    p.frames(3);
    p.phase = Phase::Plain;
    p.frames(50);
    let a3 = p.aid_of(3).unwrap();
    assert!(check_party_sets(&p, 0, &[(a3, 0, 0)]) > 40);
    let last = p.sets.iter().rev().find(|(i, _)| *i == 0).unwrap().1.clone();
    assert_eq!(last.recv_bitmap.count_ones(), 4);
    // the real children's records are theirs
    let a2 = p.aid_of(2).unwrap();
    assert_eq!(last.slot(a2).unwrap()[8], 0x12);
    assert_eq!(p.w.relay.counters.i1_asserts + p.w.relay.counters.i2_asserts + p.w.relay.counters.i3_asserts, 0);
}

#[test]
fn eight_stations_with_six_virtual() {
    let virt: Vec<VirtualSpec> = (2..=7u8).map(|s| spec(s, 1, &format!("V{}", s))).collect();
    let mut p = Party::new(2, pcfg(), &virt);
    p.lobby_and_match(8);
    p.frames(40);
    assert_eq!(p.assoc_slots(), vec![1, 2, 3, 4, 5, 6, 7]);
    let last = p.sets.iter().rev().find(|(i, _)| *i == 0).unwrap().1.clone();
    assert_eq!(last.recv_bitmap, 0x00FF);
    let virt: Vec<(u8, usize, u8)> = (2..=7u8).map(|s| (p.aid_of(s).unwrap(), 1usize, s - 2)).collect();
    assert!(check_party_sets(&p, 0, &virt) > 150);
}

/// A virtual station can only take a slot no real station holds (the
/// lobby gives it its own free slot; the relay checks again).
#[test]
fn virtual_specs_on_real_slots_are_dropped() {
    let mut w = World::new(3, pcfg());
    let now = w.now;
    // a real slot, a fine one, an owner that is not in the room, its own owner
    w.relay.set_virtuals(now, 1, &[spec(1, 0, "X"), spec(3, 2, "Y"), spec(4, 6, "Z"), spec(5, 5, "W")]);
    let pr = w.relay.party_room(1).unwrap();
    assert_eq!(pr.stations.iter().map(|s| s.slot()).collect::<Vec<_>>(), vec![3]);
}

/// K1 for a whole device: the owner lost in a running match -> the owner and
/// its virtual stations are statues in the same step, sets continue, the
/// parent never gets a DISASSOC, the relay answers every round for all three.
#[test]
fn owner_lost_in_the_match_makes_three_statues() {
    let virt = [spec(2, 1, "Ayse"), spec(3, 1, "Can")];
    let mut p = Party::new(2, pcfg(), &virt);
    p.lobby_and_match(4);
    p.frames(20);
    let before = p.w.relay.ds_state(1).unwrap().0.unwrap();
    p.host.disassocs.clear();
    p.kids[1].dead = true;
    p.w.blocked[1] = true;
    p.frames(80);
    let after = p.w.relay.ds_state(1).unwrap().0.unwrap();
    assert!(after > before + 30, "sets continue: {} -> {}", before, after);
    let c = &p.w.relay.counters;
    assert_eq!(c.k1_statues, 3);
    assert_eq!(c.party.statues, 2);
    assert_eq!(c.ds_halted, 0);
    assert!(p.host.disassocs.is_empty(), "{:?}", p.host.disassocs);
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].k1_statue_slots.len(), 3);
    assert_eq!(snap.per_room[0].ds_stats.as_ref().unwrap().statues, 3);
    // the last sets: three statue records next to the host's
    let last = p.sets.iter().rev().find(|(i, _)| *i == 0).unwrap().1.clone();
    assert_eq!(last.recv_bitmap.count_ones(), 4);
    let host = last.slot(0).unwrap().to_vec();
    for slot in [1u8, 2, 3] {
        assert_eq!(last.slot(p.aid_of(slot).unwrap()).unwrap(), k1_statue_record(&host, false).as_slice());
    }
    // every round answered for the three (ghost replies)
    let r0 = p.host.round;
    p.host.replies.clear();
    p.frames(5);
    for slot in [1u8, 2, 3] {
        let aid = p.aid_of(slot).unwrap();
        let rounds: Vec<u32> = p.replies_of(aid).iter().map(|r| r.round).filter(|r| *r > r0).collect();
        assert_eq!(rounds, ((r0 + 1)..=(r0 + 4)).collect::<Vec<_>>(), "slot {}", slot);
    }
    // quit to the lobby: the RESET removes the three statues
    p.parent_state(2, parent_state::RESET, 48);
    p.frames(5);
    assert_eq!(p.w.relay.counters.k1_statues_removed, 3);
    assert!(p.w.relay.snapshot().per_room[0].party.iter().all(|x| x.state == "idle"));
}

/// Outside a match the owner's loss is native: a DISASSOC for the owner and
/// one for each virtual station.
#[test]
fn owner_lost_in_the_lobby_disassociates_all() {
    let virt = [spec(2, 1, "Ayse"), spec(3, 1, "Can")];
    let mut p = Party::new(2, pcfg(), &virt);
    p.parent_state(1, parent_state::STARTED, 8);
    p.phase = Phase::Mb(1);
    p.until(120, "lobby full", |p| p.host.aids.len() == 3);
    p.kids[1].dead = true;
    p.w.blocked[1] = true;
    p.frames(80);
    let mut slots: Vec<u8> = p.host.disassocs.iter().map(|d| d.child_slot).collect();
    slots.sort();
    assert_eq!(slots, vec![1, 2, 3]);
    assert!(p.host.aids.is_empty());
    assert_eq!(p.w.relay.counters.k1_statues, 0);
    // the virtual stations do not come back without their owner
    p.frames(80);
    assert!(p.host.aids.is_empty(), "{:?}", p.host.aids);
}

/// The host's loss: the parent-loss path as today; the virtual stations reset.
#[test]
fn parent_lost_resets_the_virtual_stations() {
    // V3-HOSTMIG (plan stage 2): pinned to the native path
    let mut c = pcfg();
    c.host_statue = false;
    let virt = [spec(2, 1, "Ayse")];
    let mut p = Party::new(2, c, &virt);
    p.lobby_and_match(3);
    p.frames(10);
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(80);
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].associated, 0);
    assert!(snap.per_room[0].party.iter().all(|x| x.state == "idle"));
    assert!(p.w.relay.ds_state(1).is_none());
    assert_eq!(snap.counters.k1_statues, 0);
    assert_eq!(snap.counters.ds_halted, 1);
}

/// K1 off: the owner's loss ends the match natively (DISASSOC for the owner
/// and its virtual stations, the sequencer halts).
#[test]
fn k1_off_owner_loss_is_native() {
    let mut c = pcfg();
    c.k1_statue = false;
    let virt = [spec(2, 1, "Ayse"), spec(3, 1, "Can")];
    let mut p = Party::new(2, c, &virt);
    p.lobby_and_match(4);
    p.frames(10);
    p.host.disassocs.clear();
    p.kids[1].dead = true;
    p.w.blocked[1] = true;
    p.frames(80);
    let mut slots: Vec<u8> = p.host.disassocs.iter().map(|d| d.child_slot).collect();
    slots.sort();
    assert_eq!(slots, vec![1, 2, 3]);
    assert!(p.w.relay.ds_state(1).is_none());
    assert_eq!(p.w.relay.counters.ds_halted, 1);
    assert_eq!(p.w.relay.counters.k1_statues, 0);
}

/// PARTY_INPUT with the wrong nv is dropped and counted (no violation);
/// with keys missing the virtual records use 0 and nothing waits.
#[test]
fn nv_mismatch_and_missing_keys() {
    let virt = [spec(2, 1, "Ayse"), spec(3, 1, "Can")];
    let mut p = Party::new(2, pcfg(), &virt);
    p.w.c(1).set_party(1);
    p.owners[0].1 = 1;
    p.lobby_and_match(4);
    p.frames(40);
    let c = &p.w.relay.counters;
    assert!(c.party.nv_mismatch > 20, "{:?}", c.party);
    assert_eq!(c.violations, 0);
    let st = p.w.relay.snapshot().per_room[0].ds_stats.clone().unwrap();
    assert!(st.party_keys_missing > 20, "{:?}", st);
    let a2 = p.aid_of(2).unwrap();
    assert!(check_party_sets(&p, 0, &[(a2, 1, 0)]) > 20);
    let last = p.sets.iter().rev().find(|(i, _)| *i == 0).unwrap().1.clone();
    assert_eq!(&last.slot(a2).unwrap()[8..10], &[0, 0]);
}

/// The flag off: SetVirtuals is ignored, no WELCOME flag (the runner then
/// never sends PARTY_INPUT), and a PARTY_INPUT is an unknown record.
#[test]
fn party_off_ignores_virtuals_and_rejects_party_input() {
    let virt = [spec(2, 1, "Ayse")];
    let mut p = Party::new(2, cfg(), &virt);
    assert!(p.w.relay.party_room(1).is_none());
    assert_eq!(p.w.c(1).welcome.as_ref().unwrap().server_flags, 0);
    assert!(!p.w.c(1).party_active());
    p.lobby_and_match(2);
    p.frames(10);
    assert_eq!(p.assoc_slots(), vec![1]);
    assert_eq!(p.w.relay.counters.party, Default::default());
    let json = serde_json::to_string(&p.w.relay.snapshot()).unwrap();
    assert!(!json.contains("party"), "no party keys in the stats JSON: {}", json);
}

/// V3-HOSTMIG F2: the host owns a virtual station (slot 3) and child 1
/// owns one (slot 4); the host is lost in the match with two live real
/// children: a host statue. The host's virtual station becomes a statue in
/// the same step; child 1's keeps its owner's keys; every recipe comes
/// from the lead's record of the same set; nobody is told anything.
#[test]
fn hm_host_owning_virtual_stations_under_a_host_statue() {
    let mut c = pcfg();
    c.host_statue = true;
    c.host_statue_min_live = 2;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    let virt = [spec(3, 0, "Ikinci"), spec(4, 1, "Kid2")];
    let mut p = Party::new(3, c, &virt);
    p.lobby_and_match(5);
    p.frames(30);
    p.host.disassocs.clear();
    let from = p.w.relay.ds_state(1).unwrap().0.unwrap();
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.hostmig.statues, 1, "{:?}", cn.hostmig);
    assert_eq!(cn.party.statues, 1, "the host's virtual station");
    assert_eq!(cn.ds_halted, 0);
    assert!(cn.hostmig.phantom_replies > 30, "the children answer the synthetic rounds: {:?}", cn.hostmig);
    let (a1, a2, a3, a4) = (p.aid_of(1).unwrap(), p.aid_of(2).unwrap(), p.aid_of(3).unwrap(), p.aid_of(4).unwrap());
    let lead = a1.min(a2);
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].host_statue.as_ref().unwrap().lead, Some(lead));
    assert!(snap.per_room[0].party.iter().any(|x| x.slot == 3 && x.state == "statue"), "{:?}", snap.per_room[0].party);
    // the children's sets after the statue: aid 0, the host's virtual
    // station and child 1's virtual station all from the lead's record
    let mut n = 0;
    for (_, set) in p.sets.iter().filter(|(i, s)| *i == 1 && s.n as u64 > from) {
        let src = set.slot(lead).unwrap();
        let r0 = set.slot(0).unwrap();
        if r0[8] == 0x01 {
            continue; // the host's own record (keys 0x01), before the statue
        }
        let r3 = set.slot(a3).unwrap();
        let r4 = set.slot(a4).unwrap();
        assert_eq!(r0, blt2_net::dsseq::host_statue_record(src, r0[0x0A] & 1 != 0, 0x1F).as_slice(), "set {}", set.n);
        assert_eq!(r3, k1_statue_record(src, r3[0x0A] & 1 != 0).as_slice(), "set {}", set.n);
        let k = u16::from_le_bytes([r4[8], r4[9]]);
        assert_eq!(r4, party_record(src, k).as_slice(), "set {}", set.n);
        assert_eq!(k & 0xFF00, 0x0100, "child 1's keys (its virtual 0)");
        n += 1;
    }
    assert!(n > 10, "sets checked {}", n);
    assert!(p.host.disassocs.is_empty());
    assert_eq!(cn.i1_asserts + cn.i2_asserts + cn.i3_asserts, 0);
}

/// V3-SWPARTY C4 (bomberman-lt2/docs/release/V3_SWPARTY_PLAN.md §4, risk SP-10): the Switch case under a host statue. A
/// desktop host (slot 0, no local players), child 1 owning three virtual stations (a Switch with P1..P4: slots 3, 4, 5)
/// and child 2. The host is lost in the match: the host statue forms, none of child 1's virtual stations becomes a
/// statue, each of their records keeps coming from the lead's record of the same set with child 1's live keys (virtual
/// 0, 1, 2 in that order), the sets continue and nobody is told anything. Tests only: the relay code is unchanged.
#[test]
fn hm_child_owner_virtual_stations_under_a_host_statue() {
    let mut c = pcfg();
    c.host_statue = true;
    c.host_statue_min_live = 2;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    let virt = [spec(3, 1, "Sw2"), spec(4, 1, "Sw3"), spec(5, 1, "Sw4")];
    let mut p = Party::new(3, c, &virt);
    p.lobby_and_match(6);
    p.frames(30);
    let (a3, a4, a5) = (p.aid_of(3).unwrap(), p.aid_of(4).unwrap(), p.aid_of(5).unwrap());
    // before the drop: the owner's keys drive its three virtual stations (host-sourced records)
    assert!(check_party_sets(&p, 0, &[(a3, 1, 0), (a4, 1, 1), (a5, 1, 2)]) > 40);
    p.host.disassocs.clear();
    let from = p.w.relay.ds_state(1).unwrap().0.unwrap();
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.hostmig.statues, 1, "{:?}", cn.hostmig);
    assert_eq!(cn.party.statues, 0, "the child's virtual stations stay live: {:?}", cn.party);
    assert_eq!(cn.k1_statues, 0, "nobody but the host is a statue");
    assert_eq!(cn.ds_halted, 0);
    assert!(cn.hostmig.phantom_replies > 30, "the children answer the synthetic rounds: {:?}", cn.hostmig);
    let after = p.w.relay.ds_state(1).unwrap().0.unwrap();
    assert!(after > from + 30, "the match continues: {} -> {}", from, after);
    let (a1, a2) = (p.aid_of(1).unwrap(), p.aid_of(2).unwrap());
    let lead = a1.min(a2);
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].host_statue.as_ref().unwrap().lead, Some(lead));
    let ps = &snap.per_room[0].party;
    assert_eq!(ps.iter().map(|x| (x.slot, x.owner_slot, x.state.as_str())).collect::<Vec<_>>(),
               vec![(3, 1, "assoc"), (4, 1, "assoc"), (5, 1, "assoc")], "{:?}", ps);
    // the children's sets after the statue: aid 0 is the host statue (from the lead's record), the three virtual
    // records are the lead's record with child 1's live keys, in virtual order
    let mut n = 0;
    let mut keyed = [0usize; 3];
    for (_, set) in p.sets.iter().filter(|(i, s)| *i == 2 && s.n as u64 > from) {
        let src = set.slot(lead).unwrap();
        let r0 = set.slot(0).unwrap();
        if r0[8] == 0x01 {
            continue; // the host's own record (keys 0x01), before the statue
        }
        // flag2 = the members' aid mask: six stations (aids 0..5) = 0x3F
        assert_eq!(r0, blt2_net::dsseq::host_statue_record(src, r0[0x0A] & 1 != 0, 0x3F).as_slice(), "set {}", set.n);
        for (v, aid) in [a3, a4, a5].into_iter().enumerate() {
            let r = set.slot(aid).unwrap();
            let k = u16::from_le_bytes([r[8], r[9]]);
            assert_eq!(r, party_record(src, k).as_slice(), "set {} aid {}", set.n, aid);
            if k != 0 {
                assert_eq!(k & 0xFF00, 0x0100u16 << v, "child 1's virtual {} keys (set {})", v, set.n);
                keyed[v] += 1;
            }
        }
        // the set carries all six stations
        assert_eq!(set.recv_bitmap.count_ones(), 6, "set {}", set.n);
        n += 1;
    }
    assert!(n > 10, "sets checked {}", n);
    assert!(keyed.iter().all(|&k| k > 10), "the live keys reach every virtual station: {:?}", keyed);
    assert!(p.host.disassocs.is_empty());
    assert_eq!(cn.i1_asserts + cn.i2_asserts + cn.i3_asserts, 0);
}

fn qc_cfg() -> RelayConfig {
    let mut c = pcfg();
    c.host_statue = true;
    c.host_statue_min_live = 2;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    c
}

/// QC-PARTY (3.5, ruling 161; V3_SWPARTY_PLAN Q-C, risk SP-9): a desktop host (slot 0, no local players) and ONE device
/// (slot 1) with three players (the owner and two virtual stations, slots 2 and 3: a Switch with P1..P3). The host is
/// lost in the match: the host count is players now, so the statue forms (3 live players >= 2), the owner is the lead,
/// none of its virtual stations becomes a statue and the sets keep coming (K1 for the departed host).
#[test]
fn qc_party_host_drop_with_one_three_player_device_continues() {
    let virt = [spec(2, 1, "Sw2"), spec(3, 1, "Sw3")];
    let mut p = Party::new(2, qc_cfg(), &virt);
    p.lobby_and_match(4);
    p.frames(30);
    p.host.disassocs.clear();
    let from = p.w.relay.ds_state(1).unwrap().0.unwrap();
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.hostmig.statues, 1, "{:?}", cn.hostmig);
    assert_eq!(cn.hostmig.refused, 0, "{:?}", cn.hostmig);
    assert_eq!(cn.party.statues, 0, "the device's virtual stations stay live: {:?}", cn.party);
    assert_eq!(cn.k1_statues, 0);
    assert_eq!(cn.ds_halted, 0);
    assert!(cn.hostmig.phantom_replies > 30, "the lone device answers the synthetic rounds: {:?}", cn.hostmig);
    let after = p.w.relay.ds_state(1).unwrap().0.unwrap();
    assert!(after > from + 30, "the match continues: {} -> {}", from, after);
    let a1 = p.aid_of(1).unwrap();
    let snap = p.w.relay.snapshot();
    assert_eq!(snap.per_room[0].host_statue.as_ref().unwrap().lead, Some(a1));
    assert!(snap.per_room[0].party.iter().all(|x| x.state == "assoc"), "{:?}", snap.per_room[0].party);
    assert!(p.host.disassocs.is_empty());
    assert_eq!(cn.i1_asserts + cn.i2_asserts + cn.i3_asserts, 0);
    // the device then drops too: nobody is left to lead, the native end (the K1 last-live rule is unchanged)
    p.w.blocked[1] = true;
    p.kids[1].dead = true;
    p.frames(120);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.k1_statues, 0, "the last live real member never becomes a statue: {:?}", cn.hostmig);
    assert!(cn.ds_halted >= 1 || cn.hostmig.ended >= 1 || cn.hostmig.parent_lost >= 1, "{:?}", cn.hostmig);
}

/// QC-PARTY: two players (the owner and one virtual station) are enough (min live 2).
#[test]
fn qc_party_host_drop_with_one_two_player_device_continues() {
    let virt = [spec(2, 1, "Sw2")];
    let mut p = Party::new(2, qc_cfg(), &virt);
    p.lobby_and_match(3);
    p.frames(30);
    let from = p.w.relay.ds_state(1).unwrap().0.unwrap();
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!((cn.hostmig.statues, cn.hostmig.refused, cn.ds_halted), (1, 0, 0), "{:?}", cn.hostmig);
    assert!(p.w.relay.ds_state(1).unwrap().0.unwrap() > from + 30);
}

/// QC-PARTY: TODAY'S behaviour stays for one single-player device: one player left is not enough (min live 2); the host
/// drop is refused (native path, the match ends), exactly as without any virtual station in the room.
#[test]
fn qc_party_host_drop_with_one_single_player_device_is_native() {
    let mut p = Party::new(2, qc_cfg(), &[]);
    p.lobby_and_match(2);
    p.frames(30);
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.hostmig.statues, 0, "{:?}", cn.hostmig);
    assert!(cn.hostmig.refused >= 1, "{:?}", cn.hostmig);
}

/// QC-PARTY: virtual stations of the HOST do not count (they stand still with it): a host with two local players and
/// one single-player device is still one live player after the host drop: native, as today.
#[test]
fn qc_party_virtual_stations_of_the_host_do_not_count() {
    let virt = [spec(2, 0, "H2"), spec(3, 0, "H3")];
    let mut p = Party::new(2, qc_cfg(), &virt);
    p.lobby_and_match(4);
    p.frames(30);
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    let cn = p.w.relay.counters.clone();
    assert_eq!(cn.hostmig.statues, 0, "{:?}", cn.hostmig);
    assert!(cn.hostmig.refused >= 1, "{:?}", cn.hostmig);
}

/// QC-PARTY: with `--hostmig-min-live 3` (a stricter room policy) a two-player device is refused, a three-player one is
/// accepted: the knob counts players too.
#[test]
fn qc_party_min_live_counts_players() {
    let mut c = qc_cfg();
    c.host_statue_min_live = 3;
    let mut p = Party::new(2, c.clone(), &[spec(2, 1, "Sw2")]);
    p.lobby_and_match(3);
    p.frames(30);
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    assert_eq!(p.w.relay.counters.hostmig.statues, 0);
    let mut p = Party::new(2, c, &[spec(2, 1, "Sw2"), spec(3, 1, "Sw3")]);
    p.lobby_and_match(4);
    p.frames(30);
    p.w.blocked[0] = true;
    p.kids[0].dead = true;
    p.frames(90);
    assert_eq!(p.w.relay.counters.hostmig.statues, 1);
}
