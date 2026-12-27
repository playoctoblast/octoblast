//! 3.5 SEY-7: the lobby's spectator verbs (`src/lobby_spect.rs`; docs/v35/SEY-7.md, docs/v31/SEY_PROTOCOL.md §4).
//!
//! - SpectateRoom / PollSpectate / LeaveSpectate / Spectating, the room list and room detail fields, `watch` on
//!   Create/Join, `engine` on StartGame, the `SPECT_*` codes, the caps (8 per room, 32 per server);
//! - tickets: SetSpect right after OpenRoom, one AddSpectator per registered spectator of the parent's watch, the
//!   ticket text `b2t1.<id>.<secret>`; `mode "now"` during a match; the state machine;
//! - **spectators are outside `players`**: the same scenario with 0 and with 8 spectators gives byte-identical player
//!   lines (player list, `max_players`, `player_count`, owner election after the owner leaves or becomes a host statue,
//!   the chat, the launch instructions): `spectators_do_not_change_what_the_players_see`; the 9th... player still
//!   cannot join, the 8th still can with 8 spectators in the room;
//! - 3.0 / 3.1 lines: a 3.1 client (no `watch`, no `engine`) gets byte-identical answers from a `--spectate on` server
//!   and a `--spectate off` one, and `lobby_spect.txt` (golden, both directions) is written by serde and read back;
//! - START_TIMEOUT and the 30 s poll timeout are unit tests in `src/lobby_spect.rs` (they need the lobby's clock).

use std::net::IpAddr;
use std::sync::{Arc, Mutex};

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::server::RelayCmd;
use serde_json::Value;

const W: &str = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
const W2: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

/// What the stub relay saw.
type Cmds = Arc<Mutex<Vec<String>>>;

fn lobby_with(mut cfg: LobbyConfig) -> (Lobby, Cmds) {
    cfg.create_burst = 0.0;
    cfg.join_burst = 0.0;
    cfg.max_rooms_per_ip = 100;
    cfg.max_players_per_ip = 1000;
    let cmds: Cmds = Arc::new(Mutex::new(Vec::new()));
    let c = cmds.clone();
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        let mut next = 7u32;
        for cmd in rx {
            let s = match cmd {
                RelayCmd::OpenRoom { reply, members, .. } => {
                    let rr = next;
                    next += 1;
                    let _ = reply.send(rr);
                    format!("open {} members={}", rr, members.len())
                }
                RelayCmd::SetSpect { room, watch8, host_engine } => {
                    format!("setspect {} {} engine={}", room, blt2_net::util::hex(&watch8), host_engine)
                }
                RelayCmd::AddSpectator { room, spect, ticket } => format!("add {} {} {}", room, spect, blt2_net::util::hex(&ticket.id)),
                RelayCmd::RemoveSpectator { room, spect } => format!("remove {} {}", room, spect),
                RelayCmd::CloseRoom(r) => format!("close {}", r),
                RelayCmd::SetVirtuals { room, .. } => format!("virtuals {}", room),
                RelayCmd::SetRoomLMax { room, l_max } => format!("lmax {} {}", room, l_max),
                _ => "other".to_string(),
            };
            c.lock().unwrap().push(s);
        }
    });
    (Lobby::new(cfg, Some(tx)), cmds)
}

fn dedicated(spectate: bool, hostmig: bool) -> (Lobby, Cmds) {
    let mut c = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
    c.spectate = spectate;
    c.hostmig = hostmig;
    lobby_with(c)
}

fn cmds(c: &Cmds) -> Vec<String> {
    // the stub thread is fast; the lobby waits for the OpenRoom reply, so this is ordered after it
    std::thread::sleep(std::time::Duration::from_millis(30));
    c.lock().unwrap().clone()
}

fn hm() -> SeatCaps {
    SeatCaps { parent: true, lan_server: true, lan_port: None, hostmig: true }
}

fn create(l: &mut Lobby, name: &str, watch: Option<&str>, caps: Option<SeatCaps>) -> (String, String) {
    let ext = RequestExt { watch: watch.map(|w| w.to_string()), caps, ..Default::default() };
    let r = l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext,
        ip(),
    );
    match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, room: &str, name: &str, watch: Option<&str>, caps: Option<SeatCaps>) -> Result<(u8, String), String> {
    let ext = RequestExt { watch: watch.map(|w| w.to_string()), caps, ..Default::default() };
    match l.handle_ext(
        ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext,
        ip(),
    ) {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => Ok((assigned_slot, player_token.unwrap())),
        ServerResponse::Error { message } => Err(message),
        o => panic!("{:?}", o),
    }
}

fn start(l: &mut Lobby, room: &str, slot: u8, tok: &str, engine: Option<&str>) -> Value {
    let ext = RequestExt { engine: engine.map(|e| e.to_string()), ..Default::default() };
    let r = l.handle_ext(ClientRequest::StartGame { room_id: room.into(), slot, player_token: Some(tok.into()) }, ext, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn poll(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> Value {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn list(l: &mut Lobby) -> Value {
    let r = l.handle(ClientRequest::ListRooms, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn spectate(l: &mut Lobby, room: &str, name: &str, watch: &str, mode_: &str) -> Value {
    let r = l.handle(
        ClientRequest::SpectateRoom {
            room_id: room.into(),
            player_name: name.into(),
            client_build: Some("u3-app-3.5".into()),
            net_proto: Some(2),
            watch: watch.into(),
            mode: mode_.into(),
        },
        ip(),
    );
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn poll_spect(l: &mut Lobby, room: &str, spect: u64, tok: &str) -> Value {
    let r = l.handle(ClientRequest::PollSpectate { room_id: room.into(), spect: spect as u8, spect_token: tok.into() }, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn leave_spect(l: &mut Lobby, room: &str, spect: u64, tok: &str) -> Value {
    let r = l.handle(ClientRequest::LeaveSpectate { room_id: room.into(), spect: spect as u8, spect_token: tok.into() }, ip());
    serde_json::from_str(&l.response_line(r)).unwrap()
}

fn tok_of(v: &Value) -> String {
    v["Spectating"]["spect_token"].as_str().unwrap().to_string()
}

fn code(v: &Value) -> String {
    v["Error"]["code"].as_str().unwrap_or("").to_string()
}

#[test]
fn a_watchable_room_is_listed_with_the_spectator_fields() {
    let (mut l, _) = dedicated(true, true);
    let (room, _t) = create(&mut l, "Ali", Some(W), Some(hm()));
    let v = list(&mut l);
    let r = &v["RoomList"]["rooms"][0];
    assert_eq!(r["room_id"], room.as_str());
    assert_eq!(r["features"], serde_json::json!(["party", "hostmig", "spectate"]));
    assert_eq!(r["watch"], &W[..16]);
    assert_eq!(r["spectators"], 0);
    assert_eq!(r["spectators_max"], 8);
    assert!(r.get("match_age_s").is_none(), "no match, no age");
    // a room whose owner sent no watch is not watchable: nothing new in its entry
    let (room2, _) = create(&mut l, "Bea", None, Some(hm()));
    let v = list(&mut l);
    let r2 = v["RoomList"]["rooms"].as_array().unwrap().iter().find(|r| r["room_id"] == room2.as_str()).unwrap();
    assert_eq!(r2["features"], serde_json::json!(["party", "hostmig"]));
    for k in ["watch", "spectators", "spectators_max", "match_age_s"] {
        assert!(r2.get(k).is_none(), "{}", k);
    }
    // a malformed watch reads as absent
    let line = r#"{"CreateRoom":{"room_name":"","player_name":"X","client_ip_override":null,"watch":"XYZ"}}"#;
    assert_eq!(request_ext(line).watch, None);
}

#[test]
fn registration_poll_leave_and_the_room_detail() {
    let (mut l, c) = dedicated(true, true);
    let (room, t0) = create(&mut l, "Ali", Some(W), Some(hm()));
    let a = spectate(&mut l, &room, "Izle1", W, "next");
    let s = &a["Spectating"];
    assert_eq!((s["spect"].as_u64(), s["view"]["state"].as_str(), s["view"]["in_game"].as_bool()), (Some(0), Some("waiting"), Some(false)));
    assert!(s["launch"].is_null() && s.get("launch").is_some(), "launch is written as null");
    assert_eq!(s["view"]["spectators"], 1);
    assert_eq!(s["view"]["spectators_max"], 8);
    assert_eq!(s["view"]["players"], serde_json::json!([{"name": "Ali"}]));
    let b = spectate(&mut l, &room, "", W, "now");
    assert_eq!(b["Spectating"]["spect"], 1, "the lowest free index");
    // an empty name becomes Izleyici<spect+1>
    let d = poll(&mut l, &room, 0, &t0);
    let det = &d["RoomState"]["room"];
    assert_eq!(det["spectators"], serde_json::json!(["Izle1", "Izleyici2"]));
    assert_eq!(det["spectator_count"], 2);
    assert_eq!(det["players"].as_array().unwrap().len(), 1, "spectators are never in players");
    // poll keeps the registration; leave frees the index (and it is reused)
    let (t_a, t_b) = (tok_of(&a), tok_of(&b));
    assert_eq!(poll_spect(&mut l, &room, 0, &t_a)["Spectating"]["spect"], 0);
    assert_eq!(leave_spect(&mut l, &room, 0, &t_a), serde_json::json!("LeftRoom"));
    assert_eq!(code(&poll_spect(&mut l, &room, 0, &t_a)), "SPECT_NOT_FOUND");
    assert_eq!(leave_spect(&mut l, &room, 0, &t_a), serde_json::json!("LeftRoom"), "leaving twice is fine");
    let again = spectate(&mut l, &room, "Yeni", W, "next");
    assert_eq!(again["Spectating"]["spect"], 0);
    // a wrong token: refused, the registration stays
    assert_eq!(code(&poll_spect(&mut l, &room, 1, "nope")), "SPECT_NOT_FOUND");
    assert_eq!(code(&leave_spect(&mut l, &room, 1, "nope")), "SPECT_NOT_FOUND");
    assert_eq!(poll_spect(&mut l, &room, 1, &t_b)["Spectating"]["spect"], 1);
    // a spectator's token opens no player slot
    let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t_b.clone()) }, ip());
    assert!(matches!(r, ServerResponse::Error { .. }), "{:?}", r);
    // nothing reached the relay (no match)
    assert!(cmds(&c).is_empty());
}

#[test]
fn start_makes_the_room_watchable_and_issues_the_tickets() {
    let (mut l, c) = dedicated(true, true);
    let (room, t0) = create(&mut l, "Ali", Some(W), Some(hm()));
    let (s1, t1) = join(&mut l, &room, "Bea", Some(W2), Some(hm())).unwrap();
    let a = spectate(&mut l, &room, "A", W, "now");
    let other = spectate(&mut l, &room, "B", W2, "now");
    assert_eq!(code(&other), "SPECT_BUILD", "the room's watch is the owner's");
    let v = start(&mut l, &room, 0, &t0, Some("jit-a64"));
    assert!(v["RoomState"]["launch"].get("ticket").is_some(), "{}", v);
    let log = cmds(&c);
    // OpenRoom, then SetSpect (the parent's watch8, engine index of jit-a64 = 0), then one AddSpectator
    assert!(log[0].starts_with("open 7"), "{:?}", log);
    assert_eq!(log[1], format!("setspect 7 {} engine=0", blt2_net::util::hex(&hex_bytes(&W[..16]))), "{:?}", log);
    assert!(log[2].starts_with("add 7 0 "), "{:?}", log);
    assert_eq!(log.len(), 3, "{:?}", log);
    // the spectator's poll: state ticket, the ticket, the relay room; relay_addr absent
    let p = poll_spect(&mut l, &room, 0, &tok_of(&a));
    let s = &p["Spectating"];
    assert_eq!(s["view"]["state"], "ticket");
    assert_eq!(s["view"]["in_game"], true);
    assert!(s["view"]["match_age_s"].is_u64());
    let ticket = s["launch"]["ticket"].as_str().unwrap();
    assert!(ticket.starts_with("b2t1.") && ticket.len() == 5 + 32 + 1 + 64, "{}", ticket);
    assert_eq!(s["launch"]["relay_room"], 7);
    assert!(s["launch"].get("relay_addr").is_none());
    assert_eq!(poll_spect(&mut l, &room, 0, &tok_of(&a))["Spectating"]["launch"]["ticket"], ticket, "the same ticket until the relay room closes");
    // the room list during the match: watch = the match parent's, age present, in_game
    let lv = list(&mut l);
    let r = &lv["RoomList"]["rooms"][0];
    assert_eq!((r["in_game"].as_bool(), r["watch"].as_str(), r["spectators"].as_u64()), (Some(true), Some(&W[..16]), Some(1)));
    assert!(r["match_age_s"].is_u64());
    // detail during a match: the count, no names
    let d = poll(&mut l, &room, s1, &t1);
    assert_eq!(d["RoomState"]["room"]["spectator_count"], 1);
    assert!(d["RoomState"]["room"].get("spectators").is_none());
    // mode "now" during the match: a ticket at once; "next": waiting
    let n = spectate(&mut l, &room, "Late", W, "now");
    assert_eq!(n["Spectating"]["view"]["state"], "ticket");
    assert_eq!(n["Spectating"]["launch"]["relay_room"], 7);
    let w = spectate(&mut l, &room, "Next", W, "next");
    assert_eq!((w["Spectating"]["view"]["state"].as_str(), w["Spectating"]["launch"].is_null()), (Some("waiting"), true));
    // the match ends: tickets void, back to waiting; the next StartGame tickets everybody (a new relay room)
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    let p = poll_spect(&mut l, &room, 0, &tok_of(&a));
    assert_eq!((p["Spectating"]["view"]["state"].as_str(), p["Spectating"]["launch"].is_null()), (Some("waiting"), true));
    let _ = start(&mut l, &room, 0, &t0, Some("interp"));
    let log = cmds(&c);
    assert!(log.iter().any(|x| x.starts_with("setspect 8 ") && x.ends_with("engine=1")), "{:?}", log);
    assert_eq!(log.iter().filter(|x| x.starts_with("add 8 ")).count(), 3, "{:?}", log);
    let p = poll_spect(&mut l, &room, 0, &tok_of(&a));
    assert_eq!(p["Spectating"]["launch"]["relay_room"], 8);
}

fn hex_bytes(h: &str) -> [u8; 8] {
    let mut o = [0u8; 8];
    for i in 0..8 {
        o[i] = u8::from_str_radix(&h[2 * i..2 * i + 2], 16).unwrap();
    }
    o
}

#[test]
fn a_match_whose_parent_sent_no_engine_or_no_watch_is_unwatchable() {
    // no engine
    let (mut l, c) = dedicated(true, true);
    let (room, t0) = create(&mut l, "Ali", Some(W), Some(hm()));
    let a = spectate(&mut l, &room, "A", W, "now");
    start(&mut l, &room, 0, &t0, None);
    let log = cmds(&c);
    assert!(!log.iter().any(|x| x.starts_with("setspect") || x.starts_with("add")), "{:?}", log);
    let p = poll_spect(&mut l, &room, 0, &tok_of(&a));
    assert_eq!(p["Spectating"]["view"]["state"], "unwatchable");
    assert!(p["Spectating"]["launch"].is_null());
    // the running match is no longer listed as watchable, and a new registration is refused
    let v = list(&mut l);
    assert_eq!(v["RoomList"]["rooms"][0]["features"], serde_json::json!(["party", "hostmig"]));
    assert_eq!(code(&spectate(&mut l, &room, "B", W, "now")), "SPECT_OFF");
    // the match ends: waiting again
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    assert_eq!(poll_spect(&mut l, &room, 0, &tok_of(&a))["Spectating"]["view"]["state"], "waiting");

    // a parent that sent no watch (a 3.0 owner): the room is not watchable at all
    let (mut l, c) = dedicated(true, true);
    let (room, t0) = create(&mut l, "Ali", None, Some(hm()));
    assert_eq!(code(&spectate(&mut l, &room, "A", W, "next")), "SPECT_OFF");
    start(&mut l, &room, 0, &t0, Some("interp"));
    assert!(!cmds(&c).iter().any(|x| x.starts_with("setspect")));
}

#[test]
fn off_lan_and_unknown_rooms() {
    // --spectate off: SPECT_OFF, nothing listed, 3.1 bytes
    let (mut l, _) = dedicated(false, true);
    let (room, _) = create(&mut l, "Ali", Some(W), Some(hm()));
    assert_eq!(code(&spectate(&mut l, &room, "A", W, "now")), "SPECT_OFF");
    assert_eq!(code(&poll_spect(&mut l, &room, 0, "x")), "SPECT_OFF");
    assert_eq!(code(&leave_spect(&mut l, &room, 0, "x")), "SPECT_OFF");
    let r = &list(&mut l)["RoomList"]["rooms"][0];
    assert_eq!(r["features"], serde_json::json!(["party", "hostmig"]));
    assert!(r.get("watch").is_none());
    // a LAN server never has spectators even with the flag
    let mut c = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    c.spectate = true;
    let (mut l, _) = lobby_with(c);
    let (room, _) = create(&mut l, "Ali", Some(W), Some(hm()));
    assert_eq!(code(&spectate(&mut l, &room, "A", W, "now")), "SPECT_OFF");
    assert!(list(&mut l)["RoomList"]["rooms"][0].get("watch").is_none());
    // unknown room / bad values
    let (mut l, _) = dedicated(true, true);
    assert_eq!(code(&spectate(&mut l, "ODA-999", "A", W, "now")), "SPECT_NOT_FOUND");
    let (room, _) = create(&mut l, "Ali", Some(W), None);
    let bad = spectate(&mut l, &room, "A", "xyz", "now");
    assert!(bad["Error"]["message"].is_string() && code(&bad).is_empty(), "{}", bad);
    let bad = spectate(&mut l, &room, "A", W, "tomorrow");
    assert!(bad["Error"]["message"].is_string() && code(&bad).is_empty(), "{}", bad);
    // the messages
    assert_eq!(spectate(&mut l, "ODA-999", "A", W, "now")["Error"]["message"], "Izleyici kaydi bulunamadi.");
    assert_eq!(spectate(&mut l, &room, "A", W2, "now")["Error"]["message"], "Bu oda baska bir surumde.");
}

#[test]
fn caps_eight_per_room_and_thirty_two_per_server() {
    let (mut l, _) = dedicated(true, false);
    let mut rooms = Vec::new();
    for i in 0..5 {
        rooms.push(create(&mut l, &format!("O{}", i), Some(W), None).0);
    }
    for k in 0..8 {
        assert!(spectate(&mut l, &rooms[0], &format!("S{}", k), W, "next")["Spectating"].is_object());
    }
    let full = spectate(&mut l, &rooms[0], "S8", W, "next");
    assert_eq!(code(&full), "SPECT_FULL");
    assert_eq!(full["Error"]["message"], "Izleyici yeri dolu (8/8).");
    // 3 more rooms fill 24 more: 32 in all; the 33rd is refused server-wide
    for r in &rooms[1..4] {
        for k in 0..8 {
            assert!(spectate(&mut l, r, &format!("S{}", k), W, "next")["Spectating"].is_object());
        }
    }
    let sf = spectate(&mut l, &rooms[4], "Z", W, "next");
    assert_eq!(code(&sf), "SPECT_SERVER_FULL");
    assert_eq!(sf["Error"]["message"], "Sunucuda izleyici yeri dolu (32/32).");
    // a leave frees a place
    let v = list(&mut l);
    assert_eq!(v["RoomList"]["rooms"][0]["spectators"], 8);
}

#[test]
fn eight_spectators_do_not_take_a_player_seat() {
    let (mut l, _) = dedicated(true, false);
    let (room, _t0) = create(&mut l, "P0", Some(W), None);
    for k in 0..8 {
        assert!(spectate(&mut l, &room, &format!("S{}", k), W, "next")["Spectating"].is_object());
    }
    for k in 1..8 {
        join(&mut l, &room, &format!("P{}", k), None, None).unwrap();
    }
    let r = join(&mut l, &room, "P8", None, None);
    assert_eq!(r.unwrap_err(), "Bu oda dolu (8/8)!", "max_players is 8 players, whatever the spectators");
    let v = list(&mut l);
    let r = &v["RoomList"]["rooms"][0];
    assert_eq!((r["player_count"].as_u64(), r["max_players"].as_u64(), r["spectators"].as_u64()), (Some(8), Some(8), Some(8)));
}

/// One scenario for the differential test: a host-migration room of three, a match, a host statue, the owner leaving,
/// the match's end. `n_spect` spectators register (a mix of "now" and "next"), poll, and leave at various points.
/// Returns the normalised lines the PLAYERS saw (spectator fields, tickets and tokens removed).
fn scenario(n_spect: usize) -> Vec<String> {
    let (mut l, _) = dedicated(true, true);
    let mut out = Vec::new();
    let norm = |l: &mut Lobby, r: ServerResponse| -> String {
        let mut v: Value = serde_json::from_str(&l.response_line(r)).unwrap();
        strip(&mut v);
        serde_json::to_string(&v).unwrap()
    };
    let (room, t0) = create(&mut l, "Ali", Some(W), Some(hm()));
    out.push(format!("{}", room));
    let mut specs: Vec<(u64, String)> = Vec::new();
    let reg = |l: &mut Lobby, specs: &mut Vec<(u64, String)>, k: usize| {
        let v = spectate(l, &room, &format!("S{}", k), W, if k % 2 == 0 { "now" } else { "next" });
        specs.push((v["Spectating"]["spect"].as_u64().unwrap(), tok_of(&v)));
    };
    let (s1, t1) = join(&mut l, &room, "Bea", None, Some(hm())).unwrap();
    let (s2, t2) = join(&mut l, &room, "Cem", None, Some(hm())).unwrap();
    for k in 0..n_spect {
        reg(&mut l, &mut specs, k);
    }
    let pl = |_l: &mut Lobby, slot: u8, tok: &str| ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) };
    let step = |l: &mut Lobby, out: &mut Vec<String>, req: ClientRequest| {
        let r = l.handle(req, ip());
        let line = norm(l, r);
        out.push(line);
    };
    for (i, s) in [(0u8, &t0), (s1, &t1), (s2, &t2)] {
        let q = pl(&mut l, i, s);
        step(&mut l, &mut out, q);
    }
    let r = l.handle_ext(
        ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) },
        RequestExt { engine: Some("jit-a64".into()), ..Default::default() },
        ip(),
    );
    out.push(norm(&mut l, r));
    for (spect, tok) in &specs {
        let _ = poll_spect(&mut l, &room, *spect, tok);
    }
    for (slot, state) in [(0u8, "connected"), (s1, "connected"), (s2, "connected")] {
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot, state, rtt_ms: 20 + slot as u32 });
    }
    for (i, s) in [(s1, &t1), (s2, &t2)] {
        let q = pl(&mut l, i, s);
        step(&mut l, &mut out, q);
    }
    // the host's seat becomes a statue: ownership moves
    l.on_relay_event(&RelayEvent::HostStatue { room: 7, slot: 0 });
    for (i, s) in [(s1, &t1), (s2, &t2)] {
        let q = pl(&mut l, i, s);
        step(&mut l, &mut out, q);
    }
    // half of the spectators leave mid-match, a late one comes in
    for (spect, tok) in specs.iter().take(n_spect / 2) {
        let _ = leave_spect(&mut l, &room, *spect, tok);
    }
    if n_spect > 0 {
        reg(&mut l, &mut specs, 99);
    }
    // the old owner leaves
    step(&mut l, &mut out, ClientRequest::LeaveRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) });
    for (i, s) in [(s1, &t1), (s2, &t2)] {
        let q = pl(&mut l, i, s);
        step(&mut l, &mut out, q);
    }
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    for (i, s) in [(s1, &t1), (s2, &t2)] {
        let q = pl(&mut l, i, s);
        step(&mut l, &mut out, q);
    }
    // everybody leaves: the room closes whatever the spectators do
    step(&mut l, &mut out, ClientRequest::LeaveRoom { room_id: room.clone(), slot: s1, player_token: Some(t1.clone()) });
    step(&mut l, &mut out, ClientRequest::LeaveRoom { room_id: room.clone(), slot: s2, player_token: Some(t2.clone()) });
    step(&mut l, &mut out, ClientRequest::ListRooms);
    for (spect, tok) in &specs {
        assert_eq!(code(&poll_spect(&mut l, &room, *spect, tok)), "SPECT_NOT_FOUND", "the room is gone, so are its spectators");
    }
    out
}

/// Removes everything spectator-related from a response so the player-visible rest can be compared.
fn strip(v: &mut Value) {
    match v {
        Value::Object(m) => {
            for k in ["spectators", "spectator_count", "watch", "spectators_max", "match_age_s", "ticket"] {
                m.remove(k);
            }
            if let Some(Value::Array(f)) = m.get_mut("features") {
                f.retain(|x| x != "spectate");
            }
            for (_, x) in m.iter_mut() {
                strip(x);
            }
        }
        Value::Array(a) => a.iter_mut().for_each(strip),
        _ => {}
    }
}

/// The acceptance's core: spectators are outside `players`, so `max_players`, the player list, `elect_host` (host
/// statue, owner leaving) and the match lines are exactly what they are without them.
#[test]
fn spectators_do_not_change_what_the_players_see() {
    let base = scenario(0);
    assert!(base.len() > 14);
    for n in [1usize, 4, 8] {
        let with = scenario(n);
        assert_eq!(base.len(), with.len());
        for (i, (a, b)) in base.iter().zip(with.iter()).enumerate() {
            assert_eq!(a, b, "line {} differs with {} spectators", i, n);
        }
    }
    // the election really happened in the scenario (so the comparison covers it): after the statue and the leave the
    // owner is slot 1
    assert!(base.iter().any(|l| l.contains("Oda sahibi artik Bea")), "{:#?}", base);
}

/// A 3.1 client (no `watch`, no `engine`, only the 3.1 lines) gets byte-identical answers from a server with
/// `--spectate on` and one with `--spectate off`: it cannot see anything of the feature.
#[test]
fn a_31_client_sees_identical_bytes_with_spectate_on_and_off() {
    fn run(on: bool) -> Vec<String> {
        let (mut l, _) = dedicated(on, true);
        let mut out = Vec::new();
        let mut push = |l: &mut Lobby, r: ServerResponse| {
            let mut v: Value = serde_json::from_str(&l.response_line(r)).unwrap();
            // tokens and tickets are random
            fn scrub(v: &mut Value) {
                match v {
                    Value::Object(m) => {
                        for k in ["player_token", "ticket"] {
                            if m.contains_key(k) && !m[k].is_null() {
                                m.insert(k.into(), "x".into());
                            }
                        }
                        m.iter_mut().for_each(|(_, x)| scrub(x));
                    }
                    Value::Array(a) => a.iter_mut().for_each(scrub),
                    _ => {}
                }
            }
            scrub(&mut v);
            out.push(serde_json::to_string(&v).unwrap());
        };
        { let r = l_list(&mut l); push(&mut l, r); }
        let (room, t0) = {
            let r = l.handle(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: Some("u3-app-3.1".into()), net_proto: Some(2) },
                ip(),
            );
            let id = match &r {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id.clone(), player_token.clone().unwrap()),
                o => panic!("{:?}", o),
            };
            push(&mut l, r);
            id
        };
        let r = l.handle(ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: Some(2) }, ip());
        push(&mut l, r);
        { let r = l_list(&mut l); push(&mut l, r); }
        let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
        push(&mut l, r);
        let r = l.handle(ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
        push(&mut l, r);
        { let r = l_list(&mut l); push(&mut l, r); }
        let r = l.handle(ClientRequest::PollRoom { room_id: room, slot: 0, player_token: Some(t0) }, ip());
        push(&mut l, r);
        out
    }
    fn l_list(l: &mut Lobby) -> ServerResponse {
        l.handle(ClientRequest::ListRooms, ip())
    }
    let off = run(false);
    let on = run(true);
    assert_eq!(off, on);
    assert!(!off.iter().any(|l| l.contains("spectate") || l.contains("spectator") || l.contains("\"watch\"")));
}

// ---------------------------------------------------------------------------------------------- golden lines

fn summary(id: &str, name: &str, host: &str, pc: usize, in_game: bool) -> RoomSummaryExt {
    RoomSummaryExt {
        s: RoomSummary {
            room_id: id.into(),
            room_name: name.into(),
            host_name: host.into(),
            player_count: pc,
            max_players: 8,
            in_game,
            net_proto: Some(2),
            mode: Some("dedicated".into()),
        },
        features: Some(vec!["party".into(), "hostmig".into()]),
        rehome_of: None,
        l_max: Some(5),
        watch: None,
        spectators: None,
        spectators_max: None,
        match_age_s: None,
        com_seats: None, free_seats: None, private: None,
    }
}

fn player(slot: u8, name: &str, aid: Option<u8>, in_game: bool) -> LobbyPlayerExt {
    LobbyPlayerExt {
        p: LobbyPlayer {
            slot,
            name: name.into(),
            ip: String::new(),
            game_udp_port: 26710 + slot as u16,
            ready: slot == 0,
            is_host: slot == 0,
            net_state: if in_game { Some("connected".into()) } else { None },
            rtt_ms: if in_game { Some(20) } else { None },
        },
        owner_slot: None,
        caps: Some(SeatCaps { parent: true, lan_server: true, lan_port: None, hostmig: true }),
        aid,
        slow: None,
        gone_why: None,
    }
}

fn detail(in_game: bool, spectators: Option<Vec<String>>, count: Option<u8>) -> RoomDetailExt {
    RoomDetailExt {
        room_id: "ODA-007".into(),
        room_name: "Ali'nin odası".into(),
        max_players: 8,
        in_game,
        players: vec![player(0, "Ali", if in_game { Some(0) } else { None }, in_game), player(1, "Bea", if in_game { Some(1) } else { None }, in_game)],
        chat: vec!["[Sistem] 'ODA-007' odasi Ali tarafindan kuruldu.".into()],
        match_: None,
        lcap: None,
        bets: None,
        spectators,
        spectator_count: count, departed: None, takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None, cast_ok: None, cast: None, left_out: None,
    }
}

fn view(state: &str, in_game: bool, age: Option<u32>, n: u8) -> SpectView {
    SpectView {
        points: false,
        room_name: "Ali'nin odası".into(),
        in_game,
        players: vec![SpectPlayer { name: "Ali".into(), aid: if in_game { Some(0) } else { None } }, SpectPlayer { name: "Bea".into(), aid: if in_game { Some(1) } else { None } }],
        spectators: n,
        spectators_max: 8,
        state: state.into(),
        match_age_s: age,
        turbo: None,
        cush: None,
    }
}

/// The wire lines of `tests/golden/lobby_spect.txt`: `REQ` = client to server, `RESP` = server to client. Written by
/// serde / `request_line`, read back by the same code here and by `app20/spect/tests/lobby_spect_tests.cpp` (C++).
fn golden_lines() -> Vec<String> {
    let mut lines = Vec::new();
    let caps = Some(SeatCaps { parent: true, lan_server: true, lan_port: None, hostmig: true });
    let create = ClientRequest::CreateRoom { room_name: "".into(), player_name: "Ali".into(), client_ip_override: None, client_build: Some("u3-app-3.5".into()), net_proto: Some(2) };
    let join = ClientRequest::JoinRoom { room_id: "ODA-007".into(), player_name: "Bea".into(), client_ip_override: None, client_build: Some("u3-app-3.5".into()), net_proto: Some(2) };
    let start = ClientRequest::StartGame { room_id: "ODA-007".into(), slot: 0, player_token: Some("t0".into()) };
    // Create / Join with `watch`, StartGame with `engine` (the three engines), and a 3.1 line without them
    lines.push(format!("REQ {}", request_line(&create, &RequestExt { caps: caps.clone(), l_max: Some(5), watch: Some(W.into()), ..Default::default() })));
    lines.push(format!("REQ {}", request_line(&join, &RequestExt { caps: caps.clone(), watch: Some(W.into()), ..Default::default() })));
    lines.push(format!("REQ {}", request_line(&join, &RequestExt { caps: caps.clone(), ..Default::default() })));
    for e in ENGINES {
        lines.push(format!("REQ {}", request_line(&start, &RequestExt { engine: Some(e.to_string()), ..Default::default() })));
    }
    lines.push(format!("REQ {}", request_line(&start, &RequestExt::default())));
    // the three new requests
    let sp = |mode: &str, build: bool| ClientRequest::SpectateRoom {
        room_id: "ODA-007".into(),
        player_name: "Izleyici".into(),
        client_build: if build { Some("u3-app-3.5".into()) } else { None },
        net_proto: if build { Some(2) } else { None },
        watch: W.into(),
        mode: mode.into(),
    };
    for r in [
        sp("now", true),
        sp("next", false),
        ClientRequest::PollSpectate { room_id: "ODA-007".into(), spect: 2, spect_token: "6e51c0f9a8b34d2e90af11c37b5d8a42".into() },
        ClientRequest::LeaveSpectate { room_id: "ODA-007".into(), spect: 2, spect_token: "6e51c0f9a8b34d2e90af11c37b5d8a42".into() },
    ] {
        let j = serde_json::to_string(&r).unwrap();
        assert_eq!(serde_json::from_str::<ClientRequest>(&j).unwrap(), r);
        lines.push(format!("REQ {}", j));
    }
    // room list: a watchable room in a lobby, a watchable room in a match, a room that is not watchable
    let mut w1 = summary("ODA-007", "Ali'nin odası", "Ali", 2, false);
    w1.features = Some(vec!["party".into(), "hostmig".into(), "spectate".into()]);
    w1.watch = Some(W[..16].into());
    w1.spectators = Some(2);
    w1.spectators_max = Some(8);
    let mut w2 = summary("ODA-008", "Maç var", "Cem", 3, true);
    w2.features = Some(vec!["party".into(), "hostmig".into(), "spectate".into()]);
    w2.watch = Some(W[..16].into());
    w2.spectators = Some(0);
    w2.spectators_max = Some(8);
    w2.match_age_s = Some(412);
    let w3 = summary("ODA-009", "Eski sürüm", "Dan", 1, false);
    let resps: Vec<ServerResponseExt> = vec![
        ServerResponseExt::RoomList { latest: None, rooms: vec![w1, w2, w3], cast_rooms: None, },
        ServerResponseExt::JoinedRoom { assigned_slot: 1, room: detail(false, Some(vec!["Izle1".into(), "Izleyici2".into()]), Some(2)), player_token: Some("t1".into()) },
        ServerResponseExt::RoomState { room: detail(false, Some(vec![]), Some(0)), launch: None },
        ServerResponseExt::RoomState { room: detail(true, None, Some(3)), launch: None },
        ServerResponseExt::RoomState { room: detail(false, None, None), launch: None },
        ServerResponseExt::Spectating { room_id: "ODA-007".into(), spect: 2, spect_token: "6e51c0f9a8b34d2e90af11c37b5d8a42".into(), view: view("waiting", false, None, 3), launch: None, rejoin: None, voice: None, bets: None },
        ServerResponseExt::Spectating {
            room_id: "ODA-007".into(),
            spect: 2,
            spect_token: "6e51c0f9a8b34d2e90af11c37b5d8a42".into(),
            view: view("ticket", true, Some(412), 3),
            launch: Some(SpectLaunch { relay_addr: None, ticket: format!("b2t1.{}.{}", "00112233445566778899aabbccddeeff", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"), relay_room: 12 }),
            rejoin: None, voice: None, bets: None,
        },
        ServerResponseExt::Spectating {
            room_id: "ODA-007".into(),
            spect: 0,
            spect_token: "0a1b2c3d4e5f60718293a4b5c6d7e8f9".into(),
            view: view("ticket", true, Some(5), 1),
            launch: Some(SpectLaunch { relay_addr: Some("203.0.113.9:26700".into()), ticket: format!("b2t1.{}.{}", "ffeeddccbbaa99887766554433221100", "1f1e1d1c1b1a191817161514131211100f0e0d0c0b0a09080706050403020100"), relay_room: 3 }),
            rejoin: None, voice: None, bets: None,
        },
        ServerResponseExt::Spectating { room_id: "ODA-007".into(), spect: 1, spect_token: "9f8e7d6c5b4a39281706f5e4d3c2b1a0".into(), view: view("unwatchable", true, Some(60), 2), launch: None, rejoin: None, voice: None, bets: None },
        ServerResponseExt::LeftRoom,
        ServerResponseExt::Error { message: "Bu oda izlenemiyor.".into(), code: Some(SPECT_OFF.into()) },
        ServerResponseExt::Error { message: "Bu oda baska bir surumde.".into(), code: Some(SPECT_BUILD.into()) },
        ServerResponseExt::Error { message: "Izleyici yeri dolu (8/8).".into(), code: Some(SPECT_FULL.into()) },
        ServerResponseExt::Error { message: "Sunucuda izleyici yeri dolu (32/32).".into(), code: Some(SPECT_SERVER_FULL.into()) },
        ServerResponseExt::Error { message: "Izleyici kaydi bulunamadi.".into(), code: Some(SPECT_NOT_FOUND.into()) },
        // 3.7 M-PARTI2: a room with the turbo bomb on (2 frames) tells it in the view (after points; absent = off)
        ServerResponseExt::Spectating {
            room_id: "ODA-007".into(),
            spect: 3,
            spect_token: "3c2b1a09f8e7d6c5b4a3928170615f4e".into(),
            view: SpectView { turbo: Some(2), ..view("waiting", true, Some(30), 2) },
            launch: None,
            rejoin: None,
            voice: None,
            bets: None,
        },
    ];
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        // a 3.0 / 3.1 reader of the base types reads every line (unknown fields ignored, the new variant is its own)
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    lines
}

/// 3.7 M-PARTI2 (H-384): the Spectating answer tells the room's turbo bomb (`view.turbo`), so a returning player and a newcomer for a
/// seat (both registered spectators) follow the room's rule; a room with the turbo off (or no LCAP room) writes no field at all
/// (the 3.6 line byte for byte). The C++ lansrv writes the same (app20/lansrv/tests/test_lobby.cpp
/// `a_spectating_answer_tells_the_rooms_turbo`).
#[test]
fn the_spectating_answer_tells_the_rooms_turbo() {
    for (turbo, want) in [(Some(2u32), Some(2u64)), (Some(0), None), (None, None)] {
        let mut c = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
        c.spectate = true;
        c.lcap = true;
        c.l_max_bound = 9;
        let (mut l, _c) = lobby_with(c);
        let ext = RequestExt { watch: Some(W.to_string()), l_max: Some(5), turbo, ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
            ext,
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        join(&mut l, &room, "Bea", Some(W), None).unwrap();
        let before = spectate(&mut l, &room, "A", W, "next");
        assert_eq!(before["Spectating"]["view"].get("turbo").and_then(|v| v.as_u64()), want, "{}", before);
        start(&mut l, &room, 0, &t0, Some("jit-a64"));
        let p = poll_spect(&mut l, &room, 0, &tok_of(&before));
        assert_eq!(p["Spectating"]["view"]["state"], "ticket", "{}", p);
        assert_eq!(p["Spectating"]["view"].get("turbo").and_then(|v| v.as_u64()), want, "{}", p);
        if want.is_none() {
            let r = l.handle(ClientRequest::PollSpectate { room_id: room.clone(), spect: 0, spect_token: tok_of(&before) }, ip());
            assert!(!l.response_line(r).contains("turbo"));
        }
    }
}

/// 3.7 X-GIRIS (H-222): the Spectating answer tells the room's "Yetisme payi" (`view.cush`), so a newcomer and a player back after an app
/// restart play with it; "Oyuncu" writes no field (the 3.6 line). The C++ lansrv writes the same
/// (`a_spectating_answer_tells_the_rooms_cush`).
#[test]
fn the_spectating_answer_tells_the_rooms_cush() {
    for (cush, want) in [(Some(4u32), Some(4u64)), (Some(0), Some(0)), (None, None)] {
        let mut c = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
        c.spectate = true;
        c.lcap = true;
        c.l_max_bound = 9;
        let (mut l, _c) = lobby_with(c);
        let ext = RequestExt { watch: Some(W.to_string()), l_max: Some(5), cush, ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
            ext,
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        join(&mut l, &room, "Bea", Some(W), None).unwrap();
        let before = spectate(&mut l, &room, "A", W, "next");
        assert_eq!(before["Spectating"]["view"].get("cush").and_then(|v| v.as_u64()), want, "{}", before);
        start(&mut l, &room, 0, &t0, Some("jit-a64"));
        let p = poll_spect(&mut l, &room, 0, &tok_of(&before));
        assert_eq!(p["Spectating"]["view"]["state"], "ticket", "{}", p);
        assert_eq!(p["Spectating"]["view"].get("cush").and_then(|v| v.as_u64()), want, "{}", p);
        if want.is_none() {
            let r = l.handle(ClientRequest::PollSpectate { room_id: room.clone(), spect: 0, spect_token: tok_of(&before) }, ip());
            assert!(!l.response_line(r).contains("cush"));
        }
    }
}

/// tests/golden/lobby_spect.txt (BLT2_GOLDEN_REGEN=1 writes it): the lines as the apps and the server write them.
#[test]
fn spect_lines_for_the_cpp_app() {
    let lines = golden_lines();
    // every REQ line reads back through the server's own reader, and request_line writes it again byte for byte
    for l in lines.iter().filter_map(|l| l.strip_prefix("REQ ")) {
        let req: ClientRequest = serde_json::from_str(l).unwrap();
        let ext = request_ext(l);
        assert_eq!(request_line(&req, &ext), l, "{}", l);
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_spect.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}

/// The request extension fields read back (and a malformed one reads as absent).
#[test]
fn watch_and_engine_ext_fields() {
    let c = format!(r#"{{"CreateRoom":{{"room_name":"","player_name":"A","client_ip_override":null,"watch":"{}"}}}}"#, W);
    assert_eq!(request_ext(&c).watch.as_deref(), Some(W));
    let j = format!(r#"{{"JoinRoom":{{"room_id":"ODA-001","player_name":"A","client_ip_override":null,"watch":"{}"}}}}"#, W.to_uppercase());
    assert_eq!(request_ext(&j).watch, None, "upper case is not a watch identity");
    let s = r#"{"StartGame":{"room_id":"ODA-001","slot":0,"player_token":"t","engine":"jit-x64"}}"#;
    assert_eq!(request_ext(s).engine.as_deref(), Some("jit-x64"));
    let s = r#"{"StartGame":{"room_id":"ODA-001","slot":0,"player_token":"t","engine":"gpu"}}"#;
    assert_eq!(request_ext(s).engine, None);
    // the base types still read a StartGame / CreateRoom that carries the new fields (unknown fields ignored)
    let r: ClientRequest = serde_json::from_str(r#"{"StartGame":{"room_id":"ODA-001","slot":0,"player_token":"t","engine":"interp"}}"#).unwrap();
    assert!(matches!(r, ClientRequest::StartGame { .. }));
    assert!(watch_valid(W) && !watch_valid(&W[..63]) && !watch_valid(&format!("{}g", &W[..63])));
}

/// 3.7 X-GIRIS (H-125, H-213): the running match's session opened without a member: the room's state names its slot (`left_out`) and,
/// once the parent reported them, the seats a newcomer may take. Its return key opens nothing: a member whose session never came up
/// (gone_why "nobind") has no bomber, so RejoinRoom answers REJOIN_ENDED (the app offers a seat instead).
#[test]
fn a_member_the_match_left_out_is_named_and_cannot_return() {
    let mut c = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
    c.spectate = true;
    c.rejoin = true;
    c.takeover = true;
    let (mut l, _c) = lobby_with(c);
    let take = |w: &str| RequestExt { watch: Some(w.to_string()), take: true, ..Default::default() };
    let (room, t0) = match l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        take(W),
        ip(),
    ) {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    let mut toks = vec![t0.clone()];
    for n in ["Bea", "Can"] {
        match l.handle_ext(
            ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
            take(W),
            ip(),
        ) {
            ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
            o => panic!("{:?}", o),
        }
    }
    start(&mut l, &room, 0, &t0, Some("jit-a64"));
    let poll = |l: &mut Lobby, slot: u8, ext: RequestExt| -> serde_json::Value {
        let r = l.handle_ext(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(toks[slot as usize].clone()) }, ext, ip());
        serde_json::from_str(&l.response_line(r)).unwrap()
    };
    let p = poll(&mut l, 2, RequestExt::default());
    let key = p["RoomState"]["launch"]["rejoin"].as_str().map(str::to_string);
    assert!(p["RoomState"]["room"].get("left_out").is_none(), "the session is not open yet: {}", p);
    let rr = 7;
    l.on_relay_event(&RelayEvent::SeatMap { room: rr, aids: [0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
    l.on_relay_event(&RelayEvent::DsSlots { room: rr, slots: 0b011 });
    let p = poll(&mut l, 2, RequestExt::default());
    assert_eq!(p["RoomState"]["room"]["left_out"], serde_json::json!({"slots": [2]}), "{}", p);
    poll(&mut l, 0, RequestExt { com: Some(0), free: Some(0xFC), ..Default::default() });
    let p = poll(&mut l, 1, RequestExt::default());
    assert_eq!(p["RoomState"]["room"]["left_out"], serde_json::json!({"slots": [2], "seats": 6}), "{}", p);
    // its return: no aid in the match
    l.on_relay_event(&RelayEvent::MemberState { room: rr, slot: 2, state: "gone", rtt_ms: 0 });
    if let Some(key) = key {
        let r = l.handle(ClientRequest::RejoinRoom { room_id: room.clone(), slot: 2, rejoin_key: key, watch: W.into(), client_build: None, net_proto: Some(2) }, ip());
        let v: serde_json::Value = serde_json::from_str(&l.response_line(r)).unwrap();
        assert_eq!(v["Error"]["code"], "REJOIN_ENDED", "{}", v);
    } else {
        panic!("the launch carries a return key");
    }
    // in after all (late), or the session closed: nothing is said
    l.on_relay_event(&RelayEvent::DsSlots { room: rr, slots: 0b111 });
    assert!(poll(&mut l, 1, RequestExt::default())["RoomState"]["room"].get("left_out").is_none());
}
