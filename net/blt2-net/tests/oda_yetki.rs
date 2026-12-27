//! 3.5 ODA-YETKI (rulings 213 and 214; `src/lobby_owner.rs`): the owner of a dedicated-server room closes the room
//! (`CloseRoom`) or hands it to another seat (`TransferHost`). Only the current owner may (a security check: every other
//! sender is refused); the target must be a present real seat of the room; outside a match only. With the feature off, and
//! on a LAN server, the server answers both requests exactly as an unknown request, and every other line is byte for byte
//! the one before.

use std::net::{IpAddr, SocketAddr, TcpListener};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use blt2_net::evlog::LobbyLog;
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::server::RelayCmd;

fn ip(n: u8) -> IpAddr {
    format!("198.51.100.{}", n).parse().unwrap()
}

type Closed = Arc<Mutex<Vec<u32>>>;

fn cfg(m: u8, on: bool, hostmig: bool) -> LobbyConfig {
    let mut c = LobbyConfig::new(m, "10.0.0.1".into());
    c.hostmig = hostmig;
    c.owner_ops = on;
    c
}

fn lobby_cfg(c: LobbyConfig) -> (Lobby, Closed) {
    let closed: Closed = Arc::new(Mutex::new(Vec::new()));
    let cl = closed.clone();
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    thread::spawn(move || {
        for cmd in rx {
            match cmd {
                RelayCmd::OpenRoom { reply, .. } => {
                    let _ = reply.send(9);
                }
                RelayCmd::CloseRoom(id) => cl.lock().unwrap().push(id),
                _ => {}
            }
        }
    });
    let mut l = Lobby::new(c, Some(tx));
    l.evlog = LobbyLog::enabled();
    (l, closed)
}

fn caps(parent: bool) -> SeatCaps {
    SeatCaps { parent, lan_server: false, lan_port: None, hostmig: true }
}

fn ext(hostmig: bool, parent: bool) -> RequestExt {
    RequestExt { caps: hostmig.then(|| caps(parent)), ..Default::default() }
}

fn create(l: &mut Lobby, name: &str, peer: IpAddr, hostmig: bool) -> (String, String) {
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext(hostmig, true),
        peer,
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join_caps(l: &mut Lobby, room: &str, name: &str, peer: IpAddr, e: RequestExt) -> (u8, String) {
    let r = l.handle_ext(
        ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        e,
        peer,
    );
    match r {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => (assigned_slot, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, room: &str, name: &str, peer: IpAddr, hostmig: bool) -> (u8, String) {
    join_caps(l, room, name, peer, ext(hostmig, true))
}

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer)
}

fn close(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::CloseRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer)
}

fn transfer(l: &mut Lobby, room: &str, slot: u8, tok: &str, target: u8, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::TransferHost { room_id: room.into(), slot, player_token: Some(tok.into()), target }, peer)
}

fn start(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::StartGame { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer)
}

fn kick(l: &mut Lobby, room: &str, slot: u8, tok: &str, target: u8, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::KickPlayer { room_id: room.into(), slot, player_token: Some(tok.into()), target }, peer)
}

fn rooms(l: &mut Lobby) -> usize {
    match l.handle(ClientRequest::ListRooms, ip(250)) {
        ServerResponse::RoomList { rooms } => rooms.len(),
        o => panic!("{:?}", o),
    }
}

fn owner_of(r: &ServerResponse) -> Option<u8> {
    match r {
        ServerResponse::RoomState { room, .. } => room.players.iter().find(|p| p.is_host).map(|p| p.slot),
        o => panic!("{:?}", o),
    }
}

fn err_of(r: &ServerResponse) -> String {
    match r {
        ServerResponse::Error { message } => message.clone(),
        o => panic!("expected an error, got {:?}", o),
    }
}

fn is_closed_answer(r: &ServerResponse) -> bool {
    matches!(r, ServerResponse::Error { message } if message == "Oda bulunamadi.")
}

fn wait_closed(c: &Closed, n: usize) -> Vec<u32> {
    for _ in 0..100 {
        if c.lock().unwrap().len() >= n {
            break;
        }
        thread::sleep(Duration::from_millis(10));
    }
    c.lock().unwrap().clone()
}

fn ev_lines(l: &mut Lobby) -> Vec<String> {
    l.evlog.take().0.iter().map(|e| e.line("t")).collect()
}

const NOT_HOST_CLOSE: &str = "Sadece oda sahibi odayi kapatabilir!";
const NOT_HOST_TRANSFER: &str = "Sadece oda sahibi sahipligi devredebilir!";
const BAD_TARGET: &str = "Sahiplik bu oyuncuya verilemez.";

#[test]
fn the_owner_closes_the_room_every_member_gets_the_closed_answer_and_the_list_is_empty() {
    for hostmig in [false, true] {
        let (mut l, closed) = lobby_cfg(cfg(mode::DEDICATED, true, hostmig));
        let (r, t0) = create(&mut l, "Ali", ip(1), hostmig);
        let (s1, t1) = join(&mut l, &r, "Veli", ip(2), hostmig);
        let (s2, t2) = join(&mut l, &r, "Can", ip(3), hostmig);
        assert_eq!(rooms(&mut l), 1);
        let _ = ev_lines(&mut l);
        assert!(matches!(close(&mut l, &r, 0, &t0, ip(1)), ServerResponse::LeftRoom));
        assert_eq!(rooms(&mut l), 0, "hostmig={hostmig}");
        assert!(is_closed_answer(&poll(&mut l, &r, s1, &t1, ip(2))));
        assert!(is_closed_answer(&poll(&mut l, &r, s2, &t2, ip(3))));
        assert!(is_closed_answer(&poll(&mut l, &r, 0, &t0, ip(1))));
        assert!(closed.lock().unwrap().is_empty(), "no relay room in the lobby");
        // the event log: one room_close with why owner_closed, no player names
        let ev = ev_lines(&mut l);
        let rc: Vec<&String> = ev.iter().filter(|e| e.contains("\"room_close\"")).collect();
        assert_eq!(rc.len(), 1, "{ev:?}");
        assert!(rc[0].contains("\"why\":\"owner_closed\""), "{}", rc[0]);
        assert!(ev.iter().all(|e| !e.contains("Ali") && !e.contains("Veli") && !e.contains("Can")), "{ev:?}");
    }
}

#[test]
fn the_owner_closes_the_room_during_a_match_the_relay_room_closes() {
    let (mut l, closed) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    let (s2, t2) = join(&mut l, &r, "Can", ip(3), true);
    assert!(matches!(start(&mut l, &r, 0, &t0, ip(1)), ServerResponse::RoomState { .. }));
    assert!(matches!(close(&mut l, &r, 0, &t0, ip(1)), ServerResponse::LeftRoom));
    assert_eq!(wait_closed(&closed, 1), vec![9], "the relay room is closed: its sessions get BYE ROOM_CLOSED");
    assert_eq!(rooms(&mut l), 0);
    assert!(is_closed_answer(&poll(&mut l, &r, s1, &t1, ip(2))));
    assert!(is_closed_answer(&poll(&mut l, &r, s2, &t2, ip(3))));
}

#[test]
fn a_non_owner_cannot_close_or_transfer() {
    let (mut l, closed) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    let (s2, t2) = join(&mut l, &r, "Can", ip(3), true);
    let _ = ev_lines(&mut l);
    // a member with its own token
    assert_eq!(err_of(&close(&mut l, &r, s1, &t1, ip(2))), NOT_HOST_CLOSE);
    assert_eq!(err_of(&transfer(&mut l, &r, s1, &t1, s1, ip(2))), NOT_HOST_TRANSFER);
    assert_eq!(err_of(&transfer(&mut l, &r, s1, &t1, s2, ip(2))), NOT_HOST_TRANSFER);
    // a member that names the owner's slot with its own token, a forged token, no token
    assert_eq!(err_of(&close(&mut l, &r, 0, &t1, ip(2))), "Yetkisiz istek.");
    assert_eq!(err_of(&transfer(&mut l, &r, 0, &t2, s2, ip(3))), "Yetkisiz istek.");
    assert_eq!(err_of(&close(&mut l, &r, 0, &"0".repeat(32), ip(9))), "Yetkisiz istek.");
    let r0 = l.handle(ClientRequest::CloseRoom { room_id: r.clone(), slot: 0, player_token: None }, ip(9));
    assert_eq!(err_of(&r0), "Yetkisiz istek.");
    let r0 = l.handle(ClientRequest::TransferHost { room_id: r.clone(), slot: 0, player_token: None, target: s1 }, ip(9));
    assert_eq!(err_of(&r0), "Yetkisiz istek.");
    // an unknown room
    assert_eq!(err_of(&close(&mut l, "ODA-999", 0, &t0, ip(1))), "Oda bulunamadi.");
    // nothing changed: the room is listed, Ali still owns it
    assert_eq!(rooms(&mut l), 1);
    assert_eq!(owner_of(&poll(&mut l, &r, s2, &t2, ip(3))), Some(0));
    assert!(closed.lock().unwrap().is_empty());
    let ev = ev_lines(&mut l);
    assert!(ev.iter().any(|e| e.contains("\"reject\"") && e.contains("\"not_host\"") && e.contains("\"close\"")), "{ev:?}");
    assert!(ev.iter().any(|e| e.contains("\"reject\"") && e.contains("\"not_host\"") && e.contains("\"transfer\"")), "{ev:?}");
    assert!(!ev.iter().any(|e| e.contains("\"host_change\"") || e.contains("\"room_close\"")), "{ev:?}");
    // a kicked seat's token is told KICKED, and cannot close the room either
    assert!(matches!(kick(&mut l, &r, 0, &t0, s1, ip(1)), ServerResponse::RoomState { .. }));
    assert_eq!(err_of(&close(&mut l, &r, s1, &t1, ip(2))), "Oda sahibi seni odadan cikardi.");
    assert_eq!(rooms(&mut l), 1);
}

#[test]
fn transfer_gives_every_owner_power_to_the_new_owner_and_none_to_the_old_one() {
    let (mut l, closed) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    let (s2, t2) = join(&mut l, &r, "Can", ip(3), true);
    let _ = ev_lines(&mut l);
    let a = transfer(&mut l, &r, 0, &t0, s1, ip(1));
    assert_eq!(owner_of(&a), Some(s1), "the sender's answer shows the new owner");
    match &a {
        ServerResponse::RoomState { room, .. } => assert!(room.chat.iter().any(|c| c == "[Sistem] Oda sahibi artik Veli.")),
        _ => unreachable!(),
    }
    assert_eq!(owner_of(&poll(&mut l, &r, s2, &t2, ip(3))), Some(s1));
    let ev = ev_lines(&mut l);
    let hc: Vec<&String> = ev.iter().filter(|e| e.contains("\"host_change\"")).collect();
    assert_eq!(hc.len(), 1, "{ev:?}");
    assert!(hc[0].contains("\"slot\":1") && hc[0].contains("\"from\":0") && hc[0].contains("\"why\":\"transfer\""), "{}", hc[0]);
    assert!(!hc[0].contains("Veli") && !hc[0].contains("Ali"));
    // the old owner: no power left
    assert_eq!(err_of(&close(&mut l, &r, 0, &t0, ip(1))), NOT_HOST_CLOSE);
    assert_eq!(err_of(&transfer(&mut l, &r, 0, &t0, s2, ip(1))), NOT_HOST_TRANSFER);
    assert_eq!(err_of(&kick(&mut l, &r, 0, &t0, s2, ip(1))), "Sadece oda sahibi oyuncu cikarabilir!");
    assert!(err_of(&start(&mut l, &r, 0, &t0, ip(1))).contains("Sadece oda sahibi"));
    let opt = l.handle(ClientRequest::SetRoomOptions { room_id: r.clone(), slot: 0, player_token: Some(t0.clone()), l_max: Some(3), cush: None, turbo: None }, ip(1));
    assert!(matches!(opt, ServerResponse::Error { .. }), "{opt:?}");
    // the new owner: transfer back, transfer again, kick, start, close
    assert_eq!(owner_of(&transfer(&mut l, &r, s1, &t1, 0, ip(2))), Some(0), "transfer back");
    assert_eq!(owner_of(&transfer(&mut l, &r, 0, &t0, s1, ip(1))), Some(s1));
    assert!(matches!(kick(&mut l, &r, s1, &t1, s2, ip(2)), ServerResponse::RoomState { .. }));
    let (s3, t3) = join(&mut l, &r, "Ece", ip(4), true);
    let st = start(&mut l, &r, s1, &t1, ip(2));
    match &st {
        ServerResponse::RoomState { launch: Some(li), .. } => assert_eq!(li.role.as_deref(), Some("parent"), "the new owner is the match parent"),
        o => panic!("{o:?}"),
    }
    match poll(&mut l, &r, 0, &t0, ip(1)) {
        ServerResponse::RoomState { launch: Some(li), .. } => assert_eq!(li.role.as_deref(), Some("child")),
        o => panic!("{o:?}"),
    }
    // during a match the owner may not hand the room on (lobby only), but may close it
    assert_eq!(err_of(&transfer(&mut l, &r, s1, &t1, 0, ip(2))), "Oyun suruyor; sahiplik oyundan sonra devredilir.");
    assert!(matches!(close(&mut l, &r, s1, &t1, ip(2)), ServerResponse::LeftRoom));
    assert_eq!(wait_closed(&closed, 1), vec![9]);
    assert!(is_closed_answer(&poll(&mut l, &r, 0, &t0, ip(1))));
    assert!(is_closed_answer(&poll(&mut l, &r, s3, &t3, ip(4))));
    assert_eq!(rooms(&mut l), 0);
}

#[test]
fn transfer_to_a_seat_that_cannot_own_is_refused() {
    let mut c = cfg(mode::DEDICATED, true, true);
    c.party = true;
    let (mut l, _) = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    // a seat whose device cannot be a match parent (a phone without internet hosting)
    let (s2, t2) = join_caps(&mut l, &r, "Can", ip(3), ext(true, false));
    // a party guest of Veli's device (a virtual player)
    let pr = l.handle(
        ClientRequest::SetLocalPlayers {
            room_id: r.clone(),
            slot: s1,
            player_token: Some(t1.clone()),
            players: vec![LocalPlayerSpec { name: "Misafir".into(), game_name: "Misafir".into(), color: None }],
        },
        ip(2),
    );
    let guest = match &pr {
        ServerResponse::RoomState { room, .. } => room.players.iter().map(|p| p.slot).find(|s| *s != 0 && *s != s1 && *s != s2).expect("guest"),
        o => panic!("{o:?}"),
    };
    for (target, why) in [(0u8, "itself"), (guest, "a party guest"), (s2, "no caps.parent"), (6, "an empty seat"), (8, "no such seat"), (255, "no such seat")] {
        assert_eq!(err_of(&transfer(&mut l, &r, 0, &t0, target, ip(1))), BAD_TARGET, "target {target}: {why}");
    }
    // a seat that left the room
    let (s3, t3) = join(&mut l, &r, "Ece", ip(4), true);
    let lr = l.handle(ClientRequest::LeaveRoom { room_id: r.clone(), slot: s3, player_token: Some(t3) }, ip(4));
    assert!(matches!(lr, ServerResponse::LeftRoom));
    assert_eq!(err_of(&transfer(&mut l, &r, 0, &t0, s3, ip(1))), BAD_TARGET, "a slot that left");
    // nothing changed
    assert_eq!(owner_of(&poll(&mut l, &r, s2, &t2, ip(3))), Some(0));
    // a room without host migration has no caps: the same seat kind may own it
    let (mut m, _) = lobby_cfg(cfg(mode::DEDICATED, true, false));
    let (r2, ta) = create(&mut m, "Ali", ip(1), false);
    let (sb, _) = join(&mut m, &r2, "Veli", ip(2), false);
    assert_eq!(owner_of(&transfer(&mut m, &r2, 0, &ta, sb, ip(1))), Some(sb));
}

#[test]
fn transfer_to_a_silent_seat_is_refused() {
    // a seat that has not polled within the host-absent window would be handed on again by host migration at once
    let mut c = cfg(mode::DEDICATED, true, true);
    c.host_absent_secs = 1;
    let (mut l, _) = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    thread::sleep(Duration::from_millis(1300));
    assert_eq!(err_of(&transfer(&mut l, &r, 0, &t0, s1, ip(1))), BAD_TARGET);
    assert!(matches!(poll(&mut l, &r, s1, &t1, ip(2)), ServerResponse::RoomState { .. }));
    assert_eq!(owner_of(&transfer(&mut l, &r, 0, &t0, s1, ip(1))), Some(s1), "present again");
}

#[test]
fn the_new_owner_leaving_after_a_transfer_is_host_migration_as_today() {
    let (mut l, _) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r, t0) = create(&mut l, "Ali", ip(1), true);
    let (s1, t1) = join(&mut l, &r, "Veli", ip(2), true);
    let (s2, t2) = join(&mut l, &r, "Can", ip(3), true);
    assert_eq!(owner_of(&transfer(&mut l, &r, 0, &t0, s2, ip(1))), Some(s2));
    let lr = l.handle(ClientRequest::LeaveRoom { room_id: r.clone(), slot: s2, player_token: Some(t2) }, ip(3));
    assert!(matches!(lr, ServerResponse::LeftRoom));
    // host migration picks the lowest present seat with caps.parent, as before ODA-YETKI
    assert_eq!(owner_of(&poll(&mut l, &r, s1, &t1, ip(2))), Some(0));
    assert_eq!(rooms(&mut l), 1);
    // and the old owner who handed the room on and then leaves: the room stays with the new owner
    let (mut m, _) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r2, ta) = create(&mut m, "Ali", ip(1), true);
    let (sb, tb) = join(&mut m, &r2, "Veli", ip(2), true);
    assert_eq!(owner_of(&transfer(&mut m, &r2, 0, &ta, sb, ip(1))), Some(sb));
    let lr = m.handle(ClientRequest::LeaveRoom { room_id: r2.clone(), slot: 0, player_token: Some(ta) }, ip(1));
    assert!(matches!(lr, ServerResponse::LeftRoom));
    assert_eq!(owner_of(&poll(&mut m, &r2, sb, &tb, ip(2))), Some(sb));
}

#[test]
fn a_private_rooms_code_goes_to_the_new_owner() {
    let (mut l, _) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let e = RequestExt { caps: Some(caps(true)), private: true, ..Default::default() };
    let jr = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        e,
        ip(1),
    );
    let mut x = l.extend(jr);
    let seat0 = Some((String::new(), 0u8, String::new()));
    l.extend_private(&mut x, &seat0);
    let (r, t0, code) = match x {
        ServerResponseExt::JoinedRoom { room, player_token: Some(t), .. } => (room.room_id, t, room.join_code.expect("code")),
        o => panic!("{o:?}"),
    };
    let e = RequestExt { caps: Some(caps(true)), code: Some(code.clone()), ..Default::default() };
    let (s1, t1) = join_caps(&mut l, &r, "Veli", ip(2), e);
    let a = transfer(&mut l, &r, 0, &t0, s1, ip(1));
    assert_eq!(owner_of(&a), Some(s1));
    let ask = |l: &mut Lobby, slot: u8, tok: &str, peer: IpAddr| -> Option<String> {
        let resp = poll(l, &r, slot, tok, peer);
        let mut x = l.extend(resp);
        l.extend_private(&mut x, &Some((r.clone(), slot, tok.to_string())));
        match x {
            ServerResponseExt::RoomState { room, .. } => room.join_code,
            o => panic!("{o:?}"),
        }
    };
    assert_eq!(ask(&mut l, s1, &t1, ip(2)), Some(code), "the new owner sees the code");
    assert_eq!(ask(&mut l, 0, &t0, ip(1)), None, "the old owner no longer does");
}

#[test]
fn owner_ops_is_advertised_only_by_a_dedicated_server_with_the_feature() {
    for (m, on, want) in [(mode::DEDICATED, true, true), (mode::DEDICATED, false, false), (mode::LAN, true, false), (mode::LAN, false, false)] {
        let (mut l, _) = lobby_cfg(cfg(m, on, true));
        let (r, t0) = create(&mut l, "Ali", ip(1), true);
        let list = l.handle(ClientRequest::ListRooms, ip(9));
        let x = l.extend(list);
        let j = serde_json::to_string(&x).unwrap();
        assert_eq!(j.contains("\"owner_ops\""), want, "mode {m} on {on}: {j}");
        let st = poll(&mut l, &r, 0, &t0, ip(1));
        let x = l.extend(st);
        let j = serde_json::to_string(&x).unwrap();
        assert_eq!(j.contains("\"owner_ops\":true"), want, "mode {m} on {on}: {j}");
        // without the feature the requests change nothing (the TCP path answers them as garbage: below)
        let c = close(&mut l, &r, 0, &t0, ip(1));
        assert_eq!(matches!(c, ServerResponse::LeftRoom), want, "{c:?}");
        if !want {
            assert_eq!(err_of(&c), "Gecersiz istek.");
            assert_eq!(rooms(&mut l), 1);
        }
    }
}

// ------------------------------------------------------------------ the wire (B2L/3 over TCP, as an app sees it)

fn spawn_lobby(c: LobbyConfig) -> SocketAddr {
    let lst = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = lst.local_addr().unwrap();
    let lobby = Arc::new(Mutex::new(Lobby::new(c, None)));
    let chan = lobby::channel_for(&lobby);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    thread::spawn(move || lobby::serve_with(lst, lobby, chan));
    addr
}

fn rt(addr: SocketAddr, line: &str) -> String {
    blt2_net::lobby_chan::line_roundtrip(addr, format!("{line}\n").as_bytes(), Duration::from_secs(3)).expect("answer").trim_end().to_string()
}

fn field(j: &str, path: &[&str]) -> serde_json::Value {
    let mut v: serde_json::Value = serde_json::from_str(j).unwrap();
    for p in path {
        v = v.get(*p).cloned().unwrap_or(serde_json::Value::Null);
    }
    v
}

/// One scripted session (create, join, poll, list, the two owner requests, an unknown request), every answer with the
/// variable parts (room id, tokens) kept as they are: two servers with the same feature setting answer the same shape.
fn session(addr: SocketAddr) -> Vec<String> {
    let mut out = Vec::new();
    let c = rt(addr, r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null,"net_proto":2}}"#);
    let room = field(&c, &["JoinedRoom", "room", "room_id"]).as_str().unwrap().to_string();
    let t0 = field(&c, &["JoinedRoom", "player_token"]).as_str().unwrap().to_string();
    out.push(c.replace(&t0, "T0"));
    let j = rt(addr, &format!(r#"{{"JoinRoom":{{"room_id":"{room}","player_name":"Veli","client_ip_override":null,"net_proto":2}}}}"#));
    let t1 = field(&j, &["JoinedRoom", "player_token"]).as_str().unwrap().to_string();
    out.push(j.replace(&t1, "T1").replace(&t0, "T0"));
    out.push(rt(addr, "\"ListRooms\""));
    out.push(rt(addr, &format!(r#"{{"PollRoom":{{"room_id":"{room}","slot":0,"player_token":"{t0}"}}}}"#)));
    out.push(rt(addr, &format!(r#"{{"TransferHost":{{"room_id":"{room}","slot":0,"player_token":"{t0}","target":1}}}}"#)));
    out.push(rt(addr, &format!(r#"{{"CloseRoom":{{"room_id":"{room}","slot":0,"player_token":"{t0}"}}}}"#)));
    out.push(rt(addr, &format!(r#"{{"CloseRoom":{{"room_id":"{room}","slot":1,"player_token":"{t1}"}}}}"#)));
    out.push(rt(addr, r#"{"NoSuchRequest":{"room_id":"x"}}"#));
    out.push(rt(addr, "\"ListRooms\""));
    out
}

#[test]
fn wire_feature_off_and_lan_answer_the_owner_requests_as_unknown_requests() {
    let garbage = r#"{"Error":{"message":"Gecersiz istek."}}"#;
    for (m, on) in [(mode::DEDICATED, false), (mode::LAN, true), (mode::LAN, false)] {
        let a = session(spawn_lobby(cfg(m, on, false)));
        assert_eq!(a[4], garbage, "TransferHost, mode {m} on {on}");
        assert_eq!(a[5], garbage, "CloseRoom (the owner), mode {m} on {on}");
        assert_eq!(a[6], garbage, "CloseRoom (a member), mode {m} on {on}");
        assert_eq!(a[7], garbage, "an unknown request");
        assert!(a.iter().all(|x| !x.contains("owner_ops")), "{a:?}");
        assert_eq!(a[2], a[8], "the room is still listed, unchanged");
    }
    // the feature off and on in LAN mode: every answer byte for byte the same (room ids are per server, both ODA-001)
    // (the voice keys are random per room: masked)
    let mask = |v: Vec<String>| -> Vec<String> {
        v.into_iter()
            .map(|l| match l.find("\"voice_key\":\"") {
                Some(i) => format!("{}{}", &l[..i + 13], &l[i + 13 + 32..]),
                None => l,
            })
            .collect()
    };
    let a = mask(session(spawn_lobby(cfg(mode::LAN, true, false))));
    let b = mask(session(spawn_lobby(cfg(mode::LAN, false, false))));
    assert_eq!(a, b);
}

#[test]
fn wire_feature_on_closes_and_transfers_and_old_readers_parse_every_answer() {
    let a = session(spawn_lobby(cfg(mode::DEDICATED, true, false)));
    assert!(a[0].contains("\"owner_ops\":true"), "{}", a[0]);
    assert!(a[2].contains("\"features\":[") && a[2].contains("\"owner_ops\""), "{}", a[2]);
    assert!(a[4].contains("\"RoomState\"") && a[4].contains("Oda sahibi artik Veli"), "{}", a[4]);
    assert_eq!(a[5], r#"{"Error":{"message":"Sadece oda sahibi odayi kapatabilir!"}}"#, "the old owner");
    assert_eq!(a[6], r#""LeftRoom""#, "the new owner closes the room");
    assert_eq!(a[7], r#"{"Error":{"message":"Gecersiz istek."}}"#);
    assert!(a[8].contains(r#""rooms":[]"#), "{}", a[8]);
    // an app before ODA-YETKI (3.5 without the field) and the 3.1 response types read every answer: the new field and the
    // new feature name are ignored
    for line in &a {
        let _: ServerResponse = serde_json::from_str(line).unwrap_or_else(|e| panic!("{e}: {line}"));
        let _: ServerResponseExt = serde_json::from_str(line).unwrap_or_else(|e| panic!("{e}: {line}"));
    }
    let x: ServerResponseExt = serde_json::from_str(&a[0]).unwrap();
    match x {
        ServerResponseExt::JoinedRoom { room, .. } => assert_eq!(room.owner_ops, Some(true)),
        o => panic!("{o:?}"),
    }
}

#[test]
fn request_lines_round_trip() {
    let c = ClientRequest::CloseRoom { room_id: "ODA-001".into(), slot: 2, player_token: Some("ab".into()) };
    let t = ClientRequest::TransferHost { room_id: "ODA-001".into(), slot: 0, player_token: Some("cd".into()), target: 3 };
    assert_eq!(serde_json::to_string(&c).unwrap(), r#"{"CloseRoom":{"room_id":"ODA-001","slot":2,"player_token":"ab"}}"#);
    assert_eq!(serde_json::to_string(&t).unwrap(), r#"{"TransferHost":{"room_id":"ODA-001","slot":0,"player_token":"cd","target":3}}"#);
    assert_eq!(serde_json::from_str::<ClientRequest>(&serde_json::to_string(&c).unwrap()).unwrap(), c);
    assert_eq!(serde_json::from_str::<ClientRequest>(&serde_json::to_string(&t).unwrap()).unwrap(), t);
}
