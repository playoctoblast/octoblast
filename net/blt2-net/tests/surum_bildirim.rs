//! 3.5 SURUM-BILDIRIM (ruling 265; `src/lobby_owner.rs` extend_latest, `proto::lobby::LatestVersion`): a dedicated server
//! whose operator set the newest released version announces it in every room list (`RoomList.latest`). Unset, and on a LAN
//! server whatever is set, every line is byte for byte the one before. Older readers (the plain `ServerResponse`, i.e. what
//! the 3.1 launcher types compile to) ignore the field. The operator's values are checked; hostile text is refused.
//!
//! tests/golden/lobby_latest.txt is shared with app20/tests/app_tests/test_update_notice.cpp (parsed and re-emitted byte for
//! byte by the C++ app).

use std::net::{IpAddr, SocketAddr, TcpListener};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;

fn ip(n: u8) -> IpAddr {
    format!("198.51.100.{}", n).parse().unwrap()
}

fn latest() -> LatestVersion {
    LatestVersion::checked("3.6", 2001, Some("octoblast.example/indir")).unwrap()
}

fn cfg(m: u8, l: Option<LatestVersion>) -> LobbyConfig {
    let mut c = LobbyConfig::new(m, "10.0.0.1".into());
    c.latest = l;
    c
}

fn create(l: &mut Lobby, name: &str, peer: IpAddr) {
    let r = l.handle(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        peer,
    );
    assert!(matches!(r, ServerResponse::JoinedRoom { .. }), "{:?}", r);
}

/// The list line a server writes (what `serve` sends inside the B2L/3 record).
fn list_line(l: &mut Lobby) -> String {
    let r = l.handle(ClientRequest::ListRooms, ip(9));
    serde_json::to_string(&l.extend(r)).unwrap()
}

#[test]
fn unset_and_lan_lines_are_byte_identical_to_before() {
    for m in [mode::LAN, mode::DEDICATED] {
        let mut a = Lobby::new(cfg(m, None), None);
        let mut b = Lobby::new(cfg(m, Some(latest())), None);
        // empty list, then a list with a room
        let (la, lb) = (list_line(&mut a), list_line(&mut b));
        assert!(!la.contains("latest"), "{la}");
        if m == mode::LAN {
            assert_eq!(la, lb, "a LAN server never announces it");
        } else {
            assert_ne!(la, lb);
        }
        create(&mut a, "Ali", ip(1));
        create(&mut b, "Ali", ip(1));
        let (la, lb) = (list_line(&mut a), list_line(&mut b));
        assert!(!la.contains("latest"), "{la}");
        if m == mode::LAN {
            assert_eq!(la, lb);
        } else {
            // dedicated: the configured server's line is the unset one plus the field at the end of the body
            assert_eq!(lb, format!("{}{}", &la[..la.len() - 2], r#","latest":{"version":"3.6","build":2001,"download":"octoblast.example/indir"}}}"#));
        }
    }
}

#[test]
fn dedicated_list_carries_latest_after_rooms_and_nothing_else_changes() {
    let mut a = Lobby::new(cfg(mode::DEDICATED, None), None);
    let mut b = Lobby::new(cfg(mode::DEDICATED, Some(latest())), None);
    create(&mut a, "Ali", ip(1));
    create(&mut b, "Ali", ip(1));
    let (la, lb) = (list_line(&mut a), list_line(&mut b));
    let tail = r#","latest":{"version":"3.6","build":2001,"download":"octoblast.example/indir"}}}"#;
    assert!(lb.ends_with(tail), "{lb}");
    assert_eq!(format!("{}{}", &la[..la.len() - 2], tail), lb, "only the field is added, at the end of the RoomList body");
    // the other answers carry nothing new
    let ra = a.handle(ClientRequest::PollRoom { room_id: "ODA-001".into(), slot: 0, player_token: None }, ip(1));
    let rb = b.handle(ClientRequest::PollRoom { room_id: "ODA-001".into(), slot: 0, player_token: None }, ip(1));
    let (sa, sb) = (serde_json::to_string(&a.extend(ra)).unwrap(), serde_json::to_string(&b.extend(rb)).unwrap());
    assert_eq!(sa, sb);
    assert!(!sb.contains("latest"));
    // without a download line
    let mut c = Lobby::new(cfg(mode::DEDICATED, Some(LatestVersion::checked("3.6", 7, None).unwrap())), None);
    assert_eq!(list_line(&mut c), r#"{"RoomList":{"rooms":[],"latest":{"version":"3.6","build":7}}}"#);
}

#[test]
fn older_readers_ignore_the_field() {
    let mut b = Lobby::new(cfg(mode::DEDICATED, Some(latest())), None);
    create(&mut b, "Ali", ip(1));
    let lb = list_line(&mut b);
    let plain: ServerResponse = serde_json::from_str(&lb).unwrap();
    let ServerResponse::RoomList { rooms } = plain else { panic!() };
    assert_eq!(rooms.len(), 1);
    let ext: ServerResponseExt = serde_json::from_str(&lb).unwrap();
    let ServerResponseExt::RoomList { latest: Some(l), .. } = ext else { panic!() };
    assert_eq!(l, latest());
    // a line without the field reads as None
    let ext: ServerResponseExt = serde_json::from_str(r#"{"RoomList":{"rooms":[]}}"#).unwrap();
    assert!(matches!(ext, ServerResponseExt::RoomList { latest: None, .. }));
}

#[test]
fn operator_values_are_checked() {
    // good
    assert!(LatestVersion::checked("3.5", 1, None).is_ok());
    assert!(LatestVersion::checked("3.6.1-test+2", i32::MAX as u64, Some("  https://example.org/oyun  ")).is_ok());
    assert_eq!(LatestVersion::checked("3.6", 5, Some("  a b  ")).unwrap().download.as_deref(), Some("a b"));
    assert_eq!(LatestVersion::checked("3.6", 5, Some("   ")).unwrap().download, None);
    assert!(LatestVersion::checked("3.6", 5, Some("İndir: örnek.com/sürüm ğüşıöç")).is_ok());
    assert!(LatestVersion::checked("3.6", 5, Some(&"x".repeat(LATEST_DOWNLOAD_MAX))).is_ok());
    // bad version text
    for v in ["", " 3.6", "3.6 ", "3.6\n", "3.6;rm", "3/6", "<b>3.6</b>", "3.6\u{202e}", "12345678901234567", "sürüm"] {
        assert!(LatestVersion::checked(v, 5, None).is_err(), "{v:?}");
    }
    // bad build
    for b in [0u64, i32::MAX as u64 + 1, u64::MAX] {
        assert!(LatestVersion::checked("3.6", b, None).is_err(), "{b}");
    }
    // hostile download lines: control characters, escapes, line breaks, bidi overrides, zero-width, too long
    for d in [
        "a\nb",
        "a\rb",
        "a\tb",
        "\u{1b}[31mred",
        "a\u{7f}",
        "a\u{85}b",
        "a\u{2028}b",
        "a\u{2029}b",
        "evil\u{202e}gpj.exe",
        "a\u{2066}b",
        "a\u{200b}b",
        "a\u{feff}",
        "a\u{0}b",
    ] {
        assert!(LatestVersion::checked("3.6", 5, Some(d)).is_err(), "{d:?}");
    }
    assert!(LatestVersion::checked("3.6", 5, Some(&"x".repeat(LATEST_DOWNLOAD_MAX + 1))).is_err());
}

/// tests/golden/lobby_latest.txt: what the server writes (serde), read by the C++ app (parsed, re-emitted byte for byte).
#[test]
fn latest_lines_for_the_cpp_app() {
    let summary = |id: &str| RoomSummaryExt {
        s: RoomSummary {
            room_id: id.into(),
            room_name: "Cuma Aksami".into(),
            host_name: "Ali".into(),
            player_count: 2,
            max_players: 8,
            in_game: false,
            net_proto: Some(2),
            mode: Some("dedicated".into()),
        },
        features: None,
        rehome_of: None,
        l_max: None,
        watch: None,
        spectators: None,
        spectators_max: None,
        match_age_s: None,
        com_seats: None,
        free_seats: None,
        private: None,
    };
    let resps = vec![
        ServerResponseExt::RoomList { rooms: vec![summary("ODA-001")], latest: Some(latest()), cast_rooms: None },
        ServerResponseExt::RoomList { rooms: vec![], latest: Some(LatestVersion::checked("3.6", 2001, Some("İndir: örnek.org/sürüm")).unwrap()), cast_rooms: None },
        ServerResponseExt::RoomList { rooms: vec![summary("ODA-002")], latest: Some(LatestVersion::checked("3.5.1", 1950, None).unwrap()), cast_rooms: None },
        // a server before SURUM-BILDIRIM, or with the feature off
        ServerResponseExt::RoomList { rooms: vec![summary("ODA-003")], latest: None, cast_rooms: None },
    ];
    let mut lines = Vec::new();
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_latest.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}

// ------------------------------------------------------------------ the wire (B2L/3 over TCP, as an app sees it)

fn spawn_lobby(c: LobbyConfig) -> SocketAddr {
    let lst = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = lst.local_addr().unwrap();
    let lobby = Arc::new(Mutex::new(Lobby::new(c, None)));
    let chan = lobby::channel_for(&lobby);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    thread::spawn(move || lobby::serve_with(lst, lobby, chan));
    addr
}

fn rt(addr: SocketAddr, line: &str) -> String {
    blt2_net::lobby_chan::line_roundtrip(addr, format!("{line}\n").as_bytes(), Duration::from_secs(3)).expect("answer").trim_end().to_string()
}

#[test]
fn the_wire_carries_it_only_when_set() {
    let off = spawn_lobby(cfg(mode::DEDICATED, None));
    let on = spawn_lobby(cfg(mode::DEDICATED, Some(latest())));
    let lan = spawn_lobby(cfg(mode::LAN, Some(latest())));
    assert_eq!(rt(off, "\"ListRooms\""), r#"{"RoomList":{"rooms":[]}}"#);
    assert_eq!(rt(lan, "\"ListRooms\""), r#"{"RoomList":{"rooms":[]}}"#);
    assert_eq!(
        rt(on, "\"ListRooms\""),
        r#"{"RoomList":{"rooms":[],"latest":{"version":"3.6","build":2001,"download":"octoblast.example/indir"}}}"#
    );
}
