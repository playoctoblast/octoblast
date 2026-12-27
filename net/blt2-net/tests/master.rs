//! 3.7 X-MASTER (`src/master.rs`, `src/srv_password.rs`; docs/v37/X-MASTER.md): the master server's list, a dedicated server's
//! opt-in listing with the master's address and key check, the limits, and the whole-server password. Everything on 127.0.0.1:0
//! in one process (a master with `allow_private`, real lobbies with fake relays).

use std::net::{IpAddr, SocketAddr, TcpListener};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::lobby_chan::{self as lc, Client};
use blt2_net::master::{self, ListInfo, ListOn, Master, MasterConfig, MasterResponse, ServerEntryWire};
use blt2_net::proto::wire::mode;
use blt2_net::server::RelayCmd;
use blt2_net::srv_password::{self as sp, PwGate};
use blt2_net::util::{hex, unhex};

const LO: &str = "127.0.0.1";

struct Srv {
    addr: SocketAddr,
    key: [u8; 32],
    lobby: Arc<Mutex<Lobby>>,
}

/// A dedicated lobby with a fake relay; `list` and `pw` as `--list-on` / `--server-password-file` would set them.
fn server(list: Option<ListOn>, pw: Option<&[u8]>) -> Srv {
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                let _ = reply.send(7);
            }
        }
    });
    let mut cfg = LobbyConfig::new(mode::DEDICATED, LO.into());
    cfg.req_burst = 1e6;
    cfg.req_per_s = 1e6;
    cfg.list_on = list;
    cfg.server_pw = pw.map(|p| {
        let mut g = PwGate::new(p);
        g.exempt_loopback = false;
        Arc::new(g)
    });
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, Some(tx))));
    let chan = lobby::channel_for(&lb);
    let key = chan.keys().publics()[0];
    lc::remember_key(addr, key);
    let lb2 = lb.clone();
    std::thread::spawn(move || lobby::serve_with(l, lb2, chan));
    Srv { addr, key, lobby: lb }
}

struct Mst {
    addr: SocketAddr,
    key: [u8; 32],
    m: Arc<Master>,
}

fn master_with(cfg: MasterConfig) -> Mst {
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let keys = lc::ServerKeys::random();
    let key = keys.publics()[0];
    let chan = Arc::new(lc::ServerChan::new(keys, lc::ChanLimits::default()));
    let m = Master::new(cfg);
    let m2 = m.clone();
    std::thread::spawn(move || master::serve_master(l, m2, chan));
    Mst { addr, key, m }
}

fn local_master() -> Mst {
    master_with(MasterConfig { allow_private: true, ..Default::default() })
}

fn ask(m: &Mst, json: &str) -> String {
    let mut c = Client::new(m.key);
    c.request(m.addr, json).expect("master answer")
}

fn code(text: &str) -> Option<String> {
    let v: serde_json::Value = serde_json::from_str(text).ok()?;
    v.get("Error")?.get("code")?.as_str().map(|s| s.to_string())
}

fn list(m: &Mst) -> Vec<ServerEntryWire> {
    match serde_json::from_str::<MasterResponse>(&ask(m, r#"{"ServerList":{"page":0}}"#)).unwrap() {
        MasterResponse::Servers { servers, .. } => servers,
        o => panic!("{:?}", o),
    }
}

fn reg_line(port: u16, key: &[u8; 32], proof: &str, host: Option<&str>) -> String {
    match host {
        Some(h) => format!(r#"{{"ListRegister":{{"port":{},"key":"{}","proof":"{}","host":"{}"}}}}"#, port, hex(key), proof, h),
        None => format!(r#"{{"ListRegister":{{"port":{},"key":"{}","proof":"{}"}}}}"#, port, hex(key), proof),
    }
}

fn listing(name: &str, m: &Mst) -> ListOn {
    ListOn::new(&m.addr.to_string(), name, Some(m.key), None)
}

fn register(lo: &ListOn, s: &Srv) -> Result<u32, String> {
    let mut c = None;
    master::register_once(lo, &mut c, s.addr.port(), &s.key)
}

fn raw(s: &Srv, j: &str) -> String {
    lc::line_roundtrip(s.addr, j.as_bytes(), Duration::from_secs(5)).expect("no answer").trim_end().to_string()
}

fn create(s: &Srv, name: &str) -> String {
    let j = format!(r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3","net_proto":2}}}}"#, name);
    let r = raw(s, &j);
    assert!(r.starts_with(r#"{"JoinedRoom""#), "{}", r);
    r
}

#[test]
fn a_listed_server_unlisted_server_and_password_server() {
    let m = local_master();
    let a = {
        let lo = listing("Sunucu A", &m);
        let s = server(Some(lo.clone()), None);
        (lo, s)
    };
    let b = server(None, None); // unlisted (no --list-on)
    let c = {
        let lo = listing("Sunucu C", &m);
        let s = server(Some(lo.clone()), Some(b"parola"));
        (lo, s)
    };
    create(&a.1, "Oyuncu1");
    assert_eq!(register(&a.0, &a.1), Ok(180));
    assert_eq!(register(&c.0, &c.1), Ok(180));
    let l = list(&m);
    assert_eq!(l.len(), 2, "{:?}", l);
    let ea = l.iter().find(|e| e.name == "Sunucu A").unwrap();
    assert_eq!((ea.host.as_str(), ea.port, ea.key.clone(), ea.players, ea.rooms, ea.password), (LO, a.1.addr.port(), hex(&a.1.key), 1, 1, false));
    assert_eq!(ea.version, env!("CARGO_PKG_VERSION"));
    assert_eq!(ea.proto, blt2_net::proto::lobby::NET_PROTO);
    let ec = l.iter().find(|e| e.name == "Sunucu C").unwrap();
    assert!(ec.password, "the password server is listed with its lock");
    assert_eq!(ec.players, 0);
    // the unlisted server is still reachable by its address (as every server before X-MASTER)
    assert!(raw(&b, r#""ListRooms""#).starts_with(r#"{"RoomList""#));
    // the listed server's lobby answers as before
    assert!(raw(&a.1, r#""ListRooms""#).starts_with(r#"{"RoomList""#));
    // a lobby request sent to the master is told it is a list, not a server
    assert_eq!(code(&ask(&m, r#""ListRooms""#)).as_deref(), Some("NOT_A_SERVER"));
    assert_eq!(m.m.listed(), 2);
}

#[test]
fn a_spoofed_or_fake_address_is_refused() {
    let m = local_master();
    let lo = listing("Gercek", &m);
    let victim = server(Some(lo.clone()), None);
    let unlisted = server(None, None);
    // someone else's address with its real key but not its proof: the server does not confirm
    let r = ask(&m, &reg_line(victim.addr.port(), &victim.key, &"00".repeat(16), None));
    assert_eq!(code(&r).as_deref(), Some("LIST_UNVERIFIED"), "{}", r);
    // an unlisted server (no --list-on) never confirms anything
    let r = ask(&m, &reg_line(unlisted.addr.port(), &unlisted.key, &lo.proof_hex(), None));
    assert_eq!(code(&r).as_deref(), Some("LIST_UNVERIFIED"));
    // the right proof (sniffed) with another key: the handshake to the address fails
    let other = lc::ServerKeys::random().publics()[0];
    let r = ask(&m, &reg_line(victim.addr.port(), &other, &lo.proof_hex(), None));
    assert_eq!(code(&r).as_deref(), Some("LIST_UNVERIFIED"));
    // nothing at that address
    let dead = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    let r = ask(&m, &reg_line(dead, &victim.key, &lo.proof_hex(), None));
    assert_eq!(code(&r).as_deref(), Some("LIST_UNVERIFIED"));
    assert!(list(&m).is_empty());
    // malformed registers
    for bad in [reg_line(0, &victim.key, &lo.proof_hex(), None), reg_line(1, &victim.key, "zz", None),
                r#"{"ListRegister":{"port":5,"key":"ab","proof":"00000000000000000000000000000000"}}"#.to_string(),
                reg_line(victim.addr.port(), &victim.key, &lo.proof_hex(), Some("not-an-ip"))] {
        assert_eq!(code(&ask(&m, &bad)).as_deref(), Some("LIST_BAD"), "{}", bad);
    }
    // the real server lists itself
    assert_eq!(register(&lo, &victim), Ok(180));
    assert_eq!(list(&m).len(), 1);
}

#[test]
fn a_public_master_lists_public_addresses_only() {
    let m = master_with(MasterConfig::default()); // --master-private off
    let lo = listing("Yerel", &m);
    let s = server(Some(lo.clone()), None);
    let r = register(&lo, &s);
    assert!(r.as_ref().is_err_and(|e| e.contains("LIST_BAD")), "{:?}", r);
    // a loopback source may name another host (a master next to the server), but a private one is still refused here
    let r = ask(&m, &reg_line(s.addr.port(), &s.key, &lo.proof_hex(), Some("10.0.0.5")));
    assert_eq!(code(&r).as_deref(), Some("LIST_BAD"));
    assert!(list(&m).is_empty());
}

#[test]
fn entries_expire_without_heartbeats_and_heartbeats_inside_the_spacing_need_no_probe() {
    let m = master_with(MasterConfig { allow_private: true, ttl: Duration::from_millis(1500), probe_spacing: Duration::from_millis(600), ..Default::default() });
    let lo = listing("Kisa", &m);
    let s = server(Some(lo.clone()), None);
    assert_eq!(register(&lo, &s), Ok(1));
    // a heartbeat at once: accepted from the entry, no new probe (the players count is the probe's)
    create(&s, "Oyuncu2");
    assert_eq!(register(&lo, &s), Ok(1));
    assert_eq!(list(&m)[0].players, 0);
    std::thread::sleep(Duration::from_millis(700));
    assert_eq!(register(&lo, &s), Ok(1));
    assert_eq!(list(&m)[0].players, 1, "a heartbeat after the spacing probes again");
    std::thread::sleep(Duration::from_millis(1700));
    assert!(list(&m).is_empty(), "expired without a heartbeat");
    // a register with another key inside the spacing is probed (and fails); the real entry stands
    assert_eq!(register(&lo, &s), Ok(1));
    let other = lc::ServerKeys::random().publics()[0];
    assert_eq!(code(&ask(&m, &reg_line(s.addr.port(), &other, &lo.proof_hex(), None))).as_deref(), Some("LIST_UNVERIFIED"));
    assert_eq!(list(&m).len(), 1);
    assert_eq!(list(&m)[0].key, hex(&s.key));
}

#[test]
fn rate_limits_and_caps() {
    let m = master_with(MasterConfig { allow_private: true, rate_loopback: true, ..Default::default() });
    let lo = listing("Hiz", &m);
    let s = server(Some(lo.clone()), None);
    let mut codes = Vec::new();
    for _ in 0..(master::REG_BURST as usize + 1) {
        codes.push(code(&ask(&m, &reg_line(s.addr.port(), &s.key, &lo.proof_hex(), None))));
    }
    assert_eq!(codes.last().unwrap().as_deref(), Some("LIST_LIMIT"), "{:?}", codes);
    let mut last = String::new();
    for _ in 0..(master::LIST_BURST as usize + 1) {
        last = ask(&m, r#"{"ServerList":{}}"#);
    }
    assert_eq!(code(&last).as_deref(), Some("LIST_LIMIT"));

    // at most PER_HOST_MAX ports per host
    let m = local_master();
    let mut servers = Vec::new();
    for i in 0..=master::PER_HOST_MAX {
        let lo = listing(&format!("Port {}", i), &m);
        servers.push((lo.clone(), server(Some(lo), None)));
    }
    for (i, (lo, s)) in servers.iter().enumerate() {
        let r = register(lo, s);
        if i < master::PER_HOST_MAX {
            assert_eq!(r, Ok(180));
        } else {
            assert!(r.as_ref().is_err_and(|e| e.contains("LIST_FULL")), "{:?}", r);
        }
    }
    // the whole list's cap
    let m = master_with(MasterConfig { allow_private: true, max_entries: 1, ..Default::default() });
    let (lo1, s1) = (listing("Bir", &m), ());
    let _ = s1;
    let a = server(Some(lo1.clone()), None);
    let lo2 = listing("Iki", &m);
    let b = server(Some(lo2.clone()), None);
    assert_eq!(register(&lo1, &a), Ok(180));
    assert!(register(&lo2, &b).is_err_and(|e| e.contains("LIST_FULL")));
}

#[test]
fn list_paging_and_the_answer_size() {
    let m = local_master();
    for i in 0..(master::PAGE_MAX + 7) {
        let info = ListInfo {
            nonce: String::new(),
            name: format!("{:width$}", i, width = master::NAME_MAX),
            version: "3.7.0".into(),
            proto: 2,
            players: (i % 9) as u32,
            rooms: 1,
            password: i % 2 == 0,
        };
        m.m.insert_for_tests(format!("198.51.100.{}", i % 250).parse::<IpAddr>().unwrap(), 20000 + i as u16, [i as u8; 32], info);
    }
    let p0 = ask(&m, r#"{"ServerList":{"page":0}}"#);
    assert!(p0.len() < 28 * 1024, "a page fits the answer budget: {}", p0.len());
    let (s0, total, pages) = match serde_json::from_str::<MasterResponse>(&p0).unwrap() {
        MasterResponse::Servers { servers, total, pages, page } => {
            assert_eq!(page, 0);
            (servers, total, pages)
        }
        o => panic!("{:?}", o),
    };
    assert_eq!((s0.len(), total as usize, pages), (master::PAGE_MAX, master::PAGE_MAX + 7, 2));
    assert!(s0.windows(2).all(|w| w[0].players >= w[1].players), "most players first");
    match serde_json::from_str::<MasterResponse>(&ask(&m, r#"{"ServerList":{"page":9}}"#)).unwrap() {
        MasterResponse::Servers { servers, page, .. } => assert_eq!((servers.len(), page), (7, 1), "a page past the end is the last"),
        o => panic!("{:?}", o),
    }
}

/// A B2L/3 client with its session kept (the app's channel client does the same).
fn session(s: &Srv) -> Client {
    Client::new(s.key)
}

fn prove(c: &mut Client, s: &Srv, password: &[u8]) -> String {
    let r = c.request(s.addr, r#"{"PwChallenge":{}}"#).unwrap();
    let v: serde_json::Value = serde_json::from_str(&r).unwrap();
    let nonce: [u8; 16] = unhex(v["PwNonce"]["nonce"].as_str().unwrap()).unwrap().try_into().unwrap();
    let sid = c.session.as_ref().unwrap().sid;
    let p = sp::proof_of(&sp::derive_key(password), &sid, &nonce);
    c.request(s.addr, &format!(r#"{{"PwProve":{{"proof":"{}"}}}}"#, hex(&p))).unwrap()
}

#[test]
fn the_password_server_right_wrong_replay_and_lock() {
    let s = server(None, Some(b"Parola 7"));
    let mut c = session(&s);
    // locked: rooms, the leaderboard, events: nothing before the proof
    for req in [r#""ListRooms""#, r#"{"StatsList":{"sort":""}}"#, r#""ListEvents""#] {
        let r = c.request(s.addr, req).unwrap();
        assert_eq!(code(&r).as_deref(), Some("SERVER_LOCKED"), "{}: {}", req, r);
    }
    // a wrong password
    assert_eq!(code(&prove(&mut c, &s, b"parola 7")).as_deref(), Some("SERVER_PASSWORD"));
    assert_eq!(code(&c.request(s.addr, r#""ListRooms""#).unwrap()).as_deref(), Some("SERVER_LOCKED"));
    // the right one opens this session
    assert_eq!(prove(&mut c, &s, b"Parola 7"), r#"{"PwOk":{}}"#);
    assert!(c.request(s.addr, r#""ListRooms""#).unwrap().starts_with(r#"{"RoomList""#));
    let j = r#"{"CreateRoom":{"room_name":"Oda","player_name":"Oyuncu1","client_ip_override":null,"client_build":"v3","net_proto":2,"private":true}}"#;
    let r = c.request(s.addr, j).unwrap();
    assert!(r.contains("\"join_code\""), "room codes keep working inside a password server: {}", r);
    // another session is still locked; a proof replayed into it opens nothing
    let mut d = session(&s);
    assert_eq!(code(&d.request(s.addr, r#""ListRooms""#).unwrap()).as_deref(), Some("SERVER_LOCKED"));
    let r = d.request(s.addr, r#"{"PwChallenge":{}}"#).unwrap();
    assert!(r.contains("PwNonce"));
    let replay = format!(r#"{{"PwProve":{{"proof":"{}"}}}}"#, "11".repeat(32));
    assert_eq!(code(&d.request(s.addr, &replay).unwrap()).as_deref(), Some("SERVER_PASSWORD"));
    // a prove without a challenge
    assert_eq!(code(&d.request(s.addr, &replay).unwrap()).as_deref(), Some("SERVER_PASSWORD"));
    // the password server answers the master's probe (password: true) without a password
    drop(s);
}

#[test]
fn wrong_passwords_are_rate_limited() {
    let s = server(None, Some(b"dogru"));
    let mut c = session(&s);
    let mut last = None;
    for _ in 0..(sp::FAIL_BURST as usize + 1) {
        last = code(&prove(&mut c, &s, b"yanlis"));
    }
    assert_eq!(last.as_deref(), Some("SERVER_PASSWORD_RATE"));
    // throttled: even the right password waits
    assert_eq!(code(&prove(&mut c, &s, b"dogru")).as_deref(), Some("SERVER_PASSWORD_RATE"));
}

#[test]
fn a_server_without_the_new_flags_answers_byte_for_byte_as_before() {
    let m = local_master();
    let plain = server(None, None);
    let listed = server(Some(listing("Liste", &m)), None);
    for req in [r#""ListRooms""#, r#"{"PwChallenge":{}}"#, r#"{"ListVerify":{"proof":"00","nonce":"00"}}"#] {
        assert_eq!(raw(&plain, req), raw(&listed, req), "{}", req);
    }
    // an old (3.6) app's create and list on a listed server without a password: as before
    create(&listed, "Oyuncu1");
    let l = raw(&listed, r#""ListRooms""#);
    assert!(l.contains("\"Oyuncu1\""), "{}", l);
    let lk = listed.lobby.lock().unwrap().list_counts();
    assert_eq!(lk, (1, 1));
}

/// The byte-exact lines the C++ app checks (tests/golden/master_list.txt; BLT2_GOLDEN_REGEN=1 writes it): the requests it sends,
/// the answers it reads, and the password proof vector (fixed inputs).
#[test]
fn golden_lines_for_the_cpp_app() {
    let mut lines: Vec<String> = Vec::new();
    lines.push(r#"REQ {"ServerList":{"page":0}}"#.into());
    lines.push(r#"REQ {"PwChallenge":{}}"#.into());
    let key = sp::derive_key("Parola-123 ş".as_bytes());
    let sid = [0x11u8; 16];
    let nonce = [0x22u8; 16];
    let proof = sp::proof_of(&key, &sid, &nonce);
    lines.push(format!(r#"REQ {{"PwProve":{{"proof":"{}"}}}}"#, hex(&proof)));
    lines.push(format!("PW password=Parola-123 ş sid={} nonce={} key={} proof={}", hex(&sid), hex(&nonce), hex(&key), hex(&proof)));
    let servers = vec![
        ServerEntryWire {
            host: "198.51.100.20".into(),
            port: 26700,
            key: "ab".repeat(32),
            name: "Sunucu \"A\" ş".into(),
            version: "3.7.0".into(),
            proto: 2,
            players: 5,
            rooms: 2,
            password: false,
        },
        ServerEntryWire {
            host: "2001:db8::7".into(),
            port: 27000,
            key: "cd".repeat(32),
            name: "Kilitli".into(),
            version: "3.6.0".into(),
            proto: 1,
            players: 0,
            rooms: 0,
            password: true,
        },
    ];
    let r = MasterResponse::Servers { servers, total: 2, page: 0, pages: 1 };
    lines.push(format!("RESP {}", serde_json::to_string(&r).unwrap()));
    lines.push(format!("RESP {}", serde_json::to_string(&MasterResponse::Servers { servers: vec![], total: 0, page: 0, pages: 1 }).unwrap()));
    lines.push(format!("RESP {}", sp::PwAnswer::Nonce(hex(&nonce)).json()));
    lines.push(format!("RESP {}", sp::PwAnswer::Ok.json()));
    lines.push(format!("RESP {}", sp::locked_json(sp::ERR_LOCKED, sp::CODE_LOCKED)));
    lines.push(format!("RESP {}", sp::locked_json(sp::ERR_WRONG, sp::CODE_WRONG)));
    lines.push(format!("RESP {}", sp::locked_json(sp::ERR_RATE, sp::CODE_RATE)));
    lines.push(format!("RESP {}", master::error_json(master::ERR_LIMIT, master::CODE_LIMIT)));
    lines.push(format!("RESP {}", master::error_json(master::ERR_NOT_MASTER, master::CODE_NOT_MASTER)));
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/master_list.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
