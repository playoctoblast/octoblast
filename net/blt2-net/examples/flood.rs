//! v3 public-server flood test (ACIK_ISLER V3-PUB): an attacker and eight
//! honest friends against one local `blt2-server`, at the same time.
//!
//! ```text
//! blt2-server --mode dedicated --bind [::] --port 26861 --rate-limit-loopback \
//!             --stats-json /tmp/s.json --stats-interval 1 --evlog off
//! cargo run --release --example flood -- --port 26861 [--secs 20] [--stats-json /tmp/s.json]
//! ```
//! The attacker speaks from 127.0.0.1, the friends from ::1 (a dual-stack
//! listener sees two sources; both stay on the loopback interface, and the
//! server's per-IP tables key them apart). `--rate-limit-loopback` makes the
//! loopback sources subject to every limit, as public ones are.
//!
//! Attacker phases (in parallel with the friends): idle connections
//! (slowloris), a ListRooms burst, CreateRoom and JoinRoom floods, chat spam
//! from a seated player, garbage and oversized lines until banned, and UDP
//! garbage, oversized datagrams and fake HELLOs at the relay port.
//! Friends: one creates a room, seven join (eight players behind one NAT),
//! then every one polls every 1.2 s, lists every 2.5 s and chats now and then
//! for `--secs` seconds, as the app does.
//!
//! Pass: every friend request is answered without an error, the attacker
//! is limited (counts below), the server still answers afterwards, and the
//! relay counted the bad datagrams. Exit 0 on pass, 1 on fail.

use std::io::{Read, Write};
use std::net::{SocketAddr, TcpStream, UdpSocket};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::{ClientRequest, ServerResponse};
use blt2_net::proto::wire::{build_hello, Header, Hello, KIND_HELLO, PROTO_VERSION};

fn arg(name: &str, def: &str) -> String {
    let a: Vec<String> = std::env::args().collect();
    a.iter().position(|x| x == name).and_then(|i| a.get(i + 1).cloned()).unwrap_or_else(|| def.to_string())
}

/// One request line; None = closed without an answer (dropped, banned or timed out).
fn line(addr: SocketAddr, bytes: &[u8]) -> Option<String> {
    let mut s = TcpStream::connect_timeout(&addr, Duration::from_secs(2)).ok()?;
    s.set_read_timeout(Some(Duration::from_secs(4))).ok()?;
    let _ = s.write_all(bytes);
    let mut out = String::new();
    let _ = s.read_to_string(&mut out);
    if out.is_empty() {
        None
    } else {
        Some(out)
    }
}

fn req(addr: SocketAddr, r: &ClientRequest) -> Option<ServerResponse> {
    let mut j = serde_json::to_string(r).unwrap();
    j.push('\n');
    let out = line(addr, j.as_bytes())?;
    serde_json::from_str(out.trim()).ok()
}

fn create(name: &str) -> ClientRequest {
    ClientRequest::CreateRoom { room_name: name.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) }
}

fn join(room: &str, name: &str) -> ClientRequest {
    ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) }
}

#[derive(Default)]
struct Friends {
    ok: AtomicU64,
    errors: AtomicU64,
    unanswered: AtomicU64,
}

fn friends(addr: SocketAddr, secs: f64, stats: Arc<Friends>, stop: Arc<AtomicBool>) -> Vec<thread::JoinHandle<()>> {
    let tally = |s: &Friends, r: Option<ServerResponse>, what: &str| -> Option<ServerResponse> {
        match &r {
            None => {
                s.unanswered.fetch_add(1, Ordering::SeqCst);
                eprintln!("[friends] {}: no answer", what);
            }
            Some(ServerResponse::Error { message }) => {
                s.errors.fetch_add(1, Ordering::SeqCst);
                eprintln!("[friends] {}: error {}", what, message);
            }
            Some(_) => {
                s.ok.fetch_add(1, Ordering::SeqCst);
            }
        }
        r
    };
    let Some(ServerResponse::JoinedRoom { room, player_token, .. }) = tally(&stats, req(addr, &create("Host")), "create") else {
        return Vec::new();
    };
    let room_id = room.room_id;
    let mut seats = vec![(0u8, player_token.unwrap_or_default())];
    for i in 1..8 {
        if let Some(ServerResponse::JoinedRoom { assigned_slot, player_token, .. }) =
            tally(&stats, req(addr, &join(&room_id, &format!("P{}", i))), "join")
        {
            seats.push((assigned_slot, player_token.unwrap_or_default()));
        }
    }
    let mut out = Vec::new();
    for (k, (slot, tok)) in seats.into_iter().enumerate() {
        let st = stats.clone();
        let stop = stop.clone();
        let room_id = room_id.clone();
        out.push(thread::spawn(move || {
            let t0 = Instant::now();
            let mut n = 0u64;
            thread::sleep(Duration::from_millis(150 * k as u64)); // the app's polls are not in lockstep
            while t0.elapsed().as_secs_f64() < secs && !stop.load(Ordering::SeqCst) {
                let r = req(addr, &ClientRequest::PollRoom { room_id: room_id.clone(), slot, player_token: Some(tok.clone()) });
                tally(&st, r, "poll");
                if n % 2 == 0 {
                    tally(&st, req(addr, &ClientRequest::ListRooms), "list");
                }
                if n % 5 == 3 {
                    let m = ClientRequest::SendChat { room_id: room_id.clone(), slot, message: "selam".into(), player_token: Some(tok.clone()) };
                    tally(&st, req(addr, &m), "chat");
                }
                n += 1;
                thread::sleep(Duration::from_millis(1200));
            }
        }));
    }
    out
}

fn main() {
    let port: u16 = arg("--port", "26861").parse().expect("--port");
    let secs: f64 = arg("--secs", "20").parse().expect("--secs");
    let stats_json = arg("--stats-json", "");
    let atk: SocketAddr = format!("127.0.0.1:{}", port).parse().unwrap();
    let good: SocketAddr = format!("[::1]:{}", port).parse().unwrap();
    let mut fail = Vec::<String>::new();

    // the friends start first and run the whole time
    let fstats = Arc::new(Friends::default());
    let stop = Arc::new(AtomicBool::new(false));
    let fthreads = friends(good, secs, fstats.clone(), stop.clone());
    if fthreads.is_empty() {
        fail.push("the friends could not create their room".into());
    }

    // 1. idle connections (slowloris): how many does the server keep open?
    let t = Instant::now();
    let mut idle = Vec::new();
    for _ in 0..200 {
        if let Ok(s) = TcpStream::connect_timeout(&atk, Duration::from_millis(500)) {
            idle.push(s);
        }
    }
    thread::sleep(Duration::from_millis(300));
    let mut kept = 0;
    for s in idle.iter_mut() {
        s.set_nonblocking(true).ok();
        let mut b = [0u8; 1];
        match s.read(&mut b) {
            Ok(0) => {}
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => kept += 1,
            _ => {}
        }
    }
    println!("[1] idle connections: 200 opened, {} kept by the server ({} ms)", kept, t.elapsed().as_millis());
    if kept > 8 {
        fail.push(format!("{} idle connections kept from one IP (cap 8)", kept));
    }
    drop(idle);
    thread::sleep(Duration::from_millis(200));

    // 2. a request burst
    let t = Instant::now();
    let answered = (0..400).filter(|_| line(atk, b"\"ListRooms\"\n").is_some()).count();
    println!("[2] ListRooms burst: 400 sent, {} answered ({} ms)", answered, t.elapsed().as_millis());
    if answered > 100 {
        fail.push(format!("request rate limit: {} of 400 answered", answered));
    }
    thread::sleep(Duration::from_millis(2500)); // refill (burst 40, 20/s)

    // 3. CreateRoom flood
    let mut created = 0;
    let mut create_rate = 0;
    let mut first_room = None;
    for i in 0..40 {
        match req(atk, &create(&format!("Spam{}", i))) {
            Some(ServerResponse::JoinedRoom { room, player_token, .. }) => {
                created += 1;
                if first_room.is_none() {
                    first_room = Some((room.room_id, player_token.unwrap_or_default()));
                }
            }
            Some(ServerResponse::Error { message }) if message.contains("Cok sik oda") => create_rate += 1,
            _ => {}
        }
    }
    println!("[3] CreateRoom flood: 40 sent, {} rooms, {} refused by the create rate", created, create_rate);
    if created > 6 {
        fail.push(format!("{} rooms created from one IP (cap: rooms/ip 4, create burst 6)", created));
    }

    thread::sleep(Duration::from_millis(2500)); // the request bucket refills, so the next limit is the one tested
    // 4. JoinRoom flood into the attacker's own room
    let mut joined = 0;
    let mut join_refused = 0;
    if let Some((room, _)) = &first_room {
        for i in 0..40 {
            match req(atk, &join(room, &format!("J{}", i))) {
                Some(ServerResponse::JoinedRoom { .. }) => joined += 1,
                Some(ServerResponse::Error { .. }) => join_refused += 1,
                _ => {}
            }
        }
    }
    println!("[4] JoinRoom flood: 40 sent, {} seated, {} refused", joined, join_refused);
    if joined > 7 {
        fail.push(format!("{} joins seated from one IP into one room", joined));
    }

    thread::sleep(Duration::from_millis(2500));
    // 5. chat spam from the attacker's seated host
    let mut chat_ok = 0;
    let mut chat_rate = 0;
    if let Some((room, tok)) = &first_room {
        for _ in 0..60 {
            let m = ClientRequest::SendChat { room_id: room.clone(), slot: 0, message: "SPAM SPAM".into(), player_token: Some(tok.clone()) };
            match req(atk, &m) {
                Some(ServerResponse::RoomState { .. }) => chat_ok += 1,
                Some(ServerResponse::Error { message }) if message.contains("hizli") => chat_rate += 1,
                _ => {}
            }
        }
    }
    println!("[5] chat spam: 60 sent, {} accepted, {} refused by the chat rate", chat_ok, chat_rate);
    if chat_ok > 10 {
        fail.push(format!("chat rate: {} of 60 spam lines accepted", chat_ok));
    }

    // 6. UDP at the relay port: garbage, oversized datagrams, fake HELLOs
    let u = UdpSocket::bind("127.0.0.1:0").unwrap();
    let relay: SocketAddr = format!("127.0.0.1:{}", port).parse().unwrap();
    let mut x: u64 = 0x9E37_79B9_7F4A_7C15;
    let mut rnd = |buf: &mut [u8]| {
        for b in buf.iter_mut() {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            *b = x as u8;
        }
    };
    let t = Instant::now();
    let (mut garbage, mut big, mut hello) = (0u64, 0u64, 0u64);
    for i in 0..20_000u32 {
        let mut b = vec![0u8; if i % 10 == 0 { 1500 + (i as usize % 3000) } else { 40 + (i as usize % 400) }];
        rnd(&mut b);
        if i % 4 == 1 {
            // a well-formed, signed HELLO for a ticket the server never issued
            let t = Ticket::random();
            let sid = 0xF100_0000_0000_0000u64 | i as u64;
            let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
            let hl = Hello {
                proto: PROTO_VERSION,
                ticket_id: t.id,
                mac: [0; 6],
                build_hash: *b"V3FLOOD\0",
                rom_sha1: [0; 20],
                client_time_ms: blt2_net::util::unix_ms(),
            };
            b = build_hello(&h, &hl, &t.session_keys(sid).c2s);
            hello += 1;
        } else if b.len() > 1200 {
            big += 1;
        } else {
            garbage += 1;
        }
        let _ = u.send_to(&b, relay);
        if i % 2000 == 0 {
            thread::sleep(Duration::from_millis(5)); // no local buffer overrun
        }
    }
    println!(
        "[6] UDP: {} garbage, {} oversized, {} fake HELLOs sent in {} ms",
        garbage,
        big,
        hello,
        t.elapsed().as_millis()
    );

    thread::sleep(Duration::from_millis(2500));
    // 7. garbage and oversized lines until banned (strike limit 20 / 60 s, ban 60 s)
    let mut answered_bad = 0;
    let mut first_silent = None;
    for i in 0..40 {
        let r = if i % 4 == 0 { line(atk, &vec![b'x'; 64 * 1024]) } else { line(atk, b"\x00\xffnot json\n") };
        if r.is_some() {
            answered_bad += 1;
        } else if first_silent.is_none() {
            first_silent = Some(i);
        }
    }
    let banned = line(atk, b"\"ListRooms\"\n").is_none();
    println!(
        "[7] garbage: 40 bad lines, {} answered, silent from #{:?}; a good request after it {}",
        answered_bad,
        first_silent,
        if banned { "is refused (banned)" } else { "is answered (NOT banned)" }
    );
    if !banned {
        fail.push("the garbage sender was not banned".into());
    }

    // the friends finish their run
    for h in fthreads {
        let _ = h.join();
    }
    stop.store(true, Ordering::SeqCst);
    let (ok, errs, silent) =
        (fstats.ok.load(Ordering::SeqCst), fstats.errors.load(Ordering::SeqCst), fstats.unanswered.load(Ordering::SeqCst));
    println!("[friends] 8 players behind one IP: {} answered, {} errors, {} unanswered", ok, errs, silent);
    if errs > 0 || silent > 0 || ok < 20 {
        fail.push(format!("friends: {} errors, {} unanswered, {} ok", errs, silent, ok));
    }
    // the server still serves a fresh honest client
    match req(good, &ClientRequest::ListRooms) {
        Some(ServerResponse::RoomList { rooms }) => println!("[after] ListRooms from ::1: {} rooms", rooms.len()),
        o => fail.push(format!("the server does not answer after the flood: {:?}", o)),
    }
    // the relay's counters
    if !stats_json.is_empty() {
        thread::sleep(Duration::from_millis(1500));
        match std::fs::read_to_string(&stats_json).ok().and_then(|t| serde_json::from_str::<serde_json::Value>(&t).ok()) {
            Some(v) => {
                let c = &v["counters"];
                let g = |k: &str| c[k].as_u64().unwrap_or(0);
                println!(
                    "[relay] rx {} malformed {} oversized {} hello_rx {} hello_unknown_ticket {} hello_rate_limited {} sessions {}",
                    g("rx_dgrams"),
                    g("malformed"),
                    g("oversized"),
                    g("hello_rx"),
                    g("hello_unknown_ticket"),
                    g("hello_rate_limited"),
                    v["sessions"].as_u64().unwrap_or(0)
                );
                if g("hello_unknown_ticket") == 0 {
                    fail.push("the relay saw no HELLO with an unknown ticket".into());
                }
                if g("oversized") == 0 || g("malformed") == 0 {
                    fail.push("the relay did not count the bad datagrams".into());
                }
                if v["sessions"].as_u64().unwrap_or(0) != 0 {
                    fail.push("bad datagrams created relay sessions".into());
                }
            }
            None => fail.push(format!("cannot read {}", stats_json)),
        }
    }
    if fail.is_empty() {
        println!("RESULT PASS");
    } else {
        for f in &fail {
            println!("FAIL: {}", f);
        }
        println!("RESULT FAIL");
        std::process::exit(1);
    }
}
