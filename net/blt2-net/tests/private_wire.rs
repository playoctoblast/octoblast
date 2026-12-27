//! 3.5 SEC-8 (docs/v35/SEC-8.md): the wire of private rooms and the host kick, as the C++ app reads and writes it.
//! `tests/golden/lobby_private.txt` is shared with app20/tests/app_tests/test_sec8.cpp (every line parsed and re-emitted byte for byte) and is
//! a seed of the lobby fuzz targets (lobby_json, the Rust decoders test). Additive fields only: an older reader ignores them, a public room's
//! line is byte-identical to a server before SEC-8.

use blt2_net::proto::lobby::*;

fn plain_room(players: Vec<LobbyPlayerExt>, departed: Option<Vec<Departed>>, join_code: Option<&str>) -> RoomDetailExt {
    RoomDetailExt {
        room_id: "ODA-007".into(),
        room_name: "Cuma Aksami".into(),
        max_players: 8,
        in_game: false,
        players,
        chat: vec!["[Sistem] Veli oda sahibi tarafindan cikarildi.".into()],
        match_: None,
        lcap: None,
        bets: None,
        spectators: None,
        spectator_count: None,
        departed,
        takers: None,
        voice_key: None,
        join_code: join_code.map(|c| c.to_string()),
        owner_ops: None,
        stats: None, cast_ok: None, cast: None, left_out: None,
    }
}

fn player(slot: u8, name: &str, host: bool) -> LobbyPlayerExt {
    LobbyPlayer { slot, name: name.into(), ip: String::new(), game_udp_port: 26710 + slot as u16, ready: slot == 0, is_host: host, net_state: None, rtt_ms: None }.into()
}

fn summary(id: &str, name: &str, host: &str, private: bool) -> RoomSummaryExt {
    RoomSummaryExt {
        s: RoomSummary { room_id: id.into(), room_name: name.into(), host_name: host.into(), player_count: 2, max_players: 8, in_game: false, net_proto: Some(2), mode: Some("lan".into()) },
        features: None,
        rehome_of: None,
        l_max: None,
        watch: None,
        spectators: None,
        spectators_max: None,
        match_age_s: None,
        com_seats: None,
        free_seats: None,
        private: private.then_some(true),
    }
}

#[test]
fn private_lines_for_the_cpp_app() {
    let create = ClientRequest::CreateRoom { room_name: "Gizli Cuma".into(), player_name: "Ali".into(), client_ip_override: None, client_build: Some("u3-app-3.5".into()), net_proto: Some(2) };
    let join = ClientRequest::JoinRoom { room_id: "ODA-007".into(), player_name: "Bea".into(), client_ip_override: None, client_build: Some("u3-app-3.5".into()), net_proto: Some(2) };
    let spect = ClientRequest::SpectateRoom { room_id: "ODA-007".into(), player_name: "Izle".into(), client_build: None, net_proto: None, watch: "ab".repeat(32), mode: "now".into() };
    let kick = ClientRequest::KickPlayer { room_id: "ODA-007".into(), slot: 0, player_token: Some("0123456789abcdef0123456789abcdef".into()), target: 3 };
    let reqs = vec![
        request_line(&create, &RequestExt { private: true, ..Default::default() }),
        request_line(&create, &RequestExt::default()),
        request_line(&join, &RequestExt { code: Some("K7QM3X".into()), ..Default::default() }),
        request_line(&join, &RequestExt::default()),
        request_line(&spect, &RequestExt { code: Some("K7QM3X".into()), ..Default::default() }),
        serde_json::to_string(&kick).unwrap(),
    ];
    let host_state = ServerResponseExt::RoomState {
        room: plain_room(vec![player(0, "Ali", true), player(2, "Can", false)], Some(vec![Departed { n: 1, name: "Veli".into(), why: "kicked".into() }]), Some("K7QM3X")),
        launch: None,
    };
    let resps = vec![
        // the creator's answer: the code (after voice_key's place)
        ServerResponseExt::JoinedRoom { assigned_slot: 0, room: plain_room(vec![player(0, "Ali", true)], None, Some("K7QM3X")), player_token: Some("abcd".into()) },
        // a guest's answer: no code
        ServerResponseExt::JoinedRoom { assigned_slot: 1, room: plain_room(vec![player(0, "Ali", true), player(1, "Bea", false)], None, None), player_token: Some("ef01".into()) },
        // the list: a private room's name and host are hidden, a public room's line is as before
        ServerResponseExt::RoomList { latest: None, rooms: vec![summary("ODA-007", PRIVATE_ROOM_NAME, "", true), summary("ODA-008", "Acik Oda", "Ayse", false)], cast_rooms: None, },
        host_state,
        ServerResponseExt::Error { message: "Oda kodu gerekli ya da yanlis.".into(), code: Some(ROOM_CODE.into()) },
        ServerResponseExt::Error { message: "Cok fazla yanlis kod; biraz bekleyip tekrar dene.".into(), code: Some(ROOM_CODE_RATE.into()) },
        ServerResponseExt::Error { message: "Oda sahibi seni odadan cikardi.".into(), code: Some(KICKED.into()) },
    ];
    let mut lines = Vec::new();
    for r in &reqs {
        let back: ClientRequest = serde_json::from_str(r).unwrap();
        // the reader of the extension fields sees them again
        let ext = request_ext(r);
        assert_eq!(&request_line(&back, &ext), r, "{r}");
        lines.push(format!("REQ {}", r));
    }
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        // the plain (pre-SEC-8) types still read it: serde ignores the fields it does not know
        let _: ServerResponse = serde_json::from_str(&j).unwrap();
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_private.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}

#[test]
fn old_readers_ignore_the_new_fields_and_old_lines_are_unchanged() {
    // a 3.1-style request line (no extension) is exactly what request_line writes for it
    let join = ClientRequest::JoinRoom { room_id: "ODA-1".into(), player_name: "A".into(), client_ip_override: None, client_build: None, net_proto: None };
    assert_eq!(request_line(&join, &RequestExt::default()), serde_json::to_string(&join).unwrap());
    // the plain summary reads a private room's line (it has `private`) and drops the field
    let j = serde_json::to_string(&summary("ODA-007", PRIVATE_ROOM_NAME, "", true)).unwrap();
    assert!(j.ends_with(r#","private":true}"#), "{j}");
    let plain: RoomSummary = serde_json::from_str(&j).unwrap();
    assert_eq!(plain.room_name, PRIVATE_ROOM_NAME);
    // a public room's line has no `private` at all
    assert!(!serde_json::to_string(&summary("ODA-008", "Acik", "A", false)).unwrap().contains("private"));
    // the join code is not in a public room's detail
    assert!(!serde_json::to_string(&plain_room(vec![], None, None)).unwrap().contains("join_code"));
    // a launcher before SEC-8 that sends `private` as something else, or a code of the wrong type, is read as absent
    assert!(!request_ext(r#"{"CreateRoom":{"room_name":"a","player_name":"b","client_ip_override":null,"private":1}}"#).private);
    assert_eq!(request_ext(r#"{"JoinRoom":{"room_id":"a","player_name":"b","client_ip_override":null,"code":5}}"#).code, None);
}
