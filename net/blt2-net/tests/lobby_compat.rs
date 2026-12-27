//! The lobby JSON stays wire-compatible with today's launcher: this test
//! compiles the launcher's own `launcher/src/protocol.rs` (read-only) and
//! checks both directions of serde round trips, then talks to a real
//! `blt2_net::lobby` TCP server with the launcher's request shapes.

#[allow(dead_code)]
#[path = "../../../launcher/src/protocol.rs"]
mod old;

use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::lobby as new;
use blt2_net::proto::wire::mode;
use std::io::{BufRead, BufReader, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::{Arc, Mutex};

fn old_requests() -> Vec<old::ClientRequest> {
    vec![
        old::ClientRequest::ListRooms,
        old::ClientRequest::CreateRoom {
            room_name: "Oda".into(),
            player_name: "Ali".into(),
            client_ip_override: None,
        },
        old::ClientRequest::JoinRoom {
            room_id: "ODA-001".into(),
            player_name: "Veli".into(),
            client_ip_override: Some("192.168.1.9".into()),
        },
        old::ClientRequest::PollRoom {
            room_id: "ODA-001".into(),
            slot: 1,
        },
        old::ClientRequest::SetReady {
            room_id: "ODA-001".into(),
            slot: 1,
            ready: true,
        },
        old::ClientRequest::SendChat {
            room_id: "ODA-001".into(),
            slot: 1,
            message: "selam".into(),
        },
        old::ClientRequest::StartGame {
            room_id: "ODA-001".into(),
            slot: 0,
        },
        old::ClientRequest::LeaveRoom {
            room_id: "ODA-001".into(),
            slot: 1,
        },
    ]
}

#[test]
fn old_requests_parse_as_new_and_back() {
    for r in old_requests() {
        let j = serde_json::to_string(&r).unwrap();
        let n: new::ClientRequest = serde_json::from_str(&j).unwrap_or_else(|e| panic!("{}: {}", j, e));
        // new -> json -> old (extensions are skipped when absent)
        let j2 = serde_json::to_string(&n).unwrap();
        assert_eq!(j, j2, "byte-identical when no extension is used");
        let _o: old::ClientRequest = serde_json::from_str(&j2).unwrap();
    }
}

#[test]
fn new_responses_parse_in_old_launcher() {
    let player = new::LobbyPlayer {
        slot: 0,
        name: "Ali".into(),
        ip: "192.168.1.5".into(),
        game_udp_port: 26710,
        ready: true,
        is_host: true,
        net_state: Some("connected".into()),
        rtt_ms: Some(12),
    };
    let detail = new::RoomDetail {
        room_id: "ODA-001".into(),
        room_name: "Oda".into(),
        max_players: 8,
        in_game: true,
        players: vec![player],
        chat: vec!["x".into()],
    };
    let resps = vec![
        new::ServerResponse::RoomList {
            rooms: vec![new::RoomSummary {
                room_id: "ODA-001".into(),
                room_name: "Oda".into(),
                host_name: "Ali".into(),
                player_count: 1,
                max_players: 8,
                in_game: false,
                net_proto: Some(2),
                mode: Some("lan".into()),
            }],
        },
        new::ServerResponse::JoinedRoom {
            assigned_slot: 0,
            room: detail.clone(),
            player_token: Some("abcd".into()),
        },
        new::ServerResponse::RoomState {
            room: detail,
            launch: Some(new::LaunchInstruction {
                room_id: "ODA-001".into(),
                assigned_slot: 0,
                player_name: "Ali".into(),
                host_ip: "192.168.1.5".into(),
                host_udp_port: 26710,
                peers_csv: "192.168.1.9:26711".into(),
                net_mode: Some("wm".into()),
                relay_addr: None,
                ticket: Some("b2t1.00.11".into()),
                role: Some("parent".into()),
                host_slot: Some(0),
            }),
        },
        new::ServerResponse::LeftRoom,
        new::ServerResponse::Error { message: "x".into() },
    ];
    for r in resps {
        let j = serde_json::to_string(&r).unwrap();
        let _o: old::ServerResponse = serde_json::from_str(&j).unwrap_or_else(|e| panic!("{}: {}", j, e));
    }
}

/// SEC-2 (3.5, deliberate change): the launcher's JSON shapes, now inside the
/// B2L/3 channel (the JSON layer is what this file pins; the plaintext path
/// is refused, see `plaintext_launcher_gets_the_refusal_it_can_parse`).
fn req(addr: std::net::SocketAddr, r: &old::ClientRequest) -> old::ServerResponse {
    let j = serde_json::to_string(r).unwrap();
    let line = blt2_net::lobby_chan::line_roundtrip(addr, j.as_bytes(), std::time::Duration::from_secs(5)).expect("answer");
    serde_json::from_str(line.trim()).unwrap_or_else(|e| panic!("{}: {}", line, e))
}

fn spawn(m: u8) -> std::net::SocketAddr {
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lobby = Arc::new(Mutex::new(Lobby::new(LobbyConfig::new(m, "127.0.0.1".into()), None)));
    let chan = lobby::channel_for(&lobby);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lobby, chan));
    addr
}

/// The plaintext line as a 3.1 app (or the launcher) sends it, without the channel.
fn plain(addr: std::net::SocketAddr, r: &old::ClientRequest) -> old::ServerResponse {
    let mut s = TcpStream::connect(addr).unwrap();
    let mut j = serde_json::to_string(r).unwrap();
    j.push('\n');
    s.write_all(j.as_bytes()).unwrap();
    let mut line = String::new();
    BufReader::new(&s).read_line(&mut line).unwrap();
    serde_json::from_str(line.trim()).unwrap_or_else(|e| panic!("{}: {}", line, e))
}

/// SEC-2 (ruling 166 s47): a plaintext client gets no service at all: its
/// room list is one sentinel room with another net_proto (a 3.1 app draws it
/// with "Farkli surum"), every other request one Error, and nothing is
/// created on the server.
#[test]
fn plaintext_launcher_gets_the_refusal_it_can_parse() {
    for m in [mode::LAN, mode::DEDICATED] {
        let addr = spawn(m);
        match plain(addr, &old::ClientRequest::ListRooms) {
            old::ServerResponse::RoomList { rooms } => {
                assert_eq!(rooms.len(), 1);
                assert_eq!(rooms[0].room_id, blt2_net::lobby_chan::LEGACY_ROOM_ID);
                assert_eq!(rooms[0].room_name, blt2_net::lobby_chan::LEGACY_ROOM_NAME);
                assert_eq!(rooms[0].player_count, 0);
            }
            o => panic!("{:?}", o),
        }
        let create = old::ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None };
        match plain(addr, &create) {
            old::ServerResponse::Error { message } => assert_eq!(message, blt2_net::lobby_chan::LEGACY_ERROR),
            o => panic!("{:?}", o),
        }
        // nothing was created
        match req(addr, &old::ClientRequest::ListRooms) {
            old::ServerResponse::RoomList { rooms } => assert!(rooms.is_empty(), "{:?}", rooms),
            o => panic!("{:?}", o),
        }
    }
}

#[test]
fn old_launcher_flow_against_new_lobby_server() {
    let addr = spawn(mode::LAN);
    let rid = match req(
        addr,
        &old::ClientRequest::CreateRoom {
            room_name: "Oda".into(),
            player_name: "Ali".into(),
            client_ip_override: None,
        },
    ) {
        old::ServerResponse::JoinedRoom { room, assigned_slot, .. } => {
            assert_eq!(assigned_slot, 0);
            room.room_id
        }
        o => panic!("{:?}", o),
    };
    match req(
        addr,
        &old::ClientRequest::JoinRoom {
            room_id: rid.clone(),
            player_name: "Veli".into(),
            client_ip_override: None,
        },
    ) {
        old::ServerResponse::JoinedRoom { assigned_slot, .. } => assert_eq!(assigned_slot, 1),
        o => panic!("{:?}", o),
    }
    // SEC1-06 (3.5, deliberate change): the pre-token launcher (it sends no player_token) can still
    // list, create and join, but a slot request without a token is refused in LAN mode too (any
    // device on the Wi-Fi could otherwise read every ticket, kick players or start the match);
    // no shipped app is such a launcher (every 3.1 app sends its token, app20/app/lobby_client.cpp).
    match req(addr, &old::ClientRequest::StartGame { room_id: rid.clone(), slot: 0 }) {
        old::ServerResponse::Error { message } => assert!(message.contains("Yetkisiz"), "{}", message),
        o => panic!("{:?}", o),
    }
    match req(addr, &old::ClientRequest::PollRoom { room_id: rid.clone(), slot: 1 }) {
        old::ServerResponse::Error { message } => assert!(message.contains("Yetkisiz"), "{}", message),
        o => panic!("{:?}", o),
    }
    // oversized request line is refused, server keeps serving (SEC-2: inside the channel the
    // frame is too large for a request line: ERR TOO_LARGE instead of a JSON error)
    let big = vec![b'x'; 10_000];
    let line = blt2_net::lobby_chan::line_roundtrip(addr, &big, std::time::Duration::from_secs(5)).unwrap_or_default();
    assert_eq!(line, format!("ERR {}", blt2_net::lobby_chan::E_TOO_LARGE));
    match req(addr, &old::ClientRequest::ListRooms) {
        old::ServerResponse::RoomList { rooms } => assert_eq!(rooms.len(), 1),
        o => panic!("{:?}", o),
    }
}

/// V3-HOSTMIG F2: the extension fields (caps, features hostmig, match,
/// rehome_of, Error.code) parse in today's launcher (ignored), and a request
/// with caps / rehome_of parses as the old request.
#[test]
fn hostmig_extensions_parse_in_old_launcher() {
    let caps = new::SeatCaps { parent: true, lan_server: true, lan_port: Some(26790), hostmig: true };
    let p = new::LobbyPlayerExt {
        p: new::LobbyPlayer {
            slot: 0,
            name: "Ali".into(),
            ip: "192.168.1.5".into(),
            game_udp_port: 26710,
            ready: true,
            is_host: true,
            net_state: None,
            rtt_ms: None,
        },
        owner_slot: None,
        caps: Some(caps.clone()),
        aid: None,
        slow: None, gone_why: None,
    };
    let resps = vec![
        new::ServerResponseExt::RoomList { latest: None,
            rooms: vec![new::RoomSummaryExt {
                s: new::RoomSummary {
                    room_id: "ODA-002".into(),
                    room_name: "Oda".into(),
                    host_name: "Ali".into(),
                    player_count: 1,
                    max_players: 8,
                    in_game: false,
                    net_proto: Some(2),
                    mode: Some("lan".into()),
                },
                features: Some(vec!["party".into(), "hostmig".into()]),
                rehome_of: Some("ODA-001@192.168.1.5:26790".into()),
                l_max: None, watch: None, spectators: None, spectators_max: None, match_age_s: None, com_seats: None, free_seats: None, private: None,
            }], cast_rooms: None,
        },
        new::ServerResponseExt::RoomState {
            room: new::RoomDetailExt {
                room_id: "ODA-002".into(),
                room_name: "Oda".into(),
                max_players: 8,
                in_game: true,
                players: vec![p],
                chat: vec![],
                match_: Some(new::MatchInfo { parent_slot: 0, host_statue: true, parent_lost: false }),
                lcap: None,
                bets: None, spectators: None, spectator_count: None, departed: None, takers: None,
                voice_key: None,
                join_code: None,
                owner_ops: None,
                stats: None, cast_ok: None, cast: None, left_out: None,
            },
            launch: None,
        },
        new::ServerResponseExt::Error { message: "x".into(), code: Some("ROOM_MOVED".into()) },
    ];
    for r in resps {
        let j = serde_json::to_string(&r).unwrap();
        let _o: old::ServerResponse = serde_json::from_str(&j).unwrap_or_else(|e| panic!("{}: {}", j, e));
        let back: new::ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(back, r);
    }
    let req = new::ClientRequest::JoinRoom {
        room_id: "ODA-002".into(),
        player_name: "Veli".into(),
        client_ip_override: None,
        client_build: None,
        net_proto: Some(2),
    };
    let line = new::request_line(&req, &new::RequestExt { caps: Some(caps), rehome_of: None, ..Default::default() });
    let _o: old::ClientRequest = serde_json::from_str(&line).unwrap();
}

/// V3-HOSTMIG F2, stage 3 commit 1: the byte-for-byte lines shared with the C++ app
/// (`app20/tests/app_tests/test_lobby_compat.cpp` re-emits every one of them through `app20/app/lobby_proto.cpp`).
/// Each line of `tests/golden/lobby_hostmig.txt` is what serde (`request_line` for requests, `ServerResponseExt` for
/// responses) writes for the value built here, in file order; every line also reads back to the same value.
/// `BLT2_GOLDEN_REGEN=1` rewrites the file (only after an intended change; then update the C++ copy too).
#[test]
fn hostmig_golden_lines_for_the_cpp_app() {
    let caps = |parent: bool, lan: bool, port: Option<u16>| new::SeatCaps { parent, lan_server: lan, lan_port: port, hostmig: true };
    let player = |slot: u8, name: &str, host: bool, caps: Option<new::SeatCaps>, owner: Option<u8>| new::LobbyPlayerExt {
        p: new::LobbyPlayer {
            slot,
            name: name.into(),
            ip: "192.168.1.5".into(),
            game_udp_port: 26710 + slot as u16,
            ready: host,
            is_host: host,
            net_state: if slot == 2 { Some("gone".into()) } else { Some("connected".into()) },
            rtt_ms: Some(12),
        },
        owner_slot: owner,
        caps,
        aid: None,
        slow: None, gone_why: None,
    };
    let detail = |in_game: bool, m: Option<new::MatchInfo>| new::RoomDetailExt {
        room_id: "ODA-001".into(),
        room_name: "Ali'nin odası".into(),
        max_players: 8,
        in_game,
        players: vec![
            player(0, "Ali", false, Some(caps(true, true, Some(26790))), None),
            player(1, "Veli", true, Some(caps(true, true, Some(28721))), None),
            player(2, "Ayşe", false, Some(new::SeatCaps { parent: false, lan_server: false, lan_port: None, hostmig: true }), None),
            player(3, "Can", false, None, Some(1)),
            player(4, "Eski", false, None, None),
        ],
        chat: vec!["[Sistem] Ali koptu; mac suruyor.".into(), "[Sistem] Oda sahibi artik Veli.".into()],
        match_: m,
        lcap: None,
        bets: None, spectators: None, spectator_count: None, departed: None, takers: None,
        voice_key: None,
        join_code: None,
        owner_ops: None,
        stats: None, cast_ok: None, cast: None, left_out: None,
    };
    let launch = new::LaunchInstructionExt {
        l: new::LaunchInstruction {
            room_id: "ODA-001".into(),
            assigned_slot: 1,
            player_name: "Veli".into(),
            host_ip: "192.168.1.5".into(),
            host_udp_port: 26710,
            peers_csv: "192.168.1.5:26710".into(),
            net_mode: Some("wm".into()),
            relay_addr: None,
            ticket: Some("b2t1.x.y".into()),
            role: Some("child".into()),
            host_slot: Some(0),
        },
        party: Some(vec![new::PartySlot { slot: 3, name: "Can".into() }]),
        rejoin: None,
    };
    let create = new::ClientRequest::CreateRoom {
        room_name: "Oda".into(),
        player_name: "Ali".into(),
        client_ip_override: Some("192.168.1.5".into()),
        client_build: Some("u3-app-3.0".into()),
        net_proto: Some(2),
    };
    let rehome = new::ClientRequest::CreateRoom {
        room_name: "Ali'nin odası".into(),
        player_name: "Veli".into(),
        client_ip_override: Some("192.168.1.7".into()),
        client_build: Some("u3-app-3.0".into()),
        net_proto: Some(2),
    };
    let join = new::ClientRequest::JoinRoom {
        room_id: "ODA-001".into(),
        player_name: "Ayşe".into(),
        client_ip_override: Some("192.168.1.9".into()),
        client_build: Some("u3-app-3.0".into()),
        net_proto: Some(2),
    };
    let reqs: Vec<(new::ClientRequest, new::RequestExt)> = vec![
        (create.clone(), new::RequestExt { caps: Some(caps(true, true, Some(26790))), rehome_of: None, ..Default::default() }),
        (rehome, new::RequestExt { caps: Some(caps(true, true, Some(28721))), rehome_of: Some("ODA-001@192.168.1.5:26790".into()), ..Default::default() }),
        (join.clone(), new::RequestExt { caps: Some(new::SeatCaps { parent: false, lan_server: false, lan_port: None, hostmig: true }), rehome_of: None, ..Default::default() }),
        (join, new::RequestExt { caps: Some(new::SeatCaps { parent: true, lan_server: true, lan_port: None, hostmig: false }), rehome_of: None, ..Default::default() }),
        (create, new::RequestExt { caps: None, rehome_of: Some("ODA-002@127.0.0.1:28720".into()), ..Default::default() }),
    ];
    let summary = |id: &str, f: Option<Vec<&str>>, r: Option<&str>| new::RoomSummaryExt {
        s: new::RoomSummary {
            room_id: id.into(),
            room_name: "Ali'nin odası".into(),
            host_name: "Veli".into(),
            player_count: 3,
            max_players: 8,
            in_game: false,
            net_proto: Some(2),
            mode: Some("lan".into()),
        },
        features: f.map(|v| v.into_iter().map(String::from).collect()),
        rehome_of: r.map(String::from),
        l_max: None, watch: None, spectators: None, spectators_max: None, match_age_s: None, com_seats: None, free_seats: None, private: None,
    };
    let resps: Vec<new::ServerResponseExt> = vec![
        new::ServerResponseExt::RoomList { latest: None,
            rooms: vec![
                summary("ODA-002", Some(vec!["party", "hostmig"]), Some("ODA-001@192.168.1.5:26790")),
                summary("ODA-003", Some(vec!["party", "hostmig"]), None),
                summary("ODA-004", Some(vec!["party"]), None),
            ], cast_rooms: None,
        },
        new::ServerResponseExt::JoinedRoom { assigned_slot: 2, room: detail(false, None), player_token: Some("abcd".into()) },
        new::ServerResponseExt::RoomState {
            room: detail(true, Some(new::MatchInfo { parent_slot: 0, host_statue: false, parent_lost: false })),
            launch: Some(launch.clone()),
        },
        new::ServerResponseExt::RoomState {
            room: detail(true, Some(new::MatchInfo { parent_slot: 0, host_statue: true, parent_lost: false })),
            launch: Some(launch),
        },
        new::ServerResponseExt::RoomState {
            room: detail(true, Some(new::MatchInfo { parent_slot: 0, host_statue: false, parent_lost: true })),
            launch: None,
        },
        new::ServerResponseExt::Error { message: "Oda tasindi: sunucu bir sure durdu.".into(), code: Some("ROOM_MOVED".into()) },
        new::ServerResponseExt::Error { message: "Oda bulunamadi.".into(), code: None },
    ];
    let mut lines = Vec::new();
    for (r, ext) in &reqs {
        let line = new::request_line(r, ext);
        // reads back: the old request plus the same extension fields
        let back: new::ClientRequest = serde_json::from_str(&line).unwrap();
        assert_eq!(&back, r);
        assert_eq!(&new::request_ext(&line), ext);
        lines.push(format!("REQ {}", line));
    }
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: new::ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_hostmig.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    for (i, (a, b)) in have.lines().zip(text.lines()).enumerate() {
        assert_eq!(a, b, "line {} of {}", i + 1, path.display());
    }
    assert_eq!(have, text, "{}", path.display());
}
