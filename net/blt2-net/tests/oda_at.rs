//! 3.5 ODA-AT (ruling 254; `src/lobby_private.rs`): a room counts the kicks of each source address. Kicks 1 and 2 let the
//! player join that room again at once; the 3rd kick bans the address from that room (`KICK_BANNED`). The counts belong to
//! the room: they survive a hand-over (ODA-YETKI) and a host migration (the same room on the same server), they do not reach
//! another room of the server, and a new room starts clean. A kick during a running game keeps K1 for the others.

use std::net::IpAddr;

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;

fn ip(n: u8) -> IpAddr {
    format!("198.51.100.{}", n).parse().unwrap()
}

fn lobby(hostmig: bool) -> Lobby {
    let mut c = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    c.hostmig = hostmig;
    c.owner_ops = true;
    c.rate_exempt_loopback = false;
    c.create_burst = 0.0;
    c.join_burst = 0.0;
    Lobby::new(c, None)
}

fn ext() -> RequestExt {
    RequestExt { caps: Some(SeatCaps { parent: true, lan_server: false, lan_port: None, hostmig: true }), ..Default::default() }
}

fn create(l: &mut Lobby, name: &str, peer: IpAddr) -> (String, String) {
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext(),
        peer,
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn try_join(l: &mut Lobby, room: &str, name: &str, peer: IpAddr) -> ServerResponseExt {
    let req = ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) };
    let resp = l.handle_ext(req, ext(), peer);
    let mut x = l.extend(resp);
    l.extend_private(&mut x, &None);
    x
}

fn join(l: &mut Lobby, room: &str, name: &str, peer: IpAddr) -> (u8, String) {
    match try_join(l, room, name, peer) {
        ServerResponseExt::JoinedRoom { assigned_slot, player_token: Some(t), .. } => (assigned_slot, t),
        o => panic!("{:?}", o),
    }
}

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) -> ServerResponseExt {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer);
    let mut x = l.extend(r);
    l.extend_private(&mut x, &None);
    x
}

fn kick(l: &mut Lobby, room: &str, slot: u8, tok: &str, target: u8, peer: IpAddr) -> ServerResponseExt {
    let r = l.handle(ClientRequest::KickPlayer { room_id: room.into(), slot, player_token: Some(tok.into()), target }, peer);
    let mut x = l.extend(r);
    l.extend_private(&mut x, &None);
    x
}

fn leave(l: &mut Lobby, room: &str, slot: u8, tok: &str, peer: IpAddr) {
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, peer);
    assert!(matches!(r, ServerResponse::LeftRoom), "{r:?}");
}

fn code(x: &ServerResponseExt) -> Option<&str> {
    match x {
        ServerResponseExt::Error { code, .. } => code.as_deref(),
        _ => None,
    }
}

fn message(x: &ServerResponseExt) -> &str {
    match x {
        ServerResponseExt::Error { message, .. } => message,
        o => panic!("{o:?}"),
    }
}

/// Joins `peer` into `room`, the owner kicks it, and the kicked app's next poll answer's code is returned.
fn join_and_kick(l: &mut Lobby, room: &str, owner: (u8, &str, IpAddr), peer: IpAddr) -> Option<String> {
    let (s, t) = join(l, room, "B", peer);
    let x = kick(l, room, owner.0, owner.1, s, owner.2);
    assert!(matches!(x, ServerResponseExt::RoomState { .. }), "{x:?}");
    let c = code(&poll(l, room, s, &t, peer)).map(str::to_string);
    leave(l, room, s, &t, peer); // the kicked app's own leave is just answered
    c
}

#[test]
fn kicks_one_and_two_let_the_player_back_and_the_third_bans_it() {
    let mut l = lobby(true);
    let (room, at) = create(&mut l, "A", ip(1));
    assert_eq!(join_and_kick(&mut l, &room, (0, &at, ip(1)), ip(20)).as_deref(), Some(KICKED));
    assert_eq!(join_and_kick(&mut l, &room, (0, &at, ip(1)), ip(20)).as_deref(), Some(KICKED));
    assert_eq!(join_and_kick(&mut l, &room, (0, &at, ip(1)), ip(20)).as_deref(), Some(KICK_BANNED));
    let x = try_join(&mut l, &room, "B", ip(20));
    assert_eq!(code(&x), Some(KICK_BANNED));
    assert_eq!(message(&x), "Bu odadan cikarildin ve geri donemezsin.");
    // the room list still shows the room (the ban is a refusal at the join, not a hidden room); another address joins
    assert!(matches!(l.handle(ClientRequest::ListRooms, ip(20)), ServerResponse::RoomList { ref rooms } if rooms.len() == 1));
    let _ = join(&mut l, &room, "C", ip(30));
}

#[test]
fn the_counts_belong_to_the_room_not_to_the_server() {
    let mut l = lobby(true);
    let (r1, t1) = create(&mut l, "A", ip(1));
    let (r2, t2) = create(&mut l, "D", ip(2));
    for _ in 0..2 {
        assert_eq!(join_and_kick(&mut l, &r1, (0, &t1, ip(1)), ip(20)).as_deref(), Some(KICKED));
    }
    // two kicks in room 1 do not count in room 2: there the first kick is a first kick
    assert_eq!(join_and_kick(&mut l, &r2, (0, &t2, ip(2)), ip(20)).as_deref(), Some(KICKED));
    assert_eq!(join_and_kick(&mut l, &r1, (0, &t1, ip(1)), ip(20)).as_deref(), Some(KICK_BANNED));
    assert_eq!(code(&try_join(&mut l, &r1, "B", ip(20))), Some(KICK_BANNED));
    let _ = join(&mut l, &r2, "B", ip(20));
}

#[test]
fn a_new_room_of_the_same_creator_and_name_starts_clean() {
    let mut l = lobby(true);
    let (r1, t1) = create(&mut l, "A", ip(1));
    for _ in 0..3 {
        let _ = join_and_kick(&mut l, &r1, (0, &t1, ip(1)), ip(20));
    }
    assert_eq!(code(&try_join(&mut l, &r1, "B", ip(20))), Some(KICK_BANNED));
    leave(&mut l, &r1, 0, &t1, ip(1)); // alone: the room goes
    let (r2, _) = create(&mut l, "A", ip(1));
    let _ = join(&mut l, &r2, "B", ip(20));
}

#[test]
fn after_a_hand_over_the_new_owner_kicks_and_the_counts_go_on() {
    let mut l = lobby(true);
    let (room, at) = create(&mut l, "A", ip(1));
    let (cs, ct) = join(&mut l, &room, "C", ip(30));
    assert_eq!(join_and_kick(&mut l, &room, (0, &at, ip(1)), ip(20)).as_deref(), Some(KICKED));
    // A hands the room to C: A cannot kick any more, C can, and the count of ip(20) goes on (2nd, then 3rd = ban)
    let x = l.handle(ClientRequest::TransferHost { room_id: room.clone(), slot: 0, player_token: Some(at.clone()), target: cs }, ip(1));
    assert!(matches!(x, ServerResponse::RoomState { .. }), "{x:?}");
    let (bs, bt) = join(&mut l, &room, "B", ip(20));
    let x = kick(&mut l, &room, 0, &at, bs, ip(1));
    assert_eq!(message(&x), "Sadece oda sahibi oyuncu cikarabilir!");
    let x = kick(&mut l, &room, cs, &ct, bs, ip(30));
    assert!(matches!(x, ServerResponseExt::RoomState { .. }), "{x:?}");
    assert_eq!(code(&poll(&mut l, &room, bs, &bt, ip(20))), Some(KICKED));
    leave(&mut l, &room, bs, &bt, ip(20));
    assert_eq!(join_and_kick(&mut l, &room, (cs, &ct, ip(30)), ip(20)).as_deref(), Some(KICK_BANNED));
    assert_eq!(code(&try_join(&mut l, &room, "B", ip(20))), Some(KICK_BANNED));
}

#[test]
fn a_host_migration_keeps_the_rooms_counts() {
    let mut l = lobby(true);
    let (room, at) = create(&mut l, "A", ip(1));
    let (cs, ct) = join(&mut l, &room, "C", ip(30));
    for _ in 0..2 {
        assert_eq!(join_and_kick(&mut l, &room, (0, &at, ip(1)), ip(20)).as_deref(), Some(KICKED));
    }
    leave(&mut l, &room, 0, &at, ip(1)); // the owner leaves: host migration hands the room to C
    let x = poll(&mut l, &room, cs, &ct, ip(30));
    match &x {
        ServerResponseExt::RoomState { room, .. } => assert!(room.players.iter().any(|p| p.p.slot == cs && p.p.is_host)),
        o => panic!("{o:?}"),
    }
    assert_eq!(join_and_kick(&mut l, &room, (cs, &ct, ip(30)), ip(20)).as_deref(), Some(KICK_BANNED));
}

#[test]
fn a_kick_in_a_running_game_is_a_k1_leave_and_the_player_may_come_back_after_it() {
    let mut l = lobby(true);
    let (room, at) = create(&mut l, "A", ip(1));
    let (bs, bt) = join(&mut l, &room, "B", ip(20));
    let (cs, ct) = join(&mut l, &room, "C", ip(30));
    let x = l.handle(ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(at.clone()) }, ip(1));
    assert!(matches!(x, ServerResponse::RoomState { .. }), "{x:?}");
    let x = kick(&mut l, &room, 0, &at, bs, ip(1));
    match &x {
        ServerResponseExt::RoomState { room, .. } => {
            assert!(room.in_game, "the game goes on for the others (K1)");
            assert!(room.players.iter().all(|p| p.p.slot != bs));
        }
        o => panic!("{o:?}"),
    }
    // C plays on; B is told KICKED (not banned): it may join again, but not into the running game (the room's in-game refusal)
    assert!(matches!(poll(&mut l, &room, cs, &ct, ip(30)), ServerResponseExt::RoomState { ref room, .. } if room.in_game));
    assert_eq!(code(&poll(&mut l, &room, bs, &bt, ip(20))), Some(KICKED));
    let x = try_join(&mut l, &room, "B", ip(20));
    assert_eq!(code(&x), None, "{x:?}");
    assert_eq!(message(&x), "Bu odada mac suruyor.");
}
