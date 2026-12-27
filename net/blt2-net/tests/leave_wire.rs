//! 3.5 VI-1: "X odadan çıktı" (a deliberate leave) told apart from "X koptu" (a lost connection).
//!
//! Wire (all additive, nothing is sent while there is nothing to say):
//! - `LobbyPlayerExt.gone_why` = "left" for a player whose relay state is "gone" because its relay session ended with its own BYE;
//! - `RoomDetailExt.departed` = the newest (<= 4) departures `{n, name, why}`, why = "left" (LeaveRoom) | "lost" (pruned);
//! - the lobby's `[Sistem]` chat lines for a host statue / a lost parent say "odadan ayrildi" for a clean leave.
//! Compatibility: an older reader ignores both fields (checked with the plain types and with the launcher's own protocol.rs
//! in `lobby_compat.rs`); an app on a server that sends neither sees nothing new and keeps "koptu".
//! tests/golden/lobby_leave.txt is shared with app20/tests/app_tests/test_leave_wire.cpp (parsed and re-emitted byte for byte).

use std::net::IpAddr;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::server::RelayCmd;
use serde_json::Value;

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

fn lobby_cfg(cfg: LobbyConfig) -> Lobby {
    let seen: Arc<Mutex<Vec<u8>>> = Arc::new(Mutex::new(Vec::new()));
    let _ = seen;
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                let _ = reply.send(7);
            }
        }
    });
    Lobby::new(cfg, Some(tx))
}

fn lobby(hostmig: bool) -> Lobby {
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.hostmig = hostmig;
    lobby_cfg(c)
}

fn desktop() -> SeatCaps {
    SeatCaps { parent: true, lan_server: true, lan_port: Some(26790), hostmig: true }
}

fn create(l: &mut Lobby, name: &str, caps: Option<SeatCaps>) -> (String, String) {
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        RequestExt { caps, ..Default::default() },
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, room: &str, name: &str, caps: Option<SeatCaps>) -> (u8, String) {
    let r = l.handle_ext(
        ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        RequestExt { caps, ..Default::default() },
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => (assigned_slot, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> Value {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn start(l: &mut Lobby, room: &str, slot: u8, tok: &str) {
    let r = l.handle(ClientRequest::StartGame { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
}

fn leave(l: &mut Lobby, room: &str, slot: u8, tok: &str) {
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    assert!(matches!(r, ServerResponse::LeftRoom), "{:?}", r);
}

fn why(v: &Value, slot: u64) -> Option<String> {
    v["RoomState"]["room"]["players"].as_array().unwrap().iter().find(|p| p["slot"] == slot).unwrap().get("gone_why").map(|x| x.as_str().unwrap().to_string())
}

fn chat(v: &Value) -> Vec<String> {
    v["RoomState"]["room"]["chat"].as_array().unwrap().iter().map(|x| x.as_str().unwrap().to_string()).collect()
}

fn state(room: u32, slot: u8, s: &'static str) -> RelayEvent {
    RelayEvent::MemberState { room, slot, state: s, rtt_ms: 5 }
}

#[test]
fn a_clean_leave_and_a_lost_connection_are_told_apart_in_a_match() {
    let mut l = lobby(false);
    let (r, t0) = create(&mut l, "Ali", None);
    let (s1, _t1) = join(&mut l, &r, "Veli", None);
    let (s2, _t2) = join(&mut l, &r, "Can", None);
    start(&mut l, &r, 0, &t0);
    for s in [0, s1, s2] {
        l.on_relay_event(&state(7, s, "connected"));
    }
    // Veli leaves on purpose, Can's link dies
    l.on_relay_event(&RelayEvent::MemberLeft { room: 7, slot: s1 });
    l.on_relay_event(&state(7, s1, "gone"));
    l.on_relay_event(&state(7, s2, "gone"));
    let v = poll(&mut l, &r, 0, &t0);
    assert_eq!(why(&v, s1 as u64).as_deref(), Some("left"));
    assert_eq!(why(&v, s2 as u64), None, "a timeout says nothing: the app keeps 'koptu'");
    assert_eq!(why(&v, 0), None);
    // the player is back (a rejoin): no leave to report any more
    l.on_relay_event(&state(7, s1, "connected"));
    let v = poll(&mut l, &r, 0, &t0);
    assert_eq!(why(&v, s1 as u64), None);
    // a leave while the state is not "gone" yet is not shown; gone later without a leave is a drop
    l.on_relay_event(&state(7, s1, "gone"));
    assert_eq!(why(&poll(&mut l, &r, 0, &t0), s1 as u64), None);
    // the match ends: everything is cleared
    l.on_relay_event(&RelayEvent::MemberLeft { room: 7, slot: s2 });
    l.on_relay_event(&state(7, s2, "gone"));
    assert_eq!(why(&poll(&mut l, &r, 0, &t0), s2 as u64).as_deref(), Some("left"));
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    let v = poll(&mut l, &r, 0, &t0);
    assert!(!v.to_string().contains("gone_why"), "{}", v);
    // events of another relay room do nothing
    l.on_relay_event(&RelayEvent::MemberLeft { room: 99, slot: 0 });
    assert!(!poll(&mut l, &r, 0, &t0).to_string().contains("gone_why"));
}

#[test]
fn a_local_player_follows_its_owner() {
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.party = true;
    let mut l = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", None);
    let (s1, t1) = join(&mut l, &r, "Veli", None);
    let resp = l.handle(
        ClientRequest::SetLocalPlayers {
            room_id: r.clone(),
            slot: s1,
            player_token: Some(t1.clone()),
            players: vec![LocalPlayerSpec { name: "Kardes".into(), game_name: String::new(), color: None }],
        },
        ip(),
    );
    assert!(matches!(resp, ServerResponse::RoomState { .. }), "{:?}", resp);
    start(&mut l, &r, 0, &t0);
    l.on_relay_event(&state(7, 0, "connected"));
    l.on_relay_event(&state(7, s1, "connected"));
    l.on_relay_event(&RelayEvent::MemberLeft { room: 7, slot: s1 });
    l.on_relay_event(&state(7, s1, "gone"));
    let v = poll(&mut l, &r, 0, &t0);
    let virt = v["RoomState"]["room"]["players"].as_array().unwrap().iter().find(|p| p["owner_slot"] == s1).unwrap().clone();
    assert_eq!(virt["net_state"], "gone");
    assert_eq!(virt["gone_why"], "left");
}

#[test]
fn host_statue_and_lost_parent_chat_lines_say_left_for_a_clean_leave() {
    let mut l = lobby(true);
    let (r, t0) = create(&mut l, "Ali", Some(desktop()));
    let (s1, t1) = join(&mut l, &r, "Veli", Some(desktop()));
    let (s2, _t2) = join(&mut l, &r, "Can", Some(desktop()));
    start(&mut l, &r, 0, &t0);
    for s in [0, s1, s2] {
        l.on_relay_event(&state(7, s, "connected"));
    }
    // Ali (the parent) leaves on purpose: the relay makes a statue, the lobby words it
    l.on_relay_event(&RelayEvent::MemberLeft { room: 7, slot: 0 });
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    l.on_relay_event(&state(7, 0, "gone"));
    let v = poll(&mut l, &r, s1, &t1);
    let c = chat(&v);
    assert!(c.iter().any(|x| x == "[Sistem] Ali odadan ayrildi; mac suruyor."), "{:?}", c);
    assert!(!c.iter().any(|x| x.contains("koptu")), "{:?}", c);
    assert_eq!(why(&v, 0).as_deref(), Some("left"));
    // Veli's link just dies (no MemberLeft): the old sentence
    l.on_relay_event(&state(7, s1, "gone"));
    // the parent is then lost for good (host statue refused / ended)
    l.on_relay_event(&RelayEvent::ParentLost { room: 7, slot: 0 });
    let c = chat(&poll(&mut l, &r, s2, &_t2));
    assert!(c.iter().any(|x| x == "[Sistem] Host odadan ayrildi; mac bitti."), "{:?}", c);
    // a parent that is lost without a BYE keeps today's wording
    let mut l = lobby(true);
    let (r, t0) = create(&mut l, "Ali", Some(desktop()));
    let (s1, t1) = join(&mut l, &r, "Veli", Some(desktop()));
    start(&mut l, &r, 0, &t0);
    l.on_relay_event(&state(7, 0, "connected"));
    l.on_relay_event(&state(7, s1, "connected"));
    l.on_relay_event(&state(7, 0, "gone"));
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    l.on_relay_event(&RelayEvent::ParentLost { room: 7, slot: 0 });
    let c = chat(&poll(&mut l, &r, s1, &t1));
    assert!(c.iter().any(|x| x == "[Sistem] Ali koptu; mac suruyor."), "{:?}", c);
    assert!(c.iter().any(|x| x == "[Sistem] Host koptu; mac bitti."), "{:?}", c);
}

#[test]
fn the_room_lists_who_left_and_who_was_lost_newest_four() {
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.stale_secs = 2;
    let mut l = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", None);
    // nobody has left: the field is absent (byte-identical to a server before VI-1)
    assert!(poll(&mut l, &r, 0, &t0).get("RoomState").unwrap()["room"].get("departed").is_none());
    let mut slots = Vec::new();
    for k in 0..3 {
        let (s, tk) = join(&mut l, &r, &format!("Z{}", k), None);
        slots.push((s, tk));
    }
    leave(&mut l, &r, slots[0].0, &slots[0].1);
    let v = poll(&mut l, &r, 0, &t0);
    assert_eq!(v["RoomState"]["room"]["departed"], serde_json::json!([{"n": 1, "name": "Z0", "why": "left"}]));
    // Z1 stops polling: pruned ("lost"); Ali keeps polling
    std::thread::sleep(Duration::from_millis(1200));
    let _ = poll(&mut l, &r, 0, &t0);   // Ali is alive
    std::thread::sleep(Duration::from_millis(1200));
    let _ = poll(&mut l, &r, 0, &t0);
    l.tick();
    let v = poll(&mut l, &r, 0, &t0);
    let d = v["RoomState"]["room"]["departed"].as_array().unwrap().clone();
    assert_eq!(d.len(), 3, "{:?}", d);
    assert_eq!(d[0]["why"], "left");
    assert!(d[1]["why"] == "lost" && d[2]["why"] == "lost" && d[1]["n"] == 2 && d[2]["n"] == 3, "{:?}", d);
    // more than four: only the newest four stay, n keeps counting
    for k in 3..8 {
        let (s, tk) = join(&mut l, &r, &format!("Z{}", k), None);
        leave(&mut l, &r, s, &tk);
    }
    let d = poll(&mut l, &r, 0, &t0)["RoomState"]["room"]["departed"].as_array().unwrap().clone();
    assert_eq!(d.iter().map(|x| x["n"].as_u64().unwrap()).collect::<Vec<_>>(), vec![5, 6, 7, 8]);
}

fn golden_player(slot: u8, name: &str, state: Option<&str>, why: Option<&str>) -> LobbyPlayerExt {
    LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: name.into(),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: slot == 0,
            is_host: slot == 0,
            net_state: state.map(String::from),
            rtt_ms: state.map(|_| 20 + slot as u32),
        },
        owner_slot: None,
        caps: None,
        aid: Some(slot),
        slow: None,
        gone_why: why.map(String::from),
    }
}

fn golden_room(in_game: bool, players: Vec<LobbyPlayerExt>, departed: Option<Vec<Departed>>) -> RoomDetailExt {
    RoomDetailExt {
        room_id: "ODA-007".into(),
        room_name: "Cuma Aksami".into(),
        max_players: 8,
        in_game,
        players,
        chat: vec!["[Sistem] Veli odadan ayrildi.".into()],
        match_: None,
        lcap: None,
        bets: None,
        spectators: None,
        spectator_count: None,
        departed,
        takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None,
        cast_ok: None,
        cast: None,
        left_out: None,
    }
}

/// tests/golden/lobby_leave.txt: what the server writes (serde), read by the C++ app (parsed, re-emitted byte for byte).
#[test]
fn leave_lines_for_the_cpp_app() {
    let dep = |n: u32, name: &str, why: &str| Departed { n, name: name.into(), why: why.into() };
    let resps = vec![
        // a match: Veli left on purpose, Can lost the connection (no reason), Ayse still plays
        ServerResponseExt::RoomState {
            room: golden_room(
                true,
                vec![
                    golden_player(0, "Ali", Some("connected"), None),
                    golden_player(1, "Veli", Some("gone"), Some("left")),
                    golden_player(2, "Can", Some("gone"), None),
                    golden_player(3, "Ayşe", Some("stalled"), None),
                ],
                None,
            ),
            launch: None,
        },
        // the lobby afterwards: two departures listed, oldest first
        ServerResponseExt::RoomState {
            room: golden_room(false, vec![golden_player(0, "Ali", None, None), golden_player(3, "Ayşe", None, None)], Some(vec![dep(1, "Veli", "left"), dep(2, "Can", "lost")])),
            launch: None,
        },
        // a server before VI-1: neither field
        ServerResponseExt::RoomState { room: golden_room(true, vec![golden_player(0, "Ali", Some("connected"), None), golden_player(1, "Veli", Some("gone"), None)], None), launch: None },
        ServerResponseExt::JoinedRoom {
            assigned_slot: 1,
            room: golden_room(false, vec![golden_player(0, "Ali", None, None), golden_player(1, "Gül", None, None)], Some(vec![dep(7, "Veli", "left")])),
            player_token: Some("abcd".into()),
        },
    ];
    let mut lines = Vec::new();
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        // the plain (pre-VI-1) types still read it: serde ignores the fields it does not know
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_leave.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}

#[test]
fn old_readers_ignore_the_new_fields() {
    let line = r#"{"slot":1,"name":"Veli","ip":"","game_udp_port":26711,"ready":false,"is_host":false,"net_state":"gone","rtt_ms":21,"aid":1,"gone_why":"left"}"#;
    let p: LobbyPlayer = serde_json::from_str(line).unwrap();
    assert_eq!((p.slot, p.net_state.as_deref()), (1, Some("gone")));
    let x: LobbyPlayerExt = serde_json::from_str(line).unwrap();
    assert_eq!(x.gone_why.as_deref(), Some("left"));
    assert_eq!(serde_json::to_string(&x).unwrap(), line);
    // and a line without the field reads as "no reason" (today's koptu)
    let old = line.replace(r#","gone_why":"left""#, "");
    let y: LobbyPlayerExt = serde_json::from_str(&old).unwrap();
    assert_eq!(y.gone_why, None);
}
