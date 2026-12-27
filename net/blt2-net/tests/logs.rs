//! 3.6 H-GUNLUK-YUKLE (docs/v36/H-GUNLUK-YUKLE.md): the dedicated server's log upload (`log_store`, `lobby_logs`).
//!
//! - end to end through the REAL lobby over B2L/3 (127.0.0.1, an ephemeral port): LogBegin, the parts, the stored private pair on disk, the
//!   evlog record, the answers of a wrong hash, a gap and a resent part;
//! - the request-line cap: a LogPart of 32 KiB of hex passes on a server with the store, every other request keeps the lobby's 4096 bytes
//!   (a long one is "Istek cok uzun." as before), and a server without the store takes neither;
//! - the switch off: LOG_OFF in dedicated and in LAN mode, the old request set answered byte for byte the same with the store on and off;
//! - the limits through the lobby with the loopback exemption off: per source, per device, the quota and the running uploads;
//! - the server replays of the same time (`near_replays`);
//! - a server before 3.6 cannot read the lines (the launcher's own 3.0-era protocol types refuse them);
//! - the byte-exact lines the C++ wire code checks (tests/golden/lobby_logs.txt).

use std::collections::BTreeMap;
use std::net::{IpAddr, SocketAddr, TcpListener};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::lobby_logs;
use blt2_net::log_store::{self as ls, LogStore, LogsConfig, ZSTD_MAGIC};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::replay_store::{self as rs, Capture, Outcome, Store, StoreConfig};
use blt2_net::spect_wire::*;

#[allow(dead_code)]
#[path = "../../../launcher/src/protocol.rs"]
mod old;

fn scratch(name: &str) -> PathBuf {
    let base = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("h_gunluk");
    let p = base.join(format!("{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    p
}

fn store_at(dir: &PathBuf, tweak: impl FnOnce(&mut LogsConfig)) -> Arc<LogStore> {
    let mut c = LogsConfig::new(dir.join("logs"));
    c.fsync = false;
    tweak(&mut c);
    LogStore::open(c).unwrap()
}

struct Srv {
    addr: SocketAddr,
}

/// The real lobby on 127.0.0.1:0; `exempt` = the lobby's loopback rate exemption (false: the per-source and per-device upload limits
/// bind the test client too).
fn lobby_with(mode_: u8, logs: Option<Arc<LogStore>>, replays: Option<Arc<Store>>, exempt: bool) -> Srv {
    let mut cfg = LobbyConfig::new(mode_, "127.0.0.1".into());
    cfg.logs = logs;
    cfg.replays = replays;
    cfg.rate_exempt_loopback = exempt;
    cfg.req_burst = 1e6; // the lobby's own connection rate is not under test
    cfg.req_per_s = 1e6;
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    Srv { addr }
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

fn zst_like(n: usize, seed: u8) -> Vec<u8> {
    let mut v = ZSTD_MAGIC.to_vec();
    v.extend((0..n.saturating_sub(4)).map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed)));
    v
}

fn dev(i: u32) -> String {
    format!("{:032x}", 0xabcd_0000_u128 + i as u128)
}

fn begin_req(data: &[u8], player: &str, devi: u32) -> ClientRequest {
    let mut strip = BTreeMap::new();
    strip.insert("home".to_string(), 3);
    strip.insert("lan_ip".to_string(), 12);
    ClientRequest::LogBegin {
        total: data.len() as u64,
        sha256: blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[data])),
        raw: data.len() as u64 * 9,
        player: player.into(),
        room: "ODA-005".into(),
        dev: dev(devi),
        os: "macos".into(),
        build: "3.6.0 (2250)".into(),
        net: "0123456789abcdef".into(),
        t0: 1_796_000_000,
        t1: 1_796_003_600,
        strip,
        files: vec!["app20.log".into(), "app20.prev.log".into()],
    }
}

/// A whole upload through the lobby; returns the final answer.
fn upload(s: &Srv, data: &[u8], player: &str, devi: u32) -> ServerResponseExt {
    let up = match req(s, &begin_req(data, player, devi)) {
        ServerResponseExt::LogReady { up, part_max, max_bytes } => {
            assert_eq!(part_max as usize, ls::PART_MAX);
            assert_eq!(max_bytes, ls::MAX_UPLOAD);
            up
        }
        o => return o,
    };
    let mut off = 0usize;
    loop {
        let end = (off + ls::PART_MAX).min(data.len());
        let r = req(s, &ClientRequest::LogPart { up: up.clone(), offset: off as u64, data: blt2_net::util::hex(&data[off..end]) });
        match r {
            ServerResponseExt::LogAck { up: u, next } => {
                assert_eq!(u, up);
                assert_eq!(next as usize, end);
                off = end;
            }
            o => return o,
        }
    }
}

fn stored_pairs(dir: &PathBuf) -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir(dir.join("logs")).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).filter(|n| n != "tmp").collect();
    v.sort();
    v
}

// ------------------------------------------------------------------ end to end

#[test]
fn an_upload_through_the_real_lobby_is_stored_privately_and_logged() {
    let dir = scratch("e2e");
    let logs = store_at(&dir, |_| {});
    let s = lobby_with(mode::DEDICATED, Some(logs.clone()), None, true);
    let data = zst_like(100_000, 7); // 7 parts
    let r = upload(&s, &data, "Ali", 1);
    let ServerResponseExt::LogDone { id, bytes, up } = r else { panic!("{:?}", r) };
    assert_eq!((bytes, id.len(), up.len()), (100_000, 8, 32));
    assert_eq!(&id, &up[..8]);
    let names = stored_pairs(&dir);
    assert_eq!(names.len(), 2);
    let zst = names.iter().find(|n| n.ends_with(".zst")).unwrap();
    let json = names.iter().find(|n| n.ends_with(".json")).unwrap();
    assert_eq!(std::fs::read(dir.join("logs").join(zst)).unwrap(), data);
    let m: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(dir.join("logs").join(json)).unwrap()).unwrap();
    assert_eq!((m["player"].as_str(), m["room"].as_str(), m["os"].as_str()), (Some("Ali"), Some("ODA-005"), Some("macos")));
    assert_eq!(m["strip"], serde_json::json!({"home": 3, "lan_ip": 12}));
    assert_eq!(m["files"], serde_json::json!(["app20.log", "app20.prev.log"]));
    assert_eq!(m["id"], serde_json::json!(id));
    let ev = logs.take_events();
    assert_eq!(ev.len(), 1);
    assert_eq!((ev[0].room.as_str(), ev[0].player.as_str(), ev[0].id.as_str(), ev[0].bytes), ("ODA-005", "Ali", id.as_str(), 100_000));
    // a resent part (the answer was lost) says where to go on and writes nothing
    let data2 = zst_like(30_000, 8);
    let ServerResponseExt::LogReady { up, .. } = req(&s, &begin_req(&data2, "Bea", 2)) else { panic!() };
    let part = |o: usize, e: usize| ClientRequest::LogPart { up: up.clone(), offset: o as u64, data: blt2_net::util::hex(&data2[o..e]) };
    assert!(matches!(req(&s, &part(0, 16384)), ServerResponseExt::LogAck { next: 16384, .. }));
    assert!(matches!(req(&s, &part(0, 16384)), ServerResponseExt::LogAck { next: 16384, .. }));
    assert!(matches!(req(&s, &part(16384, 30_000)), ServerResponseExt::LogDone { bytes: 30_000, .. }));
    assert_eq!(stored_pairs(&dir).len(), 4);
    // a wrong hash and a gap are LOG_BAD and leave nothing
    let mut bad = begin_req(&data2, "Cem", 3);
    if let ClientRequest::LogBegin { sha256, .. } = &mut bad {
        *sha256 = "0".repeat(64);
    }
    let ServerResponseExt::LogReady { up, .. } = req(&s, &bad) else { panic!() };
    let r = req(&s, &ClientRequest::LogPart { up: up.clone(), offset: 0, data: blt2_net::util::hex(&data2[..16384]) });
    assert!(matches!(r, ServerResponseExt::LogAck { .. }));
    let r = req(&s, &ClientRequest::LogPart { up, offset: 16384, data: blt2_net::util::hex(&data2[16384..]) });
    assert_eq!(code_of(&r), Some(LOG_BAD), "{:?}", r);
    assert_eq!(stored_pairs(&dir).len(), 4);
    assert_eq!(logs.usage().3, 0, "nothing runs any more");
    // there is no request that reads a stored upload back: the id of a stored upload is not a replay id either
    let r = req(&s, &ClientRequest::GetReplay { id: "0".repeat(64), offset: 0, points: false, talk: false });
    assert_eq!(code_of(&r), Some(REPLAY_OFF));
}

#[test]
fn the_request_line_caps() {
    let dir = scratch("caps");
    let logs = store_at(&dir, |_| {});
    let s = lobby_with(mode::DEDICATED, Some(logs.clone()), None, true);
    let data = zst_like(ls::PART_MAX, 1);
    let ServerResponseExt::LogReady { up, .. } = req(&s, &begin_req(&data, "Ali", 1)) else { panic!() };
    // the biggest allowed part: PART_MAX bytes = 32 KiB of hex in one line, far over the lobby's 4096
    let line = serde_json::to_string(&ClientRequest::LogPart { up: up.clone(), offset: 0, data: blt2_net::util::hex(&data) }).unwrap();
    assert!(line.len() > 32 * 1024 && line.len() <= ls::LINE_CAP, "{}", line.len());
    assert!(matches!(req_line(&s, &line), ServerResponseExt::LogDone { .. }));
    // any OTHER request above 4096 bytes is refused as before, and a LogPart above its own cap too
    let long_chat = format!(r#"{{"SendChat":{{"room_id":"ODA-001","slot":0,"message":"{}"}}}}"#, "x".repeat(5000));
    assert!(matches!(req_line(&s, &long_chat), ServerResponseExt::Error { ref message, .. } if message == "Istek cok uzun."));
    let huge = format!(r#"{{"LogPart":{{"up":"{}","offset":0,"data":"{}"}}}}"#, up, "00".repeat(ls::PART_MAX + 4096));
    assert!(raw(&s, &huge).starts_with("ERR"), "a frame above the line cap is refused at the channel");
    // a part above PART_MAX but inside the line cap is LOG_BAD, not accepted
    let ServerResponseExt::LogReady { up, .. } = req(&s, &begin_req(&data, "Ali", 2)) else { panic!() };
    let r = req(&s, &ClientRequest::LogPart { up, offset: 0, data: "00".repeat(ls::PART_MAX + 100) });
    assert_eq!(code_of(&r), Some(LOG_BAD));
    // a server WITHOUT the store keeps the old cap for LogPart as for everything else
    let off = lobby_with(mode::DEDICATED, None, None, true);
    assert!(raw(&off, &line).starts_with("ERR"), "the old cap holds without the store");
}

#[test]
fn the_switch_off_answers_log_off_and_changes_nothing_else() {
    let dir = scratch("off");
    let on = lobby_with(mode::DEDICATED, Some(store_at(&dir, |_| {})), None, true);
    let off = lobby_with(mode::DEDICATED, None, None, true);
    let lan = lobby_with(mode::LAN, None, None, true);
    let data = zst_like(1000, 1);
    for s in [&off, &lan] {
        let r = req(s, &begin_req(&data, "Ali", 1));
        assert_eq!(code_of(&r), Some(LOG_OFF), "{:?}", r);
        let r = req(s, &ClientRequest::LogPart { up: "0".repeat(32), offset: 0, data: "00".into() });
        assert_eq!(code_of(&r), Some(LOG_OFF));
    }
    // the request set of 3.5 is answered the same, byte for byte, with the store on and off
    for j in [r#""ListRooms""#, r#"{"ListReplays":{"page":0}}"#, r#"{"ListEvents":{"page":0}}"#, r#"{"PollRoom":{"room_id":"ODA-001","slot":0}}"#, r#"{"Nonsense":{}}"#] {
        assert_eq!(raw(&on, j), raw(&off, j), "{}", j);
    }
    // the direct call (no lobby channel) gets the same refusal
    let mut l = Lobby::new(LobbyConfig::new(mode::DEDICATED, "127.0.0.1".into()), None);
    let r = l.handle(ClientRequest::LogBegin { total: 1, sha256: String::new(), raw: 0, player: String::new(), room: String::new(), dev: String::new(), os: String::new(), build: String::new(), net: String::new(), t0: 0, t1: 0, strip: BTreeMap::new(), files: vec![] }, "127.0.0.1".parse().unwrap());
    assert!(matches!(r, ServerResponse::Error { ref message } if message == lobby_logs::ERR_LOG_OFF));
}

// ------------------------------------------------------------------ limits through the lobby

#[test]
fn the_limits_through_the_real_lobby() {
    // not exempt: 127.0.0.1 is a source like any other. Per device: 3 an hour.
    let dir = scratch("limits");
    let logs = store_at(&dir, |_| {});
    let s = lobby_with(mode::DEDICATED, Some(logs.clone()), None, false);
    let data = zst_like(500, 1);
    for i in 0..3 {
        assert!(matches!(upload(&s, &zst_like(500, i), "Ali", 1), ServerResponseExt::LogDone { .. }), "{i}");
    }
    let r = upload(&s, &data, "Ali", 1);
    assert_eq!(code_of(&r), Some(LOG_LIMIT), "{:?}", r);
    // per source: 12 an hour in all (the refused fourth of device 1 used none of them: 9 more fit, the 13th does not)
    for i in 0..9u32 {
        assert!(matches!(upload(&s, &zst_like(500, 10 + i as u8), "Bea", 10 + i), ServerResponseExt::LogDone { .. }), "{i}");
    }
    let r = upload(&s, &data, "Cem", 99);
    assert_eq!(code_of(&r), Some(LOG_LIMIT), "{:?}", r);
    // over the per-upload cap
    let big = lobby_with(mode::DEDICATED, Some(store_at(&scratch("big"), |_| {})), None, true);
    let mut r = begin_req(&data, "Ali", 1);
    if let ClientRequest::LogBegin { total, .. } = &mut r {
        *total = ls::MAX_UPLOAD + 1;
    }
    assert_eq!(code_of(&req(&big, &r)), Some(LOG_TOO_BIG));
    // the disk quota: three uploads of 40 KB under a 100 KB quota leave the newest two
    let dir = scratch("quota");
    let q = store_at(&dir, |c| c.max_bytes = 100_000);
    let s = lobby_with(mode::DEDICATED, Some(q.clone()), None, true);
    for i in 0..3u32 {
        assert!(matches!(upload(&s, &zst_like(40_000, i as u8), "Ali", i), ServerResponseExt::LogDone { .. }));
        std::thread::sleep(std::time::Duration::from_millis(1100)); // the file names carry the second
    }
    assert_eq!(q.usage().0, 2, "the oldest was evicted");
    assert!(q.usage().1 <= 100_000);
    // running uploads: eight at once, the ninth is LOG_BUSY
    let s = lobby_with(mode::DEDICATED, Some(store_at(&scratch("busy"), |c| c.active_per_source = 100)), None, true);
    let mut ups = Vec::new();
    for i in 0..ls::ACTIVE_MAX as u32 {
        let ServerResponseExt::LogReady { up, .. } = req(&s, &begin_req(&data, "Ali", i)) else { panic!() };
        ups.push(up);
    }
    assert_eq!(code_of(&req(&s, &begin_req(&data, "Ali", 50))), Some(LOG_BUSY));
}

// ------------------------------------------------------------------ the server replays of the same time

fn synth(epoch: u32, n: u32, seed: u8) -> Capture {
    // the setup block names Ali, Bea, Cem, Dov; same shape as tests/replays.rs `synth`
    let mut sets = Vec::new();
    let mut rng = 0x1234_5678u32 ^ seed as u32;
    for i in 0..n {
        rng = blt2_net::splr::lcg(rng);
        let mut d = vec![0u8; 4 * 32];
        for a in 0..4usize {
            let r = &mut d[a * 32..a * 32 + 32];
            r[0] = a as u8;
            r[4] = ((i / 16) as u8).wrapping_mul(seed | 1).wrapping_add(a as u8);
            r[12..16].copy_from_slice(&rng.to_le_bytes());
        }
        sets.push((i, 0x0Fu16, d, i as u64 * 16_715 + 1_000_000));
    }
    let batches = blt2_net::relay::spect::store_batches(blt2_net::spect_codec::default_encoder(), epoch, 32, &sets);
    let open = SpecOpen { ds_epoch: epoch, bss_epoch: 2, port: 15, l: 2, aid_bitmap: 0x0F, data_len: 32, ds_flags: 0, host_engine: host_engine::JIT_A64, spec_flags: 0, codec: CODEC_SPLR1, first_n: 0, live_n: 0 };
    let mut entries = [([0u8; 6], [0u8; 30]); 8];
    for a in 0..4 {
        entries[a] = ([0xAA, 0, 0, 0, 0, a as u8], [0x55; 30]);
    }
    let mut records = vec![SpectRecord::Assoc(SpecAssoc { ds_epoch: epoch, at_n: 0, tables: vec![AssocTable { bss_epoch: 2, aid_mask: 0x0F, kind: table_kind::MATCH, entries }] })];
    let mut block = vec![0u8; SETUP_BYTES];
    for (aid, name) in ["Ali", "Bea", "Cem", "Dov"].iter().enumerate() {
        let o = rs::SETUP_ENTRY * aid;
        block[o] = 0x10 + aid as u8;
        block[o + 1] = 2;
        for (i, u) in name.encode_utf16().take(rs::SETUP_NAME_UNITS).enumerate() {
            block[o + rs::SETUP_NAME_OFF + 2 * i..o + rs::SETUP_NAME_OFF + 2 * i + 2].copy_from_slice(&u.to_le_bytes());
        }
        for t in 0..rs::SETUP_TOKEN_LEN {
            block[o + rs::SETUP_TOKEN_OFF + t] = 0xC0 | (aid as u8 * 16 + t as u8);
        }
    }
    block[rs::SETUP_MEMBERS_OFF] = 0x0F;
    block[rs::SETUP_RULE_OFF..rs::SETUP_RULE_OFF + 2].copy_from_slice(&[0x44, 0x36]);
    block[rs::SETUP_SEED_OFF..rs::SETUP_SEED_OFF + 4].copy_from_slice(&0x0000_A8DCu32.to_le_bytes());
    for (i, (first_n, count, flags, data)) in batches.into_iter().enumerate() {
        records.push(SpectRecord::Sets(SpecSets { ds_epoch: epoch, first_n, count, flags, codec: CODEC_SPLR1, t_us: first_n as u64 * 16_715, live_n: 0, data }));
        if i == 0 {
            records.push(SpectRecord::Setup(SpecSetup { ds_epoch: epoch, at_n: count as u32, block: block.clone() }));
        }
    }
    records.push(SpectRecord::Event(SpecEvent { ds_epoch: epoch, n: n - 1, kind: ev::CLOSE, aid: ev::NO_AID, reason: 0, arg: 0 }));
    let bytes = records.iter().map(|r| r.encode_body().len() + 64).sum();
    Capture { open, records, last_n: Some(n - 1), end: rs::END_CLOSE, watch8: *b"WATCH-B5", sim8: None, bytes, joined: Vec::new(), points_room: None, talk: Vec::new() }
}

#[test]
fn a_stored_upload_names_the_server_replays_of_the_same_time() {
    let dir = scratch("near");
    let rstore = {
        Store::open(StoreConfig::new(dir.join("replays"))).unwrap()
    };
    // three matches: 20:00 (the night), 20:30 (the night), the day before; each ~22 s long, players Ali Bea Cem Dov
    let night = 1_796_000_000u64;
    let mut ids = Vec::new();
    for (k, t) in [night + 600, night + 2400, night - 86_400].into_iter().enumerate() {
        let Outcome::Stored(id) = rstore.ingest(&synth(100 + k as u32, 1300, 3 + k as u8), t) else { panic!() };
        ids.push(blt2_net::util::hex(&id));
    }
    let logs = store_at(&dir, |_| {});
    let s = lobby_with(mode::DEDICATED, Some(logs), Some(rstore.clone()), true);
    let data = zst_like(2000, 1);
    // the log spans night .. night + 1 h (begin_req): the first two matches, newest first; "ali" matches case-insensitively
    let r = upload(&s, &data, "ali", 1);
    assert!(matches!(r, ServerResponseExt::LogDone { .. }), "{:?}", r);
    let json = std::fs::read_dir(dir.join("logs")).unwrap().flatten().find(|e| e.file_name().to_string_lossy().ends_with(".json")).unwrap().path();
    let m: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(json).unwrap()).unwrap();
    assert_eq!(m["matches"], serde_json::json!([ids[1], ids[0]]));
    // a name that played in none of them: no match is named
    std::fs::remove_dir_all(dir.join("logs")).unwrap();
    let logs = store_at(&dir, |_| {});
    let s = lobby_with(mode::DEDICATED, Some(logs), Some(rstore), true);
    assert!(matches!(upload(&s, &data, "Zed", 1), ServerResponseExt::LogDone { .. }));
    let json = std::fs::read_dir(dir.join("logs")).unwrap().flatten().find(|e| e.file_name().to_string_lossy().ends_with(".json")).unwrap().path();
    let m: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(json).unwrap()).unwrap();
    assert_eq!(m["matches"], serde_json::json!([]));
}

// ------------------------------------------------------------------ golden lines (C++ checks them)

fn golden_path(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden").join(name)
}

fn check_golden(name: &str, text: &str) {
    let path = golden_path(name);
    if std::env::var("BLT2_GOLDEN_REGEN").is_ok() {
        std::fs::write(&path, text).unwrap();
    }
    let want = std::fs::read_to_string(&path).expect("golden file (BLT2_GOLDEN_REGEN=1 writes it)");
    assert_eq!(text, want, "{}", name);
}

#[test]
fn log_lines_golden() {
    let mut strip = BTreeMap::new();
    strip.insert("home".to_string(), 3);
    strip.insert("lan_ip".to_string(), 12);
    strip.insert("mac".to_string(), 0);
    let sha = "ab".repeat(32);
    let reqs = vec![
        ClientRequest::LogBegin {
            total: 123_456,
            sha256: sha.clone(),
            raw: 1_234_567,
            player: "Ali".into(),
            room: "ODA-005".into(),
            dev: "5f".repeat(16),
            os: "macos".into(),
            build: "3.6.0 (2250)".into(),
            net: "0123456789abcdef".into(),
            t0: 1_796_000_000,
            t1: 1_796_003_600,
            strip,
            files: vec!["app20.log".into(), "app20.prev.log".into()],
        },
        ClientRequest::LogBegin { total: 100, sha256: "00".repeat(32), raw: 0, player: "Ş\"ç ğ".into(), room: "".into(), dev: "a0".repeat(16), os: "android".into(), build: "".into(), net: "".into(), t0: 0, t1: 0, strip: BTreeMap::new(), files: vec![] },
        ClientRequest::LogPart { up: "0011223344556677".repeat(2), offset: 0, data: "28b52ffd0123".into() },
        ClientRequest::LogPart { up: "0011223344556677".repeat(2), offset: 16384, data: "ff".into() },
    ];
    let up = "0011223344556677".repeat(2);
    let mut resps = vec![
        ServerResponseExt::LogReady { up: up.clone(), part_max: ls::PART_MAX as u32, max_bytes: ls::MAX_UPLOAD },
        ServerResponseExt::LogAck { up: up.clone(), next: 16384 },
        ServerResponseExt::LogDone { up: up.clone(), id: "00112233".into(), bytes: 123_456 },
    ];
    for e in [ls::LogErr::Bad, ls::LogErr::TooBig, ls::LogErr::Limit, ls::LogErr::Full, ls::LogErr::Busy] {
        resps.push(lobby_logs::refusal(e));
    }
    resps.push(ServerResponseExt::Error { message: lobby_logs::ERR_LOG_OFF.into(), code: Some(LOG_OFF.into()) });
    // a 3.5 server's answer to a line it does not know: no code
    resps.push(ServerResponseExt::Error { message: "Gecersiz istek.".into(), code: None });
    let mut text = String::from("# H-GUNLUK-YUKLE lobby lines (docs/v36/H-GUNLUK-YUKLE.md); REQ = app to server, RESP = server to app. Synthetic.\n");
    for r in &reqs {
        text.push_str(&format!("REQ  {}\n", serde_json::to_string(r).unwrap()));
    }
    for r in &resps {
        text.push_str(&format!("RESP {}\n", serde_json::to_string(r).unwrap()));
    }
    check_golden("lobby_logs.txt", &text);
    for l in text.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            let r: ClientRequest = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
            assert!(lobby_logs::is_log_request(&r));
        } else {
            let r: ServerResponseExt = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
            let _v31: ServerResponse = r.into();
        }
    }
    // a LogBegin without the optional fields reads (a thin client), every default empty
    let r: ClientRequest = serde_json::from_str(&format!(r#"{{"LogBegin":{{"total":5,"sha256":"{}"}}}}"#, sha)).unwrap();
    assert!(matches!(r, ClientRequest::LogBegin { raw: 0, ref player, ref files, .. } if player.is_empty() && files.is_empty()));
}

/// An older server cannot read a log line (it answers "Gecersiz istek." with no code, which is what the app reads as "this server
/// does not take logs"); the launcher's own 3.0-era protocol types refuse them too; none of the old requests reads as a log request.
#[test]
fn old_protocol_types_refuse_log_lines() {
    let golden = std::fs::read_to_string(golden_path("lobby_logs.txt")).unwrap();
    for l in golden.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            assert!(serde_json::from_str::<old::ClientRequest>(j).is_err(), "the old enum read {}", j);
        } else if !j.starts_with(r#"{"Error""#) {
            assert!(serde_json::from_str::<old::ServerResponse>(j).is_err(), "the old enum read {}", j);
        }
    }
    for j in [r#""ListRooms""#, r#"{"CreateRoom":{"room_name":"Oda","player_name":"Ali","client_ip_override":null}}"#, r#"{"ListReplays":{"page":0}}"#] {
        if let Ok(r) = serde_json::from_str::<ClientRequest>(j) {
            assert!(!lobby_logs::is_log_request(&r));
        }
    }
    assert!(lobby_logs::answer(&ClientRequest::ListRooms, None, None, "127.0.0.1".parse::<IpAddr>().unwrap(), true).is_none());
}
