//! V3-VOICE integration tests: the real `blt2-server` binary on 127.0.0.1,
//! rooms made through its lobby (JSON over TCP, real player tokens), voice
//! clients over real UDP on the same port as the relay.
//!
//!   * golden vectors shared with the C++ client (`tests/golden/b2v1_vectors.txt`)
//!   * two and four members: frames reach every other member, both ways
//!   * a member that leaves the room loses its voice session (BYE REMOVED)
//!   * `--voice off`: voice datagrams get no answer at all
//!   * v3.1 VOICE8: `--voice-talkers 7`: 7 talkers of a room of 8 all heard (the default still 4)
//!   * game traffic: a netprobe DataSharing room on the same server passes
//!     with and without a voice load (8 talkers + a flooder) running next to it

use std::net::{SocketAddr, UdpSocket};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use blt2_net::voice::client::{ClientEvent, VoiceClient};
use blt2_net::voice::{self, frame_flag};

const GOLDEN: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/golden/b2v1_vectors.txt");

/// CILA2 VOICE-TEST-LOAD: every test here starts real servers (one with two
/// 6-s netprobe runs) and waits for their answers in short windows; run in
/// parallel (cargo's default) on a loaded machine they timed out now and
/// then, and passed one at a time. They take this lock and run one after
/// the other; the waits for an expected answer also last until it is there
/// (at most [`WAIT_MS`]) instead of a fixed 200-500 ms.
static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
const WAIT_MS: u64 = 3_000;

fn serial() -> std::sync::MutexGuard<'static, ()> {
    SERIAL.lock().unwrap_or_else(|e| e.into_inner())
}

#[test]
fn golden_file_matches_codec() {
    let text = voice::vectors::render();
    if std::env::var("B2W_REGEN").is_ok() {
        std::fs::write(GOLDEN, &text).unwrap();
    }
    let on_disk = std::fs::read_to_string(GOLDEN).expect("voice golden file missing; run with B2W_REGEN=1");
    assert_eq!(on_disk, text, "voice golden vectors changed: protocol change? regenerate deliberately");
}

struct Server {
    child: Child,
    port: u16,
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn free_port() -> u16 {
    // a port free for both TCP and UDP
    for _ in 0..50 {
        let t = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let p = t.local_addr().unwrap().port();
        if UdpSocket::bind(("127.0.0.1", p)).is_ok() {
            return p;
        }
    }
    panic!("no free port");
}

fn server(extra: &[&str]) -> Server {
    server_mode("lan", extra)
}

fn server_mode(mode: &str, extra: &[&str]) -> Server {
    let port = free_port();
    let mut args: Vec<String> = vec!["--mode".into(), mode.into(), "--bind".into(), "127.0.0.1".into(), "--port".into(), port.to_string()];
    args.extend(extra.iter().map(|s| s.to_string()));
    let child = Command::new(env!("CARGO_BIN_EXE_blt2-server"))
        .args(&args)
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .expect("spawn blt2-server");
    let s = Server { child, port };
    let t0 = Instant::now();
    while t0.elapsed() < Duration::from_secs(10) {
        if lobby(port, r#""ListRooms""#).is_some() {
            return s;
        }
        std::thread::sleep(Duration::from_millis(50));
    }
    panic!("blt2-server did not answer");
}

/// One lobby request through the B2L/3 channel (SEC-2; the key by KEYQ, cached).
fn lobby(port: u16, req: &str) -> Option<serde_json::Value> {
    let addr: SocketAddr = format!("127.0.0.1:{}", port).parse().ok()?;
    let line = blt2_net::lobby_chan::line_roundtrip(addr, req.as_bytes(), Duration::from_secs(3))?;
    serde_json::from_str(&line).ok()
}

/// SEC-3 (SEC1-02): each seat's voice key (JoinedRoom.room.voice_key), by its lobby token: the voice keys come from
/// the lobby's per-match voice secret, never from the token itself.
static VOICE_KEYS: std::sync::Mutex<Vec<(String, String)>> = std::sync::Mutex::new(Vec::new());

fn voice_key_for(token: &str) -> String {
    VOICE_KEYS.lock().unwrap().iter().find(|(t, _)| t == token).map(|(_, k)| k.clone()).expect("voice key of the seat")
}

fn note_voice_key(j: &serde_json::Value) {
    let t = j["player_token"].as_str().unwrap().to_string();
    let k = j["room"]["voice_key"].as_str().expect("JoinedRoom carries the seat's voice_key").to_string();
    assert_ne!(t, k);
    VOICE_KEYS.lock().unwrap().push((t, k));
}

/// Host + n-1 joiners: (room_id, [(slot, token)]).
fn make_room(port: u16, n: usize) -> (String, Vec<(u8, String)>) {
    let r = lobby(port, r#"{"CreateRoom":{"room_name":"v","player_name":"Host","client_ip_override":null}}"#).unwrap();
    let j = &r["JoinedRoom"];
    let room = j["room"]["room_id"].as_str().unwrap().to_string();
    note_voice_key(j);
    let mut seats = vec![(j["assigned_slot"].as_u64().unwrap() as u8, j["player_token"].as_str().unwrap().to_string())];
    for i in 1..n {
        let req = format!(r#"{{"JoinRoom":{{"room_id":"{}","player_name":"P{}","client_ip_override":null}}}}"#, room, i);
        let r = lobby(port, &req).unwrap();
        let j = &r["JoinedRoom"];
        note_voice_key(j);
        seats.push((j["assigned_slot"].as_u64().unwrap() as u8, j["player_token"].as_str().unwrap().to_string()));
    }
    (room, seats)
}

struct Peer {
    c: VoiceClient,
    sock: UdpSocket,
    srv: SocketAddr,
}

impl Peer {
    fn new(port: u16, room: &str, slot: u8, token: &str, sid: u64) -> Peer {
        let sock = UdpSocket::bind("127.0.0.1:0").unwrap();
        sock.set_read_timeout(Some(Duration::from_millis(20))).unwrap();
        Peer { c: VoiceClient::new(&voice_key_for(token), room, slot, sid, blt2_net::util::unix_ms()), sock, srv: format!("127.0.0.1:{}", port).parse().unwrap() }
    }
    fn send(&self, d: &[u8]) {
        self.sock.send_to(d, self.srv).unwrap();
    }
    fn events(&mut self, for_ms: u64) -> Vec<ClientEvent> {
        let mut out = Vec::new();
        let end = Instant::now() + Duration::from_millis(for_ms);
        let mut buf = [0u8; 2048];
        while Instant::now() < end {
            if let Ok((n, _)) = self.sock.recv_from(&mut buf) {
                if let Some(e) = self.c.on_datagram(&buf[..n]) {
                    out.push(e);
                }
            }
        }
        out
    }
    /// The events until `done` holds for them (or `max_ms` passed).
    fn events_until(&mut self, max_ms: u64, done: impl Fn(&[ClientEvent]) -> bool) -> Vec<ClientEvent> {
        let mut out = Vec::new();
        let end = Instant::now() + Duration::from_millis(max_ms);
        let mut buf = [0u8; 2048];
        while Instant::now() < end && !done(&out) {
            if let Ok((n, _)) = self.sock.recv_from(&mut buf) {
                if let Some(e) = self.c.on_datagram(&buf[..n]) {
                    out.push(e);
                }
            }
        }
        out
    }
    fn join(&mut self) -> bool {
        for _ in 0..10 {
            let h = self.c.hello(0);
            self.send(&h);
            if self.events(150).iter().any(|e| matches!(e, ClientEvent::Welcome(_))) {
                return true;
            }
        }
        false
    }
}

fn frames_from(ev: &[ClientEvent], slot: u8) -> Vec<u32> {
    ev.iter()
        .filter_map(|e| match e {
            ClientEvent::Frame { from, frame } if *from == slot => Some(frame.frame_seq),
            _ => None,
        })
        .collect()
}

#[test]
fn two_members_talk_both_ways() {
    let _g = serial();
    talk_both_ways(server(&[]));
}

/// The dedicated (VPS) mode: tokens are required by the lobby, player IPs hidden; voice works the same.
#[test]
fn two_members_talk_both_ways_dedicated() {
    let _g = serial();
    // HIZ-KAPI: a dedicated server gates room creation on the app's speed verdict (default on); this raw-lobby test is no app
    talk_both_ways(server_mode("dedicated", &["--evlog", "off", "--speed-gate", "off"]));
}

fn talk_both_ways(s: Server) {
    let (room, seats) = make_room(s.port, 2);
    let mut a = Peer::new(s.port, &room, seats[0].0, &seats[0].1, 11);
    let mut b = Peer::new(s.port, &room, seats[1].0, &seats[1].1, 12);
    assert!(a.join() && b.join());
    for i in 1..=10u32 {
        let d = a.c.frame(0, i, if i == 1 { frame_flag::START } else { 0 }, 50, &[i as u8; 40]);
        a.send(&d);
    }
    let got = frames_from(&b.events_until(WAIT_MS, |ev| frames_from(ev, seats[0].0).len() >= 10), seats[0].0);
    assert_eq!(got, (1..=10).collect::<Vec<_>>(), "B hears A, in order");
    for i in 1..=5u32 {
        let d = b.c.frame(0, i, if i == 1 { frame_flag::START } else { 0 }, 50, &[1; 30]);
        b.send(&d);
    }
    assert_eq!(frames_from(&a.events_until(WAIT_MS, |ev| frames_from(ev, seats[1].0).len() >= 5), seats[1].0).len(), 5, "A hears B");
    // keepalive
    let p = a.c.ping(9, false);
    a.send(&p);
    let pong = |e: &ClientEvent| matches!(e, ClientEvent::Pong { nonce: 9, members: 0b11, .. });
    assert!(a.events_until(WAIT_MS, |ev| ev.iter().any(pong)).iter().any(pong));
}

#[test]
fn four_members_and_leave() {
    let _g = serial();
    let s = server(&[]);
    let (room, seats) = make_room(s.port, 4);
    let mut peers: Vec<Peer> =
        seats.iter().enumerate().map(|(i, (sl, t))| Peer::new(s.port, &room, *sl, t, 100 + i as u64)).collect();
    for p in peers.iter_mut() {
        assert!(p.join());
    }
    for i in 1..=20u32 {
        let d = peers[2].c.frame(0, i, if i == 1 { frame_flag::START } else { 0 }, 99, &[7; 50]);
        peers[2].send(&d);
    }
    for (i, p) in peers.iter_mut().enumerate() {
        let ev = if i == 2 { p.events(200) } else { p.events_until(WAIT_MS, |ev| frames_from(ev, seats[2].0).len() >= 20) };
        let n = frames_from(&ev, seats[2].0).len();
        assert_eq!(n, if i == 2 { 0 } else { 20 }, "peer {}", i);
    }
    // slot of peer 3 leaves the room in the lobby -> its voice session ends
    let req = format!(
        r#"{{"LeaveRoom":{{"room_id":"{}","slot":{},"player_token":"{}"}}}}"#,
        room, seats[3].0, seats[3].1
    );
    assert!(lobby(s.port, &req).is_some());
    let bye = |e: &ClientEvent| matches!(e, ClientEvent::Bye(voice::bye::REMOVED));
    let ev = peers[3].events_until(WAIT_MS, |ev| ev.iter().any(bye));
    assert!(ev.iter().any(bye), "{:?}", ev);
    for i in 21..=25u32 {
        let d = peers[2].c.frame(0, i, 0, 99, &[7; 50]);
        peers[2].send(&d);
    }
    assert_eq!(frames_from(&peers[0].events_until(WAIT_MS, |ev| frames_from(ev, seats[2].0).len() >= 5), seats[2].0).len(), 5);
    assert!(frames_from(&peers[3].events(200), seats[2].0).is_empty(), "a member who left hears nothing");
}

/// v3.1 VOICE8: `--voice-talkers 7` on the real binary: the WELCOME says 7 talkers and the room cap that goes with
/// them (3584 kbps), and 7 talkers of a room of 8 are all heard by the 8th. [3.6 H-095] A server WITHOUT the flag says 7 /
/// 3584 too (the one default of every host type); `--voice-talkers 4` is the way back (4 / 2048, 4 of the 7 get through).
#[test]
fn seven_talkers_flag() {
    let _g = serial();
    for (extra, talkers, room_kbps) in [(&["--voice-talkers", "7"][..], 7u8, 3584u32), (&[][..], 7, 3584), (&["--voice-talkers", "4"][..], 4, 2048)] {
        let s = server(extra);
        let (room, seats) = make_room(s.port, 8);
        let mut peers: Vec<Peer> =
            seats.iter().enumerate().map(|(i, (sl, t))| Peer::new(s.port, &room, *sl, t, 700 + i as u64)).collect();
        // all 8 from 127.0.0.1: the per-source HELLO limit (burst 20) is enough for one HELLO each
        let mut welcome = None;
        for p in peers.iter_mut() {
            // as Peer::join: again until WELCOME (the lobby's directory may reach the voice thread after the first)
            for _ in 0..10 {
                let h = p.c.hello(0);
                p.send(&h);
                for e in p.events(150) {
                    if let ClientEvent::Welcome(w) = e {
                        welcome = Some(w);
                    }
                }
                if p.c.welcomed {
                    break;
                }
            }
            assert!(p.c.welcomed, "every member is welcomed");
        }
        let w = welcome.expect("a WELCOME");
        assert_eq!((w.max_speakers, w.room_kbps), (talkers, room_kbps), "{:?}", extra);
        for k in 1..=10u32 {
            for p in peers.iter_mut().skip(1) {
                let d = p.c.frame(0, k, if k == 1 { frame_flag::START } else { 0 }, 99, &[7; 60]);
                p.send(&d);
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        let ev = peers[0].events(400);
        let heard = seats.iter().skip(1).filter(|(sl, _)| frames_from(&ev, *sl).len() == 10).count();
        assert_eq!(heard, talkers.min(7) as usize, "{:?}: member 0 hears {} talkers", extra, talkers);
    }
}

#[test]
fn voice_off_server_sends_nothing() {
    let _g = serial();
    let s = server(&["--voice", "off"]);
    let (room, seats) = make_room(s.port, 2);
    let mut a = Peer::new(s.port, &room, seats[0].0, &seats[0].1, 21);
    for _ in 0..5 {
        let h = a.c.hello(0);
        a.send(&h);
    }
    let d = a.c.frame(0, 1, frame_flag::START, 1, &[1]);
    a.send(&d);
    let mut buf = [0u8; 2048];
    a.sock.set_read_timeout(Some(Duration::from_millis(600))).unwrap();
    assert!(a.sock.recv_from(&mut buf).is_err(), "no voice answer from a voice-off server");
}

/// netprobe's verdict and the relay's added latency for one DataSharing room
/// on the server `port`.
fn netprobe(port: u16, secs: f64, report: &std::path::Path) -> (bool, serde_json::Value) {
    let st = Command::new(env!("CARGO_BIN_EXE_netprobe"))
        .args([
            "--server",
            &format!("127.0.0.1:{}", port),
            "--dev-secret",
            "vsecret",
            "--room",
            "GAME",
            "--stations",
            "4",
            "--secs",
            &secs.to_string(),
            "--lobby-secs",
            "1",
            "--drain-secs",
            "2",
            "--quiet",
            "--report",
            report.to_str().unwrap(),
        ])
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .status()
        .expect("netprobe");
    let rep: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(report).unwrap_or_default()).unwrap_or_default();
    (st.success(), rep)
}

#[test]
fn game_traffic_passes_next_to_a_voice_load() {
    let _g = serial();
    let dir = std::env::temp_dir().join(format!("blt2-voice-test-{}", std::process::id()));
    let _ = std::fs::create_dir_all(&dir);
    let s = server(&["--dev-room", "GAME", "--dev-secret", "vsecret", "--dev-stations", "4"]);
    let (pass0, _) = netprobe(s.port, 6.0, &dir.join("np0.json"));
    assert!(pass0, "netprobe without voice");
    // voice load: 8 talkers in a lobby room at 50 frames/s, plus one member flooding 2000/s
    let (room, seats) = make_room(s.port, 8);
    let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
    let mut threads = Vec::new();
    for (i, (slot, tok)) in seats.into_iter().enumerate() {
        let room = room.clone();
        let stop = stop.clone();
        let port = s.port;
        threads.push(std::thread::spawn(move || {
            let mut p = Peer::new(port, &room, slot, &tok, 500 + i as u64);
            p.sock.set_nonblocking(true).unwrap();
            for _ in 0..5 {
                let h = p.c.hello(0);
                p.send(&h);
            }
            let mut seq = 0u32;
            let period = if i == 7 { Duration::from_micros(500) } else { Duration::from_millis(20) };
            let mut buf = [0u8; 2048];
            while !stop.load(std::sync::atomic::Ordering::Relaxed) {
                seq += 1;
                let d = p.c.frame(0, seq, if seq == 1 { frame_flag::START } else { 0 }, 80, &[0x55; 60]);
                p.send(&d);
                while p.sock.recv_from(&mut buf).is_ok() {}
                std::thread::sleep(period);
            }
        }));
    }
    std::thread::sleep(Duration::from_millis(300));
    let (pass1, _) = netprobe(s.port, 6.0, &dir.join("np1.json"));
    stop.store(true, std::sync::atomic::Ordering::Relaxed);
    for t in threads {
        let _ = t.join();
    }
    assert!(pass1, "netprobe next to the voice load");
    let _ = std::fs::remove_dir_all(&dir);
}
