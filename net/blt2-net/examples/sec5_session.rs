//! sec5_session ADDR N TICKETS_OUT [HOLD_SECS] -- a lobby session over B2L/3 for the SEC-5 TEST-unit rehearsal (no ROM).
//! CreateRoom + JoinRoom x (N-1) + StartGame, then PollRoom until every seat has its launch ticket; the tickets go to
//! TICKETS_OUT (one `b2t1.` line per slot, the format `netprobe --tickets` reads). The seats are polled every 3 s for
//! HOLD_SECS (default 40) so the room stays alive while `netprobe --server ADDR --tickets FILE` plays the match over UDP,
//! then every seat leaves. The address is whatever the caller passes (TOFU key, as `b5_req`); nothing here names a server.
use std::net::SocketAddr;
use std::time::{Duration, Instant};

use serde_json::{json, Value};

fn main() {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 4 {
        eprintln!("usage: sec5_session HOST:PORT N TICKETS_OUT [HOLD_SECS]");
        std::process::exit(2);
    }
    let addr: SocketAddr = a[1].parse().expect("address");
    let n: usize = a[2].parse().expect("N");
    let hold: u64 = a.get(4).map(|s| s.parse().expect("HOLD_SECS")).unwrap_or(40);
    let mut c = blt2_net::lobby_chan::Client::tofu(addr).expect("keys");
    let mut ask = |v: Value| -> Value {
        let s = c.request(addr, &v.to_string()).unwrap_or_else(|e| {
            eprintln!("request failed: {:?}", e);
            std::process::exit(1);
        });
        serde_json::from_str(s.trim_end()).expect("json answer")
    };
    let r = ask(json!({"CreateRoom": {"room_name": "sec5", "player_name": "Sec5A", "client_ip_override": null,
                                      "client_build": "sec5-rehearsal", "net_proto": 2}}));
    let j = &r["JoinedRoom"];
    let room = j["room"]["room_id"].clone();
    let mut seats: Vec<(u64, String)> = vec![(j["assigned_slot"].as_u64().expect("slot"), j["player_token"].as_str().expect("token").to_string())];
    for i in 1..n {
        let r = ask(json!({"JoinRoom": {"room_id": room, "player_name": format!("Sec5{}", (b'A' + i as u8) as char),
                                        "client_ip_override": null, "client_build": "sec5-rehearsal", "net_proto": 2}}));
        let j = &r["JoinedRoom"];
        seats.push((j["assigned_slot"].as_u64().expect("slot"), j["player_token"].as_str().expect("token").to_string()));
    }
    println!("[sec5] room created, slots {:?}", seats.iter().map(|s| s.0).collect::<Vec<_>>());
    let st = ask(json!({"StartGame": {"room_id": room, "slot": seats[0].0, "player_token": seats[0].1}}));
    assert!(st.get("RoomState").is_some(), "StartGame: {}", st);
    let mut tickets: Vec<Option<String>> = vec![None; n];
    let t0 = Instant::now();
    while tickets.iter().any(|t| t.is_none()) && t0.elapsed() < Duration::from_secs(20) {
        for (slot, tok) in &seats {
            let p = ask(json!({"PollRoom": {"room_id": room, "slot": slot, "player_token": tok}}));
            if let Some(t) = p["RoomState"]["launch"]["ticket"].as_str() {
                tickets[*slot as usize] = Some(t.to_string());
            }
        }
        std::thread::sleep(Duration::from_millis(100));
    }
    assert!(tickets.iter().all(|t| t.is_some()), "not every seat got its launch ticket");
    let txt: String = tickets.iter().map(|t| format!("{}\n", t.as_ref().unwrap())).collect();
    std::fs::write(&a[3], txt).expect("write tickets");
    println!("[sec5] {} launch tickets written; holding the seats {} s", n, hold);
    let t1 = Instant::now();
    while t1.elapsed() < Duration::from_secs(hold) {
        for (slot, tok) in &seats {
            let _ = ask(json!({"PollRoom": {"room_id": room, "slot": slot, "player_token": tok}}));
        }
        std::thread::sleep(Duration::from_secs(3));
    }
    for (slot, tok) in seats.iter().rev() {
        let r = ask(json!({"LeaveRoom": {"room_id": room, "slot": slot, "player_token": tok}}));
        println!("[sec5] leave slot {}: {}", slot, r);
    }
}
