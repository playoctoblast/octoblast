//! v2.1 per-room event log (`src/evlog.rs`, `blt2-2.0/docs/SERVER_EVLOG.md`):
//! the lobby script, relay records (K1 statue and removal, host_gone,
//! hello_reject, rtt), observation only (identical counters, reports and
//! outgoing bytes with the log on and off), a schema golden per kind,
//! privacy, the 512-byte cap, the sink caps, file rotation and the CLI.

use std::collections::BTreeMap;
use std::io::Write;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::evlog::{self, Ev, RotFile, Sink, LINE_MAX};
use blt2_net::impair::ImpairConfig;
use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::probe::{evaluate, ProbeConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::{ClientRequest, ServerResponse};
use blt2_net::proto::wire::*;
use blt2_net::relay::{LAdapt, LPolicy, Relay, RelayConfig, RelayEvent};
use blt2_net::server::RelayCmd;
use blt2_net::simnet::SimNet;
use serde_json::Value;

const SECRET: &[u8] = b"evlog secret";
const RUN: &str = "0badc0de";

// ------------------------------------------------------------------ helpers

/// FNV-1a over everything the relay sends (time, destination, bytes).
/// The relay's session maps iterate in a per-instance random order, so the
/// datagrams of one step are hashed sorted (what each station receives,
/// and when, is what must not change).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
struct Fnv(u64, u64);

impl Fnv {
    fn new() -> Fnv {
        Fnv(0xcbf2_9ce4_8422_2325, 0)
    }
    fn add(&mut self, b: &[u8]) {
        for x in b {
            self.0 ^= *x as u64;
            self.0 = self.0.wrapping_mul(0x100_0000_01b3);
        }
    }
    fn datagram(&mut self, now: u64, dst: SocketAddr, bytes: &[u8]) {
        self.add(&now.to_le_bytes());
        self.add(dst.to_string().as_bytes());
        self.add(bytes);
        self.1 += 1;
    }
    fn step(&mut self, now: u64, mut out: Vec<(SocketAddr, Vec<u8>)>) {
        out.sort();
        for (d, b) in &out {
            self.datagram(now, *d, b);
        }
    }
}

/// Counters as JSON without the one wall-clock measurement in them
/// (`auto_l_ms_last`, the time the L computation took).
fn counters_json(c: &blt2_net::relay::RelayCounters) -> String {
    let mut c = c.clone();
    c.auto_l_ms_last = 0.0;
    serde_json::to_string(&c).unwrap()
}

fn lines(evs: &[Ev]) -> Vec<String> {
    evs.iter().map(|e| e.line(RUN)).collect()
}

fn kinds(evs: &[Ev]) -> Vec<&'static str> {
    evs.iter().map(|e| e.ev).collect()
}

fn field<'a>(e: &'a Ev, k: &str) -> &'a Value {
    &e.f.iter().find(|(x, _)| *x == k).unwrap_or_else(|| panic!("{} has no {}: {:?}", e.ev, k, e)).1
}

/// `want` occurs in `got` in this order (other kinds may come between).
fn assert_subsequence(got: &[&str], want: &[&str]) {
    let mut it = got.iter();
    for w in want {
        assert!(it.any(|g| g == w), "{:?} not found in order in {:?}", w, got);
    }
}

// ------------------------------------------------------------------ lobby

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

/// A lobby whose relay stub answers OpenRoom with relay room 7 (`answer`)
/// or drops the request (`!answer`: the relay gave no room).
fn lobby(answer: bool, log: bool) -> Lobby {
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                if answer {
                    let _ = reply.send(7);
                }
            }
        }
    });
    let mut cfg = LobbyConfig::new(blt2_net::proto::wire::mode::DEDICATED, "10.0.0.1".into());
    cfg.stale_secs = 1;
    let mut l = Lobby::new(cfg, Some(tx));
    if log {
        l.evlog = evlog::LobbyLog::enabled();
    }
    l
}

/// The response as JSON with the random parts (player tokens, tickets)
/// blanked, so two lobbies can be compared byte for byte.
fn masked(r: &ServerResponse) -> String {
    fn walk(v: &mut Value) {
        match v {
            Value::Object(o) => {
                for (k, x) in o.iter_mut() {
                    if (k == "player_token" || k == "ticket") && x.is_string() {
                        *x = Value::String("<random>".into());
                    } else {
                        walk(x);
                    }
                }
            }
            Value::Array(a) => a.iter_mut().for_each(walk),
            _ => {}
        }
    }
    let mut v = serde_json::to_value(r).unwrap();
    walk(&mut v);
    serde_json::to_string(&v).unwrap()
}

fn token_of(r: &ServerResponse) -> Option<String> {
    match r {
        ServerResponse::JoinedRoom { player_token, .. } => player_token.clone(),
        _ => None,
    }
}

const CHAT: &str = "gizli-sohbet-42";
const ROOM_NAME: &str = "Gizli Oda Adi";

/// The lobby script on two lobbies in lock step (log on / off): create, 7
/// joins, a 9th (room_full), a wrong-token poll (counted), a child's
/// start (not_host), the host's start, a leave, a stale timeout during the
/// match, the match end, everybody leaves. Returns the on-lobby's records,
/// every token and ticket handed out.
fn lobby_script() -> (Vec<Ev>, Vec<String>) {
    let mut on = lobby(true, true);
    let mut off = lobby(true, false);
    let mut secrets: Vec<String> = Vec::new();
    // the same request to both; responses equal modulo tokens/tickets
    let both = |req: ClientRequest, on: &mut Lobby, off: &mut Lobby, secrets: &mut Vec<String>| -> (ServerResponse, ServerResponse) {
        let a = on.handle(req.clone(), ip());
        let b = off.handle(req, ip());
        assert_eq!(masked(&a), masked(&b), "responses differ with the log on");
        for r in [&a, &b] {
            secrets.extend(token_of(r));
            if let ServerResponse::RoomState { launch: Some(li), .. } = r {
                secrets.extend(li.ticket.clone());
            }
        }
        (a, b)
    };
    let create = ClientRequest::CreateRoom {
        room_name: ROOM_NAME.into(),
        player_name: "Ali".into(),
        client_ip_override: Some("6.6.6.6".into()),
        client_build: None,
        net_proto: None,
    };
    let (a, b) = both(create, &mut on, &mut off, &mut secrets);
    let room_id = match &a {
        ServerResponse::JoinedRoom { room, .. } => room.room_id.clone(),
        o => panic!("{:?}", o),
    };
    let mut toks: Vec<(String, String)> = vec![(token_of(&a).unwrap(), token_of(&b).unwrap())];
    for i in 1..=7 {
        let join = ClientRequest::JoinRoom {
            room_id: room_id.clone(),
            player_name: format!("Oyuncu{}", i),
            client_ip_override: Some("6.6.6.6".into()),
            client_build: None,
            net_proto: None,
        };
        let (a, b) = both(join, &mut on, &mut off, &mut secrets);
        toks.push((token_of(&a).unwrap(), token_of(&b).unwrap()));
    }
    let ninth = ClientRequest::JoinRoom {
        room_id: room_id.clone(),
        player_name: "Dokuzuncu".into(),
        client_ip_override: None,
        client_build: None,
        net_proto: None,
    };
    let (a, _) = both(ninth, &mut on, &mut off, &mut secrets);
    assert!(matches!(a, ServerResponse::Error { .. }));
    // per-slot requests carry each lobby's own token
    let mut per = |on: &mut Lobby, off: &mut Lobby, mk: &dyn Fn(String) -> ClientRequest, slot: usize| {
        let a = on.handle(mk(toks[slot].0.clone()), ip());
        let b = off.handle(mk(toks[slot].1.clone()), ip());
        assert_eq!(masked(&a), masked(&b), "responses differ with the log on");
        for r in [&a, &b] {
            if let ServerResponse::RoomState { launch: Some(li), .. } = r {
                secrets.extend(li.ticket.clone());
            }
        }
        a
    };
    let rid = room_id.clone();
    // slot 3 polls naming slot 4 (wrong token): only counted
    let r = per(&mut on, &mut off, &|t| ClientRequest::PollRoom { room_id: rid.clone(), slot: 4, player_token: Some(t) }, 3);
    assert!(matches!(r, ServerResponse::Error { .. }));
    let r = per(&mut on, &mut off, &|t| ClientRequest::SendChat { room_id: rid.clone(), slot: 2, message: CHAT.into(), player_token: Some(t) }, 2);
    assert!(matches!(r, ServerResponse::RoomState { .. }));
    // a child cannot start; the host can
    let r = per(&mut on, &mut off, &|t| ClientRequest::StartGame { room_id: rid.clone(), slot: 1, player_token: Some(t) }, 1);
    assert!(matches!(r, ServerResponse::Error { .. }));
    let r = per(&mut on, &mut off, &|t| ClientRequest::StartGame { room_id: rid.clone(), slot: 0, player_token: Some(t) }, 0);
    assert!(matches!(r, ServerResponse::RoomState { launch: Some(_), .. }));
    for s in 1..8 {
        per(&mut on, &mut off, &|t| ClientRequest::PollRoom { room_id: rid.clone(), slot: s as u8, player_token: Some(t) }, s);
    }
    // relay: slots 0-5 connected; 6 leaves; 7 never connects (stale)
    for l in [&mut on, &mut off] {
        for s in 0..6u8 {
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s, state: "connected", rtt_ms: 20 + s as u32 });
        }
    }
    let r = per(&mut on, &mut off, &|t| ClientRequest::LeaveRoom { room_id: rid.clone(), slot: 6, player_token: Some(t) }, 6);
    assert!(matches!(r, ServerResponse::LeftRoom));
    std::thread::sleep(Duration::from_millis(1100));
    on.tick();
    off.tick();
    for l in [&mut on, &mut off] {
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
    }
    for s in 0..6 {
        let r = per(&mut on, &mut off, &|t| ClientRequest::LeaveRoom { room_id: rid.clone(), slot: s as u8, player_token: Some(t) }, s);
        assert!(matches!(r, ServerResponse::LeftRoom));
    }
    assert_eq!(on.room_count(), 0);
    assert_eq!(off.evlog.take().0.len(), 0, "a lobby with the log off records nothing");
    let (evs, lost) = on.evlog.take();
    assert_eq!(lost, 0);
    for (a, b) in toks {
        secrets.push(a);
        secrets.push(b);
    }
    (evs, secrets)
}

#[test]
fn lobby_script_kinds_in_order_and_identical_responses() {
    let (evs, _) = lobby_script();
    for l in lines(&evs) {
        println!("{}", l);
    }
    let mut want = vec!["room_create"];
    want.extend(["join"; 7]);
    want.extend(["reject", "reject", "start", "leave", "leave", "match_end"]);
    for _ in 0..5 {
        want.extend(["leave", "host_change"]);
    }
    want.extend(["leave", "room_close"]);
    assert_eq!(kinds(&evs), want);
    // the details that answer "who, when, why"
    assert_eq!(field(&evs[0], "name"), "Ali");
    assert_eq!(field(&evs[7], "slot"), 7);
    assert_eq!(field(&evs[8], "code"), "room_full");
    assert_eq!(field(&evs[8], "req"), "join");
    assert_eq!(field(&evs[9], "code"), "not_host");
    let start = &evs[10];
    assert_eq!(start.rr, Some(7));
    let members = field(start, "members").as_array().unwrap();
    assert_eq!(members.len(), 8);
    assert_eq!(members[0], serde_json::json!({"slot": 0, "name": "Ali", "host": true}));
    assert_eq!((field(&evs[11], "slot"), field(&evs[11], "why")), (&Value::from(6), &Value::from("left")));
    assert_eq!((field(&evs[12], "slot"), field(&evs[12], "why")), (&Value::from(7), &Value::from("timeout")));
    assert_eq!(evs[13].rr, Some(7));
    assert_eq!(field(&evs[15], "slot"), 1);
    assert_eq!(field(&evs[15], "from"), 0);
    let close = evs.last().unwrap();
    assert_eq!(field(close, "why"), "empty");
    assert_eq!(field(close, "starts"), 1);
    assert_eq!(field(close, "rejects"), &serde_json::json!({"poll": 1, "ready": 0, "chat": 0}));
    assert!(evs.iter().all(|e| e.room.as_deref() == Some(evs[0].room.as_deref().unwrap())));
}

/// A start the relay could not take (no relay room) is `start_failed`.
#[test]
fn lobby_start_failed_without_a_relay_room() {
    let mut l = lobby(false, true);
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "x".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
        ip(),
    );
    let (rid, tok) = match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    l.handle(ClientRequest::StartGame { room_id: rid, slot: 0, player_token: Some(tok) }, ip());
    let (evs, _) = l.evlog.take();
    assert_eq!(kinds(&evs), vec!["room_create", "start", "start_failed"]);
    assert_eq!(evs[1].rr, None);
    assert_eq!(field(&evs[2], "why"), "relay");
}

// ------------------------------------------------------------------ relay harness (relay_scenarios style)

struct Net {
    relay: Relay,
    clients: Vec<Option<Client>>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    up_delay_us: u64,
    uplink: std::collections::VecDeque<(u64, usize, Vec<u8>)>,
    out: Fnv,
}

fn addr(i: usize, g: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, i as u8 + 1)), 20000 + g)
}

fn client(slot: u8, sid: u64, time: u64) -> Client {
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", slot), sid, time);
    c.mac = [0, 9, 0xBF, 0, 0, slot];
    Client::new(c)
}

impl Net {
    fn new(n: usize, cfg: RelayConfig, up_delay_us: u64) -> Net {
        let mut relay = Relay::new_seeded(cfg, 9);
        let members: Vec<(Ticket, u8, u8)> = (0..n as u8)
            .map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 }))
            .collect();
        relay.open_room(1, "ODA-001", &members, 600_000_000, true);
        let clients = (0..n as u8).map(|s| Some(client(s, 0x100 + s as u64, 10))).collect();
        let mut net = Net {
            relay,
            clients,
            addrs: (0..n).map(|i| addr(i, 0)).collect(),
            now: 1_000,
            events: vec![Vec::new(); n],
            blocked: vec![false; n],
            up_delay_us,
            uplink: std::collections::VecDeque::new(),
            out: Fnv::new(),
        };
        net.run(50_000);
        for c in net.clients.iter().flatten() {
            assert!(c.is_established());
        }
        net
    }

    fn cfg(evlog: bool) -> RelayConfig {
        let mut c = RelayConfig::lan();
        c.strict = true;
        c.l_policy = LPolicy::Fixed(3);
        c.evlog = evlog;
        c
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            let blocked = self.blocked[i];
            if let Some(c) = self.clients[i].as_mut() {
                for d in c.poll(now) {
                    if !blocked {
                        self.uplink.push_back((now + self.up_delay_us, i, d));
                    }
                }
            }
        }
        while self.uplink.front().map_or(false, |x| x.0 <= now) {
            let (_, i, d) = self.uplink.pop_front().unwrap();
            if !self.blocked[i] {
                self.relay.on_datagram(now, self.addrs[i], &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        let outs = self.relay.take_out();
        self.out.step(now, outs.iter().map(|o| (o.dst, o.bytes.clone())).collect());
        for o in outs {
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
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

    fn start_parent(&mut self, bss: u32) {
        let st = ParentState { bss_epoch: bss, state: parent_state::STARTED, entry_open: true, max_entry: 7, parent_max: 512, child_max: 48, mac: [0; 6] };
        self.c(0).send_r(&Record::ParentState(st), true);
        self.run(30_000);
    }

    fn associate(&mut self, kids: &[usize], bss: u32) -> Vec<(u8, u32)> {
        for &k in kids {
            let a = AssocReq { bss_epoch: bss, assoc_epoch: 0, req_id: 1, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 0, k as u8], ssid: [0; SSID_LEN] };
            self.c(k).send_r(&Record::AssocReq(a), true);
        }
        self.run(30_000);
        let reqs: Vec<AssocReq> = self
            .r_records(0)
            .into_iter()
            .filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None })
            .collect();
        for (n, a) in reqs.into_iter().enumerate() {
            let resp = AssocResp {
                bss_epoch: a.bss_epoch,
                assoc_epoch: a.assoc_epoch,
                req_id: a.req_id,
                child_slot: a.child_slot,
                result: assoc_result::OK,
                aid: n as u8 + 1,
                parent_max: 512,
                child_max: 48,
            };
            self.c(0).send_r(&Record::AssocResp(resp), true);
        }
        self.run(30_000);
        kids.iter()
            .map(|&k| {
                let a = self
                    .r_records(k)
                    .into_iter()
                    .find_map(|r| match r {
                        Record::AssocResp(a) if a.result == assoc_result::OK => Some(a),
                        _ => None,
                    })
                    .expect("assoc ok");
                (a.aid, a.assoc_epoch)
            })
            .collect()
    }

    fn ds_open(&mut self, epoch: u32, bss: u32, data_len: u16) {
        let d = DsOpen { ds_epoch: epoch, bss_epoch: bss, port: 15, aid: 0, aid_bitmap: 0x00FF, data_len, l: 0, flags: 0, k: 0, j: 0 };
        self.c(0).send_r(&Record::DsOpen(d), true);
        self.run(30_000);
    }
}

/// relay_scenarios' K1 record: 32 bytes, keys aid+1, a shared RNG word.
fn k1_rec(aid: u8, i: u64) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[8] = aid + 1;
    v[0x0A] = if aid == 0 && i % 7 == 0 { 0x0B } else { 0x09 };
    v[0x0B] = if aid == 0 { 0x07 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
    v
}

fn k1_frame(net: &mut Net, live: &[usize], aids: &[u8]) {
    for (k, &i) in live.iter().enumerate() {
        if net.c(i).ds_take_set().is_some() {
            if let Some(ds) = net.c(i).ds.as_ref() {
                let n = ds.next_input();
                let rec = k1_rec(aids[k], n);
                net.c(i).ds_push_input(rec);
            }
        }
        net.c(i).frame();
    }
    net.run(17_000);
}

/// 3 stations, K1 on, a 20 ms uplink (so the session history has RTTs).
fn k1_net(evlog: bool) -> (Net, [u8; 3]) {
    let mut cfg = Net::cfg(evlog);
    cfg.k1_statue = true;
    // V3-HOSTMIG (stage 2): the host losses below are the native path
    // (`host_gone`, halted close); relay_scenarios.rs hm_* cover the statue
    cfg.host_statue = false;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    let mut net = Net::new(3, cfg, 20_000);
    net.start_parent(1);
    let ids = net.associate(&[1, 2], 1);
    net.ds_open(1, 1, 32);
    (net, [0, ids[0].0, ids[1].0])
}

/// K1: child slot 2 goes silent in the match (statue), the parent's RESET
/// removes the statue, the room closes. Returns the relay snapshot before
/// the close, the hash of everything sent, and the records.
fn k1_run(evlog: bool) -> (String, Fnv, Vec<Ev>) {
    let (mut net, aids) = k1_net(evlog);
    for _ in 0..30 {
        k1_frame(&mut net, &[0, 1, 2], &aids);
    }
    net.blocked[2] = true;
    for _ in 0..70 {
        k1_frame(&mut net, &[0, 1], &aids[..2]);
    }
    assert_eq!(net.relay.counters.k1_statues, 1);
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(reset), true);
    net.run(60_000);
    assert_eq!(net.relay.counters.k1_statues_removed, 1);
    let mut snap = net.relay.snapshot();
    let counters = counters_json(&snap.counters);
    snap.counters = Default::default();
    let snap = format!("{} {}", counters, serde_json::to_string(&snap).unwrap());
    let now = net.now;
    net.relay.close_room(now, 1);
    net.run(5_000);
    let (evs, lost) = net.relay.evlog.take();
    assert_eq!(lost, 0);
    (snap, net.out, evs)
}

#[test]
fn relay_k1_statue_removal_rtt_and_observation_only() {
    let (snap_on, out_on, evs) = k1_run(true);
    let (snap_off, out_off, evs_off) = k1_run(false);
    assert!(evs_off.is_empty(), "nothing is recorded with the log off");
    assert_eq!(snap_on, snap_off, "counters and snapshot identical with the log on and off");
    assert_eq!(out_on, out_off, "outgoing datagrams identical with the log on and off");
    assert!(out_on.1 > 150, "{:?}", out_on);
    for l in lines(&evs) {
        println!("{}", l);
    }
    let k = kinds(&evs);
    assert_subsequence(&k, &["bind", "bind", "bind", "ds_open", "stall", "drop", "k1_statue", "rtt", "ds_close", "k1_removed", "drop", "rtt", "drop", "rtt"]);
    assert!(!k.contains(&"host_gone"), "the lobby closing the room is not a host loss");
    assert!(evs.iter().all(|e| e.room.as_deref() == Some("ODA-001") && e.rr == Some(1)));
    let open = evs.iter().find(|e| e.ev == "ds_open").unwrap();
    assert_eq!(field(open, "l"), 3);
    assert_eq!(field(open, "why"), "fixed --l 3");
    assert_eq!(field(open, "n"), 1);
    assert_eq!(field(open, "n_rr"), 1);
    assert_eq!(field(open, "aids"), &serde_json::json!([0, 1, 2]));
    let drop = evs.iter().find(|e| e.ev == "drop").unwrap();
    assert_eq!((field(drop, "slot"), field(drop, "why"), field(drop, "ds")), (&Value::from(2), &Value::from("timeout"), &Value::from(true)));
    let silent = field(drop, "silent_ms").as_u64().unwrap();
    assert!((700..800).contains(&silent), "K1 drop after ~0.7 s: {}", silent);
    let st = evs.iter().find(|e| e.ev == "k1_statue").unwrap();
    assert_eq!((field(st, "slot"), field(st, "origin")), (&Value::from(2), &Value::from("relay_timeout")));
    let rm = evs.iter().find(|e| e.ev == "k1_removed").unwrap();
    assert_eq!((field(rm, "slot"), field(rm, "aid")), (&Value::from(2), field(st, "aid")));
    let close = evs.iter().find(|e| e.ev == "ds_close").unwrap();
    assert_eq!(field(close, "why"), "reset");
    // rtt: the victim at its drop, the others with the room's close
    let rtts: BTreeMap<u64, &Ev> = evs.iter().filter(|e| e.ev == "rtt").map(|e| (field(e, "slot").as_u64().unwrap(), e)).collect();
    assert_eq!(rtts.keys().copied().collect::<Vec<_>>(), vec![0, 1, 2]);
    for (slot, r) in &rtts {
        let p50 = field(r, "p50").as_f64().expect("p50");
        let p99 = field(r, "p99").as_f64().unwrap();
        let max = field(r, "max").as_f64().unwrap();
        assert!((15.0..=60.0).contains(&p50), "slot {} p50 {}", slot, p50);
        assert!(p50 <= p99 && p99 <= max, "{:?}", r);
        assert!(field(r, "samples").as_u64().unwrap() > 20);
        assert!(field(r, "match_s").as_f64().unwrap() > 0.3);
    }
    assert_eq!(field(rtts[&2], "stalls"), 1);
    assert_eq!(field(rtts[&0], "stalls"), 0);
}

/// The host is lost in the match: `host_gone` (still the native path),
/// then the DataSharing close as halted.
#[test]
fn relay_host_gone() {
    let (mut net, aids) = k1_net(true);
    for _ in 0..20 {
        k1_frame(&mut net, &[0, 1, 2], &aids);
    }
    net.blocked[0] = true;
    for _ in 0..80 {
        k1_frame(&mut net, &[1, 2], &aids[1..]);
    }
    let (evs, _) = net.relay.evlog.take();
    let k = kinds(&evs);
    assert_subsequence(&k, &["ds_open", "stall", "drop", "host_gone", "ds_close", "rtt"]);
    let hg = evs.iter().find(|e| e.ev == "host_gone").unwrap();
    assert_eq!((field(hg, "why"), field(hg, "ds"), field(hg, "kids")), (&Value::from("timeout"), &Value::from(true), &Value::from(2)));
    let close = evs.iter().find(|e| e.ev == "ds_close").unwrap();
    assert_eq!(field(close, "why"), "halted");
    assert!(!k.contains(&"k1_statue"));
}

#[test]
fn relay_hello_reject_build_mismatch() {
    let mut net = Net::new(2, Net::cfg(true), 0);
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", 1), 0x7777, 99);
    c.build_hash = *b"OTHERBLD";
    net.clients[1] = Some(Client::new(c));
    net.run(20_000);
    let (evs, _) = net.relay.evlog.take();
    let rej: Vec<&Ev> = evs.iter().filter(|e| e.ev == "hello_reject").collect();
    assert!(!rej.is_empty());
    assert_eq!((field(rej[0], "slot"), field(rej[0], "why")), (&Value::from(1), &Value::from("build_mismatch")));
}

/// K1 on, but the DataSharing record is not 32 bytes: the lost child cannot
/// be a statue (`k1_fallback`) and the native halt follows (`ds_halt`).
#[test]
fn relay_k1_fallback_and_native_halt() {
    let mut cfg = Net::cfg(true);
    cfg.k1_statue = true;
    let mut net = Net::new(2, cfg, 0);
    net.start_parent(1);
    let ids = net.associate(&[1], 1);
    net.ds_open(1, 1, 16);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[0].1, aid: ids[0].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(20_000);
    let (evs, _) = net.relay.evlog.take();
    assert_subsequence(&kinds(&evs), &["ds_open", "k1_fallback", "ds_halt", "ds_close"]);
    let fb = evs.iter().find(|e| e.ev == "k1_fallback").unwrap();
    assert_eq!(field(fb, "slot"), 1);
    assert_eq!(field(fb, "err"), "StatueNotSupported");
    let h = evs.iter().find(|e| e.ev == "ds_halt").unwrap();
    assert_eq!((field(h, "why"), field(h, "aid")), (&Value::from("member_lost"), &Value::from(ids[0].0)));
}

// ------------------------------------------------------------------ SimNet: observation only

fn sim_run(evlog: bool) -> (String, String, Fnv, Vec<Ev>) {
    let cfg = ProbeConfig { stations: 8, lobby_secs: 5.0, run_secs: 6.0, seed: 3, ..Default::default() };
    let mut rc = RelayConfig::lan();
    rc.strict = true;
    rc.evlog = evlog;
    let none = ImpairConfig::default();
    let mut net = SimNet::new(&cfg, rc, &none, &none);
    let mut out = Fnv::new();
    let end = net.start_us() + ((cfg.run_secs + 2.0) * 1e6) as u64;
    // SimNet::run_until with every relay datagram hashed
    let step = |net: &mut SimNet, out: &mut Fnv| {
        let now = net.now;
        for i in 0..net.stations.len() {
            for d in net.stations[i].tick(now) {
                net.up[i].submit(now, d);
            }
        }
        for i in 0..net.stations.len() {
            for d in net.up[i].pop_due(now) {
                net.relay.on_datagram(now, net.addrs[i], &d);
            }
        }
        net.relay.poll(now);
        net.relay.flush(now);
        let outs = net.relay.take_out();
        out.step(now, outs.iter().map(|o| (o.dst, o.bytes.clone())).collect());
        for o in outs {
            if o.origin_us != 0 {
                net.relay.record_latency(now.saturating_sub(o.origin_us));
            }
            if let Some(i) = net.addrs.iter().position(|a| *a == o.dst) {
                net.down[i].submit(now, o.bytes);
            }
        }
        for i in 0..net.stations.len() {
            for d in net.down[i].pop_due(now) {
                net.stations[i].on_datagram(now, &d);
            }
        }
    };
    while net.now < end {
        step(&mut net, &mut out);
        let mut t = net.relay.next_wakeup(net.now);
        for (i, s) in net.stations.iter().enumerate() {
            t = t.min(s.next_wakeup(net.now));
            t = t.min(net.up[i].next_due().unwrap_or(u64::MAX));
            t = t.min(net.down[i].next_due().unwrap_or(u64::MAX));
        }
        net.now = t.max(net.now + 1).min(end);
    }
    step(&mut net, &mut out);
    let newest = net.relay.ds_state(net.room).and_then(|x| x.0);
    let rep = evaluate(&mut net.stations, newest);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    let counters = counters_json(&net.relay.snapshot().counters);
    let (evs, _) = net.relay.evlog.take();
    (counters, serde_json::to_string(&rep).unwrap(), out, evs)
}

#[test]
fn simnet_clean_lan_8_stations_is_unchanged_by_the_log() {
    let (c_on, r_on, o_on, evs) = sim_run(true);
    let (c_off, r_off, o_off, evs_off) = sim_run(false);
    assert_eq!(c_on, c_off, "relay counters");
    assert_eq!(r_on, r_off, "probe report");
    assert_eq!(o_on, o_off, "outgoing bytes");
    assert!(o_on.1 > 5000, "{:?}", o_on);
    assert!(evs_off.is_empty());
    let k = kinds(&evs);
    assert_eq!(k.iter().filter(|x| **x == "bind").count(), 8);
    assert_eq!(k.iter().filter(|x| **x == "ds_open").count(), 1);
    assert!(!k.contains(&"drop") && !k.contains(&"stall"), "{:?}", k);
}

// ------------------------------------------------------------------ schema, privacy, cap

/// The keys after `v,t,run,room,rr,ev`, in order, per kind (schema v1).
const SCHEMA: &[(&str, &[&str])] = &[
    ("boot", &["mode", "k1", "k1_drop_ms", "t_drop_ms", "l", "l_session", "l_adapt", "l_first_step", "tick_log", "lobby", "version"]),
    ("shutdown", &["lines", "uptime_s", "no_room_rejects"]),
    ("suppressed", &["cap", "n"]),
    ("room_create", &["slot", "name"]),
    ("join", &["slot", "name"]),
    ("leave", &["slot", "why"]),
    ("host_change", &["slot", "from"]),
    ("reject", &["code", "req"]),
    ("start", &["members"]),
    ("start_failed", &["why"]),
    ("match_end", &["secs"]),
    ("room_close", &["why", "starts", "rejects"]),
    ("bind", &["slot", "role", "re"]),
    ("hello_reject", &["slot", "why"]),
    ("ds_open", &["ds", "n", "n_rr", "l", "why", "aids", "statues"]),
    ("l_change", &["ds", "mode", "from", "to", "n", "ratio", "bursts", "wait_ms", "why"]),
    ("tick_ratio", &["ds", "w", "t0", "ratio", "l", "sets", "act", "stall", "max_stall", "bursts", "pauses", "long", "long_ms"]),
    ("tick_round", &["ds", "r", "secs", "act", "ratio", "bursts", "stall", "l", "verdict", "mode"]),
    ("tick_member", &["ds", "w", "t0", "l", "sets", "speed", "ratio", "dur", "mv", "m"]),
    (
        "tick_match",
        &[
            "ds", "secs", "windows", "judged", "min", "p10", "mean", "below95", "below98", "l_open", "l_min", "l_max", "l_last", "raises", "lowers",
            "rounds", "stall", "max_stall", "bursts", "long", "long_ms",
        ],
    ),
    ("ds_close", &["ds", "why", "final"]),
    ("stall", &["slot", "n", "ds"]),
    ("drop", &["slot", "why", "silent_ms", "role", "ds"]),
    ("k1_statue", &["slot", "aid", "origin", "sets"]),
    ("k1_fallback", &["slot", "aid", "err"]),
    ("k1_removed", &["slot", "aid"]),
    ("host_gone", &["why", "ds", "kids"]),
    ("ds_halt", &["why", "aid", "slot"]),
    ("ds_violation", &["aid", "i1", "i2", "i3"]),
    ("rtt", &["slot", "p50", "p95", "p99", "max", "samples", "match_s", "stalls", "stall_max_ms"]),
    // V3-HOSTMIG F2 (evlog::KINDS_HOSTMIG, hostmig rooms only)
    ("host_statue", &["slot", "why", "flag2", "members", "lead", "live", "sets", "parent_flag2"]),
    ("host_statue_refused", &["slot", "why"]),
    ("host_statue_end", &["slot", "why"]),
    ("parent_state", &["state", "ds_open", "started"]),
];

/// V3-HOSTMIG F2: the hostmig records. 4 stations: the host goes silent
/// in the match (`host_statue`); child 3 quits (`k1_statue` under it),
/// child 2 quits, child 1 quits (the last live one cannot be a statue:
/// `k1_fallback`, the halt, then `host_statue_end`); a 2-station room
/// refuses the statue (`host_statue_refused`); a RESET with DataSharing
/// open (`parent_state`, native).
fn hostmig_records() -> Vec<Ev> {
    let mut cfg = Net::cfg(true);
    cfg.k1_statue = true;
    cfg.host_statue = true;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    let mut net = Net::new(4, cfg.clone(), 20_000);
    net.start_parent(1);
    let ids = net.associate(&[1, 2, 3], 1);
    net.ds_open(1, 1, 32);
    let aids = [0, ids[0].0, ids[1].0, ids[2].0];
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2, 3], &aids);
    }
    net.blocked[0] = true;
    for _ in 0..60 {
        k1_frame(&mut net, &[1, 2, 3], &aids[1..]);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    for (k, i) in [(2usize, 3usize), (1, 2), (0, 1)] {
        let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[k].1, aid: ids[k].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
        net.c(i).send_r(&Record::Disassoc(dis), true);
        for _ in 0..5 {
            let live: Vec<usize> = (1..=k).collect();
            let la: Vec<u8> = live.iter().map(|x| aids[*x]).collect();
            k1_frame(&mut net, &live, &la);
        }
    }
    assert_eq!(net.relay.counters.hostmig.ended, 1);
    let mut evs = net.relay.evlog.take().0;
    let mut net = Net::new(2, cfg.clone(), 20_000);
    net.start_parent(1);
    let ids = net.associate(&[1], 1);
    net.ds_open(1, 1, 32);
    let aids = [0, ids[0].0];
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1], &aids);
    }
    net.blocked[0] = true;
    for _ in 0..80 {
        k1_frame(&mut net, &[1], &aids[1..]);
    }
    assert_eq!(net.relay.counters.hostmig.refused, 1);
    evs.extend(net.relay.evlog.take().0);
    let mut net = Net::new(2, cfg, 20_000);
    net.start_parent(1);
    net.associate(&[1], 1);
    net.ds_open(1, 1, 32);
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(reset), true);
    net.run(80_000);
    evs.extend(net.relay.evlog.take().0);
    evs
}

#[test]
fn relay_hostmig_records() {
    let evs = hostmig_records();
    let k = kinds(&evs);
    assert_subsequence(&k, &["ds_open", "stall", "drop", "host_statue", "k1_statue", "k1_statue", "k1_fallback", "ds_halt", "ds_close", "host_statue_end"]);
    assert_subsequence(&k, &["host_statue_end", "ds_open", "drop", "host_statue_refused", "host_gone", "ds_close"]);
    assert_subsequence(&k, &["host_statue_refused", "ds_open", "parent_state", "ds_close"]);
    let hs = evs.iter().find(|e| e.ev == "host_statue").unwrap();
    assert_eq!((field(hs, "slot"), field(hs, "why"), field(hs, "flag2"), field(hs, "live")), (&Value::from(0), &Value::from("timeout"), &Value::from(0x0F), &Value::from(3)));
    let r = evs.iter().find(|e| e.ev == "host_statue_refused").unwrap();
    assert_eq!(field(r, "why"), "1 live children < min 2");
    let p = evs.iter().find(|e| e.ev == "parent_state").unwrap();
    assert_eq!((field(p, "state"), field(p, "ds_open"), field(p, "started")), (&Value::from("reset"), &Value::from(true), &Value::from(true)));
    assert!(!k.contains(&"host_gone") || k.iter().filter(|x| **x == "host_gone").count() == 1, "only the refused room's native loss");
}

/// U3I-7: a calm in-game lobby (small L), then a match whose uplink holds
/// ~90 ms every 30 frames, in the live mode: the relay raises L inside the
/// session (`l_change` mode live); the measurement writes `tick_ratio`
/// windows; both stations then pause 40 frames (a round boundary:
/// `tick_round`) and the parent's RESET closes the session (`tick_match`).
/// Records are idle (no keys), so the first wanted raise applies at once.
fn l_change_records() -> Vec<Ev> {
    let mut cfg = Net::cfg(true);
    cfg.l_policy = LPolicy::auto(9);
    cfg.l_adapt = LAdapt::Live;
    let mut net = Net::new(2, cfg, 3_000);
    net.start_parent(1);
    let ids = net.associate(&[1], 1);
    let aids = [0u8, ids[0].0];
    for _ in 0..(10_000 / 17) {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    net.ds_open(1, 1, 32);
    for f in 0..(45_000 / 17 + 70) {
        net.up_delay_us = if f % 30 < 5 && f < 45_000 / 17 { 90_000 } else { 3_000 };
        for st in 0..2usize {
            // the game's pause between rounds: 40 frames without a Step
            let paused = (45_000 / 17..45_000 / 17 + 40).contains(&f);
            if !paused && net.c(st).ds_take_set().is_some() {
                let n = net.c(st).ds.as_ref().unwrap().next_input();
                let mut v = vec![0u8; 32];
                v[6] = 3;
                v[0x0A] = 0x09;
                v[0x0C..0x10].copy_from_slice(&((n as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
                v[0x10] = aids[st];
                net.c(st).ds_push_input(v);
            }
            net.c(st).frame();
        }
        net.run(17_000);
    }
    assert_eq!(net.relay.counters.l_adapt.raises, 1, "{:?}", net.relay.counters.l_adapt);
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(reset), true);
    net.run(60_000);
    assert_eq!(net.relay.counters.tick.rounds, 1, "{:?}", net.relay.counters.tick);
    net.relay.evlog.take().0
}

#[test]
fn relay_l_change_and_tick_records() {
    let evs = l_change_records();
    let e: Vec<&Ev> = evs.iter().filter(|e| e.ev == "l_change").collect();
    assert_eq!(e.len(), 1);
    let (from, to) = (field(e[0], "from").as_u64().unwrap(), field(e[0], "to").as_u64().unwrap());
    assert!(from < to && to <= 9, "{} -> {}", from, to);
    assert_eq!(field(e[0], "mode"), "live");
    assert!(field(e[0], "ratio").as_f64().unwrap() < 0.98);
    // after the ds_open that chose `from`
    let k = kinds(&evs);
    assert_subsequence(&k, &["ds_open", "tick_ratio", "l_change", "tick_ratio", "tick_round", "tick_match", "ds_close"]);
    let open = evs.iter().find(|e| e.ev == "ds_open").unwrap();
    assert_eq!(field(open, "l").as_u64().unwrap(), from);
    // one window per 10 s (45 s of match + the pause), indices in order,
    // the first ones slow, L as it was at each window
    let w: Vec<&Ev> = evs.iter().filter(|e| e.ev == "tick_ratio").collect();
    assert!((4..=6).contains(&w.len()), "{}", w.len());
    for (i, x) in w.iter().enumerate() {
        assert_eq!(field(x, "w").as_u64().unwrap(), i as u64);
        assert_eq!(field(x, "t0").as_u64().unwrap(), 10 * i as u64);
    }
    assert!(field(w[0], "ratio").as_f64().unwrap() < 0.95, "{:?}", w[0]);
    assert!(field(w[0], "bursts").as_u64().unwrap() >= 3);
    // SLOWLOG: one tick_member per tick_ratio window, same index and L,
    // rows of both stations with the 14 documented columns
    let tm: Vec<&Ev> = evs.iter().filter(|e| e.ev == "tick_member").collect();
    assert_eq!(tm.len(), w.len());
    for (a, b) in tm.iter().zip(&w) {
        assert_eq!((field(a, "w"), field(a, "t0"), field(a, "l")), (field(b, "w"), field(b, "t0"), field(b, "l")));
        assert_eq!(field(a, "ratio"), field(b, "ratio"));
        let rows = field(a, "m").as_array().unwrap();
        assert_eq!(rows.len(), 2, "{:?}", a);
        assert!(rows.iter().all(|r| r.as_array().unwrap().len() == blt2_net::relay::slowlog::MEMBER_COLS.len()));
    }
    assert!(field(tm[0], "sets").as_u64().unwrap() > 100);
    let m = evs.iter().find(|e| e.ev == "tick_match").unwrap();
    assert_eq!((field(m, "l_open").as_u64(), field(m, "l_last").as_u64(), field(m, "raises").as_u64()), (Some(from), Some(to), Some(1)));
    assert!(field(m, "min").as_f64().unwrap() <= field(m, "p10").as_f64().unwrap());
    assert!(field(m, "p10").as_f64().unwrap() <= field(m, "mean").as_f64().unwrap());
    let r = evs.iter().find(|e| e.ev == "tick_round").unwrap();
    assert_eq!(field(r, "mode"), "live");
    assert_eq!(field(r, "l").as_u64(), Some(to));
}

/// Records of every kind the tests can trigger, plus the server's own
/// (`boot`, `shutdown` as blt2-server builds them; `suppressed` from the
/// sink) and a `ds_violation` as relay.rs builds it (an I1-I3 violation
/// cannot be provoked through a compliant client).
fn all_records() -> (Vec<Ev>, Vec<String>) {
    let (mut evs, secrets) = lobby_script();
    let mut l = lobby(false, true);
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "x".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
        ip(),
    );
    if let ServerResponse::JoinedRoom { room, player_token, .. } = r {
        l.handle(ClientRequest::StartGame { room_id: room.room_id, slot: 0, player_token }, ip());
    }
    evs.extend(l.evlog.take().0);
    evs.extend(k1_run(true).2);
    evs.extend(l_change_records());
    let (mut net, aids) = k1_net(true);
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids);
    }
    net.blocked[0] = true;
    for _ in 0..80 {
        k1_frame(&mut net, &[1, 2], &aids[1..]);
    }
    evs.extend(net.relay.evlog.take().0);
    let mut cfg = Net::cfg(true);
    cfg.k1_statue = true;
    let mut net = Net::new(2, cfg, 0);
    net.start_parent(1);
    let ids = net.associate(&[1], 1);
    net.ds_open(1, 1, 16);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[0].1, aid: ids[0].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(20_000);
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", 1), 0x7777, 99);
    c.build_hash = *b"OTHERBLD";
    net.clients[1] = Some(Client::new(c));
    net.run(20_000);
    evs.extend(net.relay.evlog.take().0);
    evs.extend(hostmig_records());
    evs.push(Ev::new(
        1,
        None,
        None,
        "boot",
        vec![
            ("mode", "dedicated".into()),
            ("k1", true.into()),
            ("k1_drop_ms", 4500.into()),
            ("t_drop_ms", 5000.into()),
            ("l", "Auto { min: 2, max: 9, history_s: 60.0 }".into()),
            ("l_session", true.into()),
            ("l_adapt", "off".into()),
            ("l_first_step", 1.into()),
            ("tick_log", true.into()),
            ("lobby", true.into()),
            ("version", env!("CARGO_PKG_VERSION").into()),
        ],
    ));
    evs.push(Ev::new(2, None, None, "shutdown", vec![("lines", 9.into()), ("uptime_s", 1.into()), ("no_room_rejects", 0.into())]));
    evs.push(evlog::suppressed(3, Some("ODA-001"), "room", 7));
    evs.push(Ev::new(4, Some("ODA-001".into()), Some(1), "ds_violation", vec![("aid", 1.into()), ("i1", 0.into()), ("i2", 1.into()), ("i3", 0.into())]));
    (evs, secrets)
}

#[test]
fn schema_golden_per_kind() {
    let (evs, _) = all_records();
    let mut seen: BTreeMap<&str, usize> = BTreeMap::new();
    let lead = ["\"v\":", "\"t\":", "\"run\":", "\"room\":", "\"rr\":", "\"ev\":"];
    for e in &evs {
        let line = e.line(RUN);
        assert!(line.len() <= if evlog::KINDS_MEMBER.contains(&e.ev) { evlog::LINE_MAX_MEMBER } else { LINE_MAX });
        assert!(line.starts_with("{\"v\":1,\"t\":"), "{}", line);
        let want = SCHEMA.iter().find(|(k, _)| *k == e.ev).unwrap_or_else(|| panic!("kind {} has no schema", e.ev)).1;
        // leading keys, then the kind's keys, in this order
        let mut at = 0;
        for k in lead.iter().map(|s| s.to_string()).chain(want.iter().map(|k| format!(",\"{}\":", k))) {
            let p = line[at..].find(&k).unwrap_or_else(|| panic!("{}: {} missing or out of order in {}", e.ev, k, line));
            at += p + k.len();
        }
        let v: Value = serde_json::from_str(&line).unwrap();
        let o = v.as_object().unwrap();
        assert_eq!(o.len(), 6 + want.len(), "{}: unexpected keys in {}", e.ev, line);
        assert_eq!(o["run"], RUN);
        *seen.entry(e.ev).or_default() += 1;
    }
    let all: Vec<&str> =
        evlog::KINDS_SERVER.iter().chain(evlog::KINDS_LOBBY).chain(evlog::KINDS_RELAY).chain(evlog::KINDS_HOSTMIG).copied().collect();
    for k in &all {
        assert!(seen.contains_key(k), "kind {} not covered: {:?}", k, seen);
    }
    assert_eq!(all.len(), SCHEMA.len());
}

#[test]
fn privacy_no_addresses_tokens_tickets_chat_or_room_names() {
    let (evs, secrets) = all_records();
    let text = lines(&evs).join("\n");
    assert!(secrets.len() >= 16, "tokens and tickets collected: {}", secrets.len());
    for s in &secrets {
        assert!(!text.contains(s.as_str()), "a token or ticket in the log");
    }
    for bad in ["127.0.0.1", "6.6.6.6", "192.168.", "10.9.0.", "10.0.0.1", "b2t1.", CHAT, ROOM_NAME, ":20000", "0000000000000100"] {
        assert!(!text.contains(bad), "{:?} in the log:\n{}", bad, text);
    }
    // no name in a reject (the 9th player was "Dokuzuncu")
    assert!(!text.contains("Dokuzuncu"));
    for e in evs.iter().filter(|e| e.ev == "reject") {
        assert_eq!(e.f.len(), 2);
    }
}

#[test]
fn line_cap_cuts_strings_and_falls_back() {
    // eight 10-char names of 4-byte chars: the start record must still fit
    let name = "\u{1F4A3}".repeat(10);
    let members: Vec<Value> = (0..8).map(|s| serde_json::json!({"slot": s, "name": name, "host": s == 0})).collect();
    let e = Ev::new(1_760_000_000_000, Some("ODA-123".into()), Some(42), "start", vec![("members", members.into())]);
    let l = e.line(RUN);
    assert!(l.len() <= LINE_MAX, "{}", l.len());
    let v: Value = serde_json::from_str(&l).unwrap();
    assert_eq!(v["members"].as_array().unwrap().len(), 8);
    assert_eq!(v["members"][7]["slot"], 7);
    // a long why is cut, the numbers stay
    let e = Ev::new(1, None, None, "ds_open", vec![("l", 5.into()), ("why", "x".repeat(2000).into())]);
    let v: Value = serde_json::from_str(&e.line(RUN)).unwrap();
    assert_eq!(v["l"], 5);
    // nothing to cut: the extra keys give way to "cut":true
    let e = Ev::new(1, None, None, "ds_open", vec![("aids", (0..300).collect::<Vec<u32>>().into())]);
    let l = e.line(RUN);
    assert!(l.len() <= LINE_MAX);
    assert!(l.ends_with(r#""ev":"ds_open","cut":true}"#), "{}", l);
}

// ------------------------------------------------------------------ sink caps and rotation

#[derive(Clone, Default)]
struct Mem(Arc<Mutex<Vec<u8>>>);

impl Write for Mem {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

impl Mem {
    fn lines(&self) -> Vec<Value> {
        String::from_utf8(self.0.lock().unwrap().clone())
            .unwrap()
            .lines()
            .map(|l| {
                assert!(l.len() <= LINE_MAX);
                serde_json::from_str(l).unwrap()
            })
            .collect()
    }
}

fn rec(t: u64, room: &str, ev: &'static str) -> Ev {
    Ev::new(t, Some(room.into()), None, ev, vec![("slot", 1.into())])
}

#[test]
fn room_cap_gives_one_suppressed_line() {
    let mem = Mem::default();
    let mut s = Sink::new(RUN.into(), Some(Box::new(mem.clone())), None);
    let t0 = 1_760_000_000_000u64;
    for i in 0..2100u64 {
        s.write(&rec(t0 + i * 100, "ODA-001", "stall"));
    }
    s.write(&rec(t0 + 2100 * 100, "ODA-002", "join"));
    s.write(&rec(t0 + 2101 * 100, "ODA-001", "room_close"));
    let out = mem.lines();
    let a: Vec<&Value> = out.iter().filter(|v| v["room"] == "ODA-001").collect();
    assert_eq!(a.iter().filter(|v| v["ev"] == "stall").count(), 2000);
    let sup: Vec<&&Value> = a.iter().filter(|v| v["ev"] == "suppressed").collect();
    assert_eq!(sup.len(), 1);
    assert_eq!((sup[0]["cap"].as_str(), sup[0]["n"].as_u64()), (Some("room"), Some(100)));
    assert_eq!(out.last().unwrap()["ev"], "suppressed");
    assert_eq!(out[out.len() - 2]["ev"], "room_close");
    assert!(out.iter().any(|v| v["room"] == "ODA-002"), "other rooms unaffected");
}

/// U3I-7: the measurement lines have their own cap per room, outside the
/// general one: 4400 windows in one room give 4320 and one `suppressed
/// cap=tick` after the room's close, while the room's other records still
/// pass up to their own cap.
#[test]
fn tick_cap_is_separate_from_the_room_cap() {
    let mem = Mem::default();
    let mut s = Sink::new(RUN.into(), Some(Box::new(mem.clone())), None);
    s.per_s = 1e9;
    let t0 = 1_760_000_000_000u64;
    for i in 0..4400u64 {
        s.write(&Ev::new(t0 + i * 10, Some("ODA-001".into()), Some(1), "tick_ratio", vec![("ds", 1.into()), ("w", i.into())]));
        if i < 2000 {
            s.write(&rec(t0 + i * 10 + 1, "ODA-001", "stall"));
        }
    }
    s.write(&rec(t0 + 50_000, "ODA-001", "drop"));
    s.write(&rec(t0 + 50_001, "ODA-001", "room_close"));
    let out = mem.lines();
    assert_eq!(out.iter().filter(|v| v["ev"] == "tick_ratio").count() as u64, evlog::TICK_LINES_MAX);
    assert_eq!(out.iter().filter(|v| v["ev"] == "stall").count(), 2000);
    let sup: Vec<&Value> = out.iter().filter(|v| v["ev"] == "suppressed").collect();
    assert_eq!(sup.len(), 2, "{:?}", sup);
    assert!(sup.iter().any(|v| v["cap"] == "tick" && v["n"] == 4400 - evlog::TICK_LINES_MAX));
    assert!(sup.iter().any(|v| v["cap"] == "room" && v["n"] == 1), "the drop over the general cap");
}

/// SLOWLOG: `tick_member` lines have a cap of their own (same size as the
/// tick cap), counted apart from `tick_ratio`: both kinds fill their cap in
/// one room, and each reports its own `suppressed`.
#[test]
fn member_cap_is_separate_from_the_tick_cap() {
    let mem = Mem::default();
    let mut s = Sink::new(RUN.into(), Some(Box::new(mem.clone())), None);
    s.per_s = 1e9;
    let t0 = 1_760_000_000_000u64;
    for i in 0..4400u64 {
        s.write(&Ev::new(t0 + i * 10, Some("ODA-001".into()), Some(1), "tick_ratio", vec![("ds", 1.into()), ("w", i.into())]));
        s.write(&Ev::new(t0 + i * 10 + 1, Some("ODA-001".into()), Some(1), "tick_member", vec![("ds", 1.into()), ("w", i.into())]));
    }
    s.write(&rec(t0 + 50_001, "ODA-001", "room_close"));
    let out = mem.lines();
    assert_eq!(out.iter().filter(|v| v["ev"] == "tick_ratio").count() as u64, evlog::TICK_LINES_MAX);
    assert_eq!(out.iter().filter(|v| v["ev"] == "tick_member").count() as u64, evlog::TICK_LINES_MAX);
    let over = 4400 - evlog::TICK_LINES_MAX;
    let sup: Vec<&Value> = out.iter().filter(|v| v["ev"] == "suppressed").collect();
    assert!(sup.iter().any(|v| v["cap"] == "tick" && v["n"] == over), "{:?}", sup);
    assert!(sup.iter().any(|v| v["cap"] == "member" && v["n"] == over), "{:?}", sup);
}

#[test]
fn rate_cap_gives_one_suppressed_line() {
    let mem = Mem::default();
    let mut s = Sink::new(RUN.into(), Some(Box::new(mem.clone())), None);
    let t0 = 1_760_000_000_000u64;
    // a burst of 1200 lines in one second, from many rooms
    for i in 0..1200u64 {
        s.write(&rec(t0 + i * 1000 / 1200, &format!("ODA-{:03}", i % 50), "stall"));
    }
    s.write(&rec(t0 + 20_000, "ODA-999", "join"));
    s.finish(t0 + 20_001);
    let out = mem.lines();
    let sup: Vec<&Value> = out.iter().filter(|v| v["ev"] == "suppressed").collect();
    assert_eq!(sup.len(), 1, "{:?}", sup);
    assert_eq!(sup[0]["cap"], "rate");
    let written = out.iter().filter(|v| v["ev"] == "stall").count() as u64;
    assert!((500..=560).contains(&written), "burst 500 + ~50/s: {}", written);
    assert_eq!(written + sup[0]["n"].as_u64().unwrap(), 1200);
    assert_eq!(out.last().unwrap()["ev"], "join");
}

fn temp_dir(tag: &str) -> std::path::PathBuf {
    let d = std::env::temp_dir().join(format!("blt2-evlog-{}-{}-{}", tag, std::process::id(), blt2_net::util::os_random_u64()));
    std::fs::create_dir_all(&d).unwrap();
    d
}

#[test]
fn rotation_keeps_k_files_of_at_most_max_bytes() {
    let d = temp_dir("rot");
    let p = d.join("f.jsonl");
    let max = 4096u64;
    let mut s = Sink::new(RUN.into(), None, Some(RotFile::open(&p, max, 3).unwrap()));
    s.per_s = 1e9;
    for i in 0..400u64 {
        s.write(&Ev::new(1_760_000_000_000 + i, Some(format!("ODA-{:03}", i % 7)), Some(1), "stall", vec![("slot", (i % 8).into()), ("n", i.into())]));
    }
    s.flush();
    let mut names: Vec<String> = std::fs::read_dir(&d).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
    names.sort();
    assert_eq!(names, vec!["f.jsonl", "f.jsonl.1", "f.jsonl.2"]);
    let mut total = 0;
    for n in &names {
        let b = std::fs::read(d.join(n)).unwrap();
        assert!(b.len() as u64 <= max, "{} {} bytes", n, b.len());
        assert!(b.ends_with(b"\n"));
        total += String::from_utf8(b).unwrap().lines().count();
    }
    assert!(total < 400, "the oldest lines were rotated away");
    // the newest line is in the live file
    assert!(std::fs::read_to_string(&p).unwrap().contains("\"n\":399"));
    // an IO error (the directory is gone) disables the file sink: no panic
    std::fs::remove_dir_all(&d).unwrap();
    for i in 0..200u64 {
        s.write(&Ev::new(1_760_000_100_000 + i, None, None, "stall", vec![("n", i.into())]));
    }
    s.flush();
    assert!(!d.exists());
}

// ------------------------------------------------------------------ CLI

fn cli(args: &[&str], stdin: Option<&str>) -> String {
    let mut c = std::process::Command::new(env!("CARGO_BIN_EXE_blt2-evlog"));
    c.args(args).stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::piped());
    let mut ch = c.spawn().unwrap();
    {
        let mut si = ch.stdin.take().unwrap();
        if let Some(t) = stdin {
            si.write_all(t.as_bytes()).unwrap();
        }
    }
    let out = ch.wait_with_output().unwrap();
    assert!(out.status.success());
    String::from_utf8(out.stdout).unwrap()
}

#[test]
fn cli_filters_a_fixture() {
    let d = temp_dir("cli");
    let p = d.join("f.jsonl");
    let t0 = 1_760_997_600_000u64; // 2025-10-20 22:00:00Z
    let older = vec![
        Ev::new(t0, Some("ODA-001".into()), None, "room_create", vec![("slot", 0.into()), ("name", "Ali".into())]),
        Ev::new(t0 + 1000, Some("ODA-001".into()), None, "join", vec![("slot", 1.into()), ("name", "Veli".into())]),
    ];
    let newer = vec![
        Ev::new(t0 + 2000, Some("ODA-002".into()), None, "room_create", vec![("slot", 0.into()), ("name", "Can".into())]),
        Ev::new(t0 + 3000, Some("ODA-001".into()), Some(4), "ds_open", vec![("ds", 1.into()), ("n", 1.into()), ("l", 5.into()), ("why", "session p99.5".into())]),
        Ev::new(t0 + 4000, Some("ODA-001".into()), Some(4), "drop", vec![("slot", 1.into()), ("why", "timeout".into())]),
        Ev::new(t0 + 4100, Some("ODA-001".into()), Some(4), "k1_statue", vec![("slot", 1.into()), ("aid", 1.into())]),
        Ev::new(t0 + 5000, Some("ODA-001".into()), Some(4), "ds_open", vec![("ds", 2.into()), ("n", 2.into()), ("l", 7.into())]),
    ];
    let mut rot = String::new();
    for e in &older {
        rot.push_str(&e.line(RUN));
        rot.push('\n');
    }
    let mut live = String::from("[relay] room 4 DataSharing open: not a record\n[blt2-server] mode=dedicated\n");
    for e in &newer {
        live.push_str(&e.line(RUN));
        live.push('\n');
    }
    live.push_str("{\"v\":2,\"t\":1,\"ev\":\"future\"}\nnot json {\n");
    std::fs::write(d.join("f.jsonl.1"), &rot).unwrap();
    std::fs::write(&p, &live).unwrap();
    let ps = p.to_str().unwrap();
    // the rotated set is read oldest first; one room's timeline
    let out = cli(&["--room", "ODA-001", ps], None);
    println!("{}", out);
    let rows: Vec<&str> = out.lines().filter(|l| !l.starts_with('#')).collect();
    assert_eq!(rows.len(), 6);
    assert!(rows[0].starts_with("2025-10-20 22:00:00.000Z  ODA-001"), "{}", rows[0]);
    assert!(rows[0].contains("room_create") && rows[0].contains("name=Ali"));
    assert!(rows[2].contains("rr4") && rows[2].contains("l=5") && rows[2].contains("why=\"session p99.5\""), "{}", rows[2]);
    // --kind, --since/--until, --json
    let out = cli(&["--kind", "ds_open", "--json", ps], None);
    let v: Vec<Value> = out.lines().map(|l| serde_json::from_str(l).unwrap()).collect();
    assert_eq!(v.iter().map(|x| x["l"].as_u64().unwrap()).collect::<Vec<_>>(), vec![5, 7]);
    let out = cli(&["--since", &(t0 + 2000).to_string(), "--until", &(t0 + 4000).to_string(), "--json", ps], None);
    assert_eq!(out.lines().count(), 3);
    // --rooms: one line per run and room
    let out = cli(&["--rooms", ps], None);
    println!("{}", out);
    let rows: Vec<&str> = out.lines().collect();
    assert_eq!(rows.len(), 2);
    assert!(rows[0].contains("ODA-001") && rows[0].contains("matches 2") && rows[0].contains("players 2") && rows[0].contains("max L 7"));
    assert!(rows[0].contains("drops 1") && rows[0].contains("statues 1"), "{}", rows[0]);
    let out = cli(&["--rooms", "--json", ps], None);
    let v: Value = serde_json::from_str(out.lines().next().unwrap()).unwrap();
    assert_eq!((v["room"].as_str(), v["max_l"].as_u64(), v["matches"].as_u64()), (Some("ODA-001"), Some(7), Some(2)));
    // stdin (journalctl -o cat | blt2-evlog --rooms)
    let out = cli(&["--rooms"], Some(&format!("{}{}", rot, live)));
    assert_eq!(out.lines().count(), 2);
    std::fs::remove_dir_all(&d).unwrap();
}

/// U3I-7: `--ticks` gives one line per match (DataSharing session) from its
/// `tick_match`, or rebuilt from its windows when the summary is missing;
/// `--rooms` adds the room's lowest / p10 judged window and L changes.
#[test]
fn cli_ticks_per_match_summary() {
    let d = temp_dir("ticks");
    let p = d.join("t.jsonl");
    let t0 = 1_760_997_600_000u64;
    let room = || Some("ODA-001".to_string());
    let win = |t: u64, rr: u32, ds: u32, w: u64, ratio: Option<f64>, act: f64, l: u32| {
        Ev::new(
            t,
            room(),
            Some(rr),
            "tick_ratio",
            vec![("ds", ds.into()), ("w", w.into()), ("t0", (w * 10).into()), ("ratio", ratio.into()), ("l", l.into()), ("sets", 500.into()), ("act", act.into())],
        )
    };
    let mut evs = vec![
        Ev::new(t0, room(), Some(4), "ds_open", vec![("ds", 1.into()), ("n", 1.into()), ("l", 3.into())]),
        win(t0 + 10_000, 4, 1, 0, Some(0.9), 9.5, 3),
        win(t0 + 20_000, 4, 1, 1, Some(0.97), 9.8, 3),
        Ev::new(t0 + 25_000, room(), Some(4), "tick_round", vec![("ds", 1.into()), ("r", 1.into()), ("verdict", "up".into())]),
        Ev::new(t0 + 25_001, room(), Some(4), "l_change", vec![("ds", 1.into()), ("mode", "round".into()), ("from", 3.into()), ("to", 4.into())]),
        win(t0 + 30_000, 4, 1, 2, Some(1.0), 9.9, 4),
        win(t0 + 40_000, 4, 1, 3, None, 1.0, 4),
        win(t0 + 50_000, 4, 1, 4, Some(0.85), 8.0, 4),
    ];
    let summary: Vec<(&'static str, Value)> = vec![
        ("ds", 1.into()),
        ("secs", 52.into()),
        ("windows", 5.into()),
        ("judged", 4.into()),
        ("min", 0.85.into()),
        ("p10", 0.85.into()),
        ("mean", 0.93.into()),
        ("below95", 2.into()),
        ("below98", 3.into()),
        ("l_open", 3.into()),
        ("l_min", 3.into()),
        ("l_max", 4.into()),
        ("l_last", 4.into()),
        ("raises", 1.into()),
        ("lowers", 0.into()),
        ("rounds", 1.into()),
    ];
    evs.push(Ev::new(t0 + 52_000, room(), Some(4), "tick_match", summary));
    // the next game of the room: no summary (the server stopped)
    evs.push(Ev::new(t0 + 100_000, room(), Some(5), "ds_open", vec![("ds", 2.into()), ("n", 2.into()), ("l", 4.into())]));
    for (k, x) in [0.99, 0.96, 0.93].iter().enumerate() {
        evs.push(win(t0 + 110_000 + 10_000 * k as u64, 5, 2, k as u64, Some(*x), 9.0, 4));
    }
    let mut text = String::new();
    for e in &evs {
        text.push_str(&e.line(RUN));
        text.push('\n');
    }
    std::fs::write(&p, &text).unwrap();
    let ps = p.to_str().unwrap();
    let out = cli(&["--ticks", ps], None);
    println!("{}", out);
    let rows: Vec<&str> = out.lines().collect();
    assert_eq!(rows.len(), 2);
    assert!(rows[0].contains("rr4") && rows[0].contains("windows 5 (judged 4)") && rows[0].contains("ratio min 0.850 p10 0.850 mean 0.930"), "{}", rows[0]);
    assert!(rows[0].contains("L 3 -> 4 (3..4)") && rows[0].contains("changes +1 -0") && rows[0].contains("rounds 1 (would: up 1 down 0)"), "{}", rows[0]);
    assert!(!rows[0].contains("no tick_match"));
    assert!(rows[1].contains("rr5") && rows[1].contains("windows 3 (judged 3)") && rows[1].contains("ratio min 0.930 p10 0.930 mean 0.960"), "{}", rows[1]);
    assert!(rows[1].contains("below95 1") && rows[1].contains("open") && rows[1].contains("no tick_match"), "{}", rows[1]);
    let out = cli(&["--ticks", "--json", ps], None);
    let v: Vec<Value> = out.lines().map(|l| serde_json::from_str(l).unwrap()).collect();
    assert_eq!((v[0]["summary"].as_bool(), v[1]["summary"].as_bool()), (Some(true), Some(false)));
    assert_eq!(v[1]["l_open"], 4);
    let out = cli(&["--rooms", ps], None);
    assert!(out.contains("tick min 0.850 p10 0.850  L changes 1"), "{}", out);
    std::fs::remove_dir_all(&d).unwrap();
}
