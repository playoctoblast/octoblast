//! v3.1 LCAP + B10 (PLAN §8.1 rulings 92, 93, 101; `blt2_net::lcap`, `relay_lcap`, `lobby_lcap`):
//! - the relay uses a room's own ceiling (`Relay::set_room_l_max`, the lobby's `RelayCmd::SetRoomLMax`) as that room's
//!   `--l-max`, never above its own, on the deterministic in-memory network (SimNet);
//! - the match summary (`RelayEvent::MatchLcap`) names a spiky link and keeps the others' ceiling, without the event log;
//! - the lobby: the creator's pick, the server's bound, SetRoomOptions, the summary and the pings in the responses;
//! - `lcap_lines_for_the_cpp_app` writes tests/golden/lobby_lcap.txt (BLT2_GOLDEN_REGEN=1), which
//!   app20/tests/app_tests/test_lcap.cpp parses and re-emits byte for byte.
//! The rule itself has unit tests in src/lcap.rs and its replaysim validation in examples/lcap_rec.rs.

use std::net::IpAddr;

use blt2_net::impair::{ImpairConfig, Impairer, OutagePlan};
use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::{LPolicy, RelayConfig, RelayEvent};
use blt2_net::simnet::SimNet;

/// Eight stations on `good` links (one replaced by `bad` for slot 3), the relay's policy `pol`, the room's own
/// ceiling `room_l_max`. Returns the net after the lobby and `secs` of match.
fn sim(good: &str, bad: Option<&str>, pol: LPolicy, room_l_max: Option<u32>, secs: f64, summary: bool) -> SimNet {
    let cfg = ProbeConfig { stations: 8, lobby_secs: 8.0, run_secs: secs, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    rc.l_policy = pol;
    rc.match_summary = summary;
    let g = ImpairConfig::parse(good).unwrap();
    let mut net = SimNet::new(&cfg, rc, &g, &g);
    if let Some(b) = bad {
        let imp = ImpairConfig::parse(b).unwrap();
        let plan = OutagePlan::new(imp.outage.clone(), imp.seed ^ (3u64 * 977)).for_link(&imp, net.now);
        net.up[3] = Impairer::with_outage(imp.clone(), plan.clone());
        net.down[3] = Impairer::with_outage(imp, plan);
    }
    if let Some(l) = room_l_max {
        let room = net.room;
        net.relay.set_room_l_max(room, l);
    }
    net
}

/// The L the room's DataSharing session runs with, once it is open.
fn l_in_force(net: &mut SimNet) -> u32 {
    let end = net.start_us() + 14_000_000;
    net.run_until(end);
    net.relay.ds_state(net.room).expect("DataSharing open").2
}

#[test]
fn relay_uses_the_room_ceiling_below_its_own() {
    // 60 ms each way: the automatic L wants about 8 (133 ms)
    let far = "delay=60,jitter=1,seed=3";
    let mut a = sim(far, None, LPolicy::auto(9), None, 20.0, false);
    let l_free = l_in_force(&mut a);
    assert!(l_free >= 8, "the relay's own ceiling 9: L {}", l_free);
    let mut b = sim(far, None, LPolicy::auto(9), Some(4), 20.0, false);
    assert_eq!(l_in_force(&mut b), 4, "the room's own ceiling (67 ms)");
    assert_eq!(b.relay.l_policy_for(b.room), LPolicy::Auto { min: 2, max: 4, history_s: 60.0 });
    // the server's --l-max stays the hard bound: a room ceiling above it is cut to it
    let mut c = sim(far, None, LPolicy::auto(5), Some(9), 20.0, false);
    assert_eq!(l_in_force(&mut c), 5);
    assert_eq!(c.relay.l_policy_for(c.room), LPolicy::Auto { min: 2, max: 5, history_s: 60.0 });
    // a fixed --l has no automatic ceiling: the room's is ignored
    let mut d = sim(far, None, LPolicy::Fixed(3), Some(7), 20.0, false);
    assert_eq!(l_in_force(&mut d), 3);
    assert_eq!(d.relay.l_policy_for(d.room), LPolicy::Fixed(3));
}

fn summaries(net: &mut SimNet) -> Vec<(MatchLcap, Vec<blt2_net::lcap::SlotRtt>)> {
    let rep = net.run_probe(3.0);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    let (now, room) = (net.now, net.room);
    net.relay.close_room(now, room);
    net.relay
        .take_events()
        .into_iter()
        .filter_map(|e| match e {
            RelayEvent::MatchLcap { sum, rtt, .. } => Some((sum, rtt)),
            _ => None,
        })
        .collect()
}

#[test]
fn the_match_summary_names_a_spiky_link_without_the_event_log() {
    let good = "delay=8,jitter=2,seed=21";
    // the spiky stretch of the SLOWLOG test (40 s of held packets, like the live 6 Nov session)
    let bad = "delay=15,jitter=3,poutage=1.5:80:190:hold,start=50000,stop=90000,seed=7";
    let mut net = sim(good, Some(bad), LPolicy::auto(5), None, 150.0, true);
    let s = summaries(&mut net);
    println!("{:?}", s);
    assert_eq!(s.len(), 1, "one summary per DataSharing session: {:?}", s);
    let (m, rtt) = &s[0];
    assert!(m.secs >= 120, "{:?}", m);
    assert!(m.slow_pct >= 5, "the spiky stretch slowed the room: {:?}", m);
    assert_eq!(m.cause, "link", "{:?}", m);
    assert_eq!(m.slots, vec![3]);
    assert_eq!(m.rec_l, m.l_max, "CILA RV-1: lockstep keeps the ceiling in use (the others need only L 3), never a higher one or a lower one: {:?}", m);
    assert_eq!(m.l_max, 5);
    assert!(!m.late_fill);
    assert_eq!(rtt.len(), 8, "every member's session round trip: {:?}", rtt);
    // all clean: smooth, nobody named
    let mut net = sim(good, None, LPolicy::auto(5), None, 60.0, true);
    let s = summaries(&mut net);
    assert_eq!(s.len(), 1);
    assert_eq!(s[0].0.cause, "none", "{:?}", s[0].0);
    assert!(s[0].0.slots.is_empty());
    assert_eq!(s[0].0.slow_pct, 0);
    // off (RelayConfig::lan()/dedicated()): no event
    let mut net = sim(good, None, LPolicy::auto(5), None, 60.0, false);
    assert!(summaries(&mut net).is_empty());
}

// ------------------------------------------------------------------ lobby

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

fn create(l: &mut Lobby, name: &str, l_max: Option<u32>) -> (String, String, ServerResponseExt) {
    let req = ClientRequest::CreateRoom {
        room_name: format!("{} odasi", name),
        player_name: name.into(),
        client_ip_override: None,
        client_build: None,
        net_proto: Some(2),
    };
    let r = l.handle_ext(req, RequestExt { l_max, ..Default::default() }, ip());
    let x = l.extend(r.clone());
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap(), x),
        o => panic!("{:?}", o),
    }
}

fn lcap_of(x: &ServerResponseExt) -> Option<RoomLcap> {
    match x {
        ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => room.lcap.clone(),
        _ => None,
    }
}

#[test]
fn lobby_keeps_the_pick_under_the_server_bound() {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.l_max_bound = 6;
    let mut l = Lobby::new(cfg, None);
    let (a, ta, x) = create(&mut l, "Ali", Some(8));
    let lc = lcap_of(&x).expect("an LCAP room");
    assert_eq!((lc.l_max, lc.bound), (6, 6), "the pick 8 (133 ms) cut to the server's bound");
    let (b, _, x) = create(&mut l, "Bob", None);
    assert!(lcap_of(&x).is_none(), "an app before 3.1: the response as before");
    let (_, _, x) = create(&mut l, "Can", Some(1));
    assert_eq!(lcap_of(&x).unwrap().l_max, 2, "below the stepper: 33 ms (ruling 111)");
    // the room list: the ceiling of the LCAP rooms only
    let r = l.handle(ClientRequest::ListRooms, ip());
    let list = l.extend(r);
    let ServerResponseExt::RoomList { rooms, .. } = list else { panic!() };
    let lm: Vec<(String, Option<u32>)> = rooms.iter().map(|r| (r.s.room_id.clone(), r.l_max)).collect();
    assert_eq!(lm, vec![(a.clone(), Some(6)), (b.clone(), None), ("ODA-003".into(), Some(2))]);
    // the owner lowers it; a value outside the stepper is clamped
    let opts = |room: &str, tok: &str, v: u32| ClientRequest::SetRoomOptions {
        room_id: room.into(),
        slot: 0,
        player_token: Some(tok.into()),
        l_max: Some(v),
        cush: None,
        turbo: None,
    };
    let r = l.handle(opts(&a, &ta, 4), ip());
    let x = l.extend(r);
    assert_eq!(lcap_of(&x).unwrap().l_max, 4);
    let r = l.handle(opts(&a, &ta, 0), ip());
    let x = l.extend(r);
    assert_eq!(lcap_of(&x).unwrap().l_max, 2);
    let r = l.handle(opts(&a, &ta, 2), ip());
    let x = l.extend(r);
    assert_eq!(lcap_of(&x).unwrap().l_max, 2, "33 ms is a legal pick");
    // --lcap off: l_max ignored, SetRoomOptions refused
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.lcap = false;
    let mut l = Lobby::new(cfg, None);
    let (a, ta, x) = create(&mut l, "Ali", Some(7));
    assert!(lcap_of(&x).is_none());
    match l.handle(opts(&a, &ta, 4), ip()) {
        ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby::lobby_lcap::ERR_LCAP_OFF),
        o => panic!("{:?}", o),
    }
}

/// 3.6 C-PAY-ODA: the room's "Yetişme payı" (owner 7 Dec 2026): CreateRoom `cush` sets it, the owner's SetRoomOptions `cush` changes
/// it outside a match (CUSH_PLAYER = "Oyuncu"; a value outside the choices leaves it as it is), every member's room state carries it
/// (absent = "Oyuncu": such a room's lines are as before), a member that is not the owner and a running match are refused.
#[test]
fn lobby_keeps_the_room_cush() {
    let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
    let create_c = |l: &mut Lobby, name: &str, cush: Option<u32>| {
        let req = ClientRequest::CreateRoom {
            room_name: format!("{} odasi", name),
            player_name: name.into(),
            client_ip_override: None,
            client_build: None,
            net_proto: Some(2),
        };
        let r = l.handle_ext(req, RequestExt { l_max: Some(5), cush, ..Default::default() }, ip());
        let x = l.extend(r.clone());
        match r {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap(), x),
            o => panic!("{:?}", o),
        }
    };
    let (a, ta, x) = create_c(&mut l, "Ali", Some(4));
    assert_eq!(lcap_of(&x).unwrap().cush, Some(4));
    let (_, _, x) = create_c(&mut l, "Bob", None);
    assert_eq!(lcap_of(&x).unwrap().cush, None, "no cush: Oyuncu");
    let (_, _, x) = create_c(&mut l, "Can", Some(CUSH_PLAYER));
    assert_eq!(lcap_of(&x).unwrap().cush, None, "CUSH_PLAYER: Oyuncu");
    let (_, _, x) = create_c(&mut l, "Deniz", Some(3));
    assert_eq!(lcap_of(&x).unwrap().cush, None, "3 is no choice: Oyuncu");
    // a member joins: it sees the room's number
    let j = l.handle(
        ClientRequest::JoinRoom { room_id: a.clone(), player_name: "Ekin".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        "192.168.1.21".parse().unwrap(),
    );
    let (tj, xj) = match &j {
        ServerResponse::JoinedRoom { player_token, .. } => (player_token.clone().unwrap(), l.extend(j.clone())),
        o => panic!("{:?}", o),
    };
    assert_eq!(lcap_of(&xj).unwrap().cush, Some(4));
    let opts = |tok: &str, slot: u8, l_max: Option<u32>, cush: Option<u32>| ClientRequest::SetRoomOptions {
        room_id: a.clone(),
        slot,
        player_token: Some(tok.into()),
        l_max,
        cush,
        turbo: None,
    };
    let cush_now = |l: &mut Lobby| {
        let r = l.handle(ClientRequest::PollRoom { room_id: a.clone(), slot: 1, player_token: Some(tj.clone()) }, ip());
        lcap_of(&l.extend(r)).unwrap().cush
    };
    for (req, want) in [(Some(0), Some(0)), (Some(2), Some(2)), (Some(7), Some(2)), (None, Some(2)), (Some(CUSH_PLAYER), None), (Some(1), Some(1))] {
        let r = l.handle(opts(&ta, 0, None, req), ip());
        assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
        assert_eq!(cush_now(&mut l), want, "SetRoomOptions cush {:?}", req);
    }
    // the ceiling alone leaves the cush; the cush alone leaves the ceiling
    let r = l.handle(opts(&ta, 0, Some(3), None), ip());
    let lc = lcap_of(&l.extend(r)).unwrap();
    assert_eq!((lc.l_max, lc.cush), (3, Some(1)));
    // not the owner: refused, nothing changed
    match l.handle(opts(&tj, 1, None, Some(4)), ip()) {
        ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby::lobby_lcap::ERR_LCAP_NOT_HOST),
        o => panic!("{:?}", o),
    }
    assert_eq!(cush_now(&mut l), Some(1));
    // a running match: refused
    let _ = l.handle(ClientRequest::StartGame { room_id: a.clone(), slot: 0, player_token: Some(ta.clone()) }, ip());
    match l.handle(opts(&ta, 0, None, Some(4)), ip()) {
        ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby::lobby_lcap::ERR_LCAP_IN_GAME),
        o => panic!("{:?}", o),
    }
    assert_eq!(cush_now(&mut l), Some(1));
}

/// 3.6 TURBO-BOMBA: the room's turbo bomb key (3 Dec 2026, a lobby setting): CreateRoom `turbo` sets it (0 = off,
/// 1..=4 = on; anything else = off), the owner's SetRoomOptions `turbo` changes it outside a match (a value outside the choices leaves it as
/// it is; the ceiling or the cush alone leave it), every member's room state carries it (absent = off: such a room's lines are as before),
/// a member that is not the owner and a running match are refused; `--lcap off` keeps no turbo.
#[test]
fn lobby_keeps_the_room_turbo() {
    let mut l = Lobby::new(LobbyConfig::new(mode::LAN, "192.168.1.5".into()), None);
    let create_t = |l: &mut Lobby, name: &str, l_max: Option<u32>, turbo: Option<u32>| {
        let req = ClientRequest::CreateRoom {
            room_name: format!("{} odasi", name),
            player_name: name.into(),
            client_ip_override: None,
            client_build: None,
            net_proto: Some(2),
        };
        let r = l.handle_ext(req, RequestExt { l_max, turbo, ..Default::default() }, ip());
        let x = l.extend(r.clone());
        match r {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap(), x),
            o => panic!("{:?}", o),
        }
    };
    let (a, ta, x) = create_t(&mut l, "Ali", Some(5), Some(2));
    assert_eq!(lcap_of(&x).unwrap().turbo, Some(2));
    let (_, _, x) = create_t(&mut l, "Bob", Some(5), None);
    assert_eq!(lcap_of(&x).unwrap().turbo, None, "no turbo: off");
    let (_, _, x) = create_t(&mut l, "Can", Some(5), Some(0));
    assert_eq!(lcap_of(&x).unwrap().turbo, None, "0: off");
    let (_, _, x) = create_t(&mut l, "Deniz", Some(5), Some(5));
    assert_eq!(lcap_of(&x).unwrap().turbo, None, "5 is no choice: off");
    let (_, _, x) = create_t(&mut l, "Ece", None, Some(2));
    assert!(lcap_of(&x).is_none(), "no l_max: not an LCAP room, no turbo");
    let j = l.handle(
        ClientRequest::JoinRoom { room_id: a.clone(), player_name: "Ekin".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        "192.168.1.21".parse().unwrap(),
    );
    let (tj, xj) = match &j {
        ServerResponse::JoinedRoom { player_token, .. } => (player_token.clone().unwrap(), l.extend(j.clone())),
        o => panic!("{:?}", o),
    };
    assert_eq!(lcap_of(&xj).unwrap().turbo, Some(2), "a member sees the room's turbo");
    let opts = |tok: &str, slot: u8, l_max: Option<u32>, cush: Option<u32>, turbo: Option<u32>| ClientRequest::SetRoomOptions {
        room_id: a.clone(),
        slot,
        player_token: Some(tok.into()),
        l_max,
        cush,
        turbo,
    };
    let now = |l: &mut Lobby| {
        let r = l.handle(ClientRequest::PollRoom { room_id: a.clone(), slot: 1, player_token: Some(tj.clone()) }, ip());
        let lc = lcap_of(&l.extend(r)).unwrap();
        (lc.l_max, lc.cush, lc.turbo)
    };
    for (req, want) in [(Some(0), None), (Some(4), Some(4)), (Some(9), Some(4)), (None, Some(4)), (Some(1), Some(1))] {
        let r = l.handle(opts(&ta, 0, None, None, req), ip());
        assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
        assert_eq!(now(&mut l).2, want, "SetRoomOptions turbo {:?}", req);
    }
    let r = l.handle(opts(&ta, 0, Some(3), Some(2), None), ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    assert_eq!(now(&mut l), (3, Some(2), Some(1)), "the ceiling and the cush alone leave the turbo");
    match l.handle(opts(&tj, 1, None, None, Some(0)), ip()) {
        ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby::lobby_lcap::ERR_LCAP_NOT_HOST),
        o => panic!("{:?}", o),
    }
    assert_eq!(now(&mut l).2, Some(1));
    let _ = l.handle(ClientRequest::StartGame { room_id: a.clone(), slot: 0, player_token: Some(ta.clone()) }, ip());
    match l.handle(opts(&ta, 0, None, None, Some(0)), ip()) {
        ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby::lobby_lcap::ERR_LCAP_IN_GAME),
        o => panic!("{:?}", o),
    }
    assert_eq!(now(&mut l).2, Some(1));
    // --lcap off: the field is ignored
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.lcap = false;
    let mut l = Lobby::new(cfg, None);
    let (_, _, x) = create_t(&mut l, "Ali", Some(5), Some(2));
    assert!(lcap_of(&x).is_none());
}

/// tests/golden/lobby_lcap.txt: the requests and responses of LCAP + B10 as the apps and the server write them (serde,
/// `request_line`), for app20/tests/app_tests/test_lcap.cpp (it parses them and writes them back byte for byte).
#[test]
fn lcap_lines_for_the_cpp_app() {
    let mut lines = Vec::new();
    let create = ClientRequest::CreateRoom {
        room_name: "Ali'nin odası".into(),
        player_name: "Ali".into(),
        client_ip_override: Some("192.168.1.9".into()),
        client_build: Some("u3-app-3.1".into()),
        net_proto: Some(2),
    };
    let caps = SeatCaps { parent: true, lan_server: true, lan_port: Some(26790), hostmig: true };
    let poll = ClientRequest::PollRoom { room_id: "ODA-001".into(), slot: 1, player_token: Some("t".into()) };
    let reqs: Vec<(ClientRequest, RequestExt)> = vec![
        (create.clone(), RequestExt { l_max: Some(5), ..Default::default() }),
        (create.clone(), RequestExt { caps: Some(caps), rehome_of: Some("ODA-007@192.168.1.5:26790".into()), l_max: Some(9), ping_ms: None, watch: None, engine: None, take: false, com: None, sim: None, free: None, private: false, code: None, speed: None, cush: Some(4), turbo: Some(2), seed: false, dev: None, dlabel: None, stats: None, end: None }),
        (poll.clone(), RequestExt { ping_ms: Some(42), ..Default::default() }),
        (poll, RequestExt::default()),
        (
            ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: Some("t".into()), l_max: Some(6), cush: None, turbo: None },
            RequestExt::default(),
        ),
        (ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: None, l_max: None, cush: None, turbo: None }, RequestExt::default()),
        // 3.6 C-PAY-ODA: the room's "Yetişme payı" (a number; "Oyuncu" = CUSH_PLAYER) on SetRoomOptions and CreateRoom
        (
            ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: Some("t".into()), l_max: None, cush: Some(0), turbo: None },
            RequestExt::default(),
        ),
        (
            ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: Some("t".into()), l_max: Some(3), cush: Some(CUSH_PLAYER), turbo: None },
            RequestExt::default(),
        ),
        (create.clone(), RequestExt { l_max: Some(5), speed: Some(true), cush: Some(CUSH_PLAYER), ..Default::default() }),
        // 3.6 TURBO-BOMBA: the room's turbo bomb key (on = frames, off = 0) on SetRoomOptions and CreateRoom
        (
            ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: Some("t".into()), l_max: None, cush: None, turbo: Some(0) },
            RequestExt::default(),
        ),
        (
            ClientRequest::SetRoomOptions { room_id: "ODA-001".into(), slot: 0, player_token: Some("t".into()), l_max: None, cush: Some(1), turbo: Some(2) },
            RequestExt::default(),
        ),
        (create.clone(), RequestExt { l_max: Some(5), turbo: Some(2), ..Default::default() }),
    ];
    for (r, e) in &reqs {
        let line = request_line(r, e);
        let back: ClientRequest = serde_json::from_str(&line).unwrap();
        assert_eq!(&back, r);
        assert_eq!(&request_ext(&line).l_max, &e.l_max);
        assert_eq!(&request_ext(&line).ping_ms, &e.ping_ms);
        assert_eq!(&request_ext(&line).cush, &e.cush);
        assert_eq!(&request_ext(&line).turbo, &e.turbo);
        lines.push(format!("REQ {}", line));
    }
    let summary = |id: &str, l_max: Option<u32>, rehome: Option<&str>| RoomSummaryExt {
        s: RoomSummary {
            room_id: id.into(),
            room_name: "Ali'nin odası".into(),
            host_name: "Ali".into(),
            player_count: 2,
            max_players: 8,
            in_game: false,
            net_proto: Some(2),
            mode: Some("dedicated".into()),
        },
        features: Some(vec!["party".into()]),
        rehome_of: rehome.map(String::from),
        l_max, watch: None, spectators: None, spectators_max: None, match_age_s: None, com_seats: None, free_seats: None, private: None,
    };
    let player = |slot: u8, name: &str| LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: name.into(),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: slot == 0,
            is_host: slot == 0,
            net_state: None,
            rtt_ms: None,
        },
        owner_slot: None,
        caps: None,
        aid: None,
        slow: None, gone_why: None,
    };
    let room = |lcap: Option<RoomLcap>| RoomDetailExt {
        room_id: "ODA-001".into(),
        room_name: "Ali'nin odası".into(),
        max_players: 8,
        in_game: false,
        players: vec![player(0, "Ali"), player(1, "Ekin")],
        chat: vec!["[Sistem] Mac bitti, oda tekrar hazir.".into()],
        match_: None,
        lcap,
        bets: None, spectators: None, spectator_count: None, departed: None, takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None, cast_ok: None, cast: None, left_out: None,
    };
    let last = MatchLcap {
        secs: 300,
        slow_pct: 23,
        l_used: 5,
        l_max: 5,
        wanted_l: 11,
        cause: "link".into(),
        slots: vec![1],
        names: vec!["Ekin".into()],
        rec_l: 4,
        late_fill: false,
    };
    let resps = vec![
        ServerResponseExt::RoomList { latest: None,
            rooms: vec![summary("ODA-001", Some(5), None), summary("ODA-002", None, None), summary("ODA-003", Some(9), Some("ODA-007@192.168.1.5:26790"))], cast_rooms: None,
        },
        ServerResponseExt::RoomState {
            room: room(Some(RoomLcap { l_max: 5, bound: 9, live_l: Some(10), live_slot: Some(1), last: Some(last.clone()), cush: None, turbo: None })),
            launch: None,
        },
        ServerResponseExt::RoomState {
            room: room(Some(RoomLcap {
                l_max: 4,
                bound: 5,
                live_l: None,
                live_slot: None,
                last: Some(MatchLcap { cause: "none".into(), slots: vec![], names: vec![], slow_pct: 0, late_fill: true, rec_l: 4, ..last }),
                cush: Some(4), // 3.6 C-PAY-ODA
                turbo: Some(2), // 3.6 TURBO-BOMBA
            })),
            launch: None,
        },
        ServerResponseExt::JoinedRoom {
            assigned_slot: 1,
            room: room(Some(RoomLcap { l_max: 5, bound: 5, live_l: Some(3), live_slot: Some(0), last: None, cush: Some(0), turbo: None })),
            player_token: Some("t".into()),
        },
        ServerResponseExt::RoomState { room: room(None), launch: None },
    ];
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        // and the plain (pre-3.1) types still read it
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_lcap.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
