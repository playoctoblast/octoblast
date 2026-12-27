//! V3-HOSTMIG F2 (docs/V3_HOST_ROUNDOK_PLAN.md §3 F2, stage 2), lobby side:
//! per-room activation from the creator's caps, the match parent fixed at
//! StartGame, owner election at any time (also during a match), the relay's
//! HostStatue / ParentLost events, rehome_of, ROOM_MOVED after the server's
//! own suspension; rooms without host migration answer byte for byte as
//! before.

use std::net::IpAddr;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime};

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::{mode, role};
use blt2_net::relay::RelayEvent;
use blt2_net::server::RelayCmd;
use serde_json::Value;

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

/// (hostmig flag, members (slot, role)) of every OpenRoom the stub saw.
type Opens = Arc<Mutex<Vec<(Option<bool>, Vec<(u8, u8)>)>>>;

fn lobby_cfg(cfg: LobbyConfig) -> (Lobby, Opens) {
    let opens: Opens = Arc::new(Mutex::new(Vec::new()));
    let o = opens.clone();
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, hostmig, members, .. } = cmd {
                o.lock().unwrap().push((hostmig, members.iter().map(|m| (m.1, m.2)).collect()));
                let _ = reply.send(7);
            }
        }
    });
    (Lobby::new(cfg, Some(tx)), opens)
}

fn lobby(m: u8, hostmig: bool) -> (Lobby, Opens) {
    let mut c = LobbyConfig::new(m, "192.168.1.5".into());
    c.hostmig = hostmig;
    lobby_cfg(c)
}

fn desktop() -> SeatCaps {
    SeatCaps { parent: true, lan_server: true, lan_port: Some(26790), hostmig: true }
}

fn switch() -> SeatCaps {
    SeatCaps { parent: false, lan_server: false, lan_port: None, hostmig: true }
}

fn ext(caps: Option<SeatCaps>) -> RequestExt {
    RequestExt { caps, ..Default::default() }
}

fn create(l: &mut Lobby, name: &str, e: RequestExt) -> (String, String) {
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        e,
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
        ext(caps),
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => (assigned_slot, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn poll_r(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> ServerResponse {
    l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip())
}

/// The JSON the server writes for a poll.
fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> Value {
    let r = poll_r(l, room, slot, tok);
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn start(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> Value {
    let r = l.handle(ClientRequest::StartGame { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn leave(l: &mut Lobby, room: &str, slot: u8, tok: &str) {
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    assert!(matches!(r, ServerResponse::LeftRoom), "{:?}", r);
}

fn owner(v: &Value) -> Option<u64> {
    let room = &v["RoomState"]["room"];
    room["players"].as_array().unwrap().iter().find(|p| p["is_host"] == true).map(|p| p["slot"].as_u64().unwrap())
}

fn chat(v: &Value) -> Vec<String> {
    v["RoomState"]["room"]["chat"].as_array().unwrap().iter().map(|x| x.as_str().unwrap().to_string()).collect()
}

fn list(l: &mut Lobby) -> String {
    let r = l.handle(ClientRequest::ListRooms, ip());
    l.response_line(r)
}

#[test]
fn hostmig_only_for_a_room_whose_creator_asks() {
    let (mut l, opens) = lobby(mode::LAN, true);
    let (a, ta) = create(&mut l, "Ali", ext(None));
    let (b, tb) = create(&mut l, "Can", ext(Some(desktop())));
    join(&mut l, &a, "Veli", Some(desktop()));
    join(&mut l, &b, "Ece", None);
    let line = list(&mut l);
    let v: Value = serde_json::from_str(&line).unwrap();
    let rooms = v["RoomList"]["rooms"].as_array().unwrap();
    let fa = &rooms.iter().find(|r| r["room_id"] == a.as_str()).unwrap()["features"];
    let fb = &rooms.iter().find(|r| r["room_id"] == b.as_str()).unwrap()["features"];
    assert!(!fa.to_string().contains("hostmig"), "{}", line);
    assert!(fb.to_string().contains("hostmig"), "{}", line);
    // the room state lists caps only in the hostmig room; a legacy seat has none
    let sa = poll(&mut l, &a, 0, &ta);
    let sb = poll(&mut l, &b, 0, &tb);
    assert!(!sa.to_string().contains("caps"));
    assert_eq!(sb["RoomState"]["room"]["players"][0]["caps"]["hostmig"], true);
    assert!(sb["RoomState"]["room"]["players"][1].get("caps").is_none());
    // the relay gets the room's switch
    start(&mut l, &a, 0, &ta);
    start(&mut l, &b, 0, &tb);
    let o = opens.lock().unwrap().clone();
    assert_eq!(o.iter().map(|x| x.0).collect::<Vec<_>>(), vec![Some(false), Some(true)]);
    assert!(o.iter().all(|x| x.1.contains(&(0, role::PARENT)) && x.1.contains(&(1, role::CHILD))));
    // the match field only in the hostmig room
    let sa = poll(&mut l, &a, 0, &ta);
    let sb = poll(&mut l, &b, 0, &tb);
    assert!(sa["RoomState"]["room"].get("match").is_none());
    assert_eq!(sb["RoomState"]["room"]["match"], serde_json::json!({"parent_slot": 0}));
    // the server flag off: the caps are ignored
    let (mut l, opens) = lobby(mode::LAN, false);
    let (c, tc) = create(&mut l, "Can", ext(Some(desktop())));
    join(&mut l, &c, "Ece", Some(desktop()));
    assert!(!list(&mut l).contains("hostmig"));
    start(&mut l, &c, 0, &tc);
    assert_eq!(opens.lock().unwrap()[0].0, Some(false));
    assert!(!poll(&mut l, &c, 0, &tc).to_string().contains("caps"));
}

/// A whole script of requests and relay events, every response line with
/// the tokens blanked.
fn script(hostmig_cfg: bool, caps: Option<SeatCaps>) -> Vec<String> {
    let (mut l, _) = lobby(mode::LAN, hostmig_cfg);
    let mut out = Vec::new();
    // tokens and tickets are random per lobby
    let blank = |s: String, toks: &[String]| {
        let mut s = toks.iter().fold(s, |s, t| s.replace(t.as_str(), "TOKEN"));
        while let Some(i) = s.find("\"b2t1.") {
            let j = s[i + 1..].find('"').map_or(s.len(), |k| i + 1 + k);
            s.replace_range(i + 1..j, "TICKET");
        }
        s
    };
    let (r, t0) = create(&mut l, "Ali", ext(caps.clone()));
    let (s1, t1) = join(&mut l, &r, "Veli", caps.clone());
    let (s2, t2) = join(&mut l, &r, "Can", caps.clone());
    let toks = vec![t0.clone(), t1.clone(), t2.clone()];
    out.push(blank(list(&mut l), &toks));
    let st = start(&mut l, &r, 0, &t0).to_string();
    out.push(blank(st, &toks));
    l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "connected", rtt_ms: 5 });
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    l.on_relay_event(&RelayEvent::ParentLost { room: 7, slot: 0 });
    for (s, t) in [(0u8, &t0), (s1, &t1), (s2, &t2)] {
        let v = poll(&mut l, &r, s, t).to_string();
        out.push(blank(v, &toks));
    }
    leave(&mut l, &r, 0, &t0);
    let v = poll(&mut l, &r, s1, &t1).to_string();
    out.push(blank(v, &toks));
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    let v = poll(&mut l, &r, s2, &t2).to_string();
    out.push(blank(v, &toks));
    let v = l.handle(ClientRequest::PollRoom { room_id: "ODA-999".into(), slot: 0, player_token: None }, ip());
    out.push(l.response_line(v));
    out
}

#[test]
fn flag_off_and_rooms_without_caps_answer_byte_identically() {
    let base = script(false, None);
    assert_eq!(script(true, None), base, "flag on, T1 apps (no caps)");
    assert_eq!(script(false, Some(desktop())), base, "flag off, v3 apps");
    let on = script(true, Some(desktop()));
    assert_ne!(on, base);
}

#[test]
fn match_parent_is_fixed_and_the_owner_is_elected_in_a_match() {
    let (mut l, _) = lobby(mode::LAN, true);
    let (r, t0) = create(&mut l, "Ali", ext(Some(desktop())));
    let (s1, t1) = join(&mut l, &r, "Swi", Some(switch()));
    let (s2, t2) = join(&mut l, &r, "Leg", None);
    let v = start(&mut l, &r, 0, &t0);
    assert_eq!(v["RoomState"]["launch"]["role"], "parent");
    // the owner leaves during the match: the Switch (parent=false) is
    // skipped, the legacy desktop (caps absent = parent) owns the room
    leave(&mut l, &r, 0, &t0);
    let v1 = poll(&mut l, &r, s1, &t1);
    assert_eq!(owner(&v1), Some(s2 as u64));
    assert!(chat(&v1).iter().any(|c| c == "[Sistem] Oda sahibi artik Leg."), "{:?}", chat(&v1));
    // launches keep the match's roles: parent slot 0, both children
    for (s, t) in [(s1, &t1), (s2, &t2)] {
        let v = poll(&mut l, &r, s, t);
        let li = &v["RoomState"]["launch"];
        assert_eq!((li["role"].as_str(), li["host_slot"].as_u64()), (Some("child"), Some(0)), "slot {}", s);
        assert!(Ticket::parse(li["ticket"].as_str().unwrap()).is_some());
        assert_eq!(v["RoomState"]["room"]["match"]["parent_slot"], 0);
    }
    // a non-owner cannot start; the match ends; the new owner starts and is the parent
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    let v = start(&mut l, &r, s1, &t1);
    assert!(v.to_string().contains("Sadece oda sahibi"), "{}", v);
    let v = start(&mut l, &r, s2, &t2);
    let li = &v["RoomState"]["launch"];
    assert_eq!((li["role"].as_str(), li["host_slot"].as_u64()), (Some("parent"), Some(s2 as u64)));
    assert_eq!(v["RoomState"]["room"]["match"], serde_json::json!({"parent_slot": s2}));
}

#[test]
fn host_statue_and_parent_lost_events() {
    let (mut l, opens) = lobby(mode::DEDICATED, true);
    let (r, t0) = create(&mut l, "Ali", ext(Some(desktop())));
    let (s1, t1) = join(&mut l, &r, "Veli", Some(desktop()));
    let (s2, t2) = join(&mut l, &r, "Can", Some(desktop()));
    start(&mut l, &r, 0, &t0);
    for s in [0, s1, s2] {
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s, state: "connected", rtt_ms: 9 });
    }
    l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 0, state: "gone", rtt_ms: 0 });
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    let v = poll(&mut l, &r, s1, &t1);
    assert_eq!(owner(&v), Some(s1 as u64), "the statue's seat cannot lead the room");
    assert_eq!(v["RoomState"]["room"]["match"], serde_json::json!({"parent_slot": 0, "host_statue": true}));
    let c = chat(&v);
    assert!(c.iter().any(|x| x == "[Sistem] Ali koptu; mac suruyor."), "{:?}", c);
    assert!(c.iter().any(|x| x == "[Sistem] Oda sahibi artik Veli."), "{:?}", c);
    assert_eq!(v["RoomState"]["launch"]["host_slot"], 0);
    // the old host is still seated (it may come back to the room)
    assert!(v["RoomState"]["room"]["players"].as_array().unwrap().iter().any(|p| p["slot"] == 0 && p["is_host"] == false));
    // the new owner leaves in the match: the statue's seat (still polling)
    // is not elected back while that match runs
    let r0 = poll(&mut l, &r, 0, &t0);
    assert_eq!(owner(&r0), Some(s1 as u64));
    leave(&mut l, &r, s1, &t1);
    let v = poll(&mut l, &r, s2, &t2);
    assert_eq!(owner(&v), Some(s2 as u64));
    let (s1, t1) = (s2, t2.clone());
    l.on_relay_event(&RelayEvent::ParentLost { room: 7, slot: 0 });
    let v = poll(&mut l, &r, s2, &t2);
    assert_eq!(v["RoomState"]["room"]["match"]["parent_lost"], true);
    assert!(chat(&v).iter().any(|x| x == "[Sistem] Host koptu; mac bitti."));
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    let v = poll(&mut l, &r, s2, &t2);
    assert!(v["RoomState"]["room"].get("match").is_none());
    let v = start(&mut l, &r, s1, &t1);
    assert_eq!(v["RoomState"]["launch"]["role"], "parent");
    let o = opens.lock().unwrap().clone();
    assert_eq!(o.len(), 2);
    assert!(o[1].1.contains(&(s1, role::PARENT)) && o[1].1.contains(&(0, role::CHILD)), "{:?}", o[1]);
    // events for another relay room or a room without hostmig do nothing
    let (b, tb) = create(&mut l, "Eda", ext(None));
    join(&mut l, &b, "Ozan", None);
    start(&mut l, &b, 0, &tb);
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    let vb = poll(&mut l, &b, 0, &tb);
    assert_eq!(owner(&vb), Some(0));
    assert!(!vb.to_string().contains("koptu"));
}

#[test]
fn an_absent_owner_is_replaced_after_host_absent_secs() {
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.hostmig = true;
    c.host_absent_secs = 1;
    let (mut l, _) = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", ext(Some(desktop())));
    let (s1, t1) = join(&mut l, &r, "Veli", Some(desktop()));
    assert_eq!(owner(&poll(&mut l, &r, s1, &t1)), Some(0));
    std::thread::sleep(Duration::from_millis(600));
    assert_eq!(owner(&poll(&mut l, &r, s1, &t1)), Some(0));
    std::thread::sleep(Duration::from_millis(600));
    let v = poll(&mut l, &r, s1, &t1);
    assert_eq!(owner(&v), Some(s1 as u64), "owner silent 1.2 s");
    // the old owner comes back: the new one stays (it is present)
    assert_eq!(owner(&poll(&mut l, &r, 0, &t0)), Some(s1 as u64));
}

#[test]
fn election_order_without_parent_caps_and_never_a_virtual_player() {
    // nobody with caps.parent left: the lowest real slot
    let (mut l, _) = lobby(mode::LAN, true);
    let (r, t0) = create(&mut l, "Ali", ext(Some(desktop())));
    let (s1, t1) = join(&mut l, &r, "Sw1", Some(switch()));
    join(&mut l, &r, "Sw2", Some(switch()));
    leave(&mut l, &r, 0, &t0);
    assert_eq!(owner(&poll(&mut l, &r, s1, &t1)), Some(s1 as u64));
    // a virtual player (party) is never the owner. CILA2 F-6: the party is
    // switched on here (its default is off in a `live-release` build, where
    // SetLocalPlayers was refused and this test failed); the election is
    // the same either way
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.hostmig = true;
    c.party = true;
    let (mut l, _) = lobby_cfg(c);
    let (r, t0) = create(&mut l, "Ali", ext(Some(desktop())));
    let (s1, t1) = join(&mut l, &r, "Sw1", Some(switch()));
    let lp = vec![LocalPlayerSpec { name: "Ikinci".into(), game_name: "Ikinci".into(), color: None }];
    let rr = l.handle(ClientRequest::SetLocalPlayers { room_id: r.clone(), slot: s1, player_token: Some(t1.clone()), players: lp }, ip());
    assert!(matches!(rr, ServerResponse::RoomState { .. }), "{:?}", rr);
    let (s3, t3) = join(&mut l, &r, "Des", Some(desktop()));
    assert_eq!(s3, 3, "slot 2 is the virtual player");
    leave(&mut l, &r, 0, &t0);
    assert_eq!(owner(&poll(&mut l, &r, s3, &t3)), Some(3));
}

#[test]
fn rehome_of_round_trip() {
    let (mut l, _) = lobby(mode::LAN, true);
    let tag = "ODA-003@192.168.1.5:26790";
    create(&mut l, "Ali", RequestExt { caps: Some(desktop()), rehome_of: Some(tag.into()), ..Default::default() });
    create(&mut l, "Can", RequestExt { caps: None, rehome_of: Some("ignored".into()), ..Default::default() });
    create(&mut l, "Ece", RequestExt { caps: Some(desktop()), rehome_of: Some("x".repeat(200)), ..Default::default() });
    let line = list(&mut l);
    let v: Value = serde_json::from_str(&line).unwrap();
    let rooms = v["RoomList"]["rooms"].as_array().unwrap();
    assert_eq!(rooms[0]["rehome_of"], tag);
    assert!(rooms[1].get("rehome_of").is_none());
    assert_eq!(rooms[2]["rehome_of"].as_str().unwrap().len(), 64);
}

#[test]
fn room_moved_after_the_servers_own_suspension() {
    let (mut l, opens) = lobby(mode::LAN, true);
    let (a, ta) = create(&mut l, "Ali", ext(Some(desktop())));
    let (b, tb) = create(&mut l, "Can", ext(None));
    join(&mut l, &a, "Veli", Some(desktop()));
    start(&mut l, &a, 0, &ta);
    drop(opens);
    let t0 = Instant::now();
    let w0 = SystemTime::now();
    assert!(l.heartbeat_at(t0, w0).is_empty());
    assert!(l.heartbeat_at(t0 + Duration::from_secs(4), w0 + Duration::from_secs(4)).is_empty());
    // monotonic clock stopped (system sleep), the wall clock ran 6 s
    let moved = l.heartbeat_at(t0 + Duration::from_millis(4_020), w0 + Duration::from_secs(10));
    assert_eq!(moved, vec![a.clone()]);
    let r = poll_r(&mut l, &a, 0, &ta);
    let line = l.response_line(r);
    assert_eq!(line, format!("{{\"Error\":{{\"message\":\"{}\",\"code\":\"ROOM_MOVED\"}}}}", blt2_net::lobby::ERR_ROOM_MOVED));
    // the room without hostmig is untouched
    assert_eq!(owner(&poll(&mut l, &b, 0, &tb)), Some(0));
    // dedicated mode: nothing moves
    let (mut d, _) = lobby(mode::DEDICATED, true);
    let (c, tc) = create(&mut d, "Ali", ext(Some(desktop())));
    let t0 = Instant::now();
    d.heartbeat_at(t0, w0);
    assert!(d.heartbeat_at(t0 + Duration::from_secs(9), w0 + Duration::from_secs(9)).is_empty());
    assert_eq!(owner(&poll(&mut d, &c, 0, &tc)), Some(0));
    // flag off: nothing moves
    let (mut f, _) = lobby(mode::LAN, false);
    let (e, te) = create(&mut f, "Ali", ext(Some(desktop())));
    f.heartbeat_at(t0, w0);
    assert!(f.heartbeat_at(t0 + Duration::from_secs(9), w0 + Duration::from_secs(9)).is_empty());
    assert_eq!(owner(&poll(&mut f, &e, 0, &te)), Some(0));
}

#[test]
fn request_ext_and_request_line() {
    let c = ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: Some("v3".into()), net_proto: Some(2) };
    let e = RequestExt { caps: Some(desktop()), rehome_of: Some("ODA-001@10.0.0.2:26790".into()), ..Default::default() };
    let line = request_line(&c, &e);
    assert_eq!(
        line,
        r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null,"client_build":"v3","net_proto":2,"caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true},"rehome_of":"ODA-001@10.0.0.2:26790"}}"#
    );
    assert_eq!(serde_json::from_str::<ClientRequest>(&line).unwrap(), c, "the base request still parses");
    assert_eq!(request_ext(&line), e);
    assert_eq!(request_line(&c, &RequestExt::default()), serde_json::to_string(&c).unwrap());
    let j = ClientRequest::JoinRoom { room_id: "ODA-001".into(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None };
    let jl = request_line(&j, &e);
    assert!(jl.contains("\"caps\"") && !jl.contains("rehome_of"), "{}", jl);
    assert_eq!(request_ext(&jl).caps, Some(desktop()));
    let p = ClientRequest::ListRooms;
    assert_eq!(request_line(&p, &e), "\"ListRooms\"");
    assert_eq!(request_ext("{\"CreateRoom\":{\"caps\":7}}"), RequestExt::default());
    assert_eq!(request_ext("garbage"), RequestExt::default());
}
