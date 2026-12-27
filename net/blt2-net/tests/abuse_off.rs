//! v3 server30 (PLAN §8.1 ruling 86; `blt2-2.0/docs/V3_SERVER30.md`): the
//! `--abuse off` switch of `blt2-server`.
//!
//!   * the lobby (in process, loopback NOT exempt so it stands for a public
//!     source): a garbage/oversized-line flood that bans with the defaults
//!     never bans; the request rate is gone; the per-IP connection cap stays
//!     at the 3.5 floor of 8 (SEC1-07) and a request line must complete in 2 s;
//!     the global connection cap still binds;
//!   * the lobby's create/join/chat rates are gone; the per-IP room (4) and
//!     seat (16) caps stay as the 3.5 floors (SEC1-08), the global room cap
//!     still binds;
//!   * the relay: the per-IP HELLO table is skipped, the per-ticket bucket
//!     (key derivations per seat) still holds;
//!   * the voice hub: the per-source HELLO table never refuses;
//!   * the real binary: `--abuse off` in the startup and limits lines and the
//!     event log's boot record, the overridden flags named on stderr, a TCP
//!     garbage flood that bans the default server never bans this one.
//! The R-1d memory bounds under `--abuse off` at the global caps are a
//! relay-internal test (`relay::mem_bound_tests::abuse_off_*`).

use std::io::{BufRead, BufReader, Read};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use blt2_net::abuse;
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::{ClientRequest, ServerResponse};
use blt2_net::proto::wire::{build_hello, mode, Header, Hello, KIND_HELLO, PROTO_VERSION};
use blt2_net::relay::{Relay, RelayConfig};
use blt2_net::voice::client::VoiceClient;
use blt2_net::voice::hub::{HubConfig, VoiceCmd, VoiceHub};

fn configs(off: bool) -> (LobbyConfig, RelayConfig, HubConfig) {
    let mut l = LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    let mut rc = RelayConfig::dedicated();
    let mut v = HubConfig::default();
    if off {
        abuse::permissive(&mut l, &mut rc, &mut v);
    }
    (l, rc, v)
}

// ------------------------------------------------------------------ lobby over TCP

fn spawn_lobby(cfg: LobbyConfig) -> SocketAddr {
    let lst = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = lst.local_addr().unwrap();
    let lobby = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    // SEC-2: the channel client of roundtrip() knows the key (no KEYQ connection)
    let chan = lobby::channel_for(&lobby);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    thread::spawn(move || lobby::serve_with(lst, lobby, chan));
    addr
}

/// One request through the B2L/3 channel (SEC-2; one connection, as before);
/// None = closed without an answer (banned, dropped, capped).
fn roundtrip(addr: SocketAddr, line: &[u8]) -> Option<String> {
    blt2_net::lobby_chan::line_roundtrip(addr, line, Duration::from_secs(3))
}

const LIST: &[u8] = b"\"ListRooms\"\n";

#[test]
fn lobby_garbage_flood_bans_by_default_never_with_abuse_off() {
    // default limits, loopback treated as a public source: the 20th strike bans
    let (mut l, _, _) = configs(false);
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    for i in 0..19 {
        assert!(roundtrip(addr, b"garbage\n").unwrap().contains("Gecersiz"), "line {}", i);
    }
    assert!(roundtrip(addr, &vec![b'a'; 8192]).is_some(), "the 20th strike (oversized line) is still answered");
    thread::sleep(Duration::from_millis(50));
    assert!(roundtrip(addr, LIST).is_none(), "default: banned after 20 strikes");

    // --abuse off: the same flood ten times over, never banned, every line answered
    let (mut l, _, _) = configs(true);
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    for i in 0..200 {
        let r = if i % 10 == 9 { roundtrip(addr, &vec![b'a'; 8192]) } else { roundtrip(addr, b"garbage\n") };
        let r = r.unwrap_or_else(|| panic!("line {} unanswered: banned?", i));
        // SEC-2: an oversized line no longer fits a request frame: the channel's ERR TOO_LARGE (6)
        assert!(r.contains("Gecersiz") || r.contains("cok uzun") || r == "ERR 6", "malformed input still refused: {}", r);
    }
    assert!(roundtrip(addr, LIST).unwrap().contains("RoomList"), "abuse off: still served");
}

#[test]
fn lobby_per_ip_connection_cap_and_request_rate_off_global_cap_kept() {
    // default: 8 idle connections hold the per-IP cap, the 9th is closed at once
    let (mut l, _, _) = configs(false);
    l.read_deadline_ms = 4000;
    let addr = spawn_lobby(l);
    let idle: Vec<TcpStream> = (0..8).map(|_| TcpStream::connect(addr).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(addr, LIST).is_none(), "default: over the per-IP cap");
    drop(idle);

    // --abuse off (SEC1-07): the per-IP cap of 8 holds without the ban system:
    // 7 idle connections leave room for a request, 8 do not, and a request that does
    // not complete within the 2 s deadline is dropped, freeing the seat
    let (mut l, _, _) = configs(true);
    l.read_deadline_ms = 4000; // a test harness value; the floor sets 2000 only inside permissive()
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    let idle: Vec<TcpStream> = (0..7).map(|_| TcpStream::connect(addr).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(addr, LIST).unwrap().contains("RoomList"), "abuse off: 8th connection of a source is served");
    drop(idle);
    let idle: Vec<TcpStream> = (0..8).map(|_| TcpStream::connect(addr).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(addr, LIST).is_none(), "abuse off: the per-IP cap of 8 holds");
    drop(idle);
    // the deadline: configs(true) says 2 s; 8 silent connections free their seats after it
    let (l, _, _) = configs(true);
    assert_eq!(l.read_deadline_ms, 2_000);
    let mut l = l;
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    let idle: Vec<TcpStream> = (0..8).map(|_| TcpStream::connect(addr).unwrap()).collect();
    thread::sleep(Duration::from_millis(300));
    assert!(roundtrip(addr, LIST).is_none(), "held connections block the source while they last");
    thread::sleep(Duration::from_millis(2_000));
    assert!(roundtrip(addr, LIST).unwrap().contains("RoomList"), "after the 2 s deadline the seats are free again");
    drop(idle);

    // default request rate (40 + 20/s): a burst of 120 is cut; abuse off answers all
    let (mut l, _, _) = configs(false);
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    let ok = (0..120).filter(|_| roundtrip(addr, LIST).is_some()).count();
    assert!(ok < 120, "default: the request rate cut the burst ({} of 120)", ok);
    let (mut l, _, _) = configs(true);
    l.rate_exempt_loopback = false;
    let addr = spawn_lobby(l);
    let ok = (0..300).filter(|_| roundtrip(addr, LIST).is_some()).count();
    assert_eq!(ok, 300, "abuse off: no request rate");

    // the global connection cap (a resource bound) still binds with abuse off
    let (mut l, _, _) = configs(true);
    l.max_conns = 4;
    l.read_deadline_ms = 4000;
    let addr = spawn_lobby(l);
    let idle: Vec<TcpStream> = (0..4).map(|_| TcpStream::connect(addr).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(addr, LIST).is_none(), "abuse off: the global cap still binds");
    drop(idle);
}

// ------------------------------------------------------------------ lobby requests

fn create(l: &mut Lobby, ip: IpAddr, name: &str) -> Result<(String, String), String> {
    match l.handle(
        ClientRequest::CreateRoom {
            room_name: name.into(),
            player_name: "Host".into(),
            client_ip_override: None,
            client_build: None,
            net_proto: None,
        },
        ip,
    ) {
        ServerResponse::JoinedRoom { room, player_token, .. } => Ok((room.room_id, player_token.unwrap())),
        ServerResponse::Error { message } => Err(message),
        o => panic!("{:?}", o),
    }
}

fn join(l: &mut Lobby, ip: IpAddr, room: &str) -> Result<(u8, String), String> {
    match l.handle(
        ClientRequest::JoinRoom {
            room_id: room.into(),
            player_name: "P".into(),
            client_ip_override: None,
            client_build: None,
            net_proto: None,
        },
        ip,
    ) {
        ServerResponse::JoinedRoom { assigned_slot, player_token, .. } => Ok((assigned_slot, player_token.unwrap())),
        ServerResponse::Error { message } => Err(message),
        o => panic!("{:?}", o),
    }
}

fn chat(l: &mut Lobby, ip: IpAddr, room: &str, slot: u8, tok: &str, i: usize) -> Result<(), String> {
    match l.handle(
        ClientRequest::SendChat { room_id: room.into(), slot, message: format!("m{}", i), player_token: Some(tok.into()) },
        ip,
    ) {
        ServerResponse::RoomState { .. } => Ok(()),
        ServerResponse::Error { message } => Err(message),
        o => panic!("{:?}", o),
    }
}

#[test]
fn lobby_create_join_chat_rates_and_per_ip_caps_off_global_room_cap_kept() {
    let a: IpAddr = "198.51.100.10".parse().unwrap();
    // default: the create burst (6) and rooms per IP (4) refuse early
    let (l, _, _) = configs(false);
    let mut lb = Lobby::new(l, None);
    let made = (0..10).filter(|i| create(&mut lb, a, &format!("R{}", i)).is_ok()).count();
    assert!(made <= 6, "default: create rate / rooms per IP ({} made)", made);

    // --abuse off: rates are open but the per-source SIZE caps hold (SEC1-08, 3.5): 4 rooms and 16 seats per source
    let (l, _, _) = configs(true);
    let mut lb = Lobby::new(l, None);
    let mut rooms = Vec::new();
    for i in 0..4 {
        rooms.push(create(&mut lb, a, &format!("R{}", i)).unwrap_or_else(|e| panic!("room {}: {}", i, e)));
    }
    let e = create(&mut lb, a, "R4").unwrap_err();
    assert!(e.contains("cok fazla"), "the per-source room cap holds with abuse off: {}", e);
    // 4 hosts seat 4; 12 more joins reach 16, the 13th is refused
    let mut seats = 4;
    'fill: for (room, _) in rooms.iter() {
        for _ in 0..7 {
            if seats == 16 {
                break 'fill;
            }
            join(&mut lb, a, room).unwrap();
            seats += 1;
        }
    }
    assert_eq!(seats, 16);
    assert!(join(&mut lb, a, &rooms[0].0).is_err(), "16 seats per source");
    // other sources are not affected: 60 more rooms from 60 addresses reach the global cap of 64
    let mut more = Vec::new();
    for i in 0..60u8 {
        let ip: IpAddr = format!("198.51.101.{}", i + 1).parse().unwrap();
        more.push(create(&mut lb, ip, &format!("M{}", i)).unwrap_or_else(|e| panic!("room {}: {}", i, e)));
    }
    let other: IpAddr = "198.51.102.1".parse().unwrap();
    let e = create(&mut lb, other, "R64").unwrap_err();
    assert!(e.contains("dolu"), "the global room cap still binds: {}", e);
    // chat: 60 lines from one player (default burst 6) are all accepted
    let (room0, tok0) = &rooms[0];
    for i in 0..60 {
        chat(&mut lb, a, room0, 0, tok0, i).unwrap_or_else(|e| panic!("chat {}: {}", i, e));
    }
    assert_eq!((lb.abuse.create_limited, lb.abuse.join_limited, lb.abuse.chat_limited), (0, 0, 0));
    // a wrong token is still refused (authorization is not an abuse limit)
    assert!(chat(&mut lb, a, room0, 0, "not-the-token", 0).is_err());
}

/// SEC-8: the private room's wrong-code limit and the per-source room and seat floors hold with `--abuse off` too (the limit is not
/// part of `--abuse`: it is the only thing that stands between a stranger and a 6-symbol code).
#[test]
fn private_rooms_keep_the_floors_and_the_code_limit_with_abuse_off() {
    use blt2_net::proto::lobby::{request_ext, request_line, RequestExt, ROOM_CODE, ROOM_CODE_RATE};
    let a: IpAddr = "198.51.100.10".parse().unwrap();
    let (l, _, _) = configs(true);
    let mut lb = Lobby::new(l, None);
    let mut call = |lb: &mut Lobby, req: ClientRequest, ext: RequestExt, ip: IpAddr| {
        let text = request_line(&req, &ext);
        let parsed: ClientRequest = serde_json::from_str(&text).unwrap();
        let e = request_ext(&text);
        let seat = lobby::voice_seat(&parsed);
        let r = lb.handle_ext(parsed, e, ip);
        let mut x = lb.extend(r);
        lb.extend_private(&mut x, &seat);   // as lobby.rs process_request does
        x
    };
    let create_req = |n: usize| ClientRequest::CreateRoom { room_name: format!("P{n}"), player_name: "H".into(), client_ip_override: None, client_build: None, net_proto: None };
    let mut first = None;
    for i in 0..4 {
        match call(&mut lb, create_req(i), RequestExt { private: true, ..Default::default() }, a) {
            blt2_net::proto::lobby::ServerResponseExt::JoinedRoom { room, .. } => {
                first.get_or_insert((room.room_id.clone(), room.join_code.clone().unwrap()));
            }
            o => panic!("{o:?}"),
        }
    }
    // the fifth private room from the same source is refused by the 3.5 floor (4 rooms per source)
    match call(&mut lb, create_req(4), RequestExt { private: true, ..Default::default() }, a) {
        blt2_net::proto::lobby::ServerResponseExt::Error { message, .. } => assert!(message.contains("cok fazla"), "{message}"),
        o => panic!("{o:?}"),
    }
    // five wrong codes, then the right one is refused unread (ROOM_CODE_RATE), from the same source; another source joins
    let (rid, code) = first.unwrap();
    let b: IpAddr = "198.51.100.77".parse().unwrap();
    let join = |room: &str| ClientRequest::JoinRoom { room_id: room.into(), player_name: "G".into(), client_ip_override: None, client_build: None, net_proto: None };
    for i in 0..5 {
        match call(&mut lb, join(&rid), RequestExt { code: Some(format!("BAD{i}22")), ..Default::default() }, b) {
            blt2_net::proto::lobby::ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(ROOM_CODE)),
            o => panic!("{o:?}"),
        }
    }
    match call(&mut lb, join(&rid), RequestExt { code: Some(code.clone()), ..Default::default() }, b) {
        blt2_net::proto::lobby::ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(ROOM_CODE_RATE)),
        o => panic!("{o:?}"),
    }
    let c: IpAddr = "198.51.100.78".parse().unwrap();
    assert!(matches!(call(&mut lb, join(&rid), RequestExt { code: Some(code), ..Default::default() }, c), blt2_net::proto::lobby::ServerResponseExt::JoinedRoom { .. }));
}

// ------------------------------------------------------------------ relay HELLO

const SECRET: &[u8] = b"abuse-off test";

/// 8 seats; `per_ticket` forged HELLOs (right ticket id, wrong key) for each
/// seat from ONE source, round robin, all at the same instant. Returns
/// (refused by the per-IP table, refused by the per-ticket bucket, tag checks).
fn hello_storm(rc: RelayConfig, per_ticket: usize) -> (u64, u64, u64) {
    let mut r = Relay::new_seeded(rc, 5);
    let members: Vec<(Ticket, u8, u8)> =
        (0..8u8).map(|s| (Ticket::dev(SECRET, "ABUSE", s), s, if s == 0 { 0 } else { 1 })).collect();
    r.open_room(1_000, "ABUSE", &members, 600_000_000, false); // not dev: any source may HELLO
    let src = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(203, 0, 113, 7)), 40_000);
    let forged: Vec<Vec<u8>> = (0..8u8)
        .map(|s| {
            let mut t = Ticket::random();
            t.id = Ticket::dev(SECRET, "ABUSE", s).id;
            let sid = 0xA000 + s as u64;
            let keys = t.session_keys(sid);
            let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
            let hello = Hello { proto: PROTO_VERSION, ticket_id: t.id, mac: [0; 6], build_hash: [0; 8], rom_sha1: [0; 20], client_time_ms: 9 };
            build_hello(&h, &hello, &keys.c2s)
        })
        .collect();
    let now = 2_000_000;
    for _ in 0..per_ticket {
        for d in &forged {
            r.on_datagram(now, src, d);
        }
    }
    let c = &r.counters;
    (c.hello_rate_limited - c.hello_ticket_limited, c.hello_ticket_limited, c.hello_bad_tag)
}

#[test]
fn relay_per_ip_hello_table_off_per_ticket_bucket_kept() {
    // default: one source gets 20 HELLOs through (8 seats x 25 = 200 sent), the rest stop at the per-IP table
    let (_, rc, _) = configs(false);
    let (ip, ticket, tags) = hello_storm(rc, 25);
    assert_eq!((ip, ticket, tags), (180, 0, 20), "default: per-IP table");
    // abuse off: no per-IP refusals; each seat's bucket (burst 20) still stops 5 of its 25
    let (_, rc, _) = configs(true);
    let (ip, ticket, tags) = hello_storm(rc, 25);
    assert_eq!((ip, ticket, tags), (0, 40, 160), "abuse off: per-ticket bucket only");
}

// ------------------------------------------------------------------ voice HELLO

fn voice_storm(v: HubConfig, n: u64) -> (u64, u64) {
    let mut hub = VoiceHub::new(v);
    hub.on_cmd(0, VoiceCmd::Room { room_id: "ODA-1".into(), members: vec![(0, "tok00".into()), (1, "tok01".into())] });
    let src: SocketAddr = "203.0.113.9:40000".parse().unwrap();
    for i in 0..n {
        let mut evil = VoiceClient::new("not-the-token", "ODA-1", 0, 5_000 + i, 1);
        hub.on_datagram(10, src, &evil.hello(10));
    }
    // a real seat from the same source afterwards
    let mut real = VoiceClient::new("tok01", "ODA-1", 1, 9_999, 1);
    hub.on_datagram(11, src, &real.hello(11));
    (hub.counters.drop_hello_rate, hub.session_count() as u64)
}

#[test]
fn voice_hello_per_source_off() {
    let (_, _, v) = configs(false);
    let (dropped, sessions) = voice_storm(v, 100);
    assert!(dropped >= 80, "default: the per-source HELLO table drops ({})", dropped);
    assert_eq!(sessions, 0, "default: the real seat behind the flooding source is limited too");
    let (_, _, v) = configs(true);
    let (dropped, sessions) = voice_storm(v, 100);
    assert_eq!((dropped, sessions), (0, 1), "abuse off: never refused, the real seat joins");
}

// ------------------------------------------------------------------ the real binary

struct Server {
    child: Child,
    port: u16,
    out: Arc<Mutex<Vec<String>>>,
    err: Arc<Mutex<Vec<String>>>,
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn free_port() -> u16 {
    for _ in 0..50 {
        let t = TcpListener::bind("127.0.0.1:0").unwrap();
        let p = t.local_addr().unwrap().port();
        if UdpSocket::bind(("127.0.0.1", p)).is_ok() {
            return p;
        }
    }
    panic!("no free port");
}

fn lines_of<R: Read + Send + 'static>(r: R) -> Arc<Mutex<Vec<String>>> {
    let v = Arc::new(Mutex::new(Vec::new()));
    let w = v.clone();
    thread::spawn(move || {
        for l in BufReader::new(r).lines().map_while(Result::ok) {
            w.lock().unwrap().push(l);
        }
    });
    v
}

fn server(extra: &[&str]) -> Server {
    let port = free_port();
    let mut args: Vec<String> =
        vec!["--mode".into(), "dedicated".into(), "--bind".into(), "127.0.0.1".into(), "--port".into(), port.to_string()];
    args.extend(extra.iter().map(|s| s.to_string()));
    let mut child = Command::new(env!("CARGO_BIN_EXE_blt2-server"))
        .args(&args)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn blt2-server");
    let out = lines_of(child.stdout.take().unwrap());
    let err = lines_of(child.stderr.take().unwrap());
    let s = Server { child, port, out, err };
    let t0 = Instant::now();
    while t0.elapsed() < Duration::from_secs(10) {
        if s.out.lock().unwrap().iter().any(|l| l.starts_with("[blt2-server] limits:")) {
            return s;
        }
        thread::sleep(Duration::from_millis(20));
    }
    panic!("blt2-server did not start: {:?} {:?}", s.out.lock().unwrap(), s.err.lock().unwrap());
}

impl Server {
    fn addr(&self) -> SocketAddr {
        SocketAddr::from(([127, 0, 0, 1], self.port))
    }
    fn line(&self, prefix: &str) -> String {
        self.out.lock().unwrap().iter().find(|l| l.starts_with(prefix)).cloned().unwrap_or_default()
    }
}

#[test]
fn binary_abuse_off_is_printed_and_a_banning_flood_never_bans() {
    let dir = std::env::temp_dir().join(format!("blt2-abuse-off-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let ev_on = dir.join("on.jsonl");
    let ev_off = dir.join("off.jsonl");

    // default (abuse on), loopback not exempt: 20 strikes ban
    let on = server(&["--rate-limit-loopback", "--evlog", "off", "--event-log", ev_on.to_str().unwrap()]);
    assert!(on.line("[blt2-server] mode=").ends_with(" abuse=on"), "{}", on.line("[blt2-server] mode="));
    // ruling 92: without --l / --l-max the automatic key delay stops at L = 5 (83 ms)
    assert!(
        on.line("[blt2-server] mode=").contains(" L=Auto { min: 2, max: 5, history_s: 60.0 } "),
        "{}",
        on.line("[blt2-server] mode=")
    );
    assert!(on.line("[blt2-server] limits:").contains("strikes=20/60s"), "{}", on.line("[blt2-server] limits:"));
    for _ in 0..20 {
        assert!(roundtrip(on.addr(), b"garbage\n").is_some());
    }
    thread::sleep(Duration::from_millis(50));
    assert!(roundtrip(on.addr(), LIST).is_none(), "default binary: banned");

    // --abuse off with the same flags plus overridden ones: printed, named, never banned
    let off = server(&[
        "--rate-limit-loopback",
        "--strike-limit",
        "2",
        "--max-conns-per-ip=1",
        "--abuse",
        "off",
        "--party",
        "on",
        "--hostmig",
        "on",
        "--evlog",
        "off",
        "--event-log",
        ev_off.to_str().unwrap(),
        "--event-log-max-mb",
        "16",
        "--event-log-keep",
        "4",
    ]);
    let banner = off.line("[blt2-server] mode=");
    assert!(banner.ends_with(" abuse=off") && banner.contains("party=on") && banner.contains("hostmig=on"), "{}", banner);
    let limits = off.line("[blt2-server] limits:");
    assert!(limits.starts_with("[blt2-server] limits: abuse=off (ruling 86)"), "{}", limits);
    assert!(limits.contains("conns=64 rooms=64") && limits.contains("hist=67108864B held=50331648B"), "{}", limits);
    let t0 = Instant::now();
    while !off.err.lock().unwrap().iter().any(|l| l.contains("--abuse off overrides")) && t0.elapsed() < Duration::from_secs(5) {
        thread::sleep(Duration::from_millis(20));
    }
    let err = off.err.lock().unwrap().join("\n");
    assert!(
        err.contains("--abuse off overrides --max-conns-per-ip --strike-limit --rate-limit-loopback"),
        "stderr: {}",
        err
    );
    for i in 0..100 {
        assert!(roundtrip(off.addr(), b"garbage\n").is_some(), "line {} unanswered", i);
    }
    let idle: Vec<TcpStream> = (0..7).map(|_| TcpStream::connect(off.addr()).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(off.addr(), LIST).unwrap().contains("RoomList"), "abuse off binary: served");
    drop(idle);
    // SEC1-07: the per-IP cap of 8 holds with --abuse off, whatever --max-conns-per-ip says
    let idle: Vec<TcpStream> = (0..8).map(|_| TcpStream::connect(off.addr()).unwrap()).collect();
    thread::sleep(Duration::from_millis(100));
    assert!(roundtrip(off.addr(), LIST).is_none(), "abuse off binary: 8 held connections block the 9th");
    drop(idle);

    // the event log's boot record: "abuse":"off" only with the switch off
    drop(on);
    drop(off);
    let boot = |p: &std::path::Path| -> serde_json::Value {
        let t = std::fs::read_to_string(p).unwrap_or_default();
        let l = t.lines().find(|l| l.contains("\"ev\":\"boot\"")).unwrap_or_else(|| panic!("no boot record in {}", p.display()));
        serde_json::from_str(l).unwrap()
    };
    let b_on = boot(&ev_on);
    let b_off = boot(&ev_off);
    assert!(b_on.get("abuse").is_none(), "{}", b_on);
    assert_eq!(b_off.get("abuse").and_then(|v| v.as_str()), Some("off"), "{}", b_off);
    assert!(b_off.get("hostmig").is_some(), "{}", b_off);
    let _ = std::fs::remove_dir_all(&dir);
}
