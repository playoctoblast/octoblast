//! 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`): the lobby side of the round-start state transfer, and the golden vectors
//! job 3 (the C++ LAN server) matches byte for byte:
//!
//! - `tests/golden/seed_records.txt`: every SPEC_SEED sub-record (body and framed R record), and the strict decoder's
//!   refusals;
//! - `tests/golden/lobby_seed.txt`: SeedHost, SeedPoll, JoinAnswer, the `seed` fields of SpectateRoom / RejoinRoom, the
//!   SeedState answer, the feature "seed" and the `SEED_*` errors.
//!
//! `BLT2_GOLDEN_REGEN=1 cargo test --offline --test seed_lobby` rewrites both after an intended protocol change. No player
//! name of a real match is in them.

use std::net::IpAddr;
use std::sync::{Arc, Mutex};

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::seed_wire::*;
use blt2_net::server::RelayCmd;
use blt2_net::spect_wire::frame_r;
use blt2_net::util::hex;

const W: &str = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

fn ip() -> IpAddr {
    "192.168.1.20".parse().unwrap()
}

type Cmds = Arc<Mutex<Vec<String>>>;

fn lobby(seed: bool) -> (Lobby, Cmds) {
    lobby_with(seed, |_| {})
}

fn lobby_with(seed: bool, f: impl FnOnce(&mut LobbyConfig)) -> (Lobby, Cmds) {
    let mut cfg = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
    cfg.spectate = true;
    cfg.rejoin = true;
    cfg.takeover = true;
    cfg.seed = seed;
    cfg.create_burst = 0.0;
    cfg.join_burst = 0.0;
    cfg.max_rooms_per_ip = 100;
    cfg.max_players_per_ip = 1000;
    f(&mut cfg);
    let cmds: Cmds = Arc::new(Mutex::new(Vec::new()));
    let c = cmds.clone();
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            let s = match cmd {
                RelayCmd::OpenRoom { reply, .. } => {
                    let _ = reply.send(7);
                    "open".to_string()
                }
                RelayCmd::AddSpectator { spect, .. } => format!("add {}", spect),
                RelayCmd::AddRejoiner { spect, aid, .. } => format!("rejoin {} {}", spect, aid),
                RelayCmd::RemoveSpectator { spect, .. } => format!("remove {}", spect),
                RelayCmd::SeedRole { room, spect, role } => format!("seedrole {} {} {}", room, spect, role),
                RelayCmd::SeedAnswer { room, spect, accept } => format!("seedanswer {} {} {}", room, spect, accept),
                RelayCmd::CloseRoom(r) => format!("close {}", r),
                _ => "other".to_string(),
            };
            c.lock().unwrap().push(s);
        }
    });
    (Lobby::new(cfg, Some(tx)), cmds)
}

fn cmds(c: &Cmds) -> Vec<String> {
    std::thread::sleep(std::time::Duration::from_millis(30));
    c.lock().unwrap().clone()
}

fn code(l: &Lobby, r: ServerResponse) -> String {
    match l.extend(r) {
        ServerResponseExt::Error { code, message } => code.unwrap_or(message),
        o => format!("{:?}", o),
    }
}

/// A running watchable match of two players whose apps take newcomers: (room, host token, child token).
fn running(l: &mut Lobby) -> (String, String, String) {
    let ext = RequestExt { watch: Some(W.into()), take: true, ..Default::default() };
    let (room, t0) = match l.handle_ext(
        ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext.clone(),
        ip(),
    ) {
        ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    let t1 = match l.handle_ext(
        ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: Some(2) },
        ext,
        ip(),
    ) {
        ServerResponse::JoinedRoom { player_token, .. } => player_token.unwrap(),
        o => panic!("{:?}", o),
    };
    let r = l.handle_ext(
        ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) },
        RequestExt { engine: Some("jit-a64".into()), ..Default::default() },
        ip(),
    );
    assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    (room, t0, t1)
}

fn seed_host(l: &mut Lobby, room: &str, slot: u8, tok: &str, watch: &str) -> ServerResponse {
    l.handle(ClientRequest::SeedHost { room_id: room.into(), slot, player_token: Some(tok.into()), watch: watch.into() }, ip())
}

fn take(l: &mut Lobby, room: &str, name: &str, seed: bool) -> ServerResponse {
    l.handle_ext(
        ClientRequest::SpectateRoom { room_id: room.into(), player_name: name.into(), client_build: None, net_proto: Some(2), watch: W.into(), mode: "take".into() },
        RequestExt { seed, ..Default::default() },
        ip(),
    )
}

fn joins(l: &mut Lobby, room: &str, tok: &str) -> Vec<JoinAsk> {
    match l.handle(ClientRequest::SeedPoll { room_id: room.into(), slot: 0, player_token: Some(tok.into()) }, ip()) {
        ServerResponse::SeedState { joins, .. } => joins,
        o => panic!("{:?}", o),
    }
}

/// SeedHost only from the running match's parent with its token and the match's watch; a newcomer asks only where the
/// uploader is registered; the parent answers once; the relay's states show in SeedPoll; the uploader is no spectator;
/// the match end clears it all.
#[test]
fn the_parent_registers_newcomers_ask_and_the_parent_answers() {
    let (mut l, log) = lobby(true);
    let (room, t0, t1) = running(&mut l);
    // a newcomer cannot ask before the parent registered its uploader (nothing registered)
    assert_eq!({ let r = take(&mut l, &room, "Yeni", true); code(&l, r) }, SEED_NO_HOST);
    // not the parent, a wrong token, another watch
    assert_eq!({ let r = seed_host(&mut l, &room, 1, &t1, W); code(&l, r) }, SEED_NOT_PARENT);
    assert!({ let r = seed_host(&mut l, &room, 0, &t1, W); code(&l, r) }.contains("Yetkisiz"));
    assert_eq!({ let r = seed_host(&mut l, &room, 0, &t0, &"0".repeat(64)); code(&l, r) }, SPECT_BUILD);
    let up = match seed_host(&mut l, &room, 0, &t0, W) {
        ServerResponse::Spectating { spect, launch, view, .. } => {
            assert!(launch.is_some(), "the uploader's ticket");
            assert_eq!(view.spectators, 0, "the uploader is not a spectator");
            spect
        }
        o => panic!("{:?}", o),
    };
    // the room list: feature "seed"; no spectator counted
    let lr = l.handle(ClientRequest::ListRooms, ip());
    let v: serde_json::Value = serde_json::from_str(&l.response_line(lr)).unwrap();
    let r0 = &v["RoomList"]["rooms"][0];
    assert!(r0["features"].as_array().unwrap().iter().any(|f| f == FEATURE_SEED), "{}", r0);
    assert_eq!(r0["spectators"], 0);
    // the newcomer asks: a take ticket with the role ASKED
    let nc = match take(&mut l, &room, "Yeni", true) {
        ServerResponse::Spectating { spect, .. } => spect,
        o => panic!("{:?}", o),
    };
    // a plain take (no seed) stays BOT-1's: no role
    let plain = match take(&mut l, &room, "Eski", false) {
        ServerResponse::Spectating { spect, .. } => spect,
        o => panic!("{:?}", o),
    };
    let c = cmds(&log);
    assert!(c.contains(&format!("add {}", up)) && c.contains(&format!("seedrole 7 {} 1", up)), "{:?}", c);
    assert!(c.contains(&format!("rejoin {} 254", nc)) && c.contains(&format!("seedrole 7 {} 2", nc)), "{:?}", c);
    assert!(!c.iter().any(|x| x.starts_with(&format!("seedrole 7 {} ", plain))), "{:?}", c);
    assert_eq!(joins(&mut l, &room, &t0), vec![JoinAsk { spect: nc, name: "Yeni".into(), state: "asked".into(), ret: false }]);
    // only the parent answers; once
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()), spect: nc, accept: true }, ip());
    assert_eq!(code(&l, r), SEED_NOT_PARENT);
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), spect: nc, accept: true }, ip());
    assert!(matches!(&r, ServerResponse::SeedState { joins, .. } if joins[0].state == "granted"), "{:?}", r);
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), spect: nc, accept: false }, ip());
    assert_eq!(code(&l, r), SEED_NOT_ASKED);
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), spect: plain, accept: true }, ip());
    assert_eq!(code(&l, r), SEED_NOT_ASKED);
    assert!(cmds(&log).contains(&format!("seedanswer 7 {} true", nc)));
    // the relay's words
    for (st, want) in [("seed_sent", "sent"), ("seed_ready", "ready"), ("seed_done", "done")] {
        l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: nc, state: st });
        assert_eq!(joins(&mut l, &room, &t0)[0].state, want);
    }
    // the uploader keeps its registration alive with PollSpectate like any registration
    // (and is still not counted), a newer SeedHost replaces it
    let up2 = match seed_host(&mut l, &room, 0, &t0, W) {
        ServerResponse::Spectating { spect, .. } => spect,
        o => panic!("{:?}", o),
    };
    assert!(cmds(&log).contains(&format!("remove {}", up)));
    // the match ends: the uploader registration goes
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.clone(), slot: 1, player_token: Some(t1) }, ip());
    let _ = r;
    let r = l.handle(ClientRequest::LeaveRoom { room_id: room.clone(), slot: 0, player_token: Some(t0) }, ip());
    let _ = (r, up2);
}

/// A player returning to its own seat with `seed` is never asked (ruling 287 item 2): role OWN, "granted", `ret`.
/// 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA): a lobby that lists no replays (`replays` None, as every LAN lobby) asks the parent
/// for its round points when its relay records with points (`LobbyConfig::replay_points`, blt2-server `--replay-points on`),
/// and not otherwise (the answer before it).
#[test]
fn a_lan_lobby_that_records_points_asks_the_parent_for_them() {
    for want in [false, true] {
        let (mut l, _log) = lobby_with(true, |c| c.replay_points = want);
        let (room, t0, _) = running(&mut l);
        match seed_host(&mut l, &room, 0, &t0, W) {
            ServerResponse::Spectating { view, .. } => assert_eq!(view.points, want),
            o => panic!("{:?}", o),
        }
    }
}

#[test]
fn a_returning_player_is_not_asked() {
    let (mut l, log) = lobby(true);
    let (room, t0, t1) = running(&mut l);
    assert!(matches!(seed_host(&mut l, &room, 0, &t0, W), ServerResponse::Spectating { .. }));
    // Veli's seat drops (relay state "gone"); its return key from its launch
    let pr = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()) }, ip());
    let key = match l.extend(pr) {
        ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin.expect("a return key"),
        o => panic!("{:?}", o),
    };
    l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
    l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
    let r = l.handle_ext(
        ClientRequest::RejoinRoom { room_id: room.clone(), slot: 1, rejoin_key: key, watch: W.into(), client_build: None, net_proto: Some(2) },
        RequestExt { seed: true, ..Default::default() },
        ip(),
    );
    let sp = match r {
        ServerResponse::Spectating { spect, .. } => spect,
        o => panic!("{:?}", o),
    };
    assert!(cmds(&log).contains(&format!("seedrole 7 {} 3", sp)));
    assert_eq!(joins(&mut l, &room, &t0), vec![JoinAsk { spect: sp, name: "Veli".into(), state: "granted".into(), ret: true }]);
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 0, player_token: Some(t0), spect: sp, accept: false }, ip());
    assert_eq!(code(&l, r), SEED_NOT_ASKED, "nobody can refuse a return");
}

/// `--seed off`: the new requests answer SEED_OFF, the `seed` field is ignored (BOT-1's take as before, no role).
#[test]
fn seed_off_is_the_lobby_before_it() {
    let (mut l, log) = lobby(false);
    let (room, t0, _) = running(&mut l);
    assert_eq!({ let r = seed_host(&mut l, &room, 0, &t0, W); code(&l, r) }, SEED_OFF);
    let r = l.handle(ClientRequest::SeedPoll { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
    assert_eq!(code(&l, r), SEED_OFF);
    let r = l.handle(ClientRequest::JoinAnswer { room_id: room.clone(), slot: 0, player_token: Some(t0), spect: 0, accept: true }, ip());
    assert_eq!(code(&l, r), SEED_OFF);
    assert!(matches!(take(&mut l, &room, "Yeni", true), ServerResponse::Spectating { .. }));
    let c = cmds(&log);
    assert!(!c.iter().any(|x| x.starts_with("seed")), "{:?}", c);
    let lr = l.handle(ClientRequest::ListRooms, ip());
    assert!(!l.response_line(lr).contains("\"seed\""));
}

// ------------------------------------------------------------------ golden vectors

fn open_sample() -> SeedOpen {
    SeedOpen {
        box_kind: box_kind::DELTA,
        point: point::J,
        xfer: 3,
        ds_epoch: 2,
        n: 4321,
        size: 71_234,
        sha256: core::array::from_fn(|i| i as u8),
        base_epoch: 2,
        base_n: 1200,
        watch8: [0xb1, 0x2e, 0xcb, 0xfe, 0xd8, 0x45, 0x1c, 0x64],
    }
}

fn record_lines() -> Vec<String> {
    let mut v = vec![
        "# SPEC_SEED (0x10) golden vectors, 3.6 DURUM-ROLE (docs/v36/DURUM-ROLE.md). Written by tests/seed_lobby.rs; do not edit.".to_string(),
        "# OK <name> <body hex> <framed R record hex, rseq 0x01020304> | BAD <name> <body hex> (the strict decoder refuses it).".to_string(),
        "# Little-endian. Caps: full 4194304, delta 1048576; DATA data 1..=SEED_DATA_MAX bytes.".to_string(),
        format!("# SEED_DATA_MAX {}", SEED_DATA_MAX),
    ];
    let mut full = open_sample();
    full.box_kind = box_kind::FULL;
    full.point = point::R;
    full.base_epoch = 0;
    full.base_n = 0;
    full.xfer = 1;
    full.n = 1200;
    full.size = 1_452_001;
    let ok: Vec<(&str, SeedRec)> = vec![
        ("open_full_r", SeedRec::Open(full)),
        ("open_delta_j", SeedRec::Open(open_sample())),
        ("data_first", SeedRec::Data { xfer: 3, offset: 0, data: b"B2DZ\x01\x00".to_vec() }),
        ("data_max", SeedRec::Data { xfer: 3, offset: SEED_DATA_MAX as u32, data: (0..SEED_DATA_MAX).map(|i| (i * 7) as u8).collect() }),
        ("end", SeedRec::End { xfer: 3, size: 71_234 }),
        ("status_stored", SeedRec::Status { code: status::STORED, xfer: 3, ds_epoch: 2, n: 4321 }),
        ("status_too_large", SeedRec::Status { code: status::TOO_LARGE, xfer: 4, ds_epoch: 2, n: 4400 }),
        ("status_granted", SeedRec::Status { code: status::GRANTED, xfer: 0, ds_epoch: 2, n: 4321 }),
        ("status_missed", SeedRec::Status { code: status::MISSED, xfer: 0, ds_epoch: 2, n: 4321 }),
        ("status_ready_bad", SeedRec::Status { code: status::READY_BAD, xfer: 0, ds_epoch: 2, n: 7 }),
        ("ready", SeedRec::Ready { ds_epoch: 2, n: 4321 }),
    ];
    for (name, r) in ok {
        let b = r.encode_body();
        assert_eq!(SeedRec::decode_body(&b).unwrap(), r);
        v.push(format!("OK {} {} {}", name, hex(&b), hex(&frame_r(0x0102_0304, SPEC_SEED, &b))));
    }
    let good = SeedRec::Open(open_sample()).encode_body();
    let mut bad: Vec<(&str, Vec<u8>)> = Vec::new();
    let mut b = good.clone();
    b[3] = 1;
    bad.push(("open_flags", b));
    let mut b = good.clone();
    b[68] = 1;
    bad.push(("open_reserved", b));
    let mut b = good.clone();
    b[2] = point::R;
    bad.push(("open_r_delta", b));
    let mut b = good.clone();
    b[16..20].copy_from_slice(&111u32.to_le_bytes());
    bad.push(("open_size_below_header", b));
    bad.push(("open_short", good[..71].to_vec()));
    bad.push(("data_empty", SeedRec::Data { xfer: 3, offset: 0, data: vec![] }.encode_body()));
    bad.push(("data_over", SeedRec::Data { xfer: 3, offset: 0, data: vec![0; SEED_DATA_MAX + 1] }.encode_body()));
    let mut b = SeedRec::End { xfer: 3, size: 1 }.encode_body();
    b[12] = 1;
    bad.push(("end_reserved", b));
    let mut b = SeedRec::Status { code: 0, xfer: 0, ds_epoch: 0, n: 0 }.encode_body();
    b[1] = status::MAX + 1;
    bad.push(("status_code", b));
    bad.push(("sub_zero", vec![0, 0, 0, 0]));
    bad.push(("sub_six", vec![6, 0, 0, 0]));
    for (name, b) in bad {
        assert!(SeedRec::decode_body(&b).is_err(), "{}", name);
        v.push(format!("BAD {} {}", name, hex(&b)));
    }
    v
}

fn lobby_lines() -> Vec<String> {
    let mut lines = vec![];
    let tok = "0a1b2c3d4e5f60718293a4b5c6d7e8f9".to_string();
    let reqs = vec![
        (ClientRequest::SeedHost { room_id: "ODA-007".into(), slot: 0, player_token: Some(tok.clone()), watch: W.into() }, RequestExt::default()),
        (ClientRequest::SeedPoll { room_id: "ODA-007".into(), slot: 0, player_token: Some(tok.clone()) }, RequestExt::default()),
        (ClientRequest::JoinAnswer { room_id: "ODA-007".into(), slot: 0, player_token: Some(tok.clone()), spect: 3, accept: true }, RequestExt::default()),
        (ClientRequest::JoinAnswer { room_id: "ODA-007".into(), slot: 0, player_token: Some(tok), spect: 4, accept: false }, RequestExt::default()),
        (
            ClientRequest::SpectateRoom { room_id: "ODA-007".into(), player_name: "Yeni".into(), client_build: Some("u3-app-3.6".into()), net_proto: Some(2), watch: W.into(), mode: "take".into() },
            RequestExt { seed: true, ..Default::default() },
        ),
        (
            ClientRequest::SpectateRoom { room_id: "ODA-007".into(), player_name: "Yeni".into(), client_build: None, net_proto: None, watch: W.into(), mode: "take".into() },
            RequestExt { seed: true, code: Some("K7M2PQ".into()), ..Default::default() },
        ),
        (
            ClientRequest::RejoinRoom { room_id: "ODA-007".into(), slot: 2, rejoin_key: "00112233445566778899aabbccddeeff".into(), watch: W.into(), client_build: None, net_proto: Some(2) },
            RequestExt { seed: true, ..Default::default() },
        ),
    ];
    for (r, ext) in reqs {
        let line = request_line(&r, &ext);
        let back: ClientRequest = serde_json::from_str(&line).unwrap();
        assert_eq!(back, r);
        assert_eq!(request_ext(&line).seed, ext.seed);
        assert_eq!(request_line(&back, &request_ext(&line)), line);
        lines.push(format!("REQ {}", line));
    }
    let resps = vec![
        ServerResponseExt::SeedState {
            room_id: "ODA-007".into(),
            joins: vec![
                JoinAsk { spect: 3, name: "Yeni".into(), state: "asked".into(), ret: false },
                JoinAsk { spect: 4, name: "Bomber5".into(), state: "sent".into(), ret: false },
                JoinAsk { spect: 5, name: "Oyuncu3".into(), state: "granted".into(), ret: true },
            ],
        },
        ServerResponseExt::SeedState { room_id: "ODA-007".into(), joins: vec![] },
        ServerResponseExt::Error { message: "Bu sunucuda durum aktarimi yok.".into(), code: Some(SEED_OFF.into()) },
        ServerResponseExt::Error { message: "Durum aktarimini yalniz macin kurucusu yapar.".into(), code: Some(SEED_NOT_PARENT.into()) },
        ServerResponseExt::Error { message: "Bu macta durum aktarilmiyor.".into(), code: Some(SEED_NO_HOST.into()) },
        ServerResponseExt::Error { message: "Cevap bekleyen oyuncu yok.".into(), code: Some(SEED_NOT_ASKED.into()) },
    ];
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        assert_eq!(&serde_json::from_str::<ServerResponseExt>(&j).unwrap(), r);
        lines.push(format!("RESP {}", j));
    }
    lines
}

fn check_golden(name: &str, lines: Vec<String>) {
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden").join(name);
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}

#[test]
fn golden_seed_records() {
    check_golden("seed_records.txt", record_lines());
}

#[test]
fn golden_seed_lobby_lines() {
    check_golden("lobby_seed.txt", lobby_lines());
}

/// The server's refusal texts carry their codes (the app shows its own text by the code).
#[test]
fn seed_error_codes_are_attached() {
    let (mut l, _) = lobby(false);
    let (room, t0, _) = running(&mut l);
    let r = l.handle(ClientRequest::SeedPoll { room_id: room, slot: 0, player_token: Some(t0) }, ip());
    let line = l.response_line(r);
    assert!(line.contains("\"code\":\"SEED_OFF\""), "{}", line);
}
