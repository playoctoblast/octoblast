//! 3.6 DURUM-ROLE gate bridge (`docs/v36/DURUM-ROLE.md`): the relay path of the round-start state transfer between a
//! real host app and a real loading app, before the app's own network side exists (job 5). 127.0.0.1 only.
//!
//! ```text
//! durum_bridge --server 127.0.0.1:PORT --seat FILE --out DIR --in DIR --app-log FILE --report FILE
//!              [--joins N] [--secs S] [--refuse-first] [--slow-first] [--faults sha,identity,size,game] [--name NAME]
//! ```
//! * the HOST side: reads the host app's lobby seat (`BLT2_DURUM_TEST_LOBBY` FILE: "room slot token watch"), registers
//!   as the match parent's uploader (`SeedHost`), and uploads every container the host's core writes to `--out`
//!   (`BLT2_DURUM_TEST_OUT`: index.txt "R|J epoch n file base") as SPEC_SEED OPEN / DATA / END, one at a time, each
//!   waiting for the relay's STATUS; it answers the newcomers' questions (`SeedPoll` -> `JoinAnswer`; with
//!   `--refuse-first` the first question is answered no);
//! * the NEWCOMER side: a new player (`SpectateRoom` mode "take" with `seed`), asked, granted, receives the round's base
//!   and its J (checked: sha256, and byte-equal to the host's own file of the same key), asks for the set stream from J
//!   on, and hands both containers to the loading app (`--in`, its `BLT2_DURUM_TEST_IN`); once the app's log shows that
//!   J LOADED it sends READY; at the next round start it is done, leaves and asks again, up to `--joins` times;
//! * `--slow-first`: the first granted newcomer hands nothing to the app and sends no READY, so the relay's round start
//!   finds it still on its J (MISSED); it stays and takes the next round's J;
//! * `--faults`: before the first J(s) the uploader sends crafted copies, one per kind, each of which the relay must
//!   refuse (sha: a wrong sha256, BAD_SHA; identity: another watch, IDENTITY; size: over the cap, TOO_LARGE; game: the
//!   container's game SHA-1 changed, IDENTITY), and then the real one.
//!
//! The report (JSON) lists every upload and every join with its timings, STATUS codes and checks.

use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{Read, Seek, SeekFrom, Write};
use std::net::{SocketAddr, UdpSocket};
use std::path::{Path, PathBuf};
use std::time::Duration;

use sha2::{Digest, Sha256};

use blt2_net::lobby_chan::line_roundtrip;
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::{request_line, ClientRequest, RequestExt};
use blt2_net::seed_wire::*;
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::{req_flags, SpecReq};
use blt2_net::util::{unhex, unix_ms, Args, Clock};
use serde_json::{json, Value};

fn die(m: &str) -> ! {
    eprintln!("durum_bridge: {m}");
    std::process::exit(2)
}

fn lobby(addr: SocketAddr, req: &ClientRequest, ext: &RequestExt) -> Value {
    let line = request_line(req, ext) + "\n";
    match line_roundtrip(addr, line.as_bytes(), Duration::from_secs(3)) {
        Some(s) => serde_json::from_str(s.trim()).unwrap_or_else(|_| json!({"Raw": s.trim()})),
        None => json!({"Raw": "no answer"}),
    }
}

fn err_code(v: &Value) -> Option<String> {
    v.get("Error").map(|e| e.get("code").and_then(|c| c.as_str()).unwrap_or("?").to_string())
}

/// (spect, spect_token, ticket, relay address)
fn spectating(v: &Value, lobby_addr: SocketAddr) -> Option<(u8, String, Ticket, SocketAddr)> {
    let s = v.get("Spectating")?;
    let spect = s.get("spect")?.as_u64()? as u8;
    let tok = s.get("spect_token")?.as_str()?.to_string();
    let l = s.get("launch")?;
    let t = Ticket::parse(l.get("ticket")?.as_str()?)?;
    let relay = match l.get("relay_addr").and_then(|r| r.as_str()) {
        Some(r) => r.parse().ok().or_else(|| r.parse::<std::net::IpAddr>().ok().map(|ip| SocketAddr::new(ip, lobby_addr.port())))?,
        None => lobby_addr,
    };
    if !relay.ip().is_loopback() {
        return None;
    }
    Some((spect, tok, t, relay))
}

struct Udp {
    sock: UdpSocket,
    peer: SocketAddr,
    c: SpectClient,
}

impl Udp {
    fn new(peer: SocketAddr, cfg: SpectClientConfig) -> Udp {
        let sock = UdpSocket::bind("127.0.0.1:0").unwrap_or_else(|_| die("bind"));
        sock.set_nonblocking(true).ok();
        Udp { sock, peer, c: SpectClient::new(cfg) }
    }
    fn pump(&mut self, now: u64) {
        let mut buf = [0u8; 2048];
        while let Ok((n, from)) = self.sock.recv_from(&mut buf) {
            if from == self.peer {
                self.c.on_datagram(now, &buf[..n]);
            }
        }
        for d in self.c.poll(now) {
            let _ = self.sock.send_to(&d, self.peer);
        }
    }
    fn bye(&mut self, now: u64) {
        for d in self.c.leave(now) {
            let _ = self.sock.send_to(&d, self.peer);
        }
    }
}

/// One container to upload or one received: the host's index line.
#[derive(Clone)]
struct Line {
    kind: String,
    e: u32,
    n: u32,
    file: String,
    base: String,
}

fn read_index(dir: &Path) -> Vec<Line> {
    let s = fs::read_to_string(dir.join("index.txt")).unwrap_or_default();
    s.lines()
        .filter_map(|l| {
            let t: Vec<&str> = l.split_whitespace().collect();
            if t.len() < 5 {
                return None;
            }
            Some(Line { kind: t[0].into(), e: t[1].parse().ok()?, n: t[2].parse().ok()?, file: t[3].into(), base: t[4].into() })
        })
        .collect()
}

fn parse_key(name: &str) -> Option<(u32, u32)> {
    // R_e<E>_n<N>.b2dz
    let s = name.strip_suffix(".b2dz")?;
    let (_, rest) = s.split_once("_e")?;
    let (e, n) = rest.split_once("_n")?;
    Some((e.parse().ok()?, n.parse().ok()?))
}

/// The newcomer's containers as received (OPEN .. END, checked).
fn received(c: &SpectClient, from: usize) -> (Vec<(SeedOpen, Vec<u8>, bool)>, Vec<(u8, u32, u32)>) {
    let mut out = Vec::new();
    let mut st = Vec::new();
    let mut cur: Option<(SeedOpen, Vec<u8>)> = None;
    for r in &c.seeds[from.min(c.seeds.len())..] {
        match r {
            SeedRec::Open(o) => cur = Some((o.clone(), Vec::new())),
            SeedRec::Data { xfer, offset, data } => {
                if let Some((o, b)) = cur.as_mut() {
                    if *xfer == o.xfer && *offset as usize == b.len() {
                        b.extend_from_slice(data);
                    }
                }
            }
            SeedRec::End { xfer, size } => {
                if let Some((o, b)) = cur.take() {
                    let ok = *xfer == o.xfer && *size as usize == b.len() && <[u8; 32]>::from(Sha256::digest(&b)) == o.sha256;
                    out.push((o, b, ok));
                }
            }
            SeedRec::Status { code, ds_epoch, n, .. } => st.push((*code, *ds_epoch, *n)),
            SeedRec::Ready { .. } => {}
        }
    }
    (out, st)
}

fn status_name(c: u8) -> &'static str {
    match c {
        status::STORED => "STORED",
        status::TOO_LARGE => "TOO_LARGE",
        status::BAD_SHA => "BAD_SHA",
        status::IDENTITY => "IDENTITY",
        status::NO_SESSION => "NO_SESSION",
        status::NO_BASE => "NO_BASE",
        status::FULL => "FULL",
        status::BAD_DATA => "BAD_DATA",
        status::TIMEOUT => "TIMEOUT",
        status::HEADER => "HEADER",
        status::MISSED => "MISSED",
        status::HOST_GONE => "HOST_GONE",
        status::MATCH_END => "MATCH_END",
        status::REFUSED => "REFUSED",
        status::GRANTED => "GRANTED",
        status::FAILED => "FAILED",
        status::READY_OK => "READY_OK",
        status::READY_BAD => "READY_BAD",
        _ => "?",
    }
}

/// The app log, followed from where it was: the J files it LOADED / refused.
struct LogTail {
    path: PathBuf,
    pos: u64,
    loaded: BTreeSet<String>,
    refused: BTreeMap<String, String>,
}

impl LogTail {
    fn poll(&mut self) {
        let Ok(mut f) = fs::File::open(&self.path) else { return };
        if f.seek(SeekFrom::Start(self.pos)).is_err() {
            return;
        }
        let mut s = String::new();
        if f.read_to_string(&mut s).is_err() {
            return;
        }
        let Some(cut) = s.rfind('\n') else { return };
        self.pos += cut as u64 + 1;
        for l in s[..cut].lines() {
            if let Some(i) = l.find("[durum] joiner: J ") {
                let rest = &l[i + "[durum] joiner: J ".len()..];
                let file = rest.split_whitespace().next().unwrap_or("").to_string();
                if rest.contains(" LOADED ") {
                    self.loaded.insert(file);
                } else if rest.contains("not loaded") || rest.contains("failed after the load") {
                    self.refused.insert(file, rest.chars().take(200).collect());
                }
            }
        }
    }
}

#[derive(PartialEq, Clone, Copy, Debug)]
enum Phase {
    Idle,
    Asked,
    Granted,
    Written,
    Ready,
    Leaving,
}

fn main() {
    let args = Args::from_env();
    let server: SocketAddr = args.get("--server").and_then(|s| s.parse().ok()).unwrap_or_else(|| die("--server 127.0.0.1:PORT"));
    if !server.ip().is_loopback() {
        die("127.0.0.1 only (never a remote server)");
    }
    let seat_file = PathBuf::from(args.get("--seat").unwrap_or_else(|| die("--seat FILE")));
    let out_dir = PathBuf::from(args.get("--out").unwrap_or_else(|| die("--out DIR")));
    let in_dir = PathBuf::from(args.get("--in").unwrap_or_else(|| die("--in DIR")));
    let report = PathBuf::from(args.get("--report").unwrap_or_else(|| die("--report FILE")));
    let app_log = PathBuf::from(args.get("--app-log").unwrap_or_else(|| die("--app-log FILE")));
    let joins_max: usize = args.parse("--joins", 4usize);
    let secs: f64 = args.parse("--secs", 900.0);
    let refuse_first = args.has("--refuse-first");
    let mut slow = args.has("--slow-first");
    let mut faults: Vec<String> = args.get("--faults").map(|f| f.split(',').filter(|x| !x.is_empty()).map(String::from).collect()).unwrap_or_default();
    let name = args.get("--name").unwrap_or_else(|| "Yeni".into());
    fs::create_dir_all(&in_dir).ok();
    let clock = Clock::new();
    let end = (secs * 1e6) as u64;
    let t0_ms = unix_ms();
    let mut sid_n = 0u64;
    let mut sid = || {
        sid_n += 1;
        (t0_ms << 8) ^ sid_n ^ 0xD0_0000_0000
    };
    let mut rep = json!({"uploads": [], "joins": [], "errors": [], "answers": []});
    let save = |rep: &Value| {
        if let Ok(mut f) = fs::File::create(&report) {
            let _ = f.write_all(serde_json::to_string_pretty(rep).unwrap_or_default().as_bytes());
        }
    };
    let push = |rep: &mut Value, k: &str, v: Value| {
        rep[k].as_array_mut().unwrap().push(v);
    };

    // ── the host's seat ──
    let (room, slot, token, watch) = loop {
        if clock.now_us() > end {
            die("no seat file");
        }
        if let Ok(s) = fs::read_to_string(&seat_file) {
            let t: Vec<&str> = s.split_whitespace().collect();
            if t.len() == 4 && t[3].len() == 64 {
                break (t[0].to_string(), t[1].parse::<u8>().unwrap_or(0), t[2].to_string(), t[3].to_string());
            }
        }
        std::thread::sleep(Duration::from_millis(200));
    };
    let mut watch8 = [0u8; 8];
    watch8.copy_from_slice(&unhex(&watch[..16]).unwrap_or_else(|| die("watch")));
    eprintln!("durum_bridge: seat room {room} slot {slot}");

    // ── the ROM SHA-1 the room's members announced: the game SHA-1 of the host's first container ──
    let rom: [u8; 20] = loop {
        if clock.now_us() > end {
            die("no container from the host");
        }
        if let Some(l) = read_index(&out_dir).first() {
            if let Ok(b) = fs::read(out_dir.join(&l.file)) {
                if let Some(g) = box_head(&b).and_then(|h| box_game_sha1(&b, &h)).and_then(|g| unhex(&g)) {
                    if g.len() == 20 {
                        let mut r = [0u8; 20];
                        r.copy_from_slice(&g);
                        break r;
                    }
                }
            }
        }
        std::thread::sleep(Duration::from_millis(200));
    };

    // ── the uploader: SeedHost (retried until the match runs) ──
    let host_req = ClientRequest::SeedHost { room_id: room.clone(), slot, player_token: Some(token.clone()), watch: watch.clone() };
    let (hspect, htok, hticket, relay) = loop {
        if clock.now_us() > end {
            die("SeedHost never answered Spectating");
        }
        let v = lobby(server, &host_req, &RequestExt::default());
        if let Some(x) = spectating(&v, server) {
            break x;
        }
        eprintln!("durum_bridge: SeedHost: {}", err_code(&v).unwrap_or_else(|| v.to_string()));
        std::thread::sleep(Duration::from_millis(1000));
    };
    let mut ucfg = SpectClientConfig::new(hticket, sid(), unix_ms(), watch8, rom);
    ucfg.no_req = true;
    let mut up = Udp::new(relay, ucfg);
    // the host's index lines uploaded so far (by line: a container captured again under the same key, e.g. after the
    // host's own test load, is a new line and goes up again, as job 4 hands every container latest() gives)
    let mut up_next = 0usize;
    let mut up_q: Vec<SeedRec> = Vec::new();
    let mut up_cur: Option<(u32, Line, u64, usize, Option<String>)> = None; // xfer, line, start, size, fault
    let mut up_seen = 0usize;
    let mut xfer = 0u32;
    let mut last_poll_host = 0u64;
    let mut last_seedpoll = 0u64;
    let mut answered: BTreeSet<u8> = BTreeSet::new();
    let mut refused_once = false;

    // ── the newcomer ──
    let mut nc: Option<Udp> = None;
    let mut nc_reg: Option<(u8, String)> = None;
    let mut phase = Phase::Idle;
    let mut joins: Vec<Value> = Vec::new();
    let mut cur_join: Option<Value> = None;
    let mut nc_seen = 0usize;
    let mut last_poll_nc = 0u64;
    let mut next_ask = 0u64;
    let mut wrote: Option<(String, (u32, u32))> = None; // J file name written, key
    let mut tail = LogTail { path: app_log, pos: 0, loaded: BTreeSet::new(), refused: BTreeMap::new() };
    let mut stored_r = 0usize;
    let mut stored_r_at_ready = 0usize;
    let mut last_save = 0u64;
    let take_ext = RequestExt { seed: true, ..Default::default() };

    while clock.now_us() < end {
        let now = clock.now_us();
        up.pump(now);
        if let Some(n) = nc.as_mut() {
            n.pump(now);
        }
        if matches!(up.c.state, SpectClientState::Rejected(_) | SpectClientState::Closed(_)) {
            // the relay closed the match parent's session: the match ended (BYE) or it refused the session
            rep["uploader_end"] = json!(format!("{:?}", up.c.state));
            if matches!(up.c.state, SpectClientState::Rejected(_)) {
                push(&mut rep, "errors", json!(format!("uploader session refused: {:?}", up.c.state)));
            }
            break;
        }

        // ── upload: one container at a time ──
        if up_cur.is_none() && up.c.state == SpectClientState::Established {
            let idx = read_index(&out_dir);
            if let Some(l) = idx.get(up_next).cloned() {
                let fault = if l.kind == "J" && !faults.is_empty() { Some(faults.remove(0)) } else { None };
                if fault.is_none() {
                    up_next += 1;
                }
                if let Ok(mut b) = fs::read(out_dir.join(&l.file)) {
                    let h = box_head(&b);
                    if let (Some("game"), Some(h)) = (fault.as_deref(), h.as_ref()) {
                        // the game SHA-1 hex: one digit changed (a container of another game)
                        let at = SEED_BOX_HEAD + h.ls as usize + h.lc as usize;
                        if at < b.len() {
                            b[at] = if b[at] == b'0' { b'1' } else { b'0' };
                        }
                    }
                    let (bk, pt) = h.as_ref().map(|h| (h.kind, h.point)).unwrap_or((0, 0));
                    let base = if l.base == "-" { (0, 0) } else { parse_key(&l.base).unwrap_or((0, 0)) };
                    xfer += 1;
                    let mut o = SeedOpen {
                        box_kind: bk,
                        point: pt,
                        xfer,
                        ds_epoch: l.e,
                        n: l.n,
                        size: b.len() as u32,
                        sha256: Sha256::digest(&b).into(),
                        base_epoch: base.0,
                        base_n: base.1,
                        watch8,
                    };
                    let whole = match fault.as_deref() {
                        Some("sha") => {
                            o.sha256[0] ^= 0xFF;
                            true
                        }
                        Some("identity") => {
                            o.watch8[0] ^= 0xFF;
                            false
                        }
                        Some("size") => {
                            o.size = if o.box_kind == box_kind::FULL { SEED_FULL_MAX } else { SEED_DELTA_MAX } as u32 + 1;
                            false
                        }
                        _ => true,
                    };
                    up_q.push(SeedRec::Open(o));
                    if whole {
                        for (k, c) in b.chunks(SEED_DATA_MAX).enumerate() {
                            up_q.push(SeedRec::Data { xfer, offset: (k * SEED_DATA_MAX) as u32, data: c.to_vec() });
                        }
                        up_q.push(SeedRec::End { xfer, size: b.len() as u32 });
                    }
                    up_q.reverse();
                    up_cur = Some((xfer, l, now, b.len(), fault));
                }
            }
        }
        while let Some(r) = up_q.last() {
            if !up.c.send_seed(r) {
                break;
            }
            up_q.pop();
        }
        for r in &up.c.seeds[up_seen.min(up.c.seeds.len())..] {
            if let SeedRec::Status { code, xfer: x, .. } = r {
                if let Some((cx, l, t, size, fault)) = up_cur.as_ref() {
                    if x == cx {
                        if *code == status::STORED && l.kind == "R" && fault.is_none() {
                            stored_r += 1;
                        }
                        push(
                            &mut rep,
                            "uploads",
                            json!({"kind": l.kind, "e": l.e, "n": l.n, "file": l.file, "bytes": size, "status": status_name(*code),
                                   "secs": (now - t) as f64 / 1e6, "fault": fault}),
                        );
                        up_cur = None;
                        up_q.clear();
                    }
                }
            }
        }
        up_seen = up.c.seeds.len();

        // ── lobby keepalive of the uploader, the host's answers ──
        if now - last_poll_host > 3_000_000 {
            last_poll_host = now;
            let v = lobby(server, &ClientRequest::PollSpectate { room_id: room.clone(), spect: hspect, spect_token: htok.clone() }, &RequestExt::default());
            if let Some(c) = err_code(&v) {
                push(&mut rep, "errors", json!(format!("PollSpectate (uploader): {c}")));
                if c == "SPECT_NOT_FOUND" {
                    break; // the match is over
                }
            }
        }
        if now - last_seedpoll > 400_000 {
            last_seedpoll = now;
            let v = lobby(server, &ClientRequest::SeedPoll { room_id: room.clone(), slot, player_token: Some(token.clone()) }, &RequestExt::default());
            if let Some(js) = v.get("SeedState").and_then(|s| s.get("joins")).and_then(|j| j.as_array()) {
                for j in js {
                    let sp = j.get("spect").and_then(|x| x.as_u64()).unwrap_or(255) as u8;
                    let st = j.get("state").and_then(|x| x.as_str()).unwrap_or("");
                    if st != "asked" {
                        answered.remove(&sp); // a later newcomer may get the same index
                    }
                    if st == "asked" && !answered.contains(&sp) {
                        answered.insert(sp);
                        let accept = !(refuse_first && !refused_once);
                        refused_once = true;
                        let a = lobby(
                            server,
                            &ClientRequest::JoinAnswer { room_id: room.clone(), slot, player_token: Some(token.clone()), spect: sp, accept },
                            &RequestExt::default(),
                        );
                        push(&mut rep, "answers", json!({"spect": sp, "accept": accept, "t": now as f64 / 1e6, "answer": a}));
                    }
                }
            }
        }

        // ── the newcomer ──
        tail.poll();
        match phase {
            Phase::Idle if joins.len() < joins_max && now >= next_ask && stored_r > 0 => {
                let v = lobby(
                    server,
                    &ClientRequest::SpectateRoom {
                        room_id: room.clone(),
                        player_name: name.clone(),
                        client_build: None,
                        net_proto: None,
                        watch: watch.clone(),
                        mode: "take".into(),
                    },
                    &take_ext,
                );
                if let Some((sp, tok, t, relay)) = spectating(&v, server) {
                    let mut cfg = SpectClientConfig::new(t, sid(), unix_ms(), watch8, rom);
                    cfg.no_req = true;
                    nc = Some(Udp::new(relay, cfg));
                    nc_reg = Some((sp, tok));
                    nc_seen = 0;
                    phase = Phase::Asked;
                    cur_join = Some(json!({"k": joins.len() + 1, "spect": sp, "asked": now as f64 / 1e6, "round_r": stored_r}));
                } else {
                    push(&mut rep, "errors", json!(format!("SpectateRoom take: {}", err_code(&v).unwrap_or_else(|| v.to_string()))));
                    next_ask = now + 2_000_000;
                }
            }
            Phase::Asked | Phase::Granted => {
                let n = nc.as_mut().unwrap();
                let (boxes, st) = received(&n.c, nc_seen);
                let j = cur_join.as_mut().unwrap();
                if slow && phase == Phase::Granted && st.iter().any(|s| s.0 == status::MISSED) {
                    // --slow-first: the relay moved it to the next round; it forgets what it got and goes on
                    j["missed"] = json!(now as f64 / 1e6);
                    j["slow"] = json!(true);
                    slow = false;
                    // from the record after that MISSED on (the next round's base may already be behind it)
                    let from = nc_seen.min(n.c.seeds.len());
                    if let Some(i) = n.c.seeds[from..].iter().position(|r| matches!(r, SeedRec::Status { code: status::MISSED, .. })) {
                        nc_seen = from + i + 1;
                    }
                    continue; // what it got before the MISSED is not this round's: look again with the new view
                } else if let Some(&(c, ..)) = st.iter().find(|s| s.0 != status::GRANTED) {
                    j["status"] = json!(status_name(c));
                    j["end"] = json!(now as f64 / 1e6);
                    phase = Phase::Leaving;
                } else if st.iter().any(|s| s.0 == status::GRANTED) && phase == Phase::Asked {
                    j["granted"] = json!(now as f64 / 1e6);
                    phase = Phase::Granted;
                }
                if phase == Phase::Granted && !slow {
                    // the base (full R) and the J (its delta) both here: check, write, ask for the stream
                    let base = boxes.iter().rev().find(|b| b.0.point == point::R);
                    let jb = boxes.iter().rev().find(|b| b.0.point == point::J);
                    if let (Some(rb), Some(jb)) = (base, jb) {
                        if jb.0.base_key() == rb.0.key() {
                            let same = |o: &SeedOpen, b: &[u8]| {
                                let p = if o.point == point::R { "R" } else { "J" };
                                fs::read(out_dir.join(format!("{}_e{}_n{}.b2dz", p, o.ds_epoch, o.n))).map(|h| h == b).unwrap_or(false)
                            };
                            let rn = format!("relay_R_e{}_n{}.b2dz", rb.0.ds_epoch, rb.0.n);
                            let jn = format!("relay_J_e{}_n{}.b2dz", jb.0.ds_epoch, jb.0.n);
                            let ok_w = fs::write(in_dir.join(&rn), &rb.1).is_ok() && fs::write(in_dir.join(&jn), &jb.1).is_ok();
                            if let Ok(mut f) = fs::OpenOptions::new().create(true).append(true).open(in_dir.join("index.txt")) {
                                let _ = writeln!(f, "R {} {} {} -", rb.0.ds_epoch, rb.0.n, rn);
                                let _ = writeln!(f, "J {} {} {} {}", jb.0.ds_epoch, jb.0.n, jn, rn);
                            }
                            j["base"] = json!([rb.0.ds_epoch, rb.0.n, rb.1.len(), rb.2, same(&rb.0, &rb.1)]);
                            j["j"] = json!([jb.0.ds_epoch, jb.0.n, jb.1.len(), jb.2, same(&jb.0, &jb.1)]);
                            j["written"] = json!(now as f64 / 1e6);
                            j["write_ok"] = json!(ok_w);
                            j["boxes_received"] = json!(boxes.len());
                            n.c.request(SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: jb.0.ds_epoch, resume_n: jb.0.n });
                            wrote = Some((jn, jb.0.key()));
                            phase = Phase::Written;
                        }
                    }
                }
            }
            Phase::Written => {
                let (jn, key) = wrote.clone().unwrap();
                let j = cur_join.as_mut().unwrap();
                let n = nc.as_mut().unwrap();
                if tail.loaded.contains(&jn) {
                    j["loaded"] = json!(now as f64 / 1e6);
                    let ok = n.c.send_seed(&SeedRec::Ready { ds_epoch: key.0, n: key.1 });
                    j["ready_sent"] = json!(ok);
                    stored_r_at_ready = stored_r;
                    phase = Phase::Ready;
                } else if let Some(why) = tail.refused.get(&jn) {
                    j["app_refused"] = json!(why);
                    phase = Phase::Leaving;
                }
                let (_, st) = received(&n.c, nc_seen);
                if let Some(&(c, ..)) = st.iter().find(|s| !matches!(s.0, status::GRANTED)) {
                    j["status"] = json!(status_name(c));
                    phase = Phase::Leaving;
                }
            }
            Phase::Ready => {
                let n = nc.as_mut().unwrap();
                let (_, st) = received(&n.c, nc_seen);
                let j = cur_join.as_mut().unwrap();
                let codes: Vec<&str> = st.iter().map(|s| status_name(s.0)).collect();
                j["statuses"] = json!(codes);
                // done = the next round's R stored after the READY (the relay marks the newcomer done there)
                if st.iter().any(|s| s.0 != status::GRANTED && s.0 != status::READY_OK) {
                    phase = Phase::Leaving;
                } else if stored_r > stored_r_at_ready {
                    j["done_round"] = json!(now as f64 / 1e6);
                    phase = Phase::Leaving;
                }
                let key = wrote.as_ref().map(|w| w.1).unwrap_or((0, 0));
                let sets = n.c.sessions.iter().flat_map(|s| s.set_hashes.keys()).filter(|k| **k as u32 > key.1).count();
                j["sets_after_j"] = json!(sets);
            }
            Phase::Leaving => {
                let n = nc.as_mut().unwrap();
                let (_, st) = received(&n.c, nc_seen);
                let j = cur_join.as_mut().unwrap();
                j["statuses"] = json!(st.iter().map(|s| status_name(s.0)).collect::<Vec<_>>());
                j["errors"] = json!(n.c.errors.clone());
                j["left"] = json!(now as f64 / 1e6);
                n.bye(now);
                if let Some((sp, tok)) = nc_reg.take() {
                    answered.remove(&sp);
                    let _ = lobby(server, &ClientRequest::LeaveSpectate { room_id: room.clone(), spect: sp, spect_token: tok }, &RequestExt::default());
                }
                joins.push(cur_join.take().unwrap());
                rep["joins"] = json!(joins.clone());
                nc = None;
                wrote = None;
                phase = Phase::Idle;
                next_ask = now + 1_000_000;
            }
            _ => {}
        }
        if let (Some((sp, tok)), true) = (nc_reg.as_ref(), now - last_poll_nc > 3_000_000) {
            last_poll_nc = now;
            let v = lobby(server, &ClientRequest::PollSpectate { room_id: room.clone(), spect: *sp, spect_token: tok.clone() }, &RequestExt::default());
            if let Some(c) = err_code(&v) {
                push(&mut rep, "errors", json!(format!("PollSpectate (newcomer): {c}")));
            }
        }
        if now - last_save > 1_000_000 {
            last_save = now;
            let mut r = rep.clone();
            r["joins"] = json!(joins.iter().cloned().chain(cur_join.clone()).collect::<Vec<_>>());
            r["phase"] = json!(format!("{:?}", phase));
            save(&r);
        }
        std::thread::sleep(Duration::from_millis(2));
    }
    let now = clock.now_us();
    if let Some(n) = nc.as_mut() {
        n.bye(now);
    }
    up.bye(now);
    if let Some(j) = cur_join.take() {
        joins.push(j);
    }
    rep["joins"] = json!(joins);
    rep["uploader_errors"] = json!(up.c.errors.clone());
    rep["phase"] = json!("end");
    save(&rep);
    let _ = nc_seen;
}
