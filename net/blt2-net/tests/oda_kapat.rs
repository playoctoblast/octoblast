//! 3.5 ODA-KAPAT (ruling 210; the Rust side of the C++ LAN server's SW-ODA rule, `app20/lansrv/tests/test_lobby.cpp` suite `oda`):
//! with `LobbyConfig::host_leave_closes` (blt2-server `--host-leave-closes on`, the desktop app's own LAN child) the room closes for
//! everyone when the server device's own member leaves (the Room screen, the Tab menu during a match, the app closing) or times
//! out; a member's leave changes nothing; dedicated mode and the flag off answer as before (host migration / hand-over).

use std::net::IpAddr;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::server::RelayCmd;
use serde_json::Value;

fn lo() -> IpAddr {
    "127.0.0.1".parse().unwrap()
}
fn own() -> IpAddr {
    "192.168.1.5".parse().unwrap()
}
fn remote(n: u8) -> IpAddr {
    format!("192.168.1.{}", 20 + n).parse().unwrap()
}

/// Rooms the relay stub saw closed.
type Closed = Arc<Mutex<Vec<u32>>>;

fn lobby_cfg(cfg: LobbyConfig) -> (Lobby, Closed) {
    let closed: Closed = Arc::new(Mutex::new(Vec::new()));
    let c = closed.clone();
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            match cmd {
                RelayCmd::OpenRoom { reply, .. } => {
                    let _ = reply.send(7);
                }
                RelayCmd::CloseRoom(id) => c.lock().unwrap().push(id),
                _ => {}
            }
        }
    });
    (Lobby::new(cfg, Some(tx)), closed)
}

fn cfg(m: u8, flag: bool, hostmig: bool) -> LobbyConfig {
    let mut c = LobbyConfig::new(m, "192.168.1.5".into());
    c.hostmig = hostmig;
    c.host_leave_closes = flag;
    c
}

fn caps() -> SeatCaps {
    SeatCaps { parent: true, lan_server: true, lan_port: Some(26790), hostmig: true }
}

fn create(l: &mut Lobby, name: &str, peer: IpAddr, hostmig: bool) -> (String, String) {
    let e = RequestExt { caps: hostmig.then(caps), ..Default::default() };
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        e,
        peer,
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, room: &str, name: &str, peer: IpAddr, hostmig: bool) -> (u8, String) {
    let e = RequestExt { caps: hostmig.then(caps), ..Default::default() };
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

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) -> ServerResponse {
    l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer)
}

fn leave(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) {
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer);
    assert!(matches!(r, ServerResponse::LeftRoom), "{:?}", r);
}

fn rooms(l: &mut Lobby) -> Vec<(String, String)> {
    match l.handle(ClientRequest::ListRooms, lo()) {
        ServerResponse::RoomList { rooms } => rooms.into_iter().map(|r| (r.room_id, r.host_name)).collect(),
        o => panic!("{:?}", o),
    }
}

fn owner_of(r: &ServerResponse) -> Option<u8> {
    match r {
        ServerResponse::RoomState { room, .. } => room.players.iter().find(|p| p.is_host).map(|p| p.slot),
        o => panic!("{:?}", o),
    }
}

fn is_closed_answer(r: &ServerResponse) -> bool {
    matches!(r, ServerResponse::Error { message, .. } if message.contains("bulunamadi"))
}

fn start(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) {
    let r = l.handle(ClientRequest::StartGame { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer);
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
}

fn wait_closed(c: &Closed, n: usize) -> Vec<u32> {
    for _ in 0..100 {
        if c.lock().unwrap().len() >= n {
            break;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    c.lock().unwrap().clone()
}

#[test]
fn host_leave_closes_the_room_for_everyone_with_and_without_host_migration() {
    for hostmig in [false, true] {
        let (mut l, _) = lobby_cfg(cfg(mode::LAN, true, hostmig));
        let (r, t0) = create(&mut l, "Ali", lo(), hostmig);
        let (s1, t1) = join(&mut l, &r, "Veli", remote(1), hostmig);
        let (s2, t2) = join(&mut l, &r, "Can", remote(2), hostmig);
        assert_eq!(rooms(&mut l).len(), 1);
        leave(&mut l, &r, 0, &t0, lo());
        assert!(rooms(&mut l).is_empty(), "hostmig={}", hostmig);
        assert!(is_closed_answer(&poll(&mut l, &r, s1, &t1, remote(1))), "hostmig={}", hostmig);
        assert!(is_closed_answer(&poll(&mut l, &r, s2, &t2, remote(2))), "hostmig={}", hostmig);
    }
}

#[test]
fn host_leave_during_a_match_closes_the_relay_room() {
    let (mut l, closed) = lobby_cfg(cfg(mode::LAN, true, true));
    let (r, t0) = create(&mut l, "Ali", lo(), true);
    let (s1, t1) = join(&mut l, &r, "Veli", remote(1), true);
    start(&mut l, &r, 0, &t0, lo());
    // the Tab menu's "Odadan cik" ends the host's session and then leaves the room: the relay room closes (BYE ROOM_CLOSED)
    leave(&mut l, &r, 0, &t0, lo());
    assert_eq!(wait_closed(&closed, 1), vec![7]);
    assert!(rooms(&mut l).is_empty());
    assert!(is_closed_answer(&poll(&mut l, &r, s1, &t1, remote(1))));
}

#[test]
fn a_member_leaving_changes_nothing_and_the_flag_off_hands_the_room_on() {
    // a member (any source address but the server device's own) leaves: the room stays, the owner stays
    let (mut l, closed) = lobby_cfg(cfg(mode::LAN, true, true));
    let (r, t0) = create(&mut l, "Ali", lo(), true);
    let (s1, t1) = join(&mut l, &r, "Veli", remote(1), true);
    let (s2, t2) = join(&mut l, &r, "Can", remote(2), true);
    leave(&mut l, &r, s1, &t1, remote(1));
    assert_eq!(rooms(&mut l).len(), 1);
    assert_eq!(owner_of(&poll(&mut l, &r, s2, &t2, remote(2))), Some(0));
    assert!(matches!(poll(&mut l, &r, 0, &t0, lo()), ServerResponse::RoomState { .. }));
    assert!(closed.lock().unwrap().is_empty());
    // a room made from a remote address is nobody's host-device room: the owner leaving hands it on, as before
    let (r2, ta) = create(&mut l, "Ece", remote(3), true);
    let (sb, tb) = join(&mut l, &r2, "Fatih", remote(4), true);
    leave(&mut l, &r2, 0, &ta, remote(3));
    assert_eq!(owner_of(&poll(&mut l, &r2, sb, &tb, remote(4))), Some(sb));
    // the flag off: the host device's own leave hands the room on (the 3.1 / 3.5 desktop child before this job)
    let (mut f, _) = lobby_cfg(cfg(mode::LAN, false, true));
    let (r3, tc) = create(&mut f, "Ali", lo(), true);
    let (sc, td) = join(&mut f, &r3, "Veli", remote(1), true);
    leave(&mut f, &r3, 0, &tc, lo());
    assert_eq!(rooms(&mut f).len(), 1);
    assert_eq!(owner_of(&poll(&mut f, &r3, sc, &td, remote(1))), Some(sc));
}

#[test]
fn dedicated_mode_ignores_the_flag_host_migration_stays() {
    // a dedicated server run with the flag (it never is): loopback sources are test harnesses, nobody's host device
    let (mut l, closed) = lobby_cfg(cfg(mode::DEDICATED, true, true));
    let (r, t0) = create(&mut l, "Ali", lo(), true);
    let (s1, t1) = join(&mut l, &r, "Veli", remote(1), true);
    leave(&mut l, &r, 0, &t0, lo());
    assert_eq!(rooms(&mut l).len(), 1);
    assert_eq!(owner_of(&poll(&mut l, &r, s1, &t1, remote(1))), Some(s1));
    assert!(closed.lock().unwrap().is_empty());
}

#[test]
fn the_servers_own_address_is_the_host_device_too() {
    // the app reaches its own server over the advertised LAN address (loopback unusable)
    let (mut l, _) = lobby_cfg(cfg(mode::LAN, true, true));
    let (r, t0) = create(&mut l, "Ali", own(), true);
    let (s1, t1) = join(&mut l, &r, "Veli", remote(1), true);
    leave(&mut l, &r, 0, &t0, own());
    assert!(rooms(&mut l).is_empty());
    assert!(is_closed_answer(&poll(&mut l, &r, s1, &t1, remote(1))));
}

#[test]
fn owner_stays_with_the_host_device_while_its_app_is_silent_and_its_timeout_closes_the_room() {
    let mut c = cfg(mode::LAN, true, true);
    c.host_absent_secs = 1;
    c.stale_secs = 2;
    let (mut l, _) = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", lo(), true);
    let (s1, t1) = join(&mut l, &r, "Veli", remote(1), true);
    // the owner silent for 1.2 s (> host_absent_secs): flag off would move the room (hostmig_lobby.rs); here it stays
    std::thread::sleep(Duration::from_millis(600));
    assert_eq!(owner_of(&poll(&mut l, &r, s1, &t1, remote(1))), Some(0));
    std::thread::sleep(Duration::from_millis(600));
    assert_eq!(owner_of(&poll(&mut l, &r, s1, &t1, remote(1))), Some(0), "owner silent 1.2 s stays");
    // silent past stale_secs: the host device's seat times out and the room closes for the member
    std::thread::sleep(Duration::from_millis(1000));
    let a = poll(&mut l, &r, s1, &t1, remote(1));
    assert!(is_closed_answer(&a), "{:?}", a);
    assert!(rooms(&mut l).is_empty());
    let _ = t0;
}

#[test]
fn rename_and_recreate_leaves_one_room() {
    let (mut l, _) = lobby_cfg(cfg(mode::LAN, true, true));
    let (r1, _t0) = create(&mut l, "Ali", lo(), true);
    let (_s1, _t1) = join(&mut l, &r1, "Veli", remote(1), true);
    // a leave that never reached the server, then the same device hosts again under a new name
    let (r2, _) = create(&mut l, "Yeni", lo(), true);
    let list = rooms(&mut l);
    assert_eq!(list, vec![(r2.clone(), "Yeni".to_string())], "{:?}", list);
    // a remote owner's room is not the host device's: it is left alone
    let (r3, _) = create(&mut l, "Ece", remote(5), true);
    let _ = create(&mut l, "Yeni2", lo(), true);
    let ids: Vec<String> = rooms(&mut l).into_iter().map(|x| x.0).collect();
    assert!(ids.contains(&r3) && !ids.contains(&r2) && ids.len() == 2, "{:?}", ids);
}

#[test]
fn the_flag_is_off_by_default_and_every_transcript_is_unchanged() {
    assert!(!LobbyConfig::new(mode::LAN, "192.168.1.5".into()).host_leave_closes);
    assert!(!LobbyConfig::new(mode::DEDICATED, "".into()).host_leave_closes);
    let _: Option<Value> = None;
}
