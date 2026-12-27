//! Event log end-to-end helper (`blt2-2.0/docs/SERVER_EVLOG.md`): plays the
//! launchers of a 3-player room against a local `blt2-server --mode
//! dedicated` so `netprobe --tickets` can drive the match.
//!
//! ```text
//! evlog_e2e --server 127.0.0.1:26792 --tickets FILE [--players 3] [--hold SECS]
//! ```
//! Creates a room, joins `players - 1`, starts it as the host, writes one
//! relay ticket per line (line i = slot i) to FILE, then polls every slot
//! once a second for `--hold` seconds as a launcher would (the lobby keeps
//! a seated player only while it polls) and finally leaves with every slot,
//! so the room closes. 127.0.0.1 only: this is a test tool.

use std::io::{BufRead, BufReader, Write};
use std::net::{SocketAddr, TcpStream};
use std::time::{Duration, Instant};

use blt2_net::proto::lobby::{ClientRequest, ServerResponse};
use blt2_net::util::Args;

fn request(server: SocketAddr, req: &ClientRequest) -> ServerResponse {
    let mut s = TcpStream::connect_timeout(&server, Duration::from_secs(3)).expect("lobby connect");
    s.set_read_timeout(Some(Duration::from_secs(5))).ok();
    let mut line = serde_json::to_string(req).unwrap();
    line.push('\n');
    s.write_all(line.as_bytes()).expect("lobby write");
    let mut resp = String::new();
    BufReader::new(&s).read_line(&mut resp).expect("lobby read");
    serde_json::from_str(resp.trim()).unwrap_or_else(|e| panic!("bad lobby response {:?}: {}", resp, e))
}

fn main() {
    let args = Args::from_env();
    let server: SocketAddr = args.get("--server").unwrap_or_else(|| "127.0.0.1:26792".into()).parse().expect("--server");
    assert!(server.ip().is_loopback(), "evlog_e2e talks to 127.0.0.1 only");
    let tickets_path = args.get("--tickets").expect("--tickets FILE");
    let players: u8 = args.parse("--players", 3u8).clamp(2, 8);
    let hold: f64 = args.parse("--hold", 75.0);
    let names = ["Ali", "Veli", "Ayse", "Can", "Ece", "Mert", "Su", "Ada"];

    let mut seats: Vec<(u8, String)> = Vec::new();
    let room_id = match request(
        server,
        &ClientRequest::CreateRoom {
            room_name: "E2E".into(),
            player_name: names[0].into(),
            client_ip_override: None,
            client_build: None,
            net_proto: None,
        },
    ) {
        ServerResponse::JoinedRoom { room, assigned_slot, player_token } => {
            seats.push((assigned_slot, player_token.expect("token")));
            room.room_id
        }
        o => panic!("create: {:?}", o),
    };
    for i in 1..players as usize {
        match request(
            server,
            &ClientRequest::JoinRoom {
                room_id: room_id.clone(),
                player_name: names[i].into(),
                client_ip_override: None,
                client_build: None,
                net_proto: None,
            },
        ) {
            ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => seats.push((assigned_slot, player_token.expect("token"))),
            o => panic!("join: {:?}", o),
        }
    }
    let poll = |slot: u8, tok: &str| request(server, &ClientRequest::PollRoom { room_id: room_id.clone(), slot, player_token: Some(tok.into()) });
    match request(server, &ClientRequest::StartGame { room_id: room_id.clone(), slot: 0, player_token: Some(seats[0].1.clone()) }) {
        ServerResponse::RoomState { .. } => {}
        o => panic!("start: {:?}", o),
    }
    let mut tickets = vec![String::new(); players as usize];
    for (slot, tok) in &seats {
        match poll(*slot, tok) {
            ServerResponse::RoomState { launch: Some(li), .. } => tickets[*slot as usize] = li.ticket.expect("ticket"),
            o => panic!("poll after start: {:?}", o),
        }
    }
    let tmp = format!("{}.tmp", tickets_path);
    std::fs::write(&tmp, tickets.join("\n") + "\n").expect("write tickets");
    std::fs::rename(&tmp, &tickets_path).expect("rename tickets");
    println!("[evlog_e2e] room {} started with {} players; tickets in {}", room_id, players, tickets_path);

    let t0 = Instant::now();
    while t0.elapsed().as_secs_f64() < hold {
        std::thread::sleep(Duration::from_secs(1));
        for (slot, tok) in &seats {
            let _ = poll(*slot, tok);
        }
    }
    for (slot, tok) in &seats {
        let r = request(server, &ClientRequest::LeaveRoom { room_id: room_id.clone(), slot: *slot, player_token: Some(tok.clone()) });
        assert!(matches!(r, ServerResponse::LeftRoom), "leave: {:?}", r);
    }
    println!("[evlog_e2e] room {} left by every slot", room_id);
}
