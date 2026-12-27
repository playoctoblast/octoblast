//! V22 online party, lobby side (docs/V22_PARTY_NET.md): SetLocalPlayers
//! over the real TCP lobby on 127.0.0.1, the relay commands of StartGame,
//! and the JSON lines the C++ app's lobby_compat test re-emits.

use std::net::TcpListener;
use std::sync::mpsc::{channel, Receiver};
use std::sync::{Arc, Mutex};

use serde_json::Value;

use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::lobby_party::{ERR_IN_GAME, ERR_NO_ROOM, ERR_PARTY_OFF};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::{mode, role};
use blt2_net::server::RelayCmd;

/// What the stub relay got.
#[derive(Debug)]
enum Got {
    Open { members: Vec<(u8, u8)> },
    Virtuals { room: u32, slots: Vec<(u8, u8, String, u8)> },
}

struct Srv {
    addr: std::net::SocketAddr,
    got: Receiver<Got>,
    lobby: Arc<Mutex<Lobby>>,
}

fn server(m: u8, party: bool, tweak: impl FnOnce(&mut LobbyConfig)) -> Srv {
    let (tx, rx) = channel::<RelayCmd>();
    let (gtx, grx) = channel::<Got>();
    std::thread::spawn(move || {
        for cmd in rx {
            match cmd {
                RelayCmd::OpenRoom { members, reply, .. } => {
                    let _ = gtx.send(Got::Open { members: members.iter().map(|(_, s, r)| (*s, *r)).collect() });
                    let _ = reply.send(7);
                }
                RelayCmd::SetVirtuals { room, virtuals } => {
                    let v = virtuals.into_iter().map(|s| (s.slot, s.owner_slot, s.name, s.color)).collect();
                    let _ = gtx.send(Got::Virtuals { room, slots: v });
                }
                _ => {}
            }
        }
    });
    let mut cfg = LobbyConfig::new(m, "127.0.0.1".into());
    cfg.party = party;
    tweak(&mut cfg);
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lobby = Arc::new(Mutex::new(Lobby::new(cfg, Some(tx))));
    let lb = lobby.clone();
    // SEC-2: the B2L/3 channel; its key is known to req()/raw() (no KEYQ)
    let chan = lobby::channel_for(&lobby);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    Srv { addr, got: grx, lobby }
}

/// One request through the B2L/3 channel (SEC-2): (raw line, parsed extended response).
fn req(s: &Srv, r: &ClientRequest) -> (String, ServerResponseExt) {
    let j = serde_json::to_string(r).unwrap();
    let line = blt2_net::lobby_chan::line_roundtrip(s.addr, j.as_bytes(), std::time::Duration::from_secs(5)).expect("no answer");
    let line = line.trim_end().to_string();
    let x: ServerResponseExt = serde_json::from_str(&line).unwrap_or_else(|e| panic!("{}: {}", line, e));
    (line, x)
}

fn create(s: &Srv, name: &str) -> (String, String) {
    match req(s, &ClientRequest::CreateRoom { room_name: "Parti".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) }).1 {
        ServerResponseExt::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(s: &Srv, room: &str, name: &str) -> (u8, String) {
    match req(s, &ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) }).1 {
        ServerResponseExt::JoinedRoom { assigned_slot, player_token, .. } => (assigned_slot, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn lp(name: &str, game: &str, color: Option<u8>) -> LocalPlayerSpec {
    LocalPlayerSpec { name: name.into(), game_name: game.into(), color }
}

fn set_local(s: &Srv, room: &str, slot: u8, tok: &str, players: Vec<LocalPlayerSpec>) -> ServerResponseExt {
    req(s, &ClientRequest::SetLocalPlayers { room_id: room.into(), slot, player_token: Some(tok.into()), players }).1
}

fn poll(s: &Srv, room: &str, slot: u8, tok: &str) -> (RoomDetailExt, Option<LaunchInstructionExt>) {
    match req(s, &ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }).1 {
        ServerResponseExt::RoomState { room, launch } => (room, launch),
        o => panic!("{:?}", o),
    }
}

fn error_of(r: ServerResponseExt) -> String {
    match r {
        ServerResponseExt::Error { message, .. } => message,
        o => panic!("expected an error: {:?}", o),
    }
}

fn rows(d: &RoomDetailExt) -> Vec<(u8, Option<u8>, String, bool, bool)> {
    d.players.iter().map(|p| (p.p.slot, p.owner_slot, p.p.name.clone(), p.p.ready, p.p.is_host)).collect()
}

/// One request over TCP, the raw line only: empty when the lobby thread
/// died without answering (G-V1: a panic while it held the lobby lock).
fn raw(s: &Srv, r: &ClientRequest) -> String {
    let j = serde_json::to_string(r).unwrap();
    blt2_net::lobby_chan::line_roundtrip(s.addr, j.as_bytes(), std::time::Duration::from_secs(5))
        .unwrap_or_default()
        .trim_end()
        .to_string()
}

fn tok(t: Option<&str>) -> Option<String> {
    t.map(|t| t.to_string())
}

fn leave(s: &Srv, room: &str, slot: u8, t: Option<&str>) -> ServerResponseExt {
    req(s, &ClientRequest::LeaveRoom { room_id: room.into(), slot, player_token: tok(t) }).1
}

/// Every slot request a token (or no token, LAN) could make for `slot`,
/// each must be refused as unauthorised. Returns the refusals.
fn act_for(s: &Srv, room: &str, slot: u8, t: Option<&str>) -> Vec<(&'static str, ServerResponseExt)> {
    let player_token = tok(t);
    vec![
        ("poll", req(s, &ClientRequest::PollRoom { room_id: room.into(), slot, player_token: player_token.clone() }).1),
        ("ready", req(s, &ClientRequest::SetReady { room_id: room.into(), slot, ready: true, player_token: player_token.clone() }).1),
        (
            "chat",
            req(s, &ClientRequest::SendChat { room_id: room.into(), slot, message: "sahte".into(), player_token: player_token.clone() }).1,
        ),
        ("start", req(s, &ClientRequest::StartGame { room_id: room.into(), slot, player_token: player_token.clone() }).1),
        (
            "party",
            req(s, &ClientRequest::SetLocalPlayers { room_id: room.into(), slot, player_token: player_token.clone(), players: vec![lp("X", "", None)] }).1,
        ),
        ("leave", leave(s, room, slot, t)),
    ]
}

fn assert_unauthorized(what: &str, got: Vec<(&'static str, ServerResponseExt)>) {
    for (k, r) in got {
        match r {
            ServerResponseExt::Error { message, .. } if message == "Yetkisiz istek." => {}
            o => panic!("{}: {} acted for a virtual slot: {:?}", what, k, o),
        }
    }
}

/// The rows as a room must always hold them: one row per slot (ascending),
/// and every virtual player's owner a seated real player.
fn assert_consistent(d: &RoomDetailExt) {
    let slots: Vec<u8> = d.players.iter().map(|p| p.p.slot).collect();
    assert!(slots.windows(2).all(|w| w[0] < w[1]), "duplicate or unsorted slot rows: {:?}", rows(d));
    for p in d.players.iter() {
        if let Some(o) = p.owner_slot {
            assert!(d.players.iter().any(|q| q.p.slot == o && q.owner_slot.is_none()), "orphan virtual player: {:?}", rows(d));
            assert!(!p.p.is_host, "a virtual player is host: {:?}", rows(d));
        }
    }
}

/// Dedicated: polls the host until the room holds exactly `want` slots
/// (the joiners that never poll are pruned after `stale_secs`).
fn wait_rows(s: &Srv, room: &str, t0: &str, want: &[u8]) -> RoomDetailExt {
    let end = std::time::Instant::now() + std::time::Duration::from_secs(8);
    loop {
        let (d, _) = poll(s, room, 0, t0);
        if d.players.iter().map(|p| p.p.slot).collect::<Vec<_>>() == want {
            return d;
        }
        assert!(std::time::Instant::now() < end, "never pruned to {:?}: {:?}", want, rows(&d));
        std::thread::sleep(std::time::Duration::from_millis(150));
    }
}

#[test]
fn set_local_players_rows_ready_mirror_start_and_leave() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (s1, t1) = join(&s, &room, "Veli");
    assert_eq!(s1, 1);
    // the second device adds three local players: own free slots 2, 3, 4
    let r = set_local(&s, &room, 1, &t1, vec![lp("Ayşe", "Ayse", Some(5)), lp("Can", "Can", None), lp("", "", None)]);
    let ServerResponseExt::RoomState { room: d, launch } = r else { panic!() };
    assert!(launch.is_none());
    assert_eq!(
        rows(&d),
        vec![
            (0, None, "Ali".into(), true, true),
            (1, None, "Veli".into(), false, false),
            (2, Some(1), "Ayşe".into(), false, false),
            (3, Some(1), "Can".into(), false, false),
            (4, Some(1), "Oyuncu 5".into(), false, false),
        ]
    );
    assert!(d.players[2..].iter().all(|p| p.p.ip.is_empty()));
    // a second client (the host) sees the owner_slot rows
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert_eq!(rows(&d0), rows(&d));
    // the room list counts them and names the feature
    let (line, list) = req(&s, &ClientRequest::ListRooms);
    let ServerResponseExt::RoomList { rooms, .. } = list else { panic!() };
    assert_eq!(rooms[0].s.player_count, 5);
    assert_eq!(rooms[0].features, Some(vec!["party".to_string()]));
    assert!(line.contains(r#""mode":"lan","features":["party"]}"#), "{}", line);
    // ready is mirrored from the owner
    req(&s, &ClientRequest::SetReady { room_id: room.clone(), slot: 1, ready: true, player_token: Some(t1.clone()) });
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert!(d0.players[1..].iter().all(|p| p.p.ready), "{:?}", rows(&d0));
    // a virtual slot cannot be acted for (no token)
    let r = req(&s, &ClientRequest::SetReady { room_id: room.clone(), slot: 3, ready: false, player_token: Some(t1.clone()) }).1;
    assert_eq!(error_of(r), "Yetkisiz istek.");
    // the same list again keeps the slots; two players free slot 4
    let r = set_local(&s, &room, 1, &t1, vec![lp("Ayşe", "Ayse", Some(5)), lp("Can", "Can", None)]);
    let ServerResponseExt::RoomState { room: d, .. } = r else { panic!() };
    assert_eq!(d.players.iter().map(|p| p.p.slot).collect::<Vec<_>>(), vec![0, 1, 2, 3]);
    // StartGame: tickets for the real players only, then SetVirtuals
    let r = req(&s, &ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }).1;
    let ServerResponseExt::RoomState { launch, .. } = r else { panic!() };
    let l0 = launch.unwrap();
    assert!(l0.party.is_none(), "the host owns no virtual players");
    match s.got.recv_timeout(std::time::Duration::from_secs(2)).unwrap() {
        Got::Open { members } => assert_eq!(members, vec![(0, role::PARENT), (1, role::CHILD)]),
        o => panic!("{:?}", o),
    }
    match s.got.recv_timeout(std::time::Duration::from_secs(2)).unwrap() {
        Got::Virtuals { room, slots } => {
            assert_eq!(room, 7);
            assert_eq!(slots, vec![(2, 1, "Ayse".into(), 5), (3, 1, "Can".into(), 3)]);
        }
        o => panic!("{:?}", o),
    }
    // the owner's launch lists them in key order
    let (_, l1) = poll(&s, &room, 1, &t1);
    let l1 = l1.unwrap();
    assert_eq!(l1.l.assigned_slot, 1);
    assert_eq!(l1.party, Some(vec![PartySlot { slot: 2, name: "Ayşe".into() }, PartySlot { slot: 3, name: "Can".into() }]));
    assert_eq!(l1.l.peers_csv, "127.0.0.1:26710", "virtual players are no peers");
    // no change during the match
    let r = set_local(&s, &room, 1, &t1, vec![]);
    assert_eq!(error_of(r), ERR_IN_GAME);
    // the match ends; the owner leaves: its virtual players go with it
    s.lobby.lock().unwrap().on_relay_event(&blt2_net::relay::RelayEvent::RoomEmpty(7));
    req(&s, &ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: Some(t1) });
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert_eq!(rows(&d0), vec![(0, None, "Ali".into(), true, true)]);
}

/// 3.7 M-PARTI (record YA-1): a rename of a ready device's guest (the same count, a new name) keeps the guests' slots and their
/// ready marks (mirrored from the owner, who stays ready); the room gets one `[Sistem] ... ile ayni cihazdan:` line with the new list.
#[test]
fn a_guest_rename_keeps_the_slots_and_the_ready_marks() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    set_local(&s, &room, 1, &t1, vec![lp("Oyuncu 2", "", None), lp("Oyuncu 3", "", None)]);
    req(&s, &ClientRequest::SetReady { room_id: room.clone(), slot: 1, ready: true, player_token: Some(t1.clone()) });
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert!(d0.players[1..].iter().all(|p| p.p.ready), "{:?}", rows(&d0));
    let chat_before = d0.chat.len();
    let r = set_local(&s, &room, 1, &t1, vec![lp("Oyuncu 2", "", None), lp("Ece", "", None)]);
    let ServerResponseExt::RoomState { room: d, .. } = r else { panic!() };
    assert_eq!(
        rows(&d),
        vec![
            (0, None, "Ali".into(), true, true),
            (1, None, "Veli".into(), true, false),
            (2, Some(1), "Oyuncu 2".into(), true, false),
            (3, Some(1), "Ece".into(), true, false),
        ]
    );
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert_eq!(rows(&d0), rows(&d), "the host sees the same rows, ready marks kept");
    assert_eq!(d0.chat.len(), chat_before + 1, "{:?}", d0.chat);
    assert!(d0.chat.last().is_some_and(|c| c.contains("ile ayni cihazdan: Oyuncu 2, Ece.")), "{:?}", d0.chat);
}

#[test]
fn caps_host_promotion_and_party_off() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    // 2 real + 7 virtual > 8
    let seven: Vec<LocalPlayerSpec> = (0..7).map(|i| lp(&format!("P{}", i), "", None)).collect();
    assert_eq!(error_of(set_local(&s, &room, 1, &t1, seven)), ERR_NO_ROOM);
    let six: Vec<LocalPlayerSpec> = (0..6).map(|i| lp(&format!("P{}", i), "", None)).collect();
    let ServerResponseExt::RoomState { room: d, .. } = set_local(&s, &room, 1, &t1, six) else { panic!() };
    assert_eq!(d.players.len(), 8);
    // the room is full for a real joiner too
    let r = req(&s, &ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Dokuz".into(), client_ip_override: None, client_build: None, net_proto: None }).1;
    assert_eq!(error_of(r), "Bu oda dolu (8/8)!");
    // the host leaves: the owner becomes host, never a virtual slot
    req(&s, &ClientRequest::LeaveRoom { room_id: room.clone(), slot: 0, player_token: Some(t0) });
    let (d, _) = poll(&s, &room, 1, &t1);
    let hosts: Vec<u8> = d.players.iter().filter(|p| p.p.is_host).map(|p| p.p.slot).collect();
    assert_eq!(hosts, vec![1]);
    assert!(d.players.iter().filter(|p| p.owner_slot.is_some()).all(|p| !p.p.is_host));
    // party off: refused, and no response has a V22 field
    let off = server(mode::LAN, false, |_| {});
    let (room, t0) = create(&off, "Ali");
    assert_eq!(error_of(set_local(&off, &room, 0, &t0, vec![lp("A", "A", None)])), ERR_PARTY_OFF);
    let (line, _) = req(&off, &ClientRequest::ListRooms);
    assert!(!line.contains("features"), "{}", line);
    let plain = off.lobby.lock().unwrap().handle(ClientRequest::ListRooms, "127.0.0.1".parse().unwrap());
    assert_eq!(line, serde_json::to_string(&plain).unwrap(), "byte-identical to ServerResponse");
}

#[test]
fn dedicated_per_ip_cap_counts_virtual_players() {
    let s = server(mode::DEDICATED, true, |c| c.max_players_per_ip = 4);
    let (room, t0) = create(&s, "Ali");
    // 1 seated + 4 virtual > 4 from this address
    let four: Vec<LocalPlayerSpec> = (0..4).map(|i| lp(&format!("P{}", i), "", None)).collect();
    assert_eq!(error_of(set_local(&s, &room, 0, &t0, four)), "Bu baglantidan cok fazla oyuncu var.");
    let three: Vec<LocalPlayerSpec> = (0..3).map(|i| lp(&format!("P{}", i), "", None)).collect();
    let ServerResponseExt::RoomState { room: d, .. } = set_local(&s, &room, 0, &t0, three.clone()) else { panic!() };
    assert_eq!(d.players.len(), 4);
    // the same three again is not more
    assert!(matches!(set_local(&s, &room, 0, &t0, three), ServerResponseExt::RoomState { .. }));
    // a fifth seat from this address is refused
    let r = req(&s, &ClientRequest::JoinRoom { room_id: room, player_name: "B".into(), client_ip_override: None, client_build: None, net_proto: None }).1;
    assert_eq!(error_of(r), "Bu baglantidan cok fazla oyuncu var.");
}

/// The exact JSON of the V22 lines (the C++ app's test_lobby_compat.cpp
/// re-emits these byte for byte).
#[test]
fn golden_json_lines_for_the_cpp_app() {
    let r = ClientRequest::SetLocalPlayers {
        room_id: "ODA-001".into(),
        slot: 1,
        player_token: Some("t".into()),
        players: vec![lp("Ayşe", "Ayse", Some(3)), lp("Can", "Can", None)],
    };
    assert_eq!(
        serde_json::to_string(&r).unwrap(),
        r#"{"SetLocalPlayers":{"room_id":"ODA-001","slot":1,"player_token":"t","players":[{"name":"Ayşe","game_name":"Ayse","color":3},{"name":"Can","game_name":"Can"}]}}"#
    );
    let r = ClientRequest::SetLocalPlayers { room_id: "ODA-001".into(), slot: 0, player_token: None, players: vec![] };
    assert_eq!(serde_json::to_string(&r).unwrap(), r#"{"SetLocalPlayers":{"room_id":"ODA-001","slot":0,"players":[]}}"#);
    let p = |slot: u8, owner: Option<u8>| LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: format!("P{}", slot),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: true,
            is_host: slot == 0,
            net_state: Some("connected".into()),
            rtt_ms: Some(12),
        },
        owner_slot: owner,
        caps: None,
        aid: None,
        slow: None, gone_why: None,
    };
    let resp = ServerResponseExt::RoomState {
        room: RoomDetailExt {
            room_id: "ODA-001".into(),
            room_name: "Parti".into(),
            max_players: 8,
            in_game: true,
            players: vec![p(0, None), p(1, Some(0))],
            chat: vec![],
            match_: None,
            lcap: None,
            bets: None,
            spectators: None,
            spectator_count: None, departed: None, takers: None,
            voice_key: None,
            join_code: None,
            owner_ops: None,
            stats: None, cast_ok: None, cast: None, left_out: None,
        },
        launch: Some(LaunchInstructionExt {
            l: LaunchInstruction {
                room_id: "ODA-001".into(),
                assigned_slot: 0,
                player_name: "P0".into(),
                host_ip: String::new(),
                host_udp_port: 26710,
                peers_csv: String::new(),
                net_mode: Some("wm".into()),
                relay_addr: None,
                ticket: Some("b2t1.x.y".into()),
                role: Some("parent".into()),
                host_slot: Some(0),
            },
            party: Some(vec![PartySlot { slot: 1, name: "P1".into() }]),
            rejoin: None,
        }),
    };
    assert_eq!(
        serde_json::to_string(&resp).unwrap(),
        r#"{"RoomState":{"room":{"room_id":"ODA-001","room_name":"Parti","max_players":8,"in_game":true,"players":[{"slot":0,"name":"P0","ip":"","game_udp_port":26710,"ready":true,"is_host":true,"net_state":"connected","rtt_ms":12},{"slot":1,"name":"P1","ip":"","game_udp_port":26711,"ready":true,"is_host":false,"net_state":"connected","rtt_ms":12,"owner_slot":0}],"chat":[]},"launch":{"room_id":"ODA-001","assigned_slot":0,"player_name":"P0","host_ip":"","host_udp_port":26710,"peers_csv":"","net_mode":"wm","ticket":"b2t1.x.y","role":"parent","host_slot":0,"party":[{"slot":1,"name":"P1"}]}}}"#
    );
    let list = ServerResponseExt::RoomList { latest: None,
        rooms: vec![RoomSummaryExt {
            s: RoomSummary {
                room_id: "ODA-001".into(),
                room_name: "Parti".into(),
                host_name: "P0".into(),
                player_count: 2,
                max_players: 8,
                in_game: false,
                net_proto: Some(2),
                mode: Some("lan".into()),
            },
            features: Some(vec!["party".into()]),
            rehome_of: None,
            l_max: None,
            watch: None,
            spectators: None,
            spectators_max: None,
            match_age_s: None,
            com_seats: None, free_seats: None, private: None,
        }], cast_rooms: None,
    };
    let line = serde_json::to_string(&list).unwrap();
    assert_eq!(
        line,
        r#"{"RoomList":{"rooms":[{"room_id":"ODA-001","room_name":"Parti","host_name":"P0","player_count":2,"max_players":8,"in_game":false,"net_proto":2,"mode":"lan","features":["party"]}]}}"#
    );
    // both directions: an extended line parses back, and as the plain type
    let back: ServerResponseExt = serde_json::from_str(&line).unwrap();
    assert_eq!(back, list);
    let plain: ServerResponse = serde_json::from_str(&line).unwrap();
    let ext = ServerResponseExt::from(plain.clone());
    assert_eq!(serde_json::to_string(&ext).unwrap(), serde_json::to_string(&plain).unwrap(), "no extension: the same bytes");
    let v: Value = serde_json::from_str(&line).unwrap();
    assert!(v["RoomList"]["rooms"][0]["features"].is_array());
}

/// G-V1 (verifier, P1 x I5): on a dedicated server, with nothing but a
/// seated player's rights, the old tokens of two pruned joiners "left" the
/// virtual players that had taken their slots. The rows went, the party
/// list stayed, and the next SetLocalPlayers computed `rows - mine` below
/// zero: the lobby thread panicked holding the lobby lock, and every later
/// request answered "Sunucu kilit hatasi" while the process stayed up.
#[test]
fn g_v1_old_tokens_cannot_leave_virtual_slots_and_set_local_never_panics() {
    let s = server(mode::DEDICATED, true, |c| c.stale_secs = 1);
    let (room, t0) = create(&s, "Ali");
    let (s1, t1) = join(&s, &room, "Veli");
    let (s2, t2) = join(&s, &room, "Can");
    assert_eq!((s1, s2), (1, 2));
    // the two joiners stop polling and time out; the host stays
    wait_rows(&s, &room, &t0, &[0]);
    let two = || vec![lp("Ayşe", "Ayse", None), lp("Deniz", "Deniz", None)];
    let ServerResponseExt::RoomState { room: d, .. } = set_local(&s, &room, 0, &t0, two()) else { panic!() };
    assert_eq!(rows(&d).iter().map(|r| (r.0, r.1)).collect::<Vec<_>>(), vec![(0, None), (1, Some(0)), (2, Some(0))]);
    // the pruned joiners' tokens name the slots the virtual players took
    let l1 = raw(&s, &ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()) });
    let l2 = raw(&s, &ClientRequest::LeaveRoom { room_id: room.clone(), slot: 2, player_token: Some(t2.clone()) });
    // the same device list again (before the fix: the panic)
    let again = raw(&s, &ClientRequest::SetLocalPlayers { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), players: two() });
    let after = raw(&s, &ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) });
    assert!(
        !s.lobby.is_poisoned(),
        "lobby lock poisoned: leaves {} / {}, SetLocalPlayers answered {:?}, the next poll {:?}",
        l1,
        l2,
        again,
        after
    );
    for l in [&l1, &l2] {
        assert_eq!(l, r#"{"Error":{"message":"Yetkisiz istek."}}"#, "an old token left a virtual slot");
    }
    let ServerResponseExt::RoomState { room: d, .. } = serde_json::from_str(&again).unwrap() else { panic!("{}", again) };
    assert_consistent(&d);
    assert_eq!(rows(&d).iter().map(|r| (r.0, r.1)).collect::<Vec<_>>(), vec![(0, None), (1, Some(0)), (2, Some(0))]);
    let ServerResponseExt::RoomState { room: d, .. } = serde_json::from_str(&after).unwrap() else { panic!("{}", after) };
    assert_consistent(&d);
    assert_eq!(d.players.len(), 3);
}

/// G-V1 on a LAN: requests without a token are accepted there, so they must
/// not reach a virtual slot either (the same underflow without any timing).
#[test]
fn g_v1_lan_tokenless_requests_cannot_act_for_virtual_slots() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    let three = || vec![lp("A", "A", None), lp("B", "B", None), lp("C", "C", None)];
    let ServerResponseExt::RoomState { room: d, .. } = set_local(&s, &room, 1, &t1, three()) else { panic!() };
    assert_eq!(d.players.iter().map(|p| p.p.slot).collect::<Vec<_>>(), vec![0, 1, 2, 3, 4]);
    let mut got = Vec::new();
    for v in [2u8, 3, 4] {
        got.push((format!("LAN, no token, slot {}", v), act_for(&s, &room, v, None)));
        // nor with the owner's own token
        got.push((format!("LAN, owner token, slot {}", v), act_for(&s, &room, v, Some(&t1))));
    }
    // the same device list again (before the fix: the panic)
    let again = raw(&s, &ClientRequest::SetLocalPlayers { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()), players: three() });
    assert!(!s.lobby.is_poisoned(), "lobby lock poisoned; SetLocalPlayers answered {:?}", again);
    for (what, g) in got {
        assert_unauthorized(&what, g);
    }
    let (d, _) = poll(&s, &room, 0, &t0);
    assert_consistent(&d);
    assert_eq!(
        rows(&d).iter().map(|r| (r.0, r.1, r.2.clone())).collect::<Vec<_>>(),
        vec![(0, None, "Ali".into()), (1, None, "Veli".into()), (2, Some(1), "A".into()), (3, Some(1), "B".into()), (4, Some(1), "C".into())]
    );
    assert!(!d.chat.iter().any(|c| c.contains("sahte")), "a refused chat line got in: {:?}", d.chat);
}

/// G-V2: the token of a pruned real player is dropped (party server) and
/// never acts for the virtual player that later takes its slot.
#[test]
fn g_v2_old_token_cannot_act_for_the_virtual_player_in_its_slot() {
    let s = server(mode::DEDICATED, true, |c| c.stale_secs = 1);
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    wait_rows(&s, &room, &t0, &[0]);
    // pruned: its token names no seat any more (asserted at the end)
    let pruned = req(&s, &ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()) }).1;
    let ServerResponseExt::RoomState { room: d, .. } = set_local(&s, &room, 0, &t0, vec![lp("Ayşe", "Ayse", None)]) else { panic!() };
    assert_eq!(rows(&d).iter().map(|r| (r.0, r.1)).collect::<Vec<_>>(), vec![(0, None), (1, Some(0))]);
    assert_unauthorized("old token", act_for(&s, &room, 1, Some(&t1)));
    let (d, _) = poll(&s, &room, 0, &t0);
    assert_consistent(&d);
    assert_eq!(
        rows(&d),
        vec![(0, None, "Ali".into(), true, true), (1, Some(0), "Ayşe".into(), true, false)],
        "the virtual player is unchanged (ready mirrored from the host)"
    );
    assert!(!d.chat.iter().any(|c| c.contains("sahte")), "a refused chat line got in: {:?}", d.chat);
    assert_eq!(error_of(pruned), "Yetkisiz istek.", "a party server drops a pruned player's token");
}

/// G-V2: a real joiner never lands in a virtual slot (so it is never
/// treated as virtual: it gets a ticket and keeps its seat), and a later
/// SetLocalPlayers never duplicates a slot row or takes a real seat.
#[test]
fn g_v2_real_joiner_never_becomes_virtual_and_no_duplicate_rows() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    let ServerResponseExt::RoomState { .. } = set_local(&s, &room, 1, &t1, vec![lp("A", "A", None), lp("B", "B", None)]) else { panic!() };
    // the leftover-slot attempt (before the fix this removed row 2 only)
    let _ = leave(&s, &room, 2, None);
    // a real joiner
    let (s4, t4) = match req(&s, &ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Deniz".into(), client_ip_override: None, client_build: None, net_proto: Some(2) }).1 {
        ServerResponseExt::JoinedRoom { assigned_slot, player_token, room: d } => {
            assert_consistent(&d);
            let me = d.players.iter().find(|p| p.p.slot == assigned_slot).unwrap();
            assert_eq!(me.owner_slot, None, "the real joiner is treated as virtual: {:?}", rows(&d));
            (assigned_slot, player_token.unwrap())
        }
        o => panic!("{:?}", o),
    };
    assert_eq!(s4, 4, "the joiner took a virtual slot");
    // the device grows to three: the joiner's seat stays real, no slot twice
    let ServerResponseExt::RoomState { room: d, .. } =
        set_local(&s, &room, 1, &t1, vec![lp("A", "A", None), lp("B", "B", None), lp("C", "C", None)])
    else {
        panic!()
    };
    assert_consistent(&d);
    assert_eq!(
        rows(&d).iter().map(|r| (r.0, r.1, r.2.clone())).collect::<Vec<_>>(),
        vec![
            (0, None, "Ali".into()),
            (1, None, "Veli".into()),
            (2, Some(1), "A".into()),
            (3, Some(1), "B".into()),
            (4, None, "Deniz".into()),
            (5, Some(1), "C".into()),
        ]
    );
    // the joiner still acts for its own seat
    let (d4, _) = poll(&s, &room, s4, &t4);
    assert_consistent(&d4);
    // StartGame: the joiner is a member with a ticket; 2, 3, 5 are virtual
    let r = req(&s, &ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }).1;
    assert!(matches!(r, ServerResponseExt::RoomState { launch: Some(_), .. }), "{:?}", r);
    match s.got.recv_timeout(std::time::Duration::from_secs(2)).unwrap() {
        Got::Open { members } => assert_eq!(members, vec![(0, role::PARENT), (1, role::CHILD), (4, role::CHILD)]),
        o => panic!("{:?}", o),
    }
    match s.got.recv_timeout(std::time::Duration::from_secs(2)).unwrap() {
        Got::Virtuals { slots, .. } => assert_eq!(slots.iter().map(|v| (v.0, v.1)).collect::<Vec<_>>(), vec![(2, 1), (3, 1), (5, 1)]),
        o => panic!("{:?}", o),
    }
}

/// G-V2: the duplicate-row sequence on its own (a virtual row removed by
/// a leave, then a longer list: the leftover slot was handed out twice).
#[test]
fn g_v2_set_local_players_never_duplicates_a_slot_row() {
    let s = server(mode::LAN, true, |_| {});
    let (room, t0) = create(&s, "Ali");
    let (_, t1) = join(&s, &room, "Veli");
    let ServerResponseExt::RoomState { .. } = set_local(&s, &room, 1, &t1, vec![lp("A", "A", None), lp("B", "B", None)]) else { panic!() };
    let _ = leave(&s, &room, 2, None);
    let r = set_local(&s, &room, 1, &t1, vec![lp("A", "A", None), lp("B", "B", None), lp("C", "C", None)]);
    let ServerResponseExt::RoomState { room: d, .. } = r else { panic!("{:?}", r) };
    assert_consistent(&d);
    assert_eq!(d.players.iter().map(|p| p.p.slot).collect::<Vec<_>>(), vec![0, 1, 2, 3, 4]);
    let (d0, _) = poll(&s, &room, 0, &t0);
    assert_consistent(&d0);
    let (line, list) = req(&s, &ClientRequest::ListRooms);
    let ServerResponseExt::RoomList { rooms, .. } = list else { panic!("{}", line) };
    assert_eq!(rooms[0].s.player_count, 5);
}
