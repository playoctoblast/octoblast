//! v3.1 NAME-SEAT (ACIK_ISLER "NAME-SEAT"; docs/v31/w1_NAME-SEAT.md): the relay tells the lobby which DS aid
//! each lobby slot plays (`RelayEvent::SeatMap`, `RelayConfig::seat_map`), the lobby latches it per match and
//! lists it as `LobbyPlayerExt.aid` while the match runs, so the apps put each name on its own bomber. The game
//! draws bomber aid n in colour n, and the aids follow the association order, not the lobby slots (live 3.0,
//! 6 Nov: "slot 6 = aid 1, slot 4 = aid 2").
//!
//! Relay part: real B2W/2 clients on a lossless in-memory wire (the harness of relay_scenarios.rs, copied: an
//! integration test file cannot share code). Lobby part: the stub relay thread of hostmig_lobby.rs.
//! `seat_lines_for_the_cpp_app` writes tests/golden/lobby_seats.txt (BLT2_GOLDEN_REGEN=1), which
//! app20/tests/app_tests/test_seat_map.cpp re-emits byte for byte.

use std::collections::HashMap;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::lobby::{merge_seat_map, Lobby, LobbyConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig, RelayEvent};
use blt2_net::server::RelayCmd;
use serde_json::Value;

const SECRET: &[u8] = b"scenario secret";
const N: u8 = NO_AID;

// ------------------------------------------------------------------ relay harness (relay_scenarios.rs)

struct Net {
    relay: Relay,
    clients: Vec<Option<Client>>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    seat_maps: Vec<[u8; 8]>,
}

fn addr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, i as u8 + 1)), 20000)
}

fn cfg(seat_map: bool) -> RelayConfig {
    let mut c = RelayConfig::lan();
    c.strict = true;
    c.l_policy = LPolicy::Fixed(3);
    c.k1_statue = true;
    c.t_drop_us = 1_000_000;
    c.k1_drop_us = 700_000;
    c.seat_map = seat_map;
    c
}

impl Net {
    fn new(n: usize, cfg: RelayConfig) -> Net {
        let mut relay = Relay::new_seeded(cfg, 9);
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 })).collect();
        relay.open_room(1, "SCN", &members, 600_000_000, true);
        let clients = (0..n as u8)
            .map(|s| {
                let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", s), 0x100 + s as u64, 10);
                c.mac = [0, 9, 0xBF, 0, 0, s];
                Some(Client::new(c))
            })
            .collect();
        let mut net = Net {
            relay,
            clients,
            addrs: (0..n).map(addr).collect(),
            now: 1_000,
            events: vec![Vec::new(); n],
            blocked: vec![false; n],
            seat_maps: Vec::new(),
        };
        net.run(50_000);
        net
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            if let Some(c) = self.clients[i].as_mut() {
                for d in c.poll(now) {
                    if !self.blocked[i] {
                        self.relay.on_datagram(now, self.addrs[i], &d);
                    }
                }
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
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
        for e in self.relay.take_events() {
            if let RelayEvent::SeatMap { room, aids } = e {
                assert_eq!(room, 1);
                self.seat_maps.push(aids);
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
        self.run(5_000);
    }

    /// Station `i` associates alone (its ASSOC_REQ, the parent's OK with the lowest free aid): the parent's game
    /// hands out aids in the order the stations come, whatever their lobby slots.
    fn associate(&mut self, i: usize, used: &mut Vec<u8>) -> u8 {
        let a = AssocReq { bss_epoch: 1, assoc_epoch: 0, req_id: 1, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 0, i as u8], ssid: [0; SSID_LEN] };
        self.c(i).send_r(&Record::AssocReq(a), true);
        self.run(5_000);
        let reqs: Vec<AssocReq> = self.r_records(0).into_iter().filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None }).collect();
        assert_eq!(reqs.len(), 1);
        let aid = (1..=7u8).find(|x| !used.contains(x)).unwrap();
        used.push(aid);
        let q = &reqs[0];
        let resp = AssocResp { bss_epoch: 1, assoc_epoch: q.assoc_epoch, req_id: q.req_id, child_slot: q.child_slot, result: assoc_result::OK, aid, parent_max: 512, child_max: 48 };
        self.c(0).send_r(&Record::AssocResp(resp), true);
        self.run(5_000);
        let ok = self.r_records(i).into_iter().find_map(|r| match r {
            Record::AssocResp(a) if a.result == assoc_result::OK => Some(a.aid),
            _ => None,
        });
        assert_eq!(ok, Some(aid));
        aid
    }

    fn last_map(&self) -> Option<[u8; 8]> {
        self.seat_maps.last().copied()
    }
}

/// relay_vec.rs k1_rec: a DataSharing record the K1 statue recipe accepts.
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

/// One frame of the live stations (relay_vec.rs hm_frame).
fn frame(net: &mut Net, live: &[(usize, u8)]) {
    for &(i, aid) in live {
        if net.c(i).ds_take_set().is_some() {
            if let Some(ds) = net.c(i).ds.as_ref() {
                let n = ds.next_input();
                net.c(i).ds_push_input(k1_rec(aid, n));
            }
        }
        net.c(i).frame();
    }
    net.run(17_000);
}

fn ds_open(net: &mut Net) {
    let d = DsOpen { ds_epoch: 1, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x00FF, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
    net.c(0).send_r(&Record::DsOpen(d), true);
    net.run(10_000);
}

#[test]
fn relay_seat_map_follows_the_association_order_not_the_slots() {
    let mut net = Net::new(5, cfg(true));
    // the parent's slot is aid 0 from the room's open
    assert_eq!(net.last_map(), Some([0, N, N, N, N, N, N, N]));
    net.start_parent(1);
    let mut used = vec![];
    let a3 = net.associate(3, &mut used);
    let a1 = net.associate(1, &mut used);
    let a2 = net.associate(2, &mut used);
    assert_eq!((a3, a1, a2), (1, 2, 3));
    assert_eq!(net.last_map(), Some([0, 2, 3, 1, N, N, N, N]));
    // one event per change, none while nothing changes
    let n_before = net.seat_maps.len();
    net.run(200_000);
    assert_eq!(net.seat_maps.len(), n_before);
    // the match: DataSharing, then a late joiner
    ds_open(&mut net);
    for _ in 0..10 {
        frame(&mut net, &[(0, 0), (1, a1), (2, a2), (3, a3)]);
    }
    let a4 = net.associate(4, &mut used);
    assert_eq!(a4, 4);
    assert_eq!(net.last_map(), Some([0, 2, 3, 1, 4, N, N, N]));
    for _ in 0..10 {
        frame(&mut net, &[(0, 0), (1, a1), (2, a2), (3, a3), (4, a4)]);
    }
    // K1: slot 2 is lost in the match; its bomber stays as a statue, and so does its aid
    net.blocked[2] = true;
    let k1_before = net.relay.counters.k1_statues;
    for _ in 0..70 {
        frame(&mut net, &[(0, 0), (1, a1), (3, a3), (4, a4)]);
    }
    assert_eq!(net.relay.counters.k1_statues, k1_before + 1);
    assert_eq!(net.last_map(), Some([0, 2, 3, 1, 4, N, N, N]));
}

#[test]
fn relay_seat_map_off_sends_nothing() {
    let mut net = Net::new(3, cfg(false));
    net.start_parent(1);
    let mut used = vec![];
    net.associate(2, &mut used);
    net.associate(1, &mut used);
    net.run(100_000);
    assert!(net.seat_maps.is_empty());
}

#[test]
fn relay_seat_map_after_a_disassoc_and_a_new_association() {
    let mut net = Net::new(3, cfg(true));
    net.start_parent(1);
    let mut used = vec![];
    let a2 = net.associate(2, &mut used);
    assert_eq!(net.last_map(), Some([0, N, 1, N, N, N, N, N]));
    // slot 2 leaves before the match (its own DISASSOC): the relay has no aid for it any more
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: 1, aid: a2, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    net.run(20_000);
    assert_eq!(net.last_map(), Some([0, N, N, N, N, N, N, N]));
    // slot 1 comes and takes the freed aid 1
    used.retain(|a| *a != a2);
    let a1 = net.associate(1, &mut used);
    assert_eq!(a1, 1);
    assert_eq!(net.last_map(), Some([0, 1, N, N, N, N, N, N]));
}

// ------------------------------------------------------------------ lobby

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

fn lobby() -> Lobby {
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                let _ = reply.send(7);
            }
        }
    });
    Lobby::new(LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into()), Some(tx))
}

fn create(l: &mut Lobby, name: &str) -> (String, String) {
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, room: &str, name: &str) -> (u8, String) {
    let r = l.handle(
        ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => (assigned_slot, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn poll_line(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> String {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    l.response_line(r)
}

/// slot -> aid of the players in a poll's JSON (absent = no "aid" field).
fn aids(line: &str) -> HashMap<u64, u64> {
    let v: Value = serde_json::from_str(line).unwrap();
    v["RoomState"]["room"]["players"]
        .as_array()
        .unwrap()
        .iter()
        .filter_map(|p| p.get("aid").map(|a| (p["slot"].as_u64().unwrap(), a.as_u64().unwrap())))
        .collect()
}

fn start(l: &mut Lobby, room: &str, tok: &str) {
    let r = l.handle(ClientRequest::StartGame { room_id: room.into(), slot: 0, player_token: Some(tok.into()) }, ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
}

#[test]
fn lobby_lists_the_relay_aids_while_the_match_runs() {
    let mut l = lobby();
    let (room, t0) = create(&mut l, "Ali");
    let (s1, t1) = join(&mut l, &room, "Veli");
    let (s2, _) = join(&mut l, &room, "Ayse");
    let (s3, _) = join(&mut l, &room, "Can");
    assert_eq!((s1, s2, s3), (1, 2, 3));
    // before the match and before any SeatMap: no aid anywhere, the line as before
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 2, 3, 1, N, N, N, N] });
    let line = poll_line(&mut l, &room, 0, &t0);
    assert!(!line.contains("\"aid\""), "{}", line);
    start(&mut l, &room, &t0);
    assert!(!poll_line(&mut l, &room, 1, &t1).contains("\"aid\""));
    // the relay seated the parent and slot 3 so far
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, N, N, 1, N, N, N, N] });
    assert_eq!(aids(&poll_line(&mut l, &room, 1, &t1)), HashMap::from([(0, 0), (3, 1)]));
    // everyone; another relay room's map changes nothing here
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 2, 3, 1, N, N, N, N] });
    l.on_relay_event(&RelayEvent::SeatMap { room: 8, aids: [0, 1, 2, 3, N, N, N, N] });
    let line = poll_line(&mut l, &room, 1, &t1);
    assert_eq!(aids(&line), HashMap::from([(0, 0), (1, 2), (2, 3), (3, 1)]));
    // the field comes last in the player object (LobbyPlayerExt: after caps)
    assert!(line.contains(r#""is_host":false,"aid":2}"#), "{}", line);
    // latched: a slot the relay has no aid for keeps its own (K1 statue removed, re-association gap)
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 2, N, 1, N, N, N, N] });
    assert_eq!(aids(&poll_line(&mut l, &room, 1, &t1)), HashMap::from([(0, 0), (1, 2), (2, 3), (3, 1)]));
    // an aid the relay gives to another slot moves there
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 2, N, 3, N, N, N, N] });
    assert_eq!(aids(&poll_line(&mut l, &room, 1, &t1)), HashMap::from([(0, 0), (1, 2), (3, 3)]));
    // the match ends: no aid; the next start begins empty
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    assert!(!poll_line(&mut l, &room, 1, &t1).contains("\"aid\""));
    start(&mut l, &room, &t0);
    assert!(!poll_line(&mut l, &room, 1, &t1).contains("\"aid\""));
}

#[test]
fn merge_keeps_aids_unique() {
    let mut m = HashMap::new();
    assert!(merge_seat_map(&mut m, &[0, 1, 2, N, N, N, N, N]));
    assert!(!merge_seat_map(&mut m, &[0, 1, 2, N, N, N, N, N]));
    assert!(!merge_seat_map(&mut m, &[N; 8]));
    assert!(merge_seat_map(&mut m, &[0, N, 1, N, N, N, 9, N]));   // aid 1 moves to slot 2; out-of-range ignored
    assert_eq!(m, HashMap::from([(0u8, 0u8), (2, 1)]));
}

/// A reader without the field (today's launcher LobbyPlayer, the 3.0 app) parses a line with it.
#[test]
fn old_readers_ignore_the_aid() {
    let line = r#"{"slot":3,"name":"Can","ip":"","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"aid":1}"#;
    let p: LobbyPlayer = serde_json::from_str(line).unwrap();
    assert_eq!(p.slot, 3);
    let x: LobbyPlayerExt = serde_json::from_str(line).unwrap();
    assert_eq!(x.aid, Some(1));
    let back = serde_json::to_string(&x).unwrap();
    assert_eq!(back, line);
}

/// tests/golden/lobby_seats.txt: RoomState lines with and without aids, as the server writes them (serde), for
/// app20/tests/app_tests/test_seat_map.cpp (it parses them and writes them back byte for byte).
#[test]
fn seat_lines_for_the_cpp_app() {
    let player = |slot: u8, name: &str, aid: Option<u8>, owner: Option<u8>| LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: name.into(),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: slot == 0,
            is_host: slot == 0,
            net_state: Some("connected".into()),
            rtt_ms: Some(20 + slot as u32),
        },
        owner_slot: owner,
        caps: None,
        aid,
        slow: None, gone_why: None,
    };
    let room = |players: Vec<LobbyPlayerExt>| RoomDetailExt {
        room_id: "ODA-005".into(),
        room_name: "deniz Arenasi".into(),
        max_players: 8,
        in_game: true,
        players,
        chat: vec!["[Sistem] HOST OYUNU BASLATTI! Tum oyuncularda Bomberman aciliyor...".into()],
        match_: None,
        lcap: None,
        bets: None, spectators: None, spectator_count: None, departed: None, takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None,
        cast_ok: None,
        cast: None,
        left_out: None,
    };
    let resps = vec![
        // live 3.0, 6 Nov, match 2 shape: slot 6 = aid 1, slot 4 = aid 2, slot 3 = aid 3
        ServerResponseExt::RoomState {
            room: room(vec![
                player(0, "deniz", Some(0), None),
                player(1, "Ece", Some(4), None),
                player(2, "Şule", Some(5), None),
                player(3, "Umut", Some(3), None),
                player(4, "Nil", Some(2), None),
                player(6, "Bora", Some(1), None),
            ]),
            launch: None,
        },
        // partly seated, a V22 virtual player with its own aid
        ServerResponseExt::RoomState {
            room: room(vec![player(0, "Ali", Some(0), None), player(1, "Veli", None, None), player(2, "Oyuncu 3", Some(1), Some(0))]),
            launch: None,
        },
        // a pre-3.1 server: no aid
        ServerResponseExt::RoomState { room: room(vec![player(0, "Ali", None, None), player(1, "Veli", None, None)]), launch: None },
    ];
    let mut lines = Vec::new();
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        // and the plain (pre-3.1) types still read it
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_seats.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
