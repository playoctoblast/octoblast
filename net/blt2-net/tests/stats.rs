//! 3.7 W-LIDER (rulings 328-331; docs/v37/W-LIDER.md): the server-wide leaderboard (`stats_store`, `lobby::lobby_stats`).
//!
//! - end to end through the REAL lobby over B2L/3 (127.0.0.1, an ephemeral port, a fake relay): a room whose players carry the
//!   statistics key (or not: a 3.6 app), a match, the stations' scorecards, the majority, the table, the device's own rows, the
//!   toggle, the reset, then a restart from the file;
//! - Party guests (own rows under the owner's device), computer seats, a station with its toggle off (its vote counts, its row
//!   does not), a station that joined later, a one-station match (never counted), stations that disagree;
//! - LAN mode and a server without the switch: no `stats` anywhere, STATS_OFF;
//! - hostile requests: bad keys, bad scorecards, wrong JSON types; an old app's lines answered as before;
//! - the byte-exact lines the C++ app's wire code checks (tests/golden/lobby_stats.txt; BLT2_GOLDEN_REGEN=1 writes it).

use std::net::{IpAddr, SocketAddr, TcpListener};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use blt2_net::lobby::lobby_stats::{self, ERR_STATS_OFF};
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::server::RelayCmd;
use blt2_net::stats_store::{self as ss, StatsConfig, StatsStore};

fn scratch(name: &str) -> PathBuf {
    let base = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("w_lider");
    let p = base.join(format!("{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    p
}

fn store_at(dir: &PathBuf) -> Arc<StatsStore> {
    let mut c = StatsConfig::new(dir.clone());
    c.fsync = false;
    StatsStore::open(c).unwrap()
}

fn key(i: u32) -> String {
    format!("{:032x}", 0x7a7a_0000_u128 + i as u128)
}

struct Srv {
    addr: SocketAddr,
    lobby: Arc<Mutex<Lobby>>,
}

/// The real lobby on 127.0.0.1:0 with a fake relay that opens room 7.
fn server(m: u8, stats: Option<Arc<StatsStore>>, party: bool) -> Srv {
    let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        for cmd in rx {
            if let RelayCmd::OpenRoom { reply, .. } = cmd {
                let _ = reply.send(7);
            }
        }
    });
    let mut cfg = LobbyConfig::new(m, "127.0.0.1".into());
    cfg.stats = stats;
    cfg.party = party;
    cfg.req_burst = 1e6;
    cfg.req_per_s = 1e6;
    cfg.max_players_per_ip = 16;
    cfg.max_rooms_per_ip = 16;
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, Some(tx))));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    let lb2 = lb.clone();
    std::thread::spawn(move || lobby::serve_with(l, lb2, chan));
    Srv { addr, lobby: lb }
}

fn raw(s: &Srv, j: &str) -> String {
    let line = blt2_net::lobby_chan::line_roundtrip(s.addr, j.as_bytes(), std::time::Duration::from_secs(5)).expect("no answer");
    let line = line.trim_end().to_string();
    assert!(line.len() <= 32 * 1024, "answer above the lobby's response cap: {}", line.len());
    line
}

fn req_line(s: &Srv, j: &str) -> ServerResponseExt {
    let line = raw(s, j);
    serde_json::from_str(&line).unwrap_or_else(|e| panic!("{}: {}", line, e))
}

fn req(s: &Srv, r: &ClientRequest) -> ServerResponseExt {
    req_line(s, &serde_json::to_string(r).unwrap())
}

fn code_of(r: &ServerResponseExt) -> Option<&str> {
    match r {
        ServerResponseExt::Error { code, .. } => code.as_deref(),
        _ => None,
    }
}

/// `dev`: Some((key, label, toggle)) = a 3.7 app; None = a 3.6 app (no field).
fn ext(dev: Option<(&str, &str, bool)>) -> String {
    match dev {
        Some((k, l, on)) => format!(r#","dev":"{}","dlabel":{},"stats":{}"#, k, serde_json::to_string(l).unwrap(), on),
        None => String::new(),
    }
}

fn create(s: &Srv, name: &str, dev: Option<(&str, &str, bool)>) -> (String, String, RoomDetailExt) {
    let j = format!(r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3","net_proto":2{}}}}}"#, name, ext(dev));
    match req_line(s, &j) {
        ServerResponseExt::JoinedRoom { room, player_token, .. } => (room.room_id.clone(), player_token.unwrap(), room),
        o => panic!("{:?}", o),
    }
}

fn join(s: &Srv, room: &str, name: &str, dev: Option<(&str, &str, bool)>) -> (u8, String) {
    let j = format!(
        r#"{{"JoinRoom":{{"room_id":"{}","player_name":"{}","client_ip_override":null,"client_build":"v3","net_proto":2{}}}}}"#,
        room,
        name,
        ext(dev)
    );
    match req_line(s, &j) {
        ServerResponseExt::JoinedRoom { assigned_slot, player_token, room, .. } => {
            let want = {
                let l = s.lobby.lock().unwrap();
                (l.cfg.stats.is_some() && l.cfg.mode == mode::DEDICATED).then_some(true)
            };
            assert_eq!(room.stats, want);
            (assigned_slot, player_token.unwrap())
        }
        o => panic!("{:?}", o),
    }
}

fn start(s: &Srv, room: &str, tok: &str) {
    let r = req(s, &ClientRequest::StartGame { room_id: room.into(), slot: 0, player_token: Some(tok.into()) });
    assert!(matches!(r, ServerResponseExt::RoomState { .. }), "{:?}", r);
}

/// The relay's SeatMap: `aids[slot]` (255 = none).
fn seat_map(s: &Srv, aids: [u8; 8]) {
    s.lobby.lock().unwrap().on_relay_event(&RelayEvent::SeatMap { room: 7, aids });
}

fn end_match(s: &Srv) {
    s.lobby.lock().unwrap().on_relay_event(&RelayEvent::RoomEmpty(7));
}

/// A scorecard: per seat (rounds won, kills, deaths, kahin).
fn card(game: u32, seats: &[(u32, u32, u32, u32)]) -> StatsResult {
    let rows = seats
        .iter()
        .enumerate()
        .map(|(i, (r, k, d, kahin))| {
            let mut v = vec![0u32; STATS_SEAT_COLS.len()];
            v[0] = *r;
            v[1] = *k;
            v[2] = *d;
            v[3] = u32::from(*d > 0 && i == 0); // a self-kill for seat 0
            v[7] = *k;
            v[9] = 10 + i as u32; // items
            v[10] = 20 + i as u32; // bombs
            v[13] = *kahin;
            v
        })
        .collect();
    StatsResult { game, n: seats.len() as u8, rounds: seats.iter().map(|s| s.0).sum::<u32>().max(1), seats: rows }
}

fn report(s: &Srv, room: &str, slot: u8, tok: &str, on: Option<bool>, res: &StatsResult) -> ServerResponseExt {
    req(s, &ClientRequest::StatsReport { room_id: room.into(), slot, player_token: Some(tok.into()), on, res: res.clone() })
}

fn table(s: &Srv, sort: &str, key: Option<&str>) -> (u32, Vec<StatsRowWire>, Vec<StatsRowWire>) {
    match req(s, &ClientRequest::StatsList { sort: sort.into(), key: key.map(|k| k.to_string()) }) {
        ServerResponseExt::StatsTable { cols, total, rows, mine, .. } => {
            assert_eq!(cols, STATS_COLS.iter().map(|c| c.to_string()).collect::<Vec<_>>());
            (total, rows, mine)
        }
        o => panic!("{:?}", o),
    }
}

fn col(r: &StatsRowWire, name: &str) -> u64 {
    r.s[STATS_COLS.iter().position(|c| *c == name).unwrap()]
}

#[test]
fn a_counted_game_end_to_end_with_toggle_reset_and_restart() {
    let dir = scratch("e2e");
    let s = server(mode::DEDICATED, Some(store_at(&dir)), false);
    let (k0, k2, k3) = (key(1), key(2), key(3));
    // slot 0: a 3.7 app with the toggle on; slot 1: a 3.6 app (no key); slot 2: toggle off; slot 3: toggle on
    let (room, t0, detail) = create(&s, "Ayla", Some((&k0, "macOS", true)));
    assert_eq!(detail.stats, Some(true), "the room state says the server counts games");
    let (s1, t1) = join(&s, &room, "Berk", None);
    let (s2, t2) = join(&s, &room, "Cem", Some((&k2, "Windows", false)));
    let (s3, t3) = join(&s, &room, "Deniz", Some((&k3, "Android Redmi A1", true)));
    assert_eq!((s1, s2, s3), (1, 2, 3));
    // the list advertises the feature
    match req(&s, &ClientRequest::ListRooms) {
        ServerResponseExt::RoomList { rooms, .. } => assert!(rooms[0].features.as_ref().unwrap().iter().any(|f| f == FEATURE_STATS)),
        o => panic!("{:?}", o),
    }
    // a report before the match counts nothing
    let c1 = card(1, &[(2, 3, 1, 0), (1, 2, 2, 0), (0, 1, 3, 0), (0, 0, 2, 0), (0, 4, 0, 0)]);
    assert!(matches!(report(&s, &room, 0, &t0, None, &c1), ServerResponseExt::RoomState { .. }));
    start(&s, &room, &t0);
    // DS aids: slots 0..3 -> 0..3; seat 4 is a computer
    seat_map(&s, [0, 1, 2, 3, 255, 255, 255, 255]);
    assert!(matches!(report(&s, &room, 0, &t0, None, &c1), ServerResponseExt::RoomState { .. }));
    assert_eq!(table(&s, "", None).0, 0, "one station is never enough");
    // a station's vote twice is one vote
    report(&s, &room, 0, &t0, None, &c1);
    assert_eq!(table(&s, "", None).0, 0);
    // a vote with another token is refused
    assert!(matches!(report(&s, &room, 2, &t0, None, &c1), ServerResponseExt::Error { .. }));
    // slot 2 (toggle off) votes too: 2 of 4 is not more than half
    report(&s, &room, 2, &t2, None, &c1);
    assert_eq!(table(&s, "", None).0, 0);
    // the third agreeing station (the 3.6 app would not send; slot 3 does): counted
    report(&s, &room, 3, &t3, None, &c1);
    let (total, rows, _) = table(&s, "", None);
    assert_eq!(total, 2, "Ayla and Deniz: Berk has no key, Cem's toggle is off, seat 4 is a computer");
    assert_eq!((rows[0].n.as_str(), rows[0].d.as_str()), ("Ayla", "macOS"));
    assert_eq!((col(&rows[0], "games"), col(&rows[0], "wins"), col(&rows[0], "rounds"), col(&rows[0], "kills")), (1, 1, 2, 3));
    assert_eq!((col(&rows[0], "deaths"), col(&rows[0], "self"), col(&rows[0], "items"), col(&rows[0], "bombs")), (1, 1, 10, 20));
    assert_eq!((rows[1].n.as_str(), rows[1].d.as_str(), col(&rows[1], "wins")), ("Deniz", "Android Redmi A1", 0));
    // a late vote of a counted game changes nothing
    report(&s, &room, 1, &t1, None, &c1);
    assert_eq!(table(&s, "", None).1, rows);
    // game 2 of the same match: Deniz wins, by kills
    let c2 = card(2, &[(0, 0, 2, 0), (0, 0, 1, 0), (0, 0, 1, 0), (3, 5, 0, 0), (0, 0, 3, 0)]);
    for (slot, tok) in [(0, &t0), (1, &t1), (3, &t3)] {
        report(&s, &room, slot, tok, None, &c2);
    }
    let (_, rows, mine) = table(&s, "kills", Some(&k3));
    assert_eq!((rows[0].n.as_str(), col(&rows[0], "kills"), col(&rows[0], "wins"), col(&rows[0], "streak")), ("Deniz", 5, 1, 5));
    assert!(rows[0].m && !rows[1].m);
    assert_eq!(mine.len(), 1);
    assert_eq!((mine[0].n.as_str(), mine[0].r), ("Deniz", 1));
    end_match(&s);
    // after the match a vote is not taken
    let c3 = card(3, &[(1, 0, 0, 0), (0, 0, 0, 0)]);
    report(&s, &room, 0, &t0, None, &c3);
    report(&s, &room, 3, &t3, None, &c3);
    assert_eq!(table(&s, "", None).0, 2);
    // the toggle off (a StatsMine): Ayla's rows hidden from the others, still the device's own
    match req(&s, &ClientRequest::StatsMine { key: k0.clone(), on: false, reset: false }) {
        ServerResponseExt::StatsDone { on, removed } => assert_eq!((on, removed), (false, 0)),
        o => panic!("{:?}", o),
    }
    let (total, rows, mine) = table(&s, "", Some(&k0));
    assert_eq!(total, 1);
    assert!(rows.iter().all(|r| r.n != "Ayla"));
    assert_eq!((mine.len(), mine[0].r), (1, 0));
    // a join with the toggle on shows them again
    let (_, _, _) = create(&s, "Ayla", Some((&k0, "macOS", true)));
    assert_eq!(table(&s, "", None).0, 2);
    // the restart: the same table
    let before = table(&s, "", None);
    s.lobby.lock().unwrap().cfg.stats.as_ref().unwrap().flush();
    let s2srv = server(mode::DEDICATED, Some(store_at(&dir)), false);
    assert_eq!(table(&s2srv, "", None), before);
    // the reset: every row of the device goes
    match req(&s2srv, &ClientRequest::StatsMine { key: k3.clone(), on: true, reset: true }) {
        ServerResponseExt::StatsDone { on, removed } => assert_eq!((on, removed), (true, 1)),
        o => panic!("{:?}", o),
    }
    let (total, rows, mine) = table(&s2srv, "", Some(&k3));
    assert_eq!((total, rows.len(), mine.len()), (1, 1, 0));
    // the file holds no key, no address
    s2srv.lobby.lock().unwrap().cfg.stats.as_ref().unwrap().flush();
    let file = std::fs::read_to_string(dir.join(ss::FILE_NAME)).unwrap();
    assert!(!file.contains(&k0) && !file.contains(&k3) && !file.contains("127.0.0.1"));
    assert!(file.contains(&ss::dev_id(&k0)));
}

#[test]
fn party_guests_are_rows_of_their_own_under_the_owner_device() {
    let dir = scratch("party");
    let s = server(mode::DEDICATED, Some(store_at(&dir)), true);
    let k0 = key(10);
    let k1 = key(11);
    let (room, t0, _) = create(&s, "Ayla", Some((&k0, "Switch", true)));
    let (_, t1) = join(&s, &room, "Berk", Some((&k1, "PS4", true)));
    let r = req(
        &s,
        &ClientRequest::SetLocalPlayers {
            room_id: room.clone(),
            slot: 0,
            player_token: Some(t0.clone()),
            players: vec![LocalPlayerSpec { name: "Misafir".into(), game_name: "P3".into(), color: None }],
        },
    );
    assert!(matches!(r, ServerResponseExt::RoomState { .. }), "{:?}", r);
    start(&s, &room, &t0);
    // slot 0 -> aid 0, slot 1 -> aid 1, the guest (slot 2) -> aid 2
    seat_map(&s, [0, 1, 2, 255, 255, 255, 255, 255]);
    let c = card(1, &[(0, 1, 1, 0), (1, 0, 1, 0), (2, 2, 0, 0)]);
    report(&s, &room, 0, &t0, None, &c);
    // the guest never votes (no token of its own; the owner's token for its slot is refused)
    assert!(matches!(report(&s, &room, 2, &t0, None, &c), ServerResponseExt::Error { .. }));
    assert_eq!(table(&s, "", None).0, 0);
    report(&s, &room, 1, &t1, None, &c);
    let (total, rows, mine) = table(&s, "", Some(&k0));
    assert_eq!(total, 3);
    assert_eq!((rows[0].n.as_str(), rows[0].g, rows[0].d.as_str(), col(&rows[0], "wins")), ("Misafir", true, "Switch", 1));
    assert_eq!(mine.len(), 2, "the owner and its guest are the device's rows");
    // the owner's toggle off in a report: its guest's next games are not stored either
    let c2 = card(2, &[(0, 1, 1, 0), (0, 0, 1, 0), (1, 2, 0, 0)]);
    report(&s, &room, 0, &t0, Some(false), &c2);
    report(&s, &room, 1, &t1, None, &c2);
    let (total, rows, _) = table(&s, "", None);
    assert_eq!(total, 1, "the device's rows are hidden");
    assert_eq!((rows[0].n.as_str(), col(&rows[0], "games")), ("Berk", 2));
    let all = s.lobby.lock().unwrap().cfg.stats.as_ref().unwrap().rows();
    assert_eq!(all.iter().find(|r| r.name == "Misafir").map(|r| r.v[0]), Some(1), "not counted while off");
}

#[test]
fn disagreement_one_station_and_late_stations_are_not_counted() {
    let s = server(mode::DEDICATED, Some(store_at(&scratch("disagree"))), false);
    let (k0, k1, k2) = (key(20), key(21), key(22));
    let (room, t0, _) = create(&s, "Ayla", Some((&k0, "macOS", true)));
    let (_, t1) = join(&s, &room, "Berk", Some((&k1, "macOS", true)));
    start(&s, &room, &t0);
    seat_map(&s, [0, 1, 255, 255, 255, 255, 255, 255]);
    let a = card(1, &[(1, 1, 0, 0), (0, 0, 1, 0)]);
    let mut b = a.clone();
    b.seats[1][1] = 7;
    report(&s, &room, 0, &t0, None, &a);
    report(&s, &room, 1, &t1, None, &b);
    assert_eq!(table(&s, "", None).0, 0, "two stations that disagree");
    // the Kâhin points are the UI's: a difference there alone still counts
    let mut c = card(2, &[(1, 1, 0, 5), (0, 0, 1, 0)]);
    report(&s, &room, 0, &t0, None, &c);
    c.seats[0][13] = 7;
    report(&s, &room, 1, &t1, None, &c);
    let (_, rows, _) = table(&s, "", None);
    assert_eq!(rows.len(), 2);
    assert_eq!(col(&rows[0], "kahin"), 5, "a tie takes the smaller");
    end_match(&s);
    // a one-station match (with a computer): never counted
    let (room2, u0, _) = create(&s, "Cem", Some((&k2, "iOS", true)));
    start(&s, &room2, &u0);
    seat_map(&s, [0, 255, 255, 255, 255, 255, 255, 255]);
    report(&s, &room2, 0, &u0, None, &card(1, &[(3, 3, 0, 0), (0, 0, 3, 0)]));
    assert!(table(&s, "", None).1.iter().all(|r| r.n != "Cem"));
}

/// The relay says a station's session is over (K1: the match goes on without it).
fn gone(s: &Srv, slot: u8) {
    s.lobby.lock().unwrap().on_relay_event(&RelayEvent::MemberState { room: 7, slot, state: "gone", rtt_ms: 0 });
}

fn events(s: &Srv, name: &str) -> Vec<serde_json::Value> {
    let (evs, _) = s.lobby.lock().unwrap().evlog.take();
    evs.into_iter()
        .filter(|e| e.ev == name)
        .map(|e| serde_json::Value::Object(e.f.into_iter().map(|(k, v)| (k.to_string(), v)).collect()))
        .collect()
}

#[test]
fn ruling_348_stations_that_left_do_not_hold_up_the_count_and_a_disagreement_is_logged() {
    let s = server(mode::DEDICATED, Some(store_at(&scratch("r348"))), false);
    s.lobby.lock().unwrap().evlog.on = true;
    let k: Vec<String> = (30..34).map(key).collect();
    let (room, t0, _) = create(&s, "Oyuncu1", Some((&k[0], "macOS", true)));
    let (_, t1) = join(&s, &room, "Oyuncu2", Some((&k[1], "Windows", true)));
    let (_, t2) = join(&s, &room, "Oyuncu3", Some((&k[2], "Switch", true)));
    let (_, t3) = join(&s, &room, "Oyuncu4", Some((&k[3], "PS4", true)));
    start(&s, &room, &t0);
    seat_map(&s, [0, 1, 2, 3, 255, 255, 255, 255]);
    // game 1: stations 1 and 2 drop out mid-match (K1); 0 and 3 play on to The Result and agree
    gone(&s, 1);
    gone(&s, 2);
    let c = card(1, &[(2, 3, 1, 0), (0, 1, 2, 0), (1, 0, 2, 0), (0, 2, 1, 0)]);
    report(&s, &room, 0, &t0, None, &c);
    assert_eq!(table(&s, "", None).0, 0, "one card is never enough");
    report(&s, &room, 3, &t3, None, &c);
    let (total, rows, _) = table(&s, "", None);
    assert_eq!(total, 4, "2 of the 2 stations still in the match: counted (the leavers' seats are counted too)");
    assert!(rows.iter().all(|r| col(r, "games") == 1));
    let ev = events(&s, "stats_counted");
    assert_eq!(ev.len(), 1);
    assert_eq!(ev[0]["rows"], 4);
    // the leavers' late cards change nothing
    report(&s, &room, 1, &t1, None, &c);
    report(&s, &room, 2, &t2, None, &c);
    assert!(table(&s, "", None).1.iter().all(|r| col(r, "games") == 1));
    // game 2: the two stations still in the match disagree: not counted, one stats_disagree event, no names
    let a = card(2, &[(1, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 0), (0, 0, 0, 0)]);
    let mut b = a.clone();
    b.seats[1][1] = 6;
    report(&s, &room, 0, &t0, None, &a);
    report(&s, &room, 3, &t3, None, &b);
    assert!(table(&s, "", None).1.iter().all(|r| col(r, "games") == 1));
    let ev = events(&s, "stats_disagree");
    assert_eq!(ev.len(), 1, "{:?}", ev);
    assert_eq!((ev[0]["game"].as_u64(), ev[0]["stations"].as_u64(), ev[0]["votes"].as_u64()), (Some(2), Some(2), Some(2)));
    assert_eq!(ev[0]["groups"], "0/3");
    let text = ev[0].to_string();
    assert!(!text.contains("Oyuncu") && !text.contains(&k[0]), "no names, no keys: {}", text);
    end_match(&s);

    // a game the leavers held up is settled when they leave: 3 cards of 4 stations, then the fourth's session ends
    let (room2, u0, _) = create(&s, "Oyuncu5", Some((&key(40), "iOS", true)));
    let (_, u1) = join(&s, &room2, "Oyuncu6", Some((&key(41), "macOS", true)));
    let (_, u2) = join(&s, &room2, "Oyuncu7", Some((&key(42), "macOS", true)));
    let (_, _u3) = join(&s, &room2, "Oyuncu8", Some((&key(43), "macOS", true)));
    start(&s, &room2, &u0);
    seat_map(&s, [0, 1, 2, 3, 255, 255, 255, 255]);
    let c = card(1, &[(1, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 0), (0, 0, 0, 0)]);
    let mut o = c.clone();
    o.seats[0][1] = 2;
    report(&s, &room2, 0, &u0, None, &c);
    report(&s, &room2, 1, &u1, None, &o);
    report(&s, &room2, 2, &u2, None, &c);
    assert!(table(&s, "", None).1.iter().all(|r| r.n != "Oyuncu5"), "2 of 4 agree, the fourth may still send");
    gone(&s, 3);
    let (_, rows, _) = table(&s, "", None);
    assert!(rows.iter().any(|r| r.n == "Oyuncu5" && col(r, "games") == 1), "2 of the 3 stations left agree: counted on the leave");
}

#[test]
fn lan_mode_and_a_server_without_the_switch_keep_their_lines() {
    for (m, store) in [(mode::LAN, Some(store_at(&scratch("lan")))), (mode::DEDICATED, None)] {
        let s = server(m, store, false);
        let (room, t0, detail) = create(&s, "Ayla", Some((&key(30), "macOS", true)));
        assert_eq!(detail.stats, None);
        let line = raw(&s, &format!(r#"{{"PollRoom":{{"room_id":"{}","slot":0,"player_token":"{}"}}}}"#, room, t0));
        assert!(!line.contains("\"stats\""), "{}", line);
        let list = raw(&s, r#""ListRooms""#);
        assert!(!list.contains("\"stats\""), "{}", list);
        let r = req(&s, &ClientRequest::StatsList { sort: String::new(), key: None });
        assert_eq!(code_of(&r), Some(STATS_OFF));
        let r = req(&s, &ClientRequest::StatsMine { key: key(30), on: true, reset: true });
        assert_eq!(code_of(&r), Some(STATS_OFF));
        let r = report(&s, &room, 0, &t0, None, &card(1, &[(1, 0, 0, 0), (0, 0, 0, 0)]));
        match r {
            ServerResponseExt::Error { message, .. } => assert_eq!(message, ERR_STATS_OFF),
            o => panic!("{:?}", o),
        }
    }
}

#[test]
fn hostile_requests() {
    let s = server(mode::DEDICATED, Some(store_at(&scratch("hostile"))), false);
    let (room, t0, _) = create(&s, "Ayla", Some((&key(40), "macOS", true)));
    // a bad key, a bad device key in a join (read as absent: the join still works, nothing counted for it)
    for k in ["", "ABCDEF00ABCDEF00ABCDEF00ABCDEF00", "zz", &"a".repeat(33)] {
        let r = req(&s, &ClientRequest::StatsList { sort: String::new(), key: Some(k.into()) });
        assert_eq!(code_of(&r), Some(STATS_BAD), "{k}");
        let r = req(&s, &ClientRequest::StatsMine { key: k.into(), on: true, reset: true });
        assert_eq!(code_of(&r), Some(STATS_BAD), "{k}");
    }
    let (_, t1) = join(&s, &room, "Berk", Some(("NOTHEX", "x", true)));
    // a long, dirty label is cleaned and cut
    let (_, t2) = join(&s, &room, "Cem", Some((&key(42), "\u{202e}Bir cok uzun cihaz adi ki sigmaz\u{0007}", true)));
    // bad scorecards
    start(&s, &room, &t0);
    seat_map(&s, [0, 1, 2, 255, 255, 255, 255, 255]);
    let good = card(1, &[(1, 1, 0, 0), (0, 0, 1, 0), (0, 0, 1, 0)]);
    let mut bads = Vec::new();
    let mut b = good.clone();
    b.n = 9;
    bads.push(b);
    let mut b = good.clone();
    b.seats[0].push(0);
    bads.push(b);
    let mut b = good.clone();
    b.seats[1][0] = 99;
    bads.push(b);
    let mut b = good.clone();
    b.game = 0;
    bads.push(b);
    let mut b = good.clone();
    b.seats[2][5] = 2_000_000;
    bads.push(b);
    for b in &bads {
        let r = report(&s, &room, 0, &t0, None, b);
        assert_eq!(code_of(&r), Some(STATS_BAD), "{:?}", b);
    }
    // wrong JSON types: the lobby's own refusal (and nothing stored)
    for j in [
        r#"{"StatsList":{"sort":5}}"#.to_string(),
        r#"{"StatsMine":{"key":"x"}}"#.to_string(),
        format!(r#"{{"StatsReport":{{"room_id":"{}","slot":0,"player_token":"{}","res":{{"game":1,"n":2,"rounds":1,"seats":"x"}}}}}}"#, room, t0),
    ] {
        let r = req_line(&s, &j);
        assert!(matches!(r, ServerResponseExt::Error { .. }), "{j}: {r:?}");
    }
    report(&s, &room, 0, &t0, None, &good);
    report(&s, &room, 1, &t1, None, &good);
    report(&s, &room, 2, &t2, None, &good);
    let (total, rows, _) = table(&s, "", None);
    assert_eq!(total, 2, "Berk's key was not a key");
    let cem = rows.iter().find(|r| r.n == "Cem").unwrap();
    assert!(cem.d.chars().count() <= ss::LABEL_MAX && !cem.d.contains('\u{202e}') && !cem.d.contains('\u{7}'), "{:?}", cem.d);
    // an unknown sort is the default order
    match req(&s, &ClientRequest::StatsList { sort: "rate; drop".into(), key: None }) {
        ServerResponseExt::StatsTable { sort, .. } => assert_eq!(sort, ""),
        o => panic!("{:?}", o),
    }
    // the list's per-source budget binds a remote address (loopback is exempt here: the store-level test covers it)
    let _ = lobby_stats::is_stats_request(&ClientRequest::ListRooms);
}

#[test]
fn an_old_app_joins_and_plays_as_before() {
    let s = server(mode::DEDICATED, Some(store_at(&scratch("old"))), false);
    let j = r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null}}"#;
    let r = req_line(&s, j);
    let (room, tok) = match r {
        ServerResponseExt::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
        o => panic!("{:?}", o),
    };
    let r = req_line(&s, &format!(r#"{{"JoinRoom":{{"room_id":"{}","player_name":"Bea","client_ip_override":null}}}}"#, room));
    assert!(matches!(r, ServerResponseExt::JoinedRoom { .. }));
    start(&s, &room, &tok);
    // the 3.6 launcher's own reader still parses the room state (the new field is optional)
    let line = raw(&s, &format!(r#"{{"PollRoom":{{"room_id":"{}","slot":0,"player_token":"{}"}}}}"#, room, tok));
    let _: ServerResponse = serde_json::from_str(&line).unwrap();
    assert!(line.contains(r#""stats":true"#));
}

#[test]
fn stats_lines_for_the_cpp_app() {
    let mut lines = Vec::new();
    let reqs = vec![
        ClientRequest::StatsReport {
            room_id: "ODA-001".into(),
            slot: 2,
            player_token: Some("t".into()),
            on: None,
            res: StatsResult { game: 3, n: 2, rounds: 5, seats: vec![(0..14).collect(), (100..114).collect()] },
        },
        ClientRequest::StatsReport {
            room_id: "ODA-001".into(),
            slot: 0,
            player_token: Some("t".into()),
            on: Some(false),
            res: StatsResult { game: 1, n: 3, rounds: 1, seats: vec![vec![1; 14], vec![0; 14], vec![1_000_000; 14]] },
        },
        ClientRequest::StatsList { sort: String::new(), key: None },
        ClientRequest::StatsList { sort: "kd".into(), key: Some(key(1)) },
        ClientRequest::StatsMine { key: key(1), on: true, reset: false },
        ClientRequest::StatsMine { key: key(1), on: false, reset: true },
    ];
    for r in &reqs {
        let j = serde_json::to_string(r).unwrap();
        let back: ClientRequest = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        lines.push(format!("REQ {}", j));
    }
    // the ext fields of a join, as request_line writes them after the variant's own fields
    let ext = RequestExt { dev: Some(key(1)), dlabel: Some("Android Redmi A1".into()), stats: Some(true), ..Default::default() };
    let join = ClientRequest::JoinRoom { room_id: "ODA-001".into(), player_name: "Ayşe".into(), client_ip_override: None, client_build: Some("v3".into()), net_proto: Some(2) };
    let j = request_line(&join, &ext);
    assert_eq!(request_ext(j.trim_end()).dev, ext.dev);
    assert_eq!(request_ext(j.trim_end()).dlabel, ext.dlabel);
    assert_eq!(request_ext(j.trim_end()).stats, Some(true));
    lines.push(format!("REQ {}", j.trim_end()));
    let row = |r: u32, n: &str, d: &str, g: bool, m: bool, base: u64| StatsRowWire { r, n: n.into(), d: d.into(), g, m, s: (base..base + 16).collect() };
    let resps = vec![
        ServerResponseExt::StatsTable {
            cols: STATS_COLS.iter().map(|c| c.to_string()).collect(),
            sort: String::new(),
            total: 3,
            rows: vec![row(1, "Ayşe", "macOS", false, false, 9), row(2, "Misafir", "Switch", true, false, 1), row(3, "Ali \"A\"", "Android Redmi A1", false, true, 0)],
            mine: vec![row(3, "Ali \"A\"", "Android Redmi A1", false, true, 0), row(0, "Eski", "Windows", false, true, 4)],
        },
        ServerResponseExt::StatsTable { cols: STATS_COLS.iter().map(|c| c.to_string()).collect(), sort: "kills".into(), total: 0, rows: vec![], mine: vec![] },
        ServerResponseExt::StatsDone { on: true, removed: 0 },
        ServerResponseExt::StatsDone { on: false, removed: 4 },
        ServerResponseExt::Error { message: ERR_STATS_OFF.into(), code: Some(STATS_OFF.into()) },
        ServerResponseExt::Error { message: lobby_stats::ERR_STATS_LIMIT.into(), code: Some(STATS_LIMIT.into()) },
    ];
    for r in &resps {
        let j = serde_json::to_string(r).unwrap();
        let back: ServerResponseExt = serde_json::from_str(&j).unwrap();
        assert_eq!(&back, r);
        lines.push(format!("RESP {}", j));
    }
    let text = lines.join("\n") + "\n";
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_stats.txt");
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::write(&path, &text).unwrap();
    }
    let have = std::fs::read_to_string(&path).unwrap_or_default();
    assert_eq!(have, text, "{}", path.display());
}
