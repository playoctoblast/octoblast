//! voiceload: voice load against a running blt2-server (V3-VOICE server CPU per voice stream, docs/V3_VOICE.md).
//!
//! ```text
//! cargo run --release --example voiceload -- --server 127.0.0.1:26799 --rooms 4 --members 8 --speakers 4 --secs 60
//! ```
//! Makes `--rooms` lobby rooms of `--members` players (real lobby tokens), opens one voice session per member, and
//! lets `--speakers` members of each room send a 20 ms frame (`--bytes` of payload, 60 = Opus at 24 kbps) every 20 ms
//! for `--secs` seconds while every member drains what the server forwards. Prints one JSON line: frames sent,
//! frames received, the expected forwards (speakers x (members - 1) per frame) and the drops. The server's CPU is read
//! outside (`ps` before / after, or its `--voice-stats-json` proc_ns_total). 127.0.0.1 only by intent.

use std::io::{BufRead, BufReader, Write};
use std::net::{SocketAddr, TcpStream, UdpSocket};
use std::time::{Duration, Instant};

use blt2_net::util::Args;
use blt2_net::voice::client::{ClientEvent, VoiceClient};
use blt2_net::voice::frame_flag;

fn lobby(addr: &str, req: &str) -> Option<serde_json::Value> {
    let mut s = TcpStream::connect_timeout(&addr.parse().ok()?, Duration::from_secs(2)).ok()?;
    s.set_read_timeout(Some(Duration::from_secs(3))).ok()?;
    s.write_all(req.as_bytes()).ok()?;
    s.write_all(b"\n").ok()?;
    let mut line = String::new();
    BufReader::new(s).read_line(&mut line).ok()?;
    serde_json::from_str(&line).ok()
}

struct Member {
    c: VoiceClient,
    sock: UdpSocket,
    speaker: bool,
    seq: u32,
}

fn main() {
    let args = Args::from_env();
    let server = args.get("--server").unwrap_or_else(|| "127.0.0.1:26799".into());
    let rooms: usize = args.parse("--rooms", 4);
    let members: usize = args.parse("--members", 8usize).clamp(2, 8);
    let speakers: usize = args.parse("--speakers", 4usize).min(members);
    let secs: f64 = args.parse("--secs", 60.0);
    let bytes: usize = args.parse("--bytes", 60usize).clamp(1, 400);
    let srv: SocketAddr = server.parse().expect("--server ip:port");
    let mut all: Vec<Member> = Vec::new();
    for r in 0..rooms {
        let cr = lobby(&server, &format!(r#"{{"CreateRoom":{{"room_name":"load{}","player_name":"L{}a","client_ip_override":null}}}}"#, r, r))
            .expect("lobby CreateRoom");
        let j = &cr["JoinedRoom"];
        let room = j["room"]["room_id"].as_str().expect("room id").to_string();
        let mut seats = vec![(j["assigned_slot"].as_u64().unwrap() as u8, j["player_token"].as_str().unwrap().to_string())];
        for m in 1..members {
            let jr = lobby(&server, &format!(r#"{{"JoinRoom":{{"room_id":"{}","player_name":"L{}{}","client_ip_override":null}}}}"#, room, r, m))
                .expect("lobby JoinRoom");
            let j = &jr["JoinedRoom"];
            seats.push((j["assigned_slot"].as_u64().unwrap() as u8, j["player_token"].as_str().unwrap().to_string()));
        }
        for (i, (slot, tok)) in seats.into_iter().enumerate() {
            let sock = UdpSocket::bind("127.0.0.1:0").expect("bind");
            sock.set_nonblocking(true).unwrap();
            let sid = 0x1000_0000_0000 + (r as u64) * 16 + i as u64;
            all.push(Member { c: VoiceClient::new(&tok, &room, slot, sid, blt2_net::util::unix_ms()), sock, speaker: i < speakers, seq: 0 });
        }
    }
    // HELLO until every member is welcomed. All members come from 127.0.0.1, so the server's per-source HELLO limit
    // (20 burst, 10 per s: real players are one device per address) paces the joins: try for up to 15 s
    let mut buf = [0u8; 2048];
    for _ in 0..150 {
        for m in all.iter_mut().filter(|m| !m.c.welcomed) {
            let h = m.c.hello(0);
            let _ = m.sock.send_to(&h, srv);
        }
        std::thread::sleep(Duration::from_millis(100));
        for m in all.iter_mut() {
            while let Ok((n, _)) = m.sock.recv_from(&mut buf) {
                let _ = m.c.on_datagram(&buf[..n]);
            }
        }
        if all.iter().all(|m| m.c.welcomed) {
            break;
        }
    }
    let welcomed = all.iter().filter(|m| m.c.welcomed).count();
    let payload = vec![0x5Au8; bytes];
    let (mut sent, mut recv) = (0u64, 0u64);
    let t0 = Instant::now();
    let mut next = Instant::now();
    let mut last_ping = Instant::now();
    while t0.elapsed().as_secs_f64() < secs {
        next += Duration::from_millis(20);
        for m in all.iter_mut().filter(|m| m.speaker) {
            m.seq += 1;
            let d = m.c.frame(0, m.seq, if m.seq == 1 { frame_flag::START } else { 0 }, 90, &payload);
            if m.sock.send_to(&d, srv).is_ok() {
                sent += 1;
            }
        }
        if last_ping.elapsed() >= Duration::from_secs(2) {
            last_ping = Instant::now();
            for m in all.iter_mut() {
                let p = m.c.ping(1, false);
                let _ = m.sock.send_to(&p, srv);
            }
        }
        while Instant::now() < next {
            for m in all.iter_mut() {
                while let Ok((n, _)) = m.sock.recv_from(&mut buf) {
                    if let Some(ClientEvent::Frame { .. }) = m.c.on_datagram(&buf[..n]) {
                        recv += 1;
                    }
                }
            }
            std::thread::sleep(Duration::from_micros(500));
        }
    }
    for m in all.iter_mut() {
        let b = m.c.bye();
        let _ = m.sock.send_to(&b, srv);
    }
    let expected = sent * (members as u64 - 1);
    println!(
        "{}",
        serde_json::json!({
            "rooms": rooms, "members": members, "speakers_per_room": speakers, "streams": rooms * speakers,
            "secs": secs, "bytes": bytes, "welcomed": welcomed, "sent": sent, "received": recv,
            "expected_forwards": expected, "received_ratio": if expected > 0 { recv as f64 / expected as f64 } else { 0.0 }
        })
    );
}
