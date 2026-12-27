//! v3.1 B13 Oluler Bahsi, the lobby side (`src/lobby_bets.rs`, docs/v31/w1_BAHIS.md): SetBet and
//! `RoomDetailExt.bets`, with a fake relay that opens room 7 (RoomEmpty arrives as the relay event).
//! `bets_lines_for_the_cpp_app` writes tests/golden/lobby_bets.txt (BLT2_GOLDEN_REGEN=1), which
//! app20/tests/app_tests/test_bahis.cpp parses and re-emits byte for byte.

use std::net::IpAddr;

use blt2_net::lobby::lobby_bets::*;
use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::server::RelayCmd;

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

fn lobby(bets: bool) -> Lobby {
    lobby_p(bets, false)
}

fn lobby_p(bets: bool, party: bool) -> Lobby {
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                let _ = reply.send(7);
            }
        }
    });
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.bets = bets;
    cfg.party = party;
    Lobby::new(cfg, Some(tx))
}

/// A room of three (slots 0, 1, 2); returns the room id and the tokens by slot.
fn room3(l: &mut Lobby) -> (String, Vec<String>) {
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ip(),
    );
    let (room, t0) = match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    let mut toks = vec![t0];
    for n in ["Veli", "Ayse"] {
        let r = l.handle(
            ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
            ip(),
        );
        match r {
            ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
            o => panic!("{:?}", o),
        }
    }
    (room, toks)
}

fn start(l: &mut Lobby, room: &str, tok: &str) {
    let r = l.handle(ClientRequest::StartGame { room_id: room.into(), slot: 0, player_token: Some(tok.into()) }, ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
}

fn bet(room: &str, slot: u8, tok: &str, pick: Option<u8>, pts: Option<u8>, rnd: Option<u32>) -> ClientRequest {
    ClientRequest::SetBet { room_id: room.into(), slot, player_token: Some(tok.into()), pick, pts, rnd, alive: None, at: None }
}

/// The picks a response carries (None = the field is absent), after `extend` as the server writes it.
fn bets_of(l: &Lobby, r: ServerResponse) -> Option<Vec<(u8, u8, u8, u32)>> {
    match l.extend(r) {
        ServerResponseExt::RoomState { room, .. } | ServerResponseExt::JoinedRoom { room, .. } => {
            room.bets.map(|v| v.iter().map(|b| (b.slot, b.pick, b.pts, b.rnd)).collect())
        }
        o => panic!("{:?}", o),
    }
}

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> Option<Vec<(u8, u8, u8, u32)>> {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    bets_of(l, r)
}

fn err_of(r: ServerResponse) -> String {
    match r {
        ServerResponse::Error { message } => message,
        o => panic!("not an error: {:?}", o),
    }
}

#[test]
fn bets_off_by_default_and_refused() {
    let mut l = lobby(false);
    let (room, t) = room3(&mut l);
    start(&mut l, &room, &t[0]);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), None, "no field on a server without the feature");
    let r = l.handle(bet(&room, 1, &t[1], Some(2), Some(5), Some(1)), ip());
    assert_eq!(err_of(r), ERR_BETS_OFF);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), None);
}

#[test]
fn picks_travel_through_the_lobby_while_a_match_runs() {
    let mut l = lobby(true);
    let (room, t) = room3(&mut l);
    // no field and no bets outside a match
    assert_eq!(poll(&mut l, &room, 0, &t[0]), None);
    let r = l.handle(bet(&room, 1, &t[1], Some(2), Some(5), Some(1)), ip());
    assert_eq!(err_of(r), ERR_BETS_NO_MATCH);
    start(&mut l, &room, &t[0]);
    // the empty list is the capability: this server takes bets
    assert_eq!(poll(&mut l, &room, 2, &t[2]), Some(vec![]));
    // slot 1 picks aid 3 (5 alive), slot 2 picks aid 3 (4 alive), round key 0x100
    let r = l.handle(bet(&room, 1, &t[1], Some(3), Some(5), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 3, 5, 0x100)]));
    let r = l.handle(bet(&room, 2, &t[2], Some(3), Some(4), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 3, 5, 0x100), (2, 3, 4, 0x100)]));
    // everybody sees both
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(1, 3, 5, 0x100), (2, 3, 4, 0x100)]));
    // the last pick of the same round counts (replaced, goes to the end), with the points of that moment
    let r = l.handle(bet(&room, 1, &t[1], Some(5), Some(3), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(2, 3, 4, 0x100), (1, 5, 3, 0x100)]));
    // the next round: both rounds of the slot are kept (a slow poller still sees the round that just ended)
    let r = l.handle(bet(&room, 1, &t[1], Some(0), Some(6), Some(0x101)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(2, 3, 4, 0x100), (1, 5, 3, 0x100), (1, 0, 6, 0x101)]));
    // a third round drops the slot's oldest
    let r = l.handle(bet(&room, 1, &t[1], Some(7), Some(8), Some(0x102)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(2, 3, 4, 0x100), (1, 0, 6, 0x101), (1, 7, 8, 0x102)]));
    // a pick can be withdrawn (no pick), also one that is not there
    let r = l.handle(bet(&room, 1, &t[1], None, None, Some(0x101)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(2, 3, 4, 0x100), (1, 7, 8, 0x102)]));
    let r = l.handle(bet(&room, 1, &t[1], None, None, Some(0x155)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(2, 3, 4, 0x100), (1, 7, 8, 0x102)]));
    // refused: pick outside 0..7, points outside 1..8, a pick without points, no round key; a wrong token
    for (p, q, rn) in [(Some(8), Some(3), Some(1)), (Some(2), Some(0), Some(1)), (Some(2), Some(9), Some(1)), (Some(2), None, Some(1)), (Some(2), Some(3), None)] {
        let r = l.handle(bet(&room, 1, &t[1], p, q, rn), ip());
        assert_eq!(err_of(r), ERR_BETS_BAD, "{:?}", (p, q, rn));
    }
    let r = l.handle(bet(&room, 1, &t[2], Some(2), Some(3), Some(1)), ip());
    assert_eq!(err_of(r), "Yetkisiz istek.");
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(2, 3, 4, 0x100), (1, 7, 8, 0x102)]), "nothing refused was stored");
    // a leaving player's picks go with it
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: Some(t[1].clone()) }, ip());
    assert!(matches!(r, ServerResponse::LeftRoom), "{:?}", r);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(2, 3, 4, 0x100)]));
    // the match ends: the field and the picks are gone; the next match starts clean
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    assert_eq!(poll(&mut l, &room, 0, &t[0]), None);
    start(&mut l, &room, &t[0]);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![]));
}

/// v3.1 BAHIS2: a V22 party guest (a virtual seat of the sender's device) bets for ITS seat; the owner's token is the credential.
#[test]
fn a_party_guest_bets_for_its_own_seat_with_the_owners_token() {
    let mut l = lobby_p(true, true);
    let (room, t) = room3(&mut l);
    // Veli (slot 1) takes two local players: virtual seats 3 and 4
    let spec = |n: &str| LocalPlayerSpec { name: n.into(), game_name: n.into(), color: None };
    let r = l.handle(
        ClientRequest::SetLocalPlayers { room_id: room.clone(), slot: 1, player_token: Some(t[1].clone()), players: vec![spec("Konuk"), spec("Misafir")] },
        ip(),
    );
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    start(&mut l, &room, &t[0]);
    // a guest bets with the owner's token (slot = the virtual seat)
    let r = l.handle(bet(&room, 3, &t[1], Some(0), Some(5), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(3, 0, 5, 0x100)]));
    let r = l.handle(bet(&room, 4, &t[1], Some(2), Some(4), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(3, 0, 5, 0x100), (4, 2, 4, 0x100)]));
    // the owner itself still bets for its own seat, and everybody sees all three
    let r = l.handle(bet(&room, 1, &t[1], Some(2), Some(4), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(3, 0, 5, 0x100), (4, 2, 4, 0x100), (1, 2, 4, 0x100)]));
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(3, 0, 5, 0x100), (4, 2, 4, 0x100), (1, 2, 4, 0x100)]));
    // the last pick of a guest replaces its own (and nobody else's), a withdrawal removes it
    let r = l.handle(bet(&room, 3, &t[1], Some(1), Some(3), Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(4, 2, 4, 0x100), (1, 2, 4, 0x100), (3, 1, 3, 0x100)]));
    let r = l.handle(bet(&room, 4, &t[1], None, None, Some(0x100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 2, 4, 0x100), (3, 1, 3, 0x100)]));
    // refused: another device's token, the host's token, a seat nobody sits in, a guest's own (none) token
    for (slot, tok) in [(3u8, &t[2]), (3, &t[0]), (4, &t[2])] {
        let r = l.handle(bet(&room, slot, tok, Some(1), Some(3), Some(0x101)), ip());
        assert_eq!(err_of(r), "Yetkisiz istek.", "{:?}", (slot, tok));
    }
    let r = l.handle(bet(&room, 5, &t[1], Some(1), Some(3), Some(0x101)), ip());
    assert!(matches!(r, ServerResponse::Error { .. }), "{:?}", r);
    // a real seat of another player is refused with the wrong token as before; the host's token cannot act for a guest of Veli
    let r = l.handle(bet(&room, 2, &t[1], Some(1), Some(3), Some(0x101)), ip());
    assert_eq!(err_of(r), "Yetkisiz istek.");
    // validation is the same as for a real seat
    let r = l.handle(bet(&room, 3, &t[1], Some(8), Some(3), Some(0x101)), ip());
    assert_eq!(err_of(r), ERR_BETS_BAD);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(1, 2, 4, 0x100), (3, 1, 3, 0x100)]), "nothing refused was stored");
    // the owner leaves: its guests' picks go with it
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: Some(t[1].clone()) }, ip());
    assert!(matches!(r, ServerResponse::LeftRoom), "{:?}", r);
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![]));
}

/// A guest's pick is a bet like any other (only while the match runs); without the party flag there are no virtual
/// seats, so the old refusal of a seat that is not the sender's stands.
#[test]
fn a_guest_seat_needs_the_party_flag_and_the_match() {
    let mut l = lobby_p(true, true);
    let (room, t) = room3(&mut l);
    let spec = LocalPlayerSpec { name: "Konuk".into(), game_name: "Konuk".into(), color: None };
    let r = l.handle(ClientRequest::SetLocalPlayers { room_id: room.clone(), slot: 1, player_token: Some(t[1].clone()), players: vec![spec] }, ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    // before the match: refused like any bet
    let r = l.handle(bet(&room, 3, &t[1], Some(0), Some(5), Some(1)), ip());
    assert_eq!(err_of(r), ERR_BETS_NO_MATCH);
    let mut l2 = lobby_p(true, false);
    let (room2, t2) = room3(&mut l2);
    start(&mut l2, &room2, &t2[0]);
    let r = l2.handle(bet(&room2, 3, &t2[1], Some(0), Some(5), Some(1)), ip());
    assert_eq!(err_of(r), "Yetkisiz istek.", "a seat nobody sits in");
}

/// v3.1 BAHIS2 (ruling 115a): a pick whose seat died is lost; no new pick and no withdrawal for that round, it stays listed.
#[test]
fn a_dead_pick_is_lost_for_the_round() {
    let mut l = lobby(true);
    let (room, t) = room3(&mut l);
    start(&mut l, &room, &t[0]);
    let bet_a = |slot: u8, tok: &str, pick: Option<u8>, pts: Option<u8>, rnd: u32, alive: Option<u8>| ClientRequest::SetBet {
        room_id: room.clone(), slot, player_token: Some(tok.into()), pick, pts, rnd: Some(rnd), alive, at: None,
    };
    // pick seat 3 with seats 2,3,4,5 alive; changing while the pick is alive is fine (points of that moment)
    let r = l.handle(bet_a(1, &t[1], Some(3), Some(4), 0x100, Some(0b111100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 3, 4, 0x100)]));
    let r = l.handle(bet_a(1, &t[1], Some(4), Some(3), 0x100, Some(0b011100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 4, 3, 0x100)]));
    // seat 4 dies: a new pick (alive = 2,3) and a withdrawal are refused; the pick stays
    for (p, q) in [(Some(2), Some(2)), (None, None)] {
        let r = l.handle(bet_a(1, &t[1], p, q, 0x100, Some(0b001100)), ip());
        assert_eq!(err_of(r), ERR_BETS_OUT);
    }
    assert_eq!(poll(&mut l, &room, 0, &t[0]), Some(vec![(1, 4, 3, 0x100)]));
    // the next round is open again; other slots are untouched; a request without a mask is judged as before
    let r = l.handle(bet_a(1, &t[1], Some(2), Some(2), 0x101, Some(0b001100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 4, 3, 0x100), (1, 2, 2, 0x101)]));
    let r = l.handle(bet_a(2, &t[2], Some(2), Some(2), 0x100, Some(0b001100)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 4, 3, 0x100), (1, 2, 2, 0x101), (2, 2, 2, 0x100)]));
    let r = l.handle(bet_a(1, &t[1], Some(3), Some(2), 0x100, None), ip());
    assert!(matches!(l.extend(r), ServerResponseExt::RoomState { .. }));
}

/// 3.6 D-KAHIN (O-035): a request with `at` meets the lock. At 4+ alive a pick is free; once the sender sees 3 or fewer alive
/// (or the stored pick was made with 3 or fewer) it can neither change nor be withdrawn; the same pick again is a no-op; a
/// first pick at 3 or fewer is taken and locked at once; `at` is listed with the pick; a request without `at` (a 3.5 app) is
/// judged as before.
#[test]
fn the_lock_at_three_alive() {
    let mut l = lobby(true);
    let (room, t) = room3(&mut l);
    start(&mut l, &room, &t[0]);
    let bet_t = |slot: u8, tok: &str, pick: Option<u8>, pts: Option<u8>, rnd: u32, alive: u8, at: Option<u32>| ClientRequest::SetBet {
        room_id: room.clone(), slot, player_token: Some(tok.into()), pick, pts, rnd: Some(rnd), alive: Some(alive), at,
    };
    let full = |l: &Lobby, r: ServerResponse| -> Vec<BetWire> {
        match l.extend(r) {
            ServerResponseExt::RoomState { room, .. } => room.bets.unwrap(),
            o => panic!("{:?}", o),
        }
    };
    // free at 4+ alive (seats 2..7 alive = 6): a pick, a change, a withdrawal, a new pick; `at` travels with it
    let r = l.handle(bet_t(1, &t[1], Some(3), Some(6), 0x100, 0b1111_1100, Some(40)), ip());
    assert_eq!(full(&l, r), vec![BetWire { slot: 1, pick: 3, pts: 6, rnd: 0x100, at: Some(40) }]);
    let r = l.handle(bet_t(1, &t[1], Some(4), Some(5), 0x100, 0b1111_1000, Some(90)), ip());
    assert_eq!(full(&l, r), vec![BetWire { slot: 1, pick: 4, pts: 5, rnd: 0x100, at: Some(90) }]);
    let r = l.handle(bet_t(1, &t[1], None, None, 0x100, 0b1111_0000, Some(120)), ip());
    assert_eq!(full(&l, r), vec![]);
    let r = l.handle(bet_t(1, &t[1], Some(5), Some(4), 0x100, 0b1111_0000, Some(130)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 5, 4, 0x100)]));
    // the count drops to 3 (seats 4, 5, 6): the standing pick is locked: no change, no withdrawal; the same pick again is a no-op
    for (p, q) in [(Some(6), Some(3)), (None, None)] {
        let r = l.handle(bet_t(1, &t[1], p, q, 0x100, 0b0111_0000, Some(200)), ip());
        assert_eq!(err_of(r), ERR_BETS_BAD);
    }
    let r = l.handle(bet_t(1, &t[1], Some(5), Some(4), 0x100, 0b0111_0000, Some(210)), ip());
    assert_eq!(full(&l, r), vec![BetWire { slot: 1, pick: 5, pts: 4, rnd: 0x100, at: Some(130) }], "the no-op keeps the first tick");
    // a player without a pick at 3 alive (slot 2) picks once, locked at once (its pts <= 3): even a mask of 4 (a seat came back) cannot change it
    let r = l.handle(bet_t(2, &t[2], Some(6), Some(3), 0x100, 0b0111_0000, Some(250)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 5, 4, 0x100), (2, 6, 3, 0x100)]));
    let r = l.handle(bet_t(2, &t[2], Some(4), Some(4), 0x100, 0b0111_1000, Some(260)), ip());
    assert_eq!(err_of(r), ERR_BETS_BAD);
    // the picked player dies: the 3.1 rule answers first (ERR_BETS_OUT), the pick stays
    let r = l.handle(bet_t(2, &t[2], Some(4), Some(2), 0x100, 0b0011_0000, Some(270)), ip());
    assert_eq!(err_of(r), ERR_BETS_OUT);
    // the next round is free again
    let r = l.handle(bet_t(1, &t[1], Some(2), Some(8), 0x101, 0xFF, Some(3)), ip());
    assert_eq!(bets_of(&l, r), Some(vec![(1, 5, 4, 0x100), (2, 6, 3, 0x100), (1, 2, 8, 0x101)]));
    // a 3.5 app (no `at`) at 3 alive changes as it always could; its pick is listed without a tick
    let r = l.handle(bet_t(2, &t[2], Some(5), Some(3), 0x100, 0b0111_0000, None), ip());
    let v = full(&l, r);
    assert_eq!(v.last(), Some(&BetWire { slot: 2, pick: 5, pts: 3, rnd: 0x100, at: None }));
}

/// A 3.0 reader (the plain types) still reads a response that carries the field.
#[test]
fn the_field_is_additive() {
    let mut l = lobby(true);
    let (room, t) = room3(&mut l);
    start(&mut l, &room, &t[0]);
    let r = l.handle(bet(&room, 2, &t[2], Some(1), Some(7), Some(0x201)), ip());
    let line = l.response_line(r);
    assert!(line.contains(r#""bets":[{"slot":2,"pick":1,"pts":7,"rnd":513}]"#), "{}", line);
    let _old: ServerResponse = serde_json::from_str(&line).unwrap();
    let new: ServerResponseExt = serde_json::from_str(&line).unwrap();
    assert_eq!(serde_json::to_string(&new).unwrap(), line);
    // a request of today's launcher (no bets anywhere) is unchanged: the new variant is the only addition
    let req = serde_json::to_string(&bet("ODA-001", 2, "t", Some(1), Some(7), Some(513))).unwrap();
    assert_eq!(req, r#"{"SetBet":{"room_id":"ODA-001","slot":2,"player_token":"t","pick":1,"pts":7,"rnd":513}}"#);
}

/// tests/golden/lobby_bets.txt: the SetBet lines and the responses with `bets` as the apps and the server write them
/// (serde), for app20/tests/app_tests/test_bahis.cpp (it parses them and writes them back byte for byte).
#[test]
fn bets_lines_for_the_cpp_app() {
    let mut lines = Vec::new();
    let reqs = vec![
        bet("ODA-001", 2, "t", Some(1), Some(7), Some(513)),
        bet("ODA-001", 0, "t", Some(7), Some(8), Some(65_535)),
        ClientRequest::SetBet { room_id: "ODA-001".into(), slot: 3, player_token: None, pick: None, pts: None, rnd: Some(4), alive: None, at: None },
        ClientRequest::SetBet { room_id: "ODA-001".into(), slot: 3, player_token: Some("t".into()), pick: Some(2), pts: Some(3), rnd: Some(256), alive: Some(60), at: None },
        // 3.6 D-KAHIN: the pick's game tick of the round (and a withdrawal with it)
        ClientRequest::SetBet { room_id: "ODA-001".into(), slot: 3, player_token: Some("t".into()), pick: Some(4), pts: Some(5), rnd: Some(257), alive: Some(61), at: Some(1234) },
        ClientRequest::SetBet { room_id: "ODA-001".into(), slot: 3, player_token: Some("t".into()), pick: None, pts: None, rnd: Some(257), alive: Some(61), at: Some(4_000_000_000) },
    ];
    for r in &reqs {
        let j = serde_json::to_string(r).unwrap();
        let back: ClientRequest = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        lines.push(format!("REQ {}", j));
    }
    let player = |slot: u8, name: &str| LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: name.into(),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: slot == 0,
            is_host: slot == 0,
            net_state: Some("connected".into()),
            rtt_ms: Some(20),
        },
        owner_slot: None,
        caps: None,
        aid: Some(slot),
        slow: None, gone_why: None,
    };
    let room = |bets: Option<Vec<BetWire>>| RoomDetailExt {
        room_id: "ODA-001".into(),
        room_name: "Ali'nin odası".into(),
        max_players: 8,
        in_game: true,
        players: vec![player(0, "Ali"), player(1, "Ekin"), player(2, "Ayşe")],
        chat: vec!["[Sistem] HOST OYUNU BASLATTI!".into()],
        match_: None,
        lcap: None,
        bets, spectators: None, spectator_count: None, departed: None, takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None, cast_ok: None, cast: None, left_out: None,
    };
    let b = |slot: u8, pick: u8, pts: u8, rnd: u32| BetWire { slot, pick, pts, rnd, at: None };
    let bt = |slot: u8, pick: u8, pts: u8, rnd: u32, at: u32| BetWire { slot, pick, pts, rnd, at: Some(at) };
    let resps = vec![
        ServerResponseExt::RoomState { room: room(Some(vec![])), launch: None },
        ServerResponseExt::RoomState { room: room(Some(vec![b(1, 2, 5, 256), b(2, 2, 4, 256), b(1, 0, 3, 257)])), launch: None },
        ServerResponseExt::JoinedRoom { assigned_slot: 1, room: room(Some(vec![b(2, 7, 8, 65_535)])), player_token: Some("t".into()) },
        ServerResponseExt::RoomState { room: room(None), launch: None },
        // 3.6 D-KAHIN: picks with their tick next to one without
        ServerResponseExt::RoomState { room: room(Some(vec![bt(1, 2, 5, 256, 77), b(2, 2, 4, 256), bt(1, 0, 3, 257, 1)])), launch: None },
    ];
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_bets.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
