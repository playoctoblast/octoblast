//! B9 (3.1): the "this player slows the room" mark (`RelayConfig::slow_mark`, `src/slowmark.rs`) on the
//! deterministic in-memory network (SimNet), with the topologies of tests/slowlog.rs: eight stations, one with a
//! spiky link, one with a steady slow link, the rest clean. The spiky member must get the mark (and lose it again
//! after the calm), the steady one never; with late fill on the mark follows the substitutions. The lobby part
//! (merge, `LobbyPlayerExt.slow`, JSON shape) is in the second half.

use std::collections::HashMap;
use std::net::IpAddr;

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::server::RelayCmd;
use blt2_net::impair::{ImpairConfig, Impairer, OutagePlan};
use blt2_net::probe::ProbeConfig;
use blt2_net::relay::{LPolicy, RelayConfig, RelayEvent};
use blt2_net::simnet::SimNet;

const SPIKY: &str = "delay=20,jitter=3,poutage=1.5:80:190:hold,start=50000,stop=90000,seed=7";
const STEADY: &str = "delay=34,jitter=2,seed=33";

/// The SlowMark events (room 1's marks by slot, in order) of a run.
fn run(links: &[(usize, &str)], secs: f64, l: u32, late_fill: bool) -> Vec<[u8; 8]> {
    let cfg = ProbeConfig { stations: 8, lobby_secs: 8.0, run_secs: secs, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    rc.slow_mark = true;
    rc.late_fill = late_fill;
    rc.l_policy = LPolicy::Fixed(l);
    let good = ImpairConfig::parse("delay=8,jitter=2,seed=21").unwrap();
    let mut net = SimNet::new(&cfg, rc, &good, &good);
    for &(slot, spec) in links {
        let imp = ImpairConfig::parse(spec).unwrap();
        let plan = OutagePlan::new(imp.outage.clone(), imp.seed ^ (slot as u64 * 977)).for_link(&imp, net.now);
        net.up[slot] = Impairer::with_outage(imp.clone(), plan.clone());
        net.down[slot] = Impairer::with_outage(imp, plan);
    }
    let rep = net.run_probe(3.0);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    net.relay
        .take_events()
        .into_iter()
        .filter_map(|e| if let RelayEvent::SlowMark { marks, .. } = e { Some(marks) } else { None })
        .collect()
}

#[test]
fn the_spiky_member_is_marked_and_the_steady_slow_one_is_not() {
    // a spiky stretch (50-90 s), calm before and after; slot 5 is a steady far link, L = 5 covers it
    let ev = run(&[(5, STEADY), (3, SPIKY)], 170.0, 5, false);
    println!("mark events (by slot): {:?}", ev);
    assert!(!ev.is_empty(), "nobody was marked");
    assert!(ev.iter().any(|m| m[3] > 0), "the spiky member got no mark: {:?}", ev);
    for m in &ev {
        for (s, l) in m.iter().enumerate() {
            assert!(s == 3 || *l == 0, "slot {} marked: {:?}", s, ev);
        }
    }
    // it takes some time to appear (hysteresis) and goes away after the calm: the last state is clear
    assert_eq!(*ev.last().unwrap(), [0; 8], "{:?}", ev);
    // no flicker: a handful of changes (up, maybe 2, down), not one per window
    assert!(ev.len() <= 6, "{} changes: {:?}", ev.len(), ev);
}

#[test]
fn a_steady_slow_link_alone_and_clean_links_mark_nobody() {
    let ev = run(&[(5, STEADY)], 80.0, 5, false);
    assert!(ev.is_empty(), "{:?}", ev);
    let ev = run(&[], 60.0, 3, false);
    assert!(ev.is_empty(), "{:?}", ev);
}

#[test]
fn with_late_fill_the_mark_follows_the_replaced_keys() {
    let ev = run(&[(3, SPIKY)], 170.0, 3, true);
    println!("late fill mark events: {:?}", ev);
    assert!(ev.iter().any(|m| m[3] > 0), "{:?}", ev);
    assert!(ev.iter().all(|m| m.iter().enumerate().all(|(s, l)| s == 3 || *l == 0)), "{:?}", ev);
    assert_eq!(*ev.last().unwrap(), [0; 8], "{:?}", ev);
}

#[test]
fn off_by_default_sends_nothing() {
    let cfg = ProbeConfig { stations: 4, lobby_secs: 4.0, run_secs: 40.0, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    assert!(!rc.slow_mark);
    let bad = ImpairConfig::parse(SPIKY).unwrap();
    let good = ImpairConfig::parse("delay=8,jitter=2,seed=21").unwrap();
    let mut net = SimNet::new(&cfg, rc, &good, &good);
    let plan = OutagePlan::new(bad.outage.clone(), 1).for_link(&bad, net.now);
    net.up[1] = Impairer::with_outage(bad.clone(), plan.clone());
    net.down[1] = Impairer::with_outage(bad, plan);
    net.run_probe(2.0);
    assert!(!net.relay.take_events().iter().any(|e| matches!(e, RelayEvent::SlowMark { .. })));
}

// ------------------------------------------------------------------ lobby (the harness of seat_map.rs)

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

fn poll_line(l: &mut Lobby, room: &str, slot: u8, tok: &str) -> String {
    let r = l.handle(ClientRequest::PollRoom { room_id: room.into(), slot, player_token: Some(tok.into()) }, ip());
    l.response_line(r)
}

/// slot -> slow level of the players in a poll's JSON (absent = no "slow" field).
fn slows(line: &str) -> HashMap<u64, u64> {
    let v: serde_json::Value = serde_json::from_str(line).unwrap();
    v["RoomState"]["room"]["players"]
        .as_array()
        .unwrap()
        .iter()
        .filter_map(|p| p.get("slow").map(|a| (p["slot"].as_u64().unwrap(), a.as_u64().unwrap())))
        .collect()
}

#[test]
fn lobby_lists_the_marks_while_the_match_runs() {
    let mut l = lobby();
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ip(),
    );
    let (room, t0) = match r {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    for n in ["Veli", "Ayse"] {
        let r = l.handle(
            ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
            ip(),
        );
        assert!(matches!(r, ServerResponse::JoinedRoom { .. }), "{:?}", r);
    }
    // a mark before the match is not listed
    l.on_relay_event(&RelayEvent::SlowMark { room: 7, marks: [0, 1, 0, 0, 0, 0, 0, 0] });
    assert!(!poll_line(&mut l, &room, 0, &t0).contains("\"slow\""));
    let r = l.handle(ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    assert!(!poll_line(&mut l, &room, 0, &t0).contains("\"slow\""));
    // listed (level 0 is absent), replaced by the newest event, another relay room's event ignored
    l.on_relay_event(&RelayEvent::SlowMark { room: 7, marks: [0, 1, 2, 0, 0, 0, 0, 0] });
    l.on_relay_event(&RelayEvent::SlowMark { room: 8, marks: [2, 2, 2, 2, 0, 0, 0, 0] });
    let line = poll_line(&mut l, &room, 0, &t0);
    assert_eq!(slows(&line), HashMap::from([(1, 1), (2, 2)]));
    l.on_relay_event(&RelayEvent::SlowMark { room: 7, marks: [0, 0, 2, 0, 0, 0, 0, 0] });
    assert_eq!(slows(&poll_line(&mut l, &room, 0, &t0)), HashMap::from([(2, 2)]));
    // the match ends: gone
    l.on_relay_event(&RelayEvent::RoomEmpty(7));
    assert!(!poll_line(&mut l, &room, 0, &t0).contains("\"slow\""));
}

/// The wire shape the C++ app test (app20/tests/app_tests/test_slow_mark.cpp) embeds, and the old readers.
#[test]
fn the_field_is_additive() {
    let line = r#"{"slot":3,"name":"Can","ip":"","game_udp_port":26713,"ready":false,"is_host":false,"net_state":"connected","rtt_ms":12,"aid":1,"slow":2}"#;
    let p: LobbyPlayer = serde_json::from_str(line).unwrap();
    assert_eq!(p.slot, 3);
    let x: LobbyPlayerExt = serde_json::from_str(line).unwrap();
    assert_eq!((x.aid, x.slow), (Some(1), Some(2)));
    assert_eq!(serde_json::to_string(&x).unwrap(), line);
    let none = line.replace(r#","slow":2"#, "");
    let x: LobbyPlayerExt = serde_json::from_str(&none).unwrap();
    assert_eq!(x.slow, None);
    assert_eq!(serde_json::to_string(&x).unwrap(), none);
}
