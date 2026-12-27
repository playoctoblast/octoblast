//! B5-1 (3.5): the server's match replays (`replay_store`, `lobby_replay`, the relay's captures; docs/v35/B5-1.md,
//! B5 addendum docs/v35/B5_PROTOCOL.md).
//!
//! - end to end: a match through the real relay with a live spectator, the session captured at its CLOSE, stored by
//!   the store, listed and downloaded through the REAL lobby over B2L/3 (127.0.0.1, an ephemeral port), and the bytes
//!   checked against what the live spectator received: every record equal (live_n aside), setup tokens and MACs
//!   sanitised, the decoded sets equal to the spectator's and the players';
//! - with the switch off nothing is captured and the members' and the spectator's streams are byte-identical to a run
//!   with the switch on (the store is a side channel, never a change of the room);
//! - the caps: disk (bytes), files, age (90 days), per file, the writer queue, the download budget; a store filled to
//!   its file cap (10,000) and the index memory; the same match once (exists / extended / conflict);
//! - crash safety: leftover temporary files, torn and foreign files, a restart, files the owner's tool removed;
//! - hostile requests: ids, offsets, pages; mutated files never panic the reader.

use std::collections::BTreeMap;
use std::net::{IpAddr, Ipv4Addr, SocketAddr, TcpListener};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::lobby::{self, Lobby, LobbyConfig};
use blt2_net::lobby_replay;
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig};
use blt2_net::replay_store::{self as rs, Capture, Outcome, PartError, Refuse, Store, StoreConfig};
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

// ------------------------------------------------------------------ scratch folders (inside the build tree)

fn scratch(name: &str) -> PathBuf {
    let base = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("b5_replays");
    let p = base.join(format!("{}-{}", name, std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    p
}

fn store_at(dir: &PathBuf, tweak: impl FnOnce(&mut StoreConfig)) -> Arc<Store> {
    let mut c = StoreConfig::new(dir.clone());
    tweak(&mut c);
    Store::open(c).unwrap()
}

// ------------------------------------------------------------------ the relay harness (as tests/spectate.rs)

const SECRET: &[u8] = b"b5 replay scenario secret";
const WATCH: [u8; 8] = *b"WATCH-B5";
const ROM: [u8; 20] = [0x5B; 20];

fn maddr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 7, 0, i as u8 + 1)), 21000)
}
fn saddr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 8, 0, i as u8 + 1)), 22000)
}

struct Net {
    relay: Relay,
    room: u32,
    clients: Vec<Client>,
    events: Vec<Vec<ClientEvent>>,
    specs: Vec<SpectClient>,
    now: u64,
    /// per member: every datagram the relay sent it (bytes)
    member_rx: Vec<Vec<Vec<u8>>>,
}

impl Net {
    fn new(n: usize, replays: bool) -> Net {
        Net::new_with(n, replays, false)
    }

    /// 3.7 P-YEREL: `lan` = the desktop host's LAN child (`--mode lan --rejoin on`: the set store, recording for the host).
    fn new_with(n: usize, replays: bool, lan: bool) -> Net {
        let mut c = if lan { RelayConfig::lan() } else { RelayConfig::dedicated() };
        c.rejoin |= lan;
        c.spectate = true;
        c.l_policy = LPolicy::Fixed(3);
        let mut relay = Relay::new_seeded(c, 3);
        relay.spect_seed(4);
        relay.replays_enable(replays);
        assert_eq!(relay.replays_on(), replays);
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, "B5R", s), s, if s == 0 { 0 } else { 1 })).collect();
        let room = relay.open_room(1, "B5R", &members, 600_000_000, true);
        assert!(relay.set_spect(room, WATCH, host_engine::JIT_A64));
        let clients = (0..n as u8)
            .map(|s| {
                let mut cc = ClientConfig::new(Ticket::dev(SECRET, "B5R", s), 0x100 + s as u64, 10);
                cc.mac = [0, 9, 0xBF, 0, 0, s];
                cc.build_hash = [0x77; 8];
                cc.rom_sha1 = ROM;
                Client::new(cc)
            })
            .collect();
        let mut net = Net { relay, room, clients, events: vec![Vec::new(); n], specs: Vec::new(), now: 1_000, member_rx: vec![Vec::new(); n] };
        net.run(50_000);
        net
    }

    fn spect(&mut self, i: u8) -> usize {
        let t = Ticket::dev(SECRET, "SPECTATOR", i);
        assert!(self.relay.add_spectator(self.now, self.room, i, t.clone()));
        let mut c = SpectClient::new(SpectClientConfig::new(t, 0x9000 + i as u64, 20 + i as u64, WATCH, ROM));
        c.log = Some(Vec::new());
        self.specs.push(c);
        self.specs.len() - 1
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            for d in self.clients[i].poll(now) {
                self.relay.on_datagram(now, maddr(i), &d);
            }
        }
        for i in 0..self.specs.len() {
            for d in self.specs[i].poll(now) {
                self.relay.on_datagram(now, saddr(i), &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = (0..self.clients.len()).find(|i| maddr(*i) == o.dst) {
                self.member_rx[i].push(o.bytes.clone());
                self.clients[i].on_datagram(now, &o.bytes);
                let ev = self.clients[i].take_events();
                self.events[i].extend(ev);
            } else if let Some(i) = (0..self.specs.len()).find(|i| saddr(*i) == o.dst) {
                self.specs[i].on_datagram(now, &o.bytes);
            }
        }
        let _ = self.relay.take_events();
    }

    fn run(&mut self, us: u64) {
        let end = self.now + us;
        while self.now < end {
            self.step();
            self.now += 1_000;
        }
    }

    fn parent_state(&mut self, bss: u32, state: u8, mac: [u8; 6]) {
        let st = ParentState { bss_epoch: bss, state, entry_open: true, max_entry: 7, parent_max: 512, child_max: 48, mac };
        self.clients[0].send_r(&Record::ParentState(st), true);
        self.run(5_000);
    }

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        std::mem::take(&mut self.events[i])
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }

    fn associate(&mut self, k: usize, bss: u32, aid: u8, ssid_tag: u8) {
        self.associate_mac(k, bss, aid, [2, 0, 0, 0, bss as u8, k as u8], ssid_tag);
    }

    /// B5-FMT2: an association with the device's own MAC (a real device keeps one MAC in the lobby and the match BSS).
    fn associate_mac(&mut self, k: usize, bss: u32, aid: u8, mac: [u8; 6], ssid_tag: u8) {
        let a = AssocReq { bss_epoch: bss, assoc_epoch: 0, req_id: aid as u16, child_slot: NO_SLOT, mac, ssid: [ssid_tag; SSID_LEN] };
        self.clients[k].send_r(&Record::AssocReq(a), true);
        self.run(5_000);
        let reqs: Vec<AssocReq> = self.r_records(0).into_iter().filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None }).collect();
        for a in reqs {
            let resp = AssocResp { bss_epoch: a.bss_epoch, assoc_epoch: a.assoc_epoch, req_id: a.req_id, child_slot: a.child_slot, result: assoc_result::OK, aid, parent_max: 512, child_max: 48 };
            self.clients[0].send_r(&Record::AssocResp(resp), true);
        }
        self.run(5_000);
    }

    fn round(&mut self, bss: u32, round: u32, frames: Vec<Vec<u8>>) {
        let pkts = frames.into_iter().map(|f| WmPacket { dest: 0xFFFF, port: 0, prio: 1, data: f }).collect();
        self.clients[0].send_r(&Record::WmRound(WmRound { bss_epoch: bss, assoc_epoch: 0, round, flags: 0, pkts }), false);
        self.run(5_000);
    }

    fn play(&mut self, frames: usize) {
        self.play_alt(frames, 0);
    }

    /// `play` with every input changed by `alt` (0: the same inputs as `play`): a forged suffix (P-YEREL review)
    fn play_alt(&mut self, frames: usize, alt: u8) {
        for _ in 0..frames {
            for i in 0..self.clients.len() {
                if self.clients[i].ds.is_some() {
                    if let Some(set) = self.clients[i].ds_take_set() {
                        let mut v = vec![i as u8; 32];
                        v[1..9].copy_from_slice(&(set.n as u64).to_le_bytes());
                        // the key bytes change every 8 sets (an input stream with idle runs and changes)
                        v[20] = (set.n / 8) as u8 ^ (i as u8 * 37);
                        v[21] ^= alt;
                        self.clients[i].ds_push_input(v);
                    }
                }
                self.clients[i].frame();
            }
            self.run(17_000);
        }
    }
}

fn setup_frame(block: &[u8]) -> Vec<u8> {
    let len = 8 + block.len();
    let hdr: u16 = 0x8000 | 0x1000 | 0x0800 | (14 << 8) | (len / 2) as u16;
    let mut f = hdr.to_le_bytes().to_vec();
    f.extend_from_slice(&1u16.to_le_bytes());
    f.extend_from_slice(&3u16.to_le_bytes());
    f.extend_from_slice(&(SETUP_BYTES as u32).to_le_bytes());
    f.extend_from_slice(block);
    f.extend_from_slice(&7u16.to_le_bytes());
    f.extend_from_slice(&0x00FEu16.to_le_bytes());
    f
}

/// A setup block like the game's: names (UTF-16), non-zero friend tokens, members 0x07, rule, seed.
fn game_block(names: &[&str]) -> Vec<u8> {
    let mut b = vec![0u8; SETUP_BYTES];
    for (aid, name) in names.iter().enumerate() {
        let o = rs::SETUP_ENTRY * aid;
        b[o] = 0x10 + aid as u8;
        b[o + 1] = 2;
        for (i, u) in name.encode_utf16().take(rs::SETUP_NAME_UNITS).enumerate() {
            b[o + rs::SETUP_NAME_OFF + 2 * i..o + rs::SETUP_NAME_OFF + 2 * i + 2].copy_from_slice(&u.to_le_bytes());
        }
        for t in 0..rs::SETUP_TOKEN_LEN {
            b[o + rs::SETUP_TOKEN_OFF + t] = 0xC0 | (aid as u8 * 16 + t as u8);
        }
    }
    b[rs::SETUP_MEMBERS_OFF] = ((1u16 << names.len()) - 1) as u8;
    b[rs::SETUP_RULE_OFF..rs::SETUP_RULE_OFF + 2].copy_from_slice(&[0x44, 0x36]);
    b[rs::SETUP_SEED_OFF..rs::SETUP_SEED_OFF + 4].copy_from_slice(&0x0000_A8DCu32.to_le_bytes());
    b
}

/// A 3-station match of `frames` frames on the relay, a live spectator bound before it; ends with the parent's
/// DS_CLOSE when `close`.
fn play_match(replays: bool, frames: usize, close: bool) -> (Net, usize, Vec<u8>) {
    let mut net = Net::new(3, replays);
    let si = net.spect(0);
    net.run(300_000);
    assert_eq!(net.specs[si].state, SpectClientState::Established);
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    let block = game_block(&["Ali", "Bea", "Cem"]);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 1_793_914_250, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.play(20);
    net.round(1, 10, vec![setup_frame(&block)]);
    net.play(frames);
    if close {
        net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 1_793_914_250, aid: 0, reason: 0, final_n: None }), true);
        net.play(5);
    }
    (net, si, block)
}

// ------------------------------------------------------------------ the test client: list and download over B2L/3

struct Srv {
    addr: SocketAddr,
}

fn lobby_with(store: Option<Arc<Store>>) -> Srv {
    let mut cfg = LobbyConfig::new(mode::DEDICATED, "127.0.0.1".into());
    cfg.replays = store;
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    Srv { addr }
}

fn req(s: &Srv, r: &ClientRequest) -> ServerResponseExt {
    req_line(s, &serde_json::to_string(r).unwrap())
}

fn req_line(s: &Srv, j: &str) -> ServerResponseExt {
    let line = blt2_net::lobby_chan::line_roundtrip(s.addr, j.as_bytes(), std::time::Duration::from_secs(5)).expect("no answer");
    let line = line.trim_end();
    assert!(line.len() <= 32 * 1024, "answer above the lobby's response cap: {}", line.len());
    serde_json::from_str(line).unwrap_or_else(|e| panic!("{}: {}", line, e))
}

/// The whole list (every page).
fn list_all(s: &Srv) -> Vec<ReplayItem> {
    let mut out = Vec::new();
    for page in 0.. {
        match req(s, &ClientRequest::ListReplays { page }) {
            ServerResponseExt::ReplayList { items, more, page: p, .. } => {
                assert_eq!(p, page);
                out.extend(items);
                if !more {
                    break;
                }
            }
            o => panic!("{:?}", o),
        }
    }
    out
}

/// GetReplay part by part; checks the parts' total / sha256 and the whole file's SHA-256.
fn download(s: &Srv, id: &str) -> Vec<u8> {
    let mut out = Vec::new();
    let mut want: Option<(u64, String)> = None;
    loop {
        match req(s, &ClientRequest::GetReplay { id: id.into(), offset: out.len() as u64, points: false, talk: false }) {
            ServerResponseExt::ReplayPart { id: pid, offset, total, sha256, data } => {
                assert_eq!((pid.as_str(), offset), (id, out.len() as u64));
                if let Some(w) = &want {
                    assert_eq!(w, &(total, sha256.clone()), "total / sha256 change between parts");
                }
                want = Some((total, sha256));
                let b = blt2_net::util::unhex(&data).expect("hex");
                assert!(!b.is_empty() && b.len() <= rs::PART_MAX);
                out.extend_from_slice(&b);
                if out.len() as u64 >= total {
                    break;
                }
            }
            // B5-FMT2: an 8 MiB file is larger than the server's 4 MiB download burst: wait and ask the same offset again
            ref o if code_of(o) == Some(REPLAY_BUSY) => std::thread::sleep(std::time::Duration::from_millis(250)),
            o => panic!("{:?}", o),
        }
    }
    let (total, sha) = want.unwrap();
    assert_eq!(out.len() as u64, total);
    // `sha256` = the trailer's value: SHA-256 of every byte before the 35-byte trailer
    assert_eq!(blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[&out[..out.len() - 35]])), sha, "file sha256");
    assert_eq!(blt2_net::util::hex(&out[out.len() - 32..]), sha, "the trailer");
    out
}

fn code_of(r: &ServerResponseExt) -> Option<&str> {
    match r {
        ServerResponseExt::Error { code, .. } => code.as_deref(),
        _ => None,
    }
}

/// A live record normalised as the file stores it (live_n of the file, setup and association sanitised; B5-FMT2: the real
/// MACs mapped to the room's stable virtual MACs in first-seen order, `map` as the relay keeps it).
fn as_stored(r: &SpectRecord, last_n: u32, map: &mut Vec<[u8; 6]>) -> SpectRecord {
    match r {
        SpectRecord::Open(o) => SpectRecord::Open(SpecOpen { live_n: last_n, ..o.clone() }),
        SpectRecord::Sets(s) => SpectRecord::Sets(SpecSets { live_n: last_n, ..s.clone() }),
        SpectRecord::Setup(s) => {
            let mut s = s.clone();
            rs::sanitize_setup(&mut s.block);
            SpectRecord::Setup(s)
        }
        SpectRecord::Assoc(a) => {
            let mut a = a.clone();
            rs::sanitize_assoc_stable(&mut a, map);
            SpectRecord::Assoc(a)
        }
        o => o.clone(),
    }
}

// ------------------------------------------------------------------ end to end

#[test]
fn a_match_is_stored_listed_and_downloaded_equal_to_the_live_spectator_stream() {
    let (mut net, si, block) = play_match(true, 760, true);
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1, "one capture at the CLOSE");
    assert_eq!(net.relay.spect_counters().b5_captures, 1);
    let cap = &caps[0];
    assert_eq!(cap.end, rs::END_CLOSE);
    // the relay already sanitised: no token, no real MAC in the capture
    for r in &cap.records {
        match r {
            SpectRecord::Setup(s) => {
                for aid in 0..8 {
                    let o = rs::SETUP_ENTRY * aid + rs::SETUP_TOKEN_OFF;
                    assert_eq!(&s.block[o..o + rs::SETUP_TOKEN_LEN], &[0u8; 12]);
                }
                assert_ne!(s.block, block, "the live block had tokens");
            }
            SpectRecord::Assoc(a) => {
                for t in &a.tables {
                    for aid in 0..8u8 {
                        if t.aid_mask & (1 << aid) != 0 {
                            // B5-FMT2: a stable virtual MAC per device (parent first, then the children as they appeared)
                            assert!(rs::is_stable_mac(&t.entries[aid as usize].0), "{:?}", t.entries[aid as usize].0);
                            assert_eq!(t.entries[aid as usize].1, [0u8; 30]);
                        }
                    }
                }
            }
            _ => {}
        }
    }
    let dir = scratch("e2e");
    let store = store_at(&dir, |_| {});
    let out = store.ingest(cap, rs::unix_now());
    let Outcome::Stored(id) = out else { panic!("{:?}", out) };
    let idh = blt2_net::util::hex(&id);
    // the same capture again: stored once
    assert_eq!(store.ingest(cap, rs::unix_now()), Outcome::Exists(id));
    assert_eq!(store.usage().0, 1);
    // the real lobby (B2L/3) on 127.0.0.1
    let srv = lobby_with(Some(store.clone()));
    let items = list_all(&srv);
    assert_eq!(items.len(), 1);
    let it = &items[0];
    assert_eq!(it.id, idh);
    assert_eq!(it.watch, blt2_net::util::hex(&WATCH));
    assert_eq!(it.engine, "jit-a64");
    let names: Vec<(u8, &str)> = it.players.iter().map(|p| (p.aid, p.name.as_str())).collect();
    assert_eq!(names, vec![(0, "Ali"), (1, "Bea"), (2, "Cem")], "names as the match showed them");
    let file = download(&srv, &idh);
    assert_eq!(file.len() as u64, it.bytes);
    let disk = std::fs::read(dir.join(format!("{}.b5r", idh))).unwrap();
    assert_eq!(file, disk, "the download is the file");
    // first line: readable by the kit's shell tool
    let nl = file.iter().position(|b| *b == b'\n').unwrap();
    assert!(file[..nl].starts_with(b"BLT2SRP2 {") && !file[..nl].contains(&0));
    let p0 = rs::parse_file(&file).unwrap();
    assert_eq!((p0.header.format, p0.header.rev, p0.header.key.as_str()), (2, rs::HEADER_REV, rs::KEY_WATCH8), "format 2, versioned header");
    // the file against the live spectator's stream
    let p = rs::parse_file(&file).expect("strict parse");
    assert_eq!(p.header.match_id, idh);
    let live = net.specs[si].log.clone().unwrap();
    assert!(net.specs[si].errors.is_empty(), "{:?}", net.specs[si].errors);
    let last_n = p.header.sets - 1;
    let mut map = Vec::new();
    let live_norm: Vec<SpectRecord> = live.iter().map(|r| as_stored(r, last_n, &mut map)).collect();
    // every record but SPEC_SETS: equal and in the same order
    let not_sets = |v: &[SpectRecord]| v.iter().filter(|r| !matches!(r, SpectRecord::Sets(_))).cloned().collect::<Vec<_>>();
    assert_eq!(not_sets(&live_norm), not_sets(&p.records), "OPEN, ASSOC, SETUP, events");
    // the key stream: the SPLR bytes byte-identical (live batches may travel merged, never split)
    let splr = |v: &[SpectRecord]| v.iter().filter_map(|r| if let SpectRecord::Sets(s) = r { Some(s.data.clone()) } else { None }).collect::<Vec<_>>();
    assert_eq!(splr(&live).concat(), splr(&p.records).concat(), "SPLR bytes");
    let same_framing = live_norm == p.records;
    eprintln!("live records {}, file records {}, record-for-record equal: {}", live_norm.len(), p.records.len(), same_framing);
    // decoded sets = the spectator's set hashes = what the players consumed
    let sets = rs::decode_sets(&p.records).unwrap();
    assert_eq!(sets.len() as u32, p.header.sets);
    assert!(p.header.sets >= rs::MIN_SETS, "{} sets", p.header.sets);
    let w = &net.specs[si].sessions[0];
    let mut checked = 0;
    for s in &sets {
        let h = blt2_net::dsseq::set_hash(s.n as u64, s.bitmap, &s.data);
        assert_eq!(w.set_hashes.get(&(s.n as u64)), Some(&h), "set {}", s.n);
        checked += 1;
    }
    assert_eq!(checked, w.set_hashes.len());
    // the file has no token and no real MAC anywhere
    for r in &p.records {
        if let SpectRecord::Setup(s) = r {
            assert!(rs::setup_players(&s.block).len() == 3);
            for aid in 0..8 {
                let o = rs::SETUP_ENTRY * aid + rs::SETUP_TOKEN_OFF;
                assert_eq!(&s.block[o..o + 12], &[0u8; 12]);
            }
        }
    }
    for mac in [[0xA0u8, 1, 2, 3, 4, 5], [2, 0, 0, 0, 1, 1], [2, 0, 0, 0, 1, 2]] {
        assert!(!file.windows(6).any(|w| w == mac), "a real MAC in the file");
    }
    // a restart: the same list
    drop(srv);
    let again = store_at(&dir, |_| {});
    assert_eq!(again.usage(), store.usage());
    assert_eq!(again.list(0).0, store.list(0).0);
}

#[test]
fn with_the_switch_off_nothing_is_captured_and_the_streams_are_unchanged() {
    let (mut off, so, _) = play_match(false, 700, true);
    let (mut on, sn, _) = play_match(true, 700, true);
    assert!(off.relay.take_replay_captures().is_empty());
    assert_eq!(on.relay.take_replay_captures().len(), 1);
    for i in 0..3 {
        assert_eq!(off.member_rx[i], on.member_rx[i], "member {} datagrams", i);
    }
    assert_eq!(off.specs[so].log, on.specs[sn].log, "the spectator's stream");
    let c = off.relay.spect_counters();
    assert_eq!((c.b5_captures, c.b5_incomplete, c.b5_dropped), (0, 0, 0));
    let snap = serde_json::to_string(&off.relay.snapshot()).unwrap();
    assert!(!snap.contains("b5_"), "no B5 counter in an off relay's snapshot");
    // a LAN relay never records, even when asked
    let mut lan = Relay::new_seeded(RelayConfig::lan(), 1);
    lan.replays_enable(true);
    assert!(!lan.replays_on());
    // a relay without spectate never records
    let mut nos = Relay::new_seeded(RelayConfig::dedicated(), 1);
    nos.replays_enable(true);
    assert!(!nos.replays_on());
}

#[test]
fn a_room_closing_mid_session_is_captured_without_close() {
    let (mut net, _si, _) = play_match(true, 700, false);
    let room = net.room;
    net.relay.close_room(net.now, room);
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1);
    assert_eq!(caps[0].end, rs::END_ROOM_CLOSED);
    assert!(!caps[0].records.iter().any(|r| matches!(r, SpectRecord::Event(e) if e.kind == ev::CLOSE)));
    let dir = scratch("roomclose");
    let store = store_at(&dir, |_| {});
    let Outcome::Stored(id) = store.ingest(&caps[0], rs::unix_now()) else { panic!() };
    let b = std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&id)))).unwrap();
    let p = rs::parse_file(&b).unwrap();
    assert_eq!(p.header.end, "room_closed");
}

/// Nobody watches: the session's items are moved out of the spectator store (no copy) and the store is empty after.
#[test]
fn without_a_spectator_the_store_items_move_to_the_capture() {
    let mut net = Net::new(3, true);
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 88, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.round(1, 10, vec![setup_frame(&game_block(&["A", "B", "C"]))]);
    net.play(700);
    let before = net.relay.spect_store_bytes(Some(net.room));
    assert!(before > 0);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 88, aid: 0, reason: 0, final_n: None }), true);
    net.play(3);
    assert_eq!(net.relay.spect_store_bytes(None), 0, "the closed session left the store with its items");
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1);
    assert!(caps[0].bytes >= before);
    let dir = scratch("move");
    let store = store_at(&dir, |_| {});
    assert!(matches!(store.ingest(&caps[0], rs::unix_now()), Outcome::Stored(_)));
}

#[test]
fn short_and_pruned_sessions_are_not_stored() {
    // fewer than 664 sets: captured, refused by the store
    let (mut net, _si, _) = play_match(true, 300, true);
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1);
    let dir = scratch("short");
    let store = store_at(&dir, |_| {});
    assert!(matches!(store.ingest(&caps[0], rs::unix_now()), Outcome::Refused(Refuse::TooShort(n)) if n < rs::MIN_SETS));
    assert_eq!(store.usage(), (0, 0));
    // a store whose head was pruned (tiny room cap): not captured at all
    let mut net = Net::new(3, true);
    net.relay.spect_store_caps(4 << 10, 64 << 20);
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 77, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.round(1, 10, vec![setup_frame(&game_block(&["A", "B", "C"]))]);
    net.play(700);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 77, aid: 0, reason: 0, final_n: None }), true);
    net.play(5);
    assert!(net.relay.take_replay_captures().is_empty());
    assert_eq!(net.relay.spect_counters().b5_incomplete, 1);
}

// ------------------------------------------------------------------ synthetic captures (the store alone)

/// A capture of `n` sets of 4 seats (epoch = `epoch`), keys from `seed`; the sets after `diverge_from` use another
/// seed (a conflicting recording of the same window).
fn synth(epoch: u32, n: u32, seed: u8, diverge_from: Option<u32>) -> Capture {
    synth_with(epoch, n, seed, diverge_from, false)
}

/// `dense`: every seat's keys change on every set (a large file).
fn synth_with(epoch: u32, n: u32, seed: u8, diverge_from: Option<u32>, dense: bool) -> Capture {
    let mut sets = Vec::new();
    let mut rng = 0x1234_5678u32 ^ seed as u32;
    for i in 0..n {
        let s = if diverge_from.map_or(false, |d| i >= d) { seed.wrapping_add(99) } else { seed };
        rng = blt2_net::splr::lcg(rng);
        let mut d = vec![0u8; 4 * 32];
        for a in 0..4usize {
            let r = &mut d[a * 32..a * 32 + 32];
            r[0] = a as u8;
            r[4] = ((i / 16) as u8).wrapping_mul(s | 1).wrapping_add(a as u8);
            r[12..16].copy_from_slice(&rng.to_le_bytes());
            if dense {
                r[20..24].copy_from_slice(&blt2_net::splr::lcg(rng ^ (a as u32 * 0x9E37)).to_le_bytes());
            }
        }
        sets.push((i, 0x0Fu16, d, i as u64 * 16_715 + 1_000_000));
    }
    let batches = blt2_net::relay::spect::store_batches(blt2_net::spect_codec::default_encoder(), epoch, 32, &sets);
    let open = SpecOpen {
        ds_epoch: epoch, bss_epoch: 2, port: 15, l: 2, aid_bitmap: 0x0F, data_len: 32, ds_flags: 0, host_engine: host_engine::JIT_A64,
        spec_flags: 0, codec: CODEC_SPLR1, first_n: 0, live_n: 0,
    };
    let mut entries = [([0u8; 6], [0u8; 30]); 8];
    for a in 0..4 {
        entries[a] = ([0xAA, 0, 0, 0, 0, a as u8], [0x55; 30]);
    }
    let mut records = vec![SpectRecord::Assoc(SpecAssoc { ds_epoch: epoch, at_n: 0, tables: vec![AssocTable { bss_epoch: 2, aid_mask: 0x0F, kind: table_kind::MATCH, entries }] })];
    let mut block = game_block(&["Ali", "Bea", "Cem", "Dov"]);
    block[rs::SETUP_MEMBERS_OFF] = 0x0F;
    for (i, (first_n, count, flags, data)) in batches.into_iter().enumerate() {
        records.push(SpectRecord::Sets(SpecSets { ds_epoch: epoch, first_n, count, flags, codec: CODEC_SPLR1, t_us: first_n as u64 * 16_715, live_n: 0, data }));
        if i == 0 {
            records.push(SpectRecord::Setup(SpecSetup { ds_epoch: epoch, at_n: count as u32, block: block.clone() }));
        }
    }
    records.push(SpectRecord::Event(SpecEvent { ds_epoch: epoch, n: n - 1, kind: ev::CLOSE, aid: ev::NO_AID, reason: 0, arg: 0 }));
    let bytes = records.iter().map(|r| r.encode_body().len() + 64).sum();
    Capture { open, records, last_n: Some(n - 1), end: rs::END_CLOSE, watch8: WATCH, sim8: None, bytes, joined: Vec::new(), points_room: None, talk: Vec::new() }
}

fn files_in(dir: &PathBuf) -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir(dir).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).filter(|n| n.ends_with(".b5r")).collect();
    v.sort();
    v
}

#[test]
fn the_store_sanitises_again_and_the_file_round_trips() {
    let dir = scratch("sanitise");
    let store = store_at(&dir, |_| {});
    let cap = synth(1000, 1300, 1, None); // tokens and real MACs: the relay did not run here
    let Outcome::Stored(id) = store.ingest(&cap, 1_800_000_000) else { panic!() };
    let b = std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&id)))).unwrap();
    let p = rs::parse_file(&b).unwrap();
    assert_eq!(p.header.sets, 1300);
    assert_eq!(p.header.duration_ms, rs::duration_ms(1300));
    assert_eq!(p.header.created_unix, 1_800_000_000);
    assert!(!b.windows(6).any(|w| w == [0xAA, 0, 0, 0, 0, 1]), "a real MAC on disk");
    assert!(!b.windows(4).any(|w| w == [0x55; 4]), "association info on disk");
    assert!(!b.windows(3).any(|w| w == [0xD0, 0xD1, 0xD2]), "a friend token on disk");
    // match id: from the setup fields and the window, not from the time or the tokens
    let mut c2 = cap.clone();
    if let Some(SpectRecord::Setup(s)) = c2.records.iter_mut().find(|r| matches!(r, SpectRecord::Setup(_))) {
        s.block[rs::SETUP_TOKEN_OFF] ^= 0xFF;
    }
    let b2 = rs::build_file(&c2, 1).unwrap();
    assert_eq!(b2.id, id, "tokens and created time are not in the id");
    let mut c3 = cap.clone();
    c3.open.ds_epoch = 1001;
    for r in c3.records.iter_mut() {
        match r {
            SpectRecord::Sets(s) => s.ds_epoch = 1001,
            SpectRecord::Setup(s) => s.ds_epoch = 1001,
            SpectRecord::Assoc(a) => a.ds_epoch = 1001,
            SpectRecord::Event(e) => e.ds_epoch = 1001,
            _ => {}
        }
    }
    assert!(rs::build_file(&c3, 1).is_err() || rs::build_file(&c3, 1).unwrap().id != id);
    // no setup block: not stored
    let mut c4 = cap.clone();
    c4.records.retain(|r| !matches!(r, SpectRecord::Setup(_)));
    assert_eq!(store.ingest(&c4, 1), Outcome::Refused(Refuse::NoSetup));
}

#[test]
fn the_same_match_once_exists_extended_conflict() {
    let dir = scratch("dedupe");
    let store = store_at(&dir, |_| {});
    let short = synth(2000, 900, 2, None);
    let long = synth(2000, 1500, 2, None);
    let other = synth(2000, 1500, 2, Some(800)); // same window 64..664, different sets after 800
    let Outcome::Stored(id) = store.ingest(&short, 10) else { panic!() };
    assert_eq!(store.ingest(&short, 11), Outcome::Exists(id));
    assert_eq!(store.ingest(&long, 12), Outcome::Extended(id), "a longer recording with the same overlap replaces it");
    assert_eq!(store.entry(&id).unwrap().sets, 1500);
    assert_eq!(store.ingest(&short, 13), Outcome::Exists(id), "a shorter one never replaces");
    let other_short = synth(2000, 1600, 2, Some(900));
    assert_eq!(store.ingest(&other_short, 14), Outcome::Conflict(id), "a different set on the overlap: dropped");
    assert_eq!(store.ingest(&other, 15), Outcome::Exists(id));
    assert_eq!(files_in(&dir).len(), 1);
    assert_eq!(store.counters.conflict.load(std::sync::atomic::Ordering::Relaxed), 1);
}

#[test]
fn disk_files_and_age_caps_hold_oldest_first() {
    let dir = scratch("caps");
    let one = rs::build_file(&synth(1, 800, 3, None), 0).unwrap().bytes.len() as u64;
    let store = store_at(&dir, |c| {
        c.max_bytes = one * 5 + one / 2; // 5 files fit
        c.max_files = 1000;
    });
    let mut ids = Vec::new();
    for k in 0..12u32 {
        let Outcome::Stored(id) = store.ingest(&synth(5000 + k, 800, 3, None), 1_000 + k as u64) else { panic!() };
        ids.push(id);
        let (n, b) = store.usage();
        assert!(b <= store.cfg.max_bytes, "after {}: {} bytes > cap", k, b);
        assert!(n <= 5);
        let on_disk: u64 = files_in(&dir).iter().map(|f| std::fs::metadata(dir.join(f)).unwrap().len()).sum();
        assert_eq!(on_disk, b, "the index counts what is on disk");
    }
    // the five newest are left
    let left: Vec<[u8; 32]> = ids[7..].to_vec();
    for id in &left {
        assert!(store.entry(id).is_some());
    }
    assert!(store.entry(&ids[6]).is_none());
    // file count cap
    let dir2 = scratch("files");
    let store2 = store_at(&dir2, |c| c.max_files = 3);
    for k in 0..7u32 {
        store2.ingest(&synth(6000 + k, 700, 4, None), 100 + k as u64);
        assert!(store2.usage().0 <= 3);
    }
    assert_eq!(files_in(&dir2).len(), 3);
    // age: 90 days, the oldest first
    let dir3 = scratch("age");
    let store3 = store_at(&dir3, |_| {});
    let now = 1_900_000_000u64;
    let day = 86_400;
    let Outcome::Stored(old) = store3.ingest(&synth(7000, 700, 5, None), now - 91 * day) else { panic!() };
    let Outcome::Stored(edge) = store3.ingest(&synth(7001, 700, 5, None), now - 89 * day) else { panic!() };
    let Outcome::Stored(new) = store3.ingest(&synth(7002, 700, 5, None), now) else { panic!() };
    store3.sweep(now);
    assert!(store3.entry(&old).is_none() && store3.entry(&edge).is_some() && store3.entry(&new).is_some());
    store3.sweep(now + 2 * day);
    assert!(store3.entry(&edge).is_none() && store3.entry(&new).is_some());
    assert_eq!(files_in(&dir3).len(), 1);
    // per-file cap, and a file larger than the whole cap
    let dir4 = scratch("filemax");
    let store4 = store_at(&dir4, |c| c.file_max = 1024);
    assert!(matches!(store4.ingest(&synth(8000, 700, 6, None), 1), Outcome::Refused(Refuse::TooLarge(_))));
    let dir5 = scratch("whole");
    let store5 = store_at(&dir5, |c| c.max_bytes = 512);
    assert!(matches!(store5.ingest(&synth(8001, 700, 6, None), 1), Outcome::Refused(Refuse::TooLarge(_))));
    assert_eq!(files_in(&dir5).len(), 0);
}

/// The default ceilings filled: 10,000 files (the file cap), the index memory, the list and a rescan stay small.
#[test]
fn a_store_filled_to_its_file_cap_index_memory_and_list() {
    let dir = scratch("full");
    // files with a valid header and trailer (what a load checks), made directly
    let names = ["Ali", "Bea", "Cem", "Dov", "Eda", "Fuat", "Gul", "Hande"];
    let n_files = rs::MAX_FILES_DEFAULT + 50;
    for k in 0..n_files {
        let id = blt2_net::lobby_chan::sha256(&[b"b5 fill".as_slice(), &(k as u64).to_le_bytes()]);
        let h = rs::ReplayHeader {
            format: 1,
            rev: 0,
            key: String::new(),
            match_id: blt2_net::util::hex(&id),
            created_unix: 1_800_000_000 + k as u64,
            ds_epoch: k as u32,
            sets: 50_000,
            duration_ms: rs::duration_ms(50_000),
            sets_sha256: "0".repeat(64),
            players: names.iter().enumerate().map(|(a, n)| ReplayPlayer { aid: a as u8, name: format!("{}{}", n, k % 100) }).collect(),
            watch: "0011223344556677".into(),
            sim: String::new(),
            engine: "jit-a64".into(),
            end: "close".into(),
            records: 1,
            src: String::new(),
            by: String::new(),
        };
        let mut b = b"BLT2SRP1 ".to_vec();
        b.extend_from_slice(serde_json::to_string(&h).unwrap().as_bytes());
        b.push(b'\n');
        let sha = blt2_net::lobby_chan::sha256(&[&b]);
        b.push(0);
        b.extend_from_slice(&32u16.to_le_bytes());
        b.extend_from_slice(&sha);
        std::fs::write(dir.join(format!("{}.b5r", h.match_id)), &b).unwrap();
    }
    let t0 = std::time::Instant::now();
    let store = store_at(&dir, |_| {});
    let open_ms = t0.elapsed().as_millis();
    let (n, _) = store.usage();
    assert_eq!(n, rs::MAX_FILES_DEFAULT, "the file cap holds at load (the 50 oldest went)");
    assert_eq!(files_in(&dir).len(), rs::MAX_FILES_DEFAULT);
    let heap = store.index_heap();
    eprintln!("index of {} files: ~{} KiB, open+scan+sweep {} ms", n, heap >> 10, open_ms);
    assert!(heap < 3 << 20, "index memory {} bytes", heap);
    let t1 = std::time::Instant::now();
    let (items, more, total) = store.list(0);
    let (last, more_last, _) = store.list((rs::MAX_FILES_DEFAULT / rs::PAGE_ITEMS) as u32 - 1);
    eprintln!("two list pages: {} us", t1.elapsed().as_micros());
    assert_eq!((items.len(), more, total as usize), (rs::PAGE_ITEMS, true, rs::MAX_FILES_DEFAULT));
    assert!(items[0].created_unix > items[1].created_unix, "newest first");
    assert_eq!(last.len(), rs::PAGE_ITEMS);
    assert!(more_last == (rs::MAX_FILES_DEFAULT % rs::PAGE_ITEMS != 0));
    let j = serde_json::to_string(&ServerResponseExt::ReplayList { items, page: 0, more, total, upload: false, upload_points: false, spiker: 0 }).unwrap();
    assert!(j.len() < 32 * 1024, "{}", j.len());
    let t2 = std::time::Instant::now();
    store.rescan();
    eprintln!("rescan of {} files: {} ms", n, t2.elapsed().as_millis());
    assert_eq!(store.usage().0, rs::MAX_FILES_DEFAULT);
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn worst_case_list_page_fits_the_response_cap() {
    let dir = scratch("listcap");
    let store = store_at(&dir, |_| {});
    // 8 players with 10 four-byte characters and quotes/backslashes in every name
    let mut cap = synth(9000, 700, 7, None);
    let mut block = vec![0u8; SETUP_BYTES];
    for aid in 0..8 {
        let name = "😀\"\\😀\"\\😀\"\\😀\"\\";
        let o = rs::SETUP_ENTRY * aid + rs::SETUP_NAME_OFF;
        for (i, u) in name.encode_utf16().take(rs::SETUP_NAME_UNITS).enumerate() {
            block[o + 2 * i..o + 2 * i + 2].copy_from_slice(&u.to_le_bytes());
        }
    }
    block[rs::SETUP_MEMBERS_OFF] = 0xFF;
    for r in cap.records.iter_mut() {
        if let SpectRecord::Setup(s) = r {
            s.block = block.clone();
        }
    }
    for k in 0..30u32 {
        let mut c = cap.clone();
        c.open.ds_epoch = 9000 + k;
        for r in c.records.iter_mut() {
            match r {
                SpectRecord::Sets(s) => s.ds_epoch = 9000 + k,
                SpectRecord::Setup(s) => s.ds_epoch = 9000 + k,
                SpectRecord::Assoc(a) => a.ds_epoch = 9000 + k,
                SpectRecord::Event(e) => e.ds_epoch = 9000 + k,
                _ => {}
            }
        }
        // the sets carry the epoch, so re-encode them for the new epoch
        let fresh = synth(9000 + k, 700, 7, None);
        let mut it = fresh.records.into_iter().filter(|r| matches!(r, SpectRecord::Sets(_)));
        for r in c.records.iter_mut() {
            if let SpectRecord::Sets(_) = r {
                *r = it.next().unwrap();
            }
        }
        assert!(matches!(store.ingest(&c, 100 + k as u64), Outcome::Stored(_)));
    }
    let (items, more, total) = store.list(0);
    assert_eq!((items.len(), more, total), (24, true, 30));
    assert_eq!(items[0].players.len(), 8);
    assert!(items[0].players[0].name.chars().count() <= 10);
    let j = serde_json::to_string(&ServerResponseExt::ReplayList { items, page: 0, more, total, upload: false, upload_points: false, spiker: 0 }).unwrap();
    eprintln!("worst-case page: {} bytes", j.len());
    assert!(j.len() < 32 * 1024);
    let (p1, more1, _) = store.list(1);
    assert_eq!((p1.len(), more1), (6, false));
    assert!(store.list(u32::MAX).0.is_empty());
}

#[test]
fn crash_leftovers_torn_and_foreign_files_and_the_owner_deleting() {
    let dir = scratch("crash");
    let store = store_at(&dir, |_| {});
    let Outcome::Stored(a) = store.ingest(&synth(11, 700, 8, None), rs::unix_now()) else { panic!() };
    let Outcome::Stored(b) = store.ingest(&synth(12, 700, 8, None), rs::unix_now()) else { panic!() };
    drop(store);
    // a crash during a write leaves a .part in tmp/: removed at start, never listed
    std::fs::write(dir.join("tmp").join("deadbeef.1.0.part"), b"half a file").unwrap();
    // a torn final file (cut in the middle) under a valid name
    let fa = dir.join(format!("{}.b5r", blt2_net::util::hex(&a)));
    let full = std::fs::read(&fa).unwrap();
    std::fs::write(&fa, &full[..full.len() / 2]).unwrap();
    // foreign names: never loaded, never touched
    std::fs::write(dir.join("notes.txt"), b"x").unwrap();
    std::fs::write(dir.join(format!("{}.b5r", "A".repeat(64))), b"x").unwrap();
    let wrong = blt2_net::util::hex(&[7u8; 32]);
    std::fs::copy(dir.join(format!("{}.b5r", blt2_net::util::hex(&b))), dir.join(format!("{}.b5r", wrong))).unwrap();
    let store = store_at(&dir, |_| {});
    assert!(std::fs::read_dir(dir.join("tmp")).unwrap().next().is_none(), "tmp emptied");
    assert_eq!(store.usage().0, 1, "only the good file is listed");
    assert!(store.entry(&b).is_some() && store.entry(&a).is_none());
    assert_eq!(store.counters.bad_files.load(std::sync::atomic::Ordering::Relaxed), 2, "torn + wrong id");
    assert!(dir.join("notes.txt").exists(), "foreign files are left alone");
    // the owner's tool removes a file: the next rescan drops it; a download meanwhile gets NOT_FOUND
    let srv = lobby_with(Some(store.clone()));
    std::fs::remove_file(dir.join(format!("{}.b5r", blt2_net::util::hex(&b)))).unwrap();
    let r = req(&srv, &ClientRequest::GetReplay { id: blt2_net::util::hex(&b), offset: 0, points: false, talk: false });
    assert_eq!(code_of(&r), Some(REPLAY_NOT_FOUND));
    store.rescan();
    assert_eq!(store.usage().0, 0);
    assert!(list_all(&srv).is_empty());
    assert_eq!(store.counters.removed_outside.load(std::sync::atomic::Ordering::Relaxed), 1);
}

#[test]
fn hostile_requests_and_the_download_budget() {
    let dir = scratch("hostile");
    let store = store_at(&dir, |c| {
        c.dl_burst = (rs::PART_MAX * 2) as f64;
        c.dl_per_s = 1.0;
    });
    let Outcome::Stored(id) = store.ingest(&synth_with(31, 2000, 9, None, true), 10) else { panic!() };
    let idh = blt2_net::util::hex(&id);
    let total = store.entry(&id).unwrap().bytes;
    assert!(total > 3 * rs::PART_MAX as u64, "a file of several parts: {}", total);
    let srv = lobby_with(Some(store.clone()));
    let off = lobby_with(None);
    // the switch off: REPLAY_OFF, nothing else
    assert_eq!(code_of(&req(&off, &ClientRequest::ListReplays { page: 0 })), Some(REPLAY_OFF));
    assert_eq!(code_of(&req(&off, &ClientRequest::GetReplay { id: idh.clone(), offset: 0, points: false, talk: false })), Some(REPLAY_OFF));
    for bad in ["../../etc/passwd", &idh.to_uppercase(), &idh[..63], &format!("{}0", idh), "", &format!("{}/{}", &idh[..32], &idh[33..]), "%2e%2e%2f"] {
        assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: bad.to_string(), offset: 0, points: false, talk: false })), Some(REPLAY_BAD), "{:?}", bad);
    }
    // a valid-looking id that is not stored: NOT_FOUND (no file name is ever made from it)
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: "ab".repeat(32), offset: 0, points: false, talk: false })), Some(REPLAY_NOT_FOUND));
    for o in [total, total + 1, u64::MAX] {
        assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: idh.clone(), offset: o, points: false, talk: false })), Some(REPLAY_BAD), "offset {}", o);
    }
    // malformed JSON fields: the lobby's "Gecersiz istek." (a strike), never a panic
    for line in [r#"{"GetReplay":{"id":"x","offset":-1}}"#, r#"{"GetReplay":{"id":5}}"#, r#"{"ListReplays":{"page":-3}}"#, r#"{"ListReplays":{"page":1e99}}"#] {
        match req_line(&srv, line) {
            ServerResponseExt::Error { message, .. } => assert_eq!(message, "Gecersiz istek."),
            o => panic!("{}: {:?}", line, o),
        }
    }
    // the budget: two parts, then BUSY (it stays on with --abuse off: it is the store's own bound)
    assert!(matches!(req(&srv, &ClientRequest::GetReplay { id: idh.clone(), offset: 0, points: false, talk: false }), ServerResponseExt::ReplayPart { .. }));
    assert!(matches!(req(&srv, &ClientRequest::GetReplay { id: idh.clone(), offset: rs::PART_MAX as u64, points: false, talk: false }), ServerResponseExt::ReplayPart { .. }));
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: idh.clone(), offset: 0, points: false, talk: false })), Some(REPLAY_BUSY));
    assert_eq!(store.read_part(&idh, 0), Err(PartError::Busy));
    // the page field: any value
    assert!(matches!(req(&srv, &ClientRequest::ListReplays { page: u32::MAX }), ServerResponseExt::ReplayList { ref items, more: false, .. } if items.is_empty()));
    // nothing outside the folder was created or read
    let names: Vec<String> = std::fs::read_dir(&dir).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    assert_eq!(names.len(), 2, "{:?}", names); // the file and tmp/
}

#[test]
fn the_writer_queue_never_blocks_and_drops_beyond_its_caps() {
    let (sink, rx, _q) = rs::sink_pair();
    let mut cap = synth(41, 700, 10, None);
    cap.bytes = 1 << 20; // as if each were a 1 MiB store
    let t0 = std::time::Instant::now();
    let mut ok = 0;
    for _ in 0..200 {
        if sink.offer(cap.clone()) {
            ok += 1;
        }
        assert!(sink.queued_bytes() <= rs::QUEUE_BYTES_MAX);
    }
    let ms = t0.elapsed().as_millis();
    assert_eq!(ok, rs::QUEUE_BYTES_MAX >> 20, "the byte cap");
    assert_eq!(sink.dropped.load(std::sync::atomic::Ordering::Relaxed), 200 - ok as u64);
    assert!(ms < 2_000, "offering took {} ms", ms);
    // the item cap
    let (sink2, _rx2, _) = rs::sink_pair();
    let mut small = synth(42, 700, 10, None);
    small.bytes = 1;
    let n = (0..200).filter(|_| sink2.offer(small.clone())).count();
    assert_eq!(n, rs::QUEUE_ITEMS_MAX);
    drop(rx);
    // a real writer: stores what it gets, counts the queue down
    let dir = scratch("writer");
    let store = store_at(&dir, |_| {});
    let w = rs::spawn_writer(store.clone(), false);
    for k in 0..5u32 {
        assert!(w.offer(synth(50 + k, 700, 11, None)));
    }
    let t = std::time::Instant::now();
    while store.usage().0 < 5 && t.elapsed().as_secs() < 20 {
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    assert_eq!(store.usage().0, 5);
    while w.queued_bytes() != 0 && t.elapsed().as_secs() < 20 {
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
    assert_eq!(w.queued_bytes(), 0);
}

#[test]
fn mutated_files_never_panic_the_reader() {
    let b = rs::build_file(&synth(61, 1300, 12, None), 5).unwrap().bytes;
    assert!(rs::parse_file(&b).is_ok());
    let mut x = 0x9E37_79B9u32;
    let mut rnd = || {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        x
    };
    let mut accepted = 0;
    for i in 0..4000 {
        let mut m = b.clone();
        match i % 4 {
            0 => {
                let p = rnd() as usize % m.len();
                m[p] ^= 1 << (rnd() % 8);
            }
            1 => m.truncate(rnd() as usize % m.len()),
            2 => {
                let p = rnd() as usize % m.len();
                m.insert(p, rnd() as u8);
            }
            _ => {
                let p = rnd() as usize % m.len();
                let q = (p + 1 + rnd() as usize % 64).min(m.len());
                m.drain(p..q);
            }
        }
        if rs::parse_file(&m).is_ok() {
            accepted += 1;
        }
        let _ = rs::parse_header(&m);
    }
    // the trailer SHA-256 covers every byte: no mutation is accepted
    assert_eq!(accepted, 0);
}

// ------------------------------------------------------------------ the wire lines (for B5-2's C++ client)

#[test]
fn replay_lines_golden() {
    let path = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lobby_replays.txt");
    let reqs = vec![
        ClientRequest::ListReplays { page: 0 },
        ClientRequest::ListReplays { page: 3 },
        ClientRequest::GetReplay { id: "5f".repeat(32), offset: 0, points: false, talk: false },
        ClientRequest::GetReplay { id: "5f".repeat(32), offset: 12288, points: false, talk: false },
    ];
    let item = ReplayItem {
        id: "5f".repeat(32),
        created_unix: 1_795_000_000,
        duration_ms: 412_345,
        sets: 24_669,
        players: vec![ReplayPlayer { aid: 0, name: "Ali".into() }, ReplayPlayer { aid: 1, name: "Bea".into() }],
        bytes: 54_321,
        watch: "b12ecbfed8451c64".into(),
        engine: "jit-a64".into(),
        sim: None,
        points: None,
        talk: None,
        src: None,
        by: None,
    };
    let resps = vec![
        ServerResponseExt::ReplayList { items: vec![item], page: 0, more: false, total: 1, upload: false, upload_points: false, spiker: 0 },
        ServerResponseExt::ReplayList { items: vec![], page: 3, more: false, total: 1, upload: false, upload_points: false, spiker: 0 },
        ServerResponseExt::ReplayPart { id: "5f".repeat(32), offset: 0, total: 54_321, sha256: "a0".repeat(32), data: "424c543253525031207b".into() },
        ServerResponseExt::Error { message: lobby_replay::ERR_REPLAY_OFF.into(), code: Some(REPLAY_OFF.into()) },
        ServerResponseExt::Error { message: lobby_replay::ERR_REPLAY_NOT_FOUND.into(), code: Some(REPLAY_NOT_FOUND.into()) },
        ServerResponseExt::Error { message: lobby_replay::ERR_REPLAY_BUSY.into(), code: Some(REPLAY_BUSY.into()) },
        ServerResponseExt::Error { message: lobby_replay::ERR_REPLAY_BAD.into(), code: Some(REPLAY_BAD.into()) },
    ];
    let mut text = String::from("# B5-1 lobby lines (docs/v35/B5_PROTOCOL.md §B.4); REQ = app to server, RESP = server to app. Synthetic.\n");
    for r in &reqs {
        text.push_str(&format!("REQ  {}\n", serde_json::to_string(r).unwrap()));
    }
    for r in &resps {
        text.push_str(&format!("RESP {}\n", serde_json::to_string(r).unwrap()));
    }
    if std::env::var("BLT2_GOLDEN_REGEN").is_ok() {
        std::fs::write(&path, &text).unwrap();
    }
    let want = std::fs::read_to_string(&path).expect("golden file (BLT2_GOLDEN_REGEN=1 writes it)");
    assert_eq!(text, want);
    // every line parses back; the 3.1 view of a response (ServerResponse) round-trips too
    for l in want.lines().filter(|l| !l.starts_with('#')) {
        let (k, j) = l.split_at(5);
        if k == "REQ  " {
            let r: ClientRequest = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
        } else {
            let r: ServerResponseExt = serde_json::from_str(j).unwrap();
            assert_eq!(serde_json::to_string(&r).unwrap(), j);
            let _v31: ServerResponse = r.into();
        }
    }
    // an old request form without the optional fields
    let r: ClientRequest = serde_json::from_str(r#"{"ListReplays":{}}"#).unwrap();
    assert_eq!(r, ClientRequest::ListReplays { page: 0 });
}

#[test]
fn ids_names_and_the_match_id_vector() {
    // the match id of a fixed input (B5_PROTOCOL §B.3 vector)
    let block = game_block(&["Ali", "Bea", "Cem"]);
    let w = [0x11u8; 32];
    let id = rs::match_id(1_793_914_250, &block, &w);
    let mut manual = Vec::new();
    manual.extend_from_slice(b"blt2-match 1");
    manual.extend_from_slice(&1_793_914_250u32.to_le_bytes());
    manual.push(0x07);
    manual.extend_from_slice(&[0x44, 0x36]);
    manual.extend_from_slice(&0x0000_A8DCu32.to_le_bytes());
    manual.extend_from_slice(&w);
    assert_eq!(id, blt2_net::lobby_chan::sha256(&[&manual]));
    eprintln!("match_id vector: {}", blt2_net::util::hex(&id));
    let names: BTreeMap<u8, String> = rs::setup_players(&block).into_iter().map(|p| (p.aid, p.name)).collect();
    assert_eq!(names.len(), 3);
    // control characters and a leading '[' go, 10 characters at most
    let mut b = game_block(&["[Sistem\u{7}xyzw"]);
    b[rs::SETUP_MEMBERS_OFF] = 1;
    assert_eq!(rs::setup_players(&b)[0].name, "Sistemxyz");
    assert!(rs::id_valid(&"0a".repeat(32)) && !rs::id_valid(&"0A".repeat(32)) && !rs::id_valid("0a"));
}

fn rss_kib() -> u64 {
    let out = std::process::Command::new("ps").args(["-o", "rss=", "-p", &std::process::id().to_string()]).output().unwrap();
    String::from_utf8_lossy(&out.stdout).trim().parse().unwrap_or(0)
}

/// Resident memory the store adds with every B5 bound reached at once (B5-FMT2: the 8 MiB per-file cap and the ONE
/// in-flight budget of 12 MiB shared by the relay's parked captures and the writer queue): an index of 10,000 files and
/// the in-flight budget full of real captures (one of them the size of an 8 MiB file). Run alone:
/// `cargo test --release --test replays b5_memory -- --ignored --nocapture --test-threads=1`.
#[test]
#[ignore]
fn b5_memory_at_its_caps() {
    // the captures first (building their set lists leaves freed heap behind), then the files, then the baseline
    let one = synth_with(70, 36_000, 13, None, true);
    let big = synth_with(71, 210_000, 13, None, true);
    let dir = scratch("mem");
    for k in 0..rs::MAX_FILES_DEFAULT {
        let id = blt2_net::lobby_chan::sha256(&[b"b5 mem".as_slice(), &(k as u64).to_le_bytes()]);
        let h = rs::ReplayHeader {
            format: 2, rev: rs::HEADER_REV, key: rs::KEY_WATCH8.into(), match_id: blt2_net::util::hex(&id), created_unix: 1_800_000_000 + k as u64,
            ds_epoch: k as u32, sets: 9000, duration_ms: rs::duration_ms(9000), sets_sha256: "0".repeat(64),
            players: (0..8u8).map(|a| ReplayPlayer { aid: a, name: format!("Oyuncu{}", a) }).collect(),
            watch: "0011223344556677".into(), sim: String::new(), engine: "jit-a64".into(), end: "close".into(), records: 1,
            src: String::new(), by: String::new(),
        };
        let mut b = b"BLT2SRP2 ".to_vec();
        b.extend_from_slice(serde_json::to_string(&h).unwrap().as_bytes());
        b.push(b'\n');
        let sha = blt2_net::lobby_chan::sha256(&[&b]);
        b.extend_from_slice(&[0, 32, 0]);
        b.extend_from_slice(&sha);
        std::fs::write(dir.join(format!("{}.b5r", h.match_id)), &b).unwrap();
    }
    let base = rss_kib();
    let store = store_at(&dir, |_| {});
    assert_eq!(store.usage().0, rs::MAX_FILES_DEFAULT);
    let after_index = rss_kib();
    // captures of real bytes: dense 4-seat sets; the big one is the size of a file at the 8 MiB cap
    let real = |c: &Capture| -> usize { c.records.iter().map(|r| r.encode_body().len()).sum() };
    let mut one = one;
    one.bytes = real(&one);
    let mut big = big;
    big.bytes = real(&big);
    let big_file = rs::prepare(&big, 1).unwrap().size;
    assert!(big_file <= rs::FILE_MAX_DEFAULT && big_file > rs::FILE_MAX_DEFAULT - (1 << 20), "the big capture's file: {} bytes", big_file);
    let (sink, _rx, _q) = rs::sink_pair();
    assert!(sink.offer(big.clone()), "a capture of an 8 MiB file fits the in-flight budget");
    let mut queued = 1;
    while sink.offer(one.clone()) {
        queued += 1;
    }
    let inflight = sink.queued_bytes();
    assert!(inflight <= rs::INFLIGHT_BYTES_MAX);
    let after_all = rss_kib();
    eprintln!(
        "B5 memory: base {} KiB; index of {} files +{} KiB (counted {} KiB); in flight {} captures ({} KiB: one {} KiB = an {} B file, the rest {} KiB each) +{} KiB; total +{} KiB",
        base, rs::MAX_FILES_DEFAULT, after_index.saturating_sub(base), store.index_heap() >> 10, queued, inflight >> 10,
        big.bytes >> 10, big_file, one.bytes >> 10, after_all.saturating_sub(after_index), after_all.saturating_sub(base)
    );
    assert!(after_all.saturating_sub(base) < 20 << 10, "B5 adds {} KiB", after_all.saturating_sub(base));
    let _ = std::fs::remove_dir_all(&dir);
}

// ------------------------------------------------------------------ B5-FMT2: format 2

/// The bytes per set of a dense synthetic capture, then a file just under and one just over the 8 MiB cap.
#[test]
fn the_per_file_cap_is_8_mib() {
    assert_eq!(rs::FILE_MAX_DEFAULT, 8 << 20);
    let probe = rs::prepare(&synth_with(80, 20_000, 14, None, true), 1).unwrap().size;
    let per_set = probe as f64 / 20_000.0;
    let n_under = ((8u64 << 20) as f64 * 0.97 / per_set) as u32;
    let n_over = ((8u64 << 20) as f64 * 1.03 / per_set) as u32;
    let under = synth_with(81, n_under, 14, None, true);
    let over = synth_with(82, n_over, 14, None, true);
    let dir = scratch("cap8");
    let store = store_at(&dir, |_| {});
    let su = rs::prepare(&under, 1).unwrap().size;
    let so = rs::prepare(&over, 1).unwrap().size;
    eprintln!("8 MiB cap: {} sets = {} B stored, {} sets = {} B refused ({:.1} B/set)", n_under, su, n_over, so, per_set);
    assert!(su > 4 << 20 && su <= 8 << 20 && so > 8 << 20);
    let Outcome::Stored(id) = store.ingest(&under, 10) else { panic!("an under-8-MiB match is stored") };
    assert!(matches!(store.ingest(&over, 11), Outcome::Refused(Refuse::TooLarge(x)) if x > 8 << 20));
    // the whole download through the real lobby, part by part: equal to the file
    let srv = lobby_with(Some(store.clone()));
    let file = download(&srv, &blt2_net::util::hex(&id));
    assert_eq!(file.len() as u64, store.entry(&id).unwrap().bytes);
    assert!(file.len() as u64 > 4 << 20 && file.len() as u64 <= 8 << 20);
    let p = rs::parse_file(&file).unwrap();
    assert_eq!((p.header.format, p.header.sets), (2, n_under));
    // the queue takes one such capture alone; two at once exceed the in-flight budget (the second is dropped)
    let (sink, _rx, _) = rs::sink_pair();
    let mut a = under.clone();
    a.bytes = 8 << 20;
    assert!(sink.offer(a.clone()));
    assert!(!sink.offer(a), "a second 8 MiB capture while the first waits: dropped, never waits");
    assert_eq!(sink.dropped.load(std::sync::atomic::Ordering::Relaxed), 1);
}

/// The relay counts the writer queue's bytes with its own parked captures (one in-flight budget).
#[test]
fn the_relay_shares_the_in_flight_budget_with_the_writer_queue() {
    // queue nearly full: the relay drops the next capture (counted) instead of parking it
    let full = Arc::new(std::sync::atomic::AtomicUsize::new(rs::INFLIGHT_BYTES_MAX - 1024));
    let mut net = Net::new(3, true);
    net.relay.replays_share_budget(full.clone());
    let block = game_block(&["Ali", "Bea", "Cem"]);
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 66, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.round(1, 10, vec![setup_frame(&block)]);
    net.play(700);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 66, aid: 0, reason: 0, final_n: None }), true);
    net.play(3);
    assert!(net.relay.take_replay_captures().is_empty());
    assert_eq!(net.relay.spect_counters().b5_dropped, 1);
    // the queue drained: the next session is captured
    full.store(0, std::sync::atomic::Ordering::Release);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 67, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.round(1, 11, vec![setup_frame(&block)]);
    net.play(700);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 67, aid: 0, reason: 0, final_n: None }), true);
    net.play(3);
    assert_eq!(net.relay.take_replay_captures().len(), 1);
}

/// The MACs of the assoc tables of a parsed file, per (table kind, aid).
fn file_macs(p: &rs::ParsedFile) -> Vec<BTreeMap<(u8, u8), [u8; 6]>> {
    p.records
        .iter()
        .filter_map(|r| match r {
            SpectRecord::Assoc(a) => {
                let mut m = BTreeMap::new();
                for t in &a.tables {
                    for aid in 0..8u8 {
                        if t.aid_mask & (1 << aid) != 0 {
                            assert_eq!(t.entries[aid as usize].1, [0u8; 30], "info bytes zero");
                            m.insert((t.kind, aid), t.entries[aid as usize].0);
                        }
                    }
                }
                Some(m)
            }
            _ => None,
        })
        .collect()
}

/// One session of the stable-MAC room: DS_OPEN on `bss`, the setup block, `frames` frames, the parent's close; the file.
fn stable_session(net: &mut Net, epoch: u32, bss: u32, bitmap: u16, frames: usize) -> rs::ParsedFile {
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: epoch, bss_epoch: bss, port: 15, aid: 0, aid_bitmap: bitmap, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.play(20);
    net.round(bss, 10, vec![setup_frame(&game_block(&["Ali", "Bea", "Cem"]))]);
    net.play(frames);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: epoch, aid: 0, reason: 0, final_n: None }), true);
    net.play(5);
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1);
    let b = rs::build_file(&caps[0], 1).unwrap().bytes;
    rs::parse_file(&b).unwrap()
}

/// B5-FMT2 (owner decision 3, B5-2 question 4): ONE stable virtual MAC per device for the whole room. A lobby of three
/// children, one leaves before the match, the other two associate to the match BSS in the other order (their aids
/// change); the stored match table gives each device the MAC it had in the lobby table. A second match of the same room
/// keeps them; the map goes with the room; no real MAC reaches the file.
#[test]
fn one_stable_virtual_mac_per_device_for_the_room_even_when_aids_change() {
    let dev = |k: u8| [0x5C, 0x17, 0x9A, 0x40, 0x00, k];
    let parent = [0xA0, 1, 2, 3, 4, 5];
    let mut net = Net::new(4, true);
    // lobby BSS 1: children 1, 2, 3 at aids 1, 2, 3
    net.parent_state(1, parent_state::STARTED, parent);
    net.associate_mac(1, 1, 1, dev(1), 0x11);
    net.associate_mac(2, 1, 2, dev(2), 0x12);
    net.associate_mac(3, 1, 3, dev(3), 0x13);
    let st = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.clients[0].send_r(&Record::ParentState(st), true);
    net.run(20_000);
    // match BSS 2: child 2 left; child 3 associates first (aid 1), child 1 second (aid 2)
    net.parent_state(2, parent_state::STARTED, parent);
    net.associate_mac(3, 2, 1, dev(3), 0x23);
    net.associate_mac(1, 2, 2, dev(1), 0x21);
    let p = stable_session(&mut net, 501, 2, 0x07, 700);
    assert_eq!((p.header.format, p.header.rev), (2, rs::HEADER_REV));
    let tabs = file_macs(&p);
    assert!(!tabs.is_empty());
    let t = &tabs[0];
    let (m, l) = (table_kind::MATCH, table_kind::LOBBY);
    assert!(t.contains_key(&(l, 3)), "the lobby table is stored: {:?}", t);
    for mac in t.values() {
        assert!(rs::is_stable_mac(mac), "{:?}", mac);
    }
    assert_eq!(t[&(m, 0)], t[&(l, 0)], "the parent: one MAC in both tables");
    assert_eq!(t[&(m, 1)], t[&(l, 3)], "child 3: lobby aid 3, match aid 1, the same MAC");
    assert_eq!(t[&(m, 2)], t[&(l, 1)], "child 1: lobby aid 1, match aid 2, the same MAC");
    let lobby_macs: std::collections::BTreeSet<[u8; 6]> = (0..4).map(|a| t[&(l, a)]).collect();
    assert_eq!(lobby_macs.len(), 4, "four devices, four MACs (the child that left keeps its own)");
    // the B5-1 format would have given the match aids other MACs than the lobby aids of the same device
    assert_ne!(rs::virtual_mac(m, 1), rs::virtual_mac(l, 3));
    // nothing real in the file
    let file_bytes: Vec<u8> = p.records.iter().flat_map(|r| r.encode_body()).collect();
    for mac in [parent, dev(1), dev(2), dev(3)] {
        assert!(!file_bytes.windows(6).any(|w| w == mac), "a real MAC in the file: {:?}", mac);
    }
    assert_eq!(net.relay.replay_room_devices(net.room), 4);
    // a second match of the same room, aids back in lobby order and a new device joining at aid 3
    let st = ParentState { bss_epoch: 2, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.clients[0].send_r(&Record::ParentState(st), true);
    net.run(20_000);
    net.parent_state(3, parent_state::STARTED, parent);
    net.associate_mac(1, 3, 1, dev(1), 0x31);
    net.associate_mac(2, 3, 2, dev(2), 0x32);
    net.associate_mac(3, 3, 3, dev(9), 0x33); // another device on the third client
    let p2 = stable_session(&mut net, 502, 3, 0x0F, 700);
    let t2 = &file_macs(&p2)[0];
    assert_eq!(t2[&(m, 0)], t[&(m, 0)], "the parent keeps its MAC across the room's matches");
    assert_eq!(t2[&(m, 1)], t[&(l, 1)], "child 1 keeps its MAC");
    assert_eq!(t2[&(m, 2)], t[&(l, 2)], "child 2 (back) keeps its MAC");
    assert!(!t.values().any(|v| *v == t2[&(m, 3)]), "a new device gets a new MAC");
    assert_eq!(net.relay.replay_room_devices(net.room), 5);
    assert_eq!(net.relay.replay_mac_overflow(), 0);
    // the room closes: the map goes with it
    let room = net.room;
    net.relay.close_room(net.now, room);
    assert_eq!(net.relay.replay_room_devices(room), 0);
}

/// The relay's map: first-seen order, a cap, an entry beyond it gets the format-1 virtual MAC.
#[test]
fn the_stable_mac_map_and_its_cap() {
    let mut entries = [([0u8; 6], [0x77u8; 30]); 8];
    for a in 0..8 {
        entries[a].0 = [0x10, 0, 0, 0, 0, a as u8];
    }
    let mut a = SpecAssoc { ds_epoch: 1, at_n: 0, tables: vec![AssocTable { bss_epoch: 2, aid_mask: 0xFF, kind: table_kind::MATCH, entries }] };
    let mut map = Vec::new();
    let mut a1 = a.clone();
    assert_eq!(rs::sanitize_assoc_stable(&mut a1, &mut map), 0);
    for k in 0..8 {
        assert_eq!(a1.tables[0].entries[k], (rs::stable_mac(k as u16 + 1), [0u8; 30]));
    }
    // the same devices again (another table order): the same MACs
    a.tables[0].entries.reverse();
    let mut a2 = a.clone();
    rs::sanitize_assoc_stable(&mut a2, &mut map);
    assert_eq!(a2.tables[0].entries[0].0, rs::stable_mac(8));
    // the store's second pass keeps stable MACs and replaces anything else
    let mut a3 = a1.clone();
    a3.tables[0].entries[3].0 = [0x10, 0, 0, 0, 0, 3];
    rs::sanitize_assoc(&mut a3);
    assert_eq!(a3.tables[0].entries[2].0, rs::stable_mac(3));
    assert_eq!(a3.tables[0].entries[3].0, rs::virtual_mac(table_kind::MATCH, 3));
    // the cap
    let mut big: Vec<[u8; 6]> = (0..rs::STABLE_MACS_MAX).map(|i| [0x20, 0, 0, 0, (i >> 8) as u8, i as u8]).collect();
    let mut a4 = a.clone();
    assert_eq!(rs::sanitize_assoc_stable(&mut a4, &mut big), 8);
    assert_eq!(big.len(), rs::STABLE_MACS_MAX);
    assert!(!rs::is_stable_mac(&a4.tables[0].entries[0].0));
    assert!(!rs::is_stable_mac(&[0x02, 0x00, 0xB5, 0x02, 0, 0]), "k = 0 is not a stable MAC");
}

/// Format 1 files (B5-1) stay readable, listed and served; a format-2 header that is not of this server's shape (a key
/// it does not know, no rev) is refused; format 2 with a higher rev and extra keys is read (additive).
#[test]
fn format_1_files_stay_listed_served_and_readable() {
    let dir = scratch("fmt1");
    let cap = synth(90, 900, 15, None);
    // a format-1 file written the B5-1 way (same records, BLT2SRP1 + format 1 header)
    let b2 = rs::build_file(&cap, 1_800_000_000).unwrap();
    let nl = b2.bytes.iter().position(|b| *b == b'\n').unwrap();
    let mut h1 = b2.header.clone();
    h1.format = 1;
    h1.rev = 0;
    h1.key.clear();
    let to_file = |magic: &[u8], json: &str, body: &[u8]| -> Vec<u8> {
        let mut f = magic.to_vec();
        f.push(b' ');
        f.extend_from_slice(json.as_bytes());
        f.push(b'\n');
        f.extend_from_slice(body);
        let sha = blt2_net::lobby_chan::sha256(&[&f]);
        f.extend_from_slice(&[0, 32, 0]);
        f.extend_from_slice(&sha);
        f
    };
    let body = &b2.bytes[nl + 1..b2.bytes.len() - 35];
    let json1 = serde_json::to_string(&h1).unwrap();
    assert!(!json1.contains("\"rev\"") && !json1.contains("\"key\""), "a format-1 header has neither key: {}", json1);
    let f1 = to_file(rs::MAGIC, &json1, body);
    let p1 = rs::parse_file(&f1).expect("a format-1 file parses");
    assert_eq!((p1.header.format, p1.header.rev, p1.header.key.as_str()), (1, 0, ""));
    std::fs::write(dir.join(format!("{}.b5r", h1.match_id)), &f1).unwrap();
    let store = store_at(&dir, |_| {});
    assert_eq!(store.usage().0, 1, "listed after a restart");
    let srv = lobby_with(Some(store.clone()));
    let items = list_all(&srv);
    assert_eq!(items.len(), 1);
    assert_eq!(download(&srv, &items[0].id), f1, "served byte for byte");
    // the same match recorded again (format 2, longer): extended over the format-1 file; equal length: exists
    assert_eq!(store.ingest(&cap, 5), Outcome::Exists(b2.id));
    assert_eq!(store.ingest(&synth(90, 1200, 15, None), 6), Outcome::Extended(b2.id));
    let now = std::fs::read(dir.join(format!("{}.b5r", h1.match_id))).unwrap();
    assert!(now.starts_with(rs::MAGIC2));
    // header checks: format 1 with rev/key, format 2 without rev or with another key, a mixed magic: refused
    let mut bad = b2.header.clone();
    bad.key = "sim1".into();
    assert!(rs::parse_header(&to_file(rs::MAGIC2, &serde_json::to_string(&bad).unwrap(), body)).is_err(), "an unknown key");
    let mut bad = b2.header.clone();
    bad.rev = 0;
    assert!(rs::parse_header(&to_file(rs::MAGIC2, &serde_json::to_string(&bad).unwrap(), body)).is_err(), "format 2 without rev");
    assert!(rs::parse_header(&to_file(rs::MAGIC, &serde_json::to_string(&b2.header).unwrap(), body)).is_err(), "SRP1 with a format-2 header");
    assert!(rs::parse_header(&to_file(rs::MAGIC2, &json1, body)).is_err(), "SRP2 with a format-1 header");
    // additive: a later revision with a key this reader does not know is read
    let mut later: serde_json::Value = serde_json::to_value(&b2.header).unwrap();
    later["rev"] = 7.into();
    later["sim"] = "ab".repeat(32).into();
    let f7 = to_file(rs::MAGIC2, &later.to_string(), body);
    assert_eq!(rs::parse_file(&f7).unwrap().header.rev, 7);
}

/// The format-2 header line (the app's parser and the owner's kit tool read it): field order and the versioned keys.
#[test]
fn format_2_header_line() {
    let b = rs::build_file(&synth(91, 800, 16, None), 1_800_000_123).unwrap();
    let nl = b.bytes.iter().position(|x| *x == b'\n').unwrap();
    let line = std::str::from_utf8(&b.bytes[..nl]).unwrap();
    eprintln!("{}", line);
    assert!(line.starts_with("BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\""), "{}", line);
    assert!(line.contains("\"watch\":\"57415443482d4235\""));
}

// REPLAY-SIMID (docs/v35/REPLAY-SIMID.md): a match parent that sent its simulation watch identity gives a format-2 file of
// rev 2 with the key "sim8" (its `sim`, 16 hex, after `watch`), listed with `sim`; without one the file and the list item are
// byte for byte as before (rev 1, "watch8", no `sim`).
#[test]
fn a_parent_sim8_gives_rev_2_with_the_key_sim8() {
    let mut cap = synth(92, 800, 17, None);
    let plain = rs::build_file(&cap, 1_800_000_124).unwrap();
    cap.sim8 = Some([0x5a; 8]);
    let b = rs::build_file(&cap, 1_800_000_124).unwrap();
    let nl = b.bytes.iter().position(|x| *x == b'\n').unwrap();
    let line = std::str::from_utf8(&b.bytes[..nl]).unwrap();
    assert!(line.starts_with("BLT2SRP2 {\"format\":2,\"rev\":2,\"key\":\"sim8\",\"match_id\":\""), "{}", line);
    assert!(line.contains("\"watch\":\"57415443482d4235\",\"sim\":\"5a5a5a5a5a5a5a5a\",\"engine\""), "{}", line);
    // the same match: the same id (the key is not in it), the same records
    assert_eq!(b.id, plain.id);
    let (h, _) = rs::parse_header(&b.bytes).unwrap();
    assert_eq!((h.rev, h.key.as_str(), h.sim.as_str()), (2, "sim8", "5a5a5a5a5a5a5a5a"));
    let p = rs::parse_file(&b.bytes).unwrap();
    assert_eq!(p.records.len(), rs::parse_file(&plain.bytes).unwrap().records.len());
    // without a sim8: rev 1, "watch8", no sim (the B5-FMT2 line)
    let nl0 = plain.bytes.iter().position(|x| *x == b'\n').unwrap();
    let line0 = std::str::from_utf8(&plain.bytes[..nl0]).unwrap();
    assert!(line0.starts_with("BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",") && !line0.contains("\"sim\""), "{}", line0);
    // the list: `sim` only on the item of a sim8 file
    let dir = scratch("simid");
    let store = store_at(&dir, |_| {});
    let Outcome::Stored(_) = store.ingest(&cap, 1_800_000_000) else { panic!() };
    let other = synth(93, 800, 18, None);
    let Outcome::Stored(_) = store.ingest(&other, 1_800_000_001) else { panic!() };
    let (items, _, _) = store.list(0);
    assert_eq!(items.len(), 2);
    let with: Vec<_> = items.iter().filter(|i| i.sim.is_some()).collect();
    assert_eq!(with.len(), 1);
    assert_eq!(with[0].sim.as_deref(), Some("5a5a5a5a5a5a5a5a"));
    let js = serde_json::to_string(items.iter().find(|i| i.sim.is_none()).unwrap()).unwrap();
    assert!(!js.contains("\"sim\""), "{}", js);
    let js = serde_json::to_string(with[0]).unwrap();
    assert!(js.ends_with(",\"engine\":\"jit-a64\",\"sim\":\"5a5a5a5a5a5a5a5a\"}") || js.contains("\"sim\":\"5a5a5a5a5a5a5a5a\""), "{}", js);
}

#[test]
fn the_sim8_header_shapes() {
    let mut cap = synth(94, 800, 19, None);
    cap.sim8 = Some([0x11; 8]);
    let b = rs::build_file(&cap, 1_800_000_125).unwrap();
    let nl = b.bytes.iter().position(|x| *x == b'\n').unwrap();
    let line = std::str::from_utf8(&b.bytes[..nl]).unwrap().to_string();
    let with = |from: &str, to: &str| -> Vec<u8> {
        let l = line.replacen(from, to, 1);
        let mut v = l.into_bytes();
        v.push(b'\n');
        v
    };
    assert!(rs::parse_header(&with("", "")).is_ok());
    assert!(rs::parse_header(&with("\"rev\":2,", "\"rev\":9,")).is_ok()); // a later rev, the same key
    assert!(rs::parse_header(&with("\"rev\":2,", "\"rev\":1,")).is_err()); // sim8 came with rev 2
    assert!(rs::parse_header(&with("\"sim\":\"1111111111111111\"", "\"sim\":\"11\"")).is_err());
    assert!(rs::parse_header(&with("\"sim\":\"1111111111111111\"", "\"sim\":\"111111111111111G\"")).is_err());
    assert!(rs::parse_header(&with(",\"sim\":\"1111111111111111\"", "")).is_err()); // the key without its field
    assert!(rs::parse_header(&with("\"key\":\"sim8\"", "\"key\":\"sim9\"")).is_err()); // a key this server does not know
    assert!(rs::parse_header(&with("\"key\":\"sim8\"", "\"key\":\"watch8\"")).is_ok()); // watch8 ignores an extra sim
}

// MERGE-GEC-1: REPLAY-SIMID's key "sim8" and GEC-1's newcomers in `players` share ONE header rev 2. A file of either parent
// branch alone (GEC-1: rev 2 / "watch8" + a joined player; REPLAY-SIMID: rev 2 / "sim8", no joined player) and the
// combined form (rev 2 / "sim8" + a joined player) are written, parsed, stored and listed; neither = rev 1 / "watch8".
fn header_line(b: &rs::Built) -> String {
    let nl = b.bytes.iter().position(|x| *x == b'\n').unwrap();
    std::str::from_utf8(&b.bytes[..nl]).unwrap().to_string()
}

#[test]
fn merge_gec1_joined_and_sim8_share_rev_2() {
    let newcomer = ReplayPlayer { aid: 5, name: "Yeni1".into() };
    let plain = synth(95, 800, 21, None);
    let base_players = rs::parse_header(&rs::build_file(&plain, 1_800_000_130).unwrap().bytes).unwrap().0.players;
    assert!(!base_players.iter().any(|p| p.aid == 5), "the synthetic match has no seat 5 player");
    // (1) GEC-1 alone: rev 2, key watch8, no sim, the newcomer listed
    let mut gec = plain.clone();
    gec.joined = vec![newcomer.clone()];
    let bg = rs::build_file(&gec, 1_800_000_130).unwrap();
    let lg = header_line(&bg);
    assert!(lg.starts_with("BLT2SRP2 {\"format\":2,\"rev\":2,\"key\":\"watch8\",") && !lg.contains("\"sim\""), "{}", lg);
    let (hg, _) = rs::parse_header(&bg.bytes).unwrap();
    assert_eq!((hg.rev, hg.key.as_str(), hg.sim.as_str()), (2, "watch8", ""));
    assert!(hg.players.contains(&newcomer) && hg.players.len() == base_players.len() + 1);
    // (2) REPLAY-SIMID alone: rev 2, key sim8, players as the setup block names them
    let mut sim = plain.clone();
    sim.sim8 = Some([0x22; 8]);
    let bs = rs::build_file(&sim, 1_800_000_130).unwrap();
    let (hs, _) = rs::parse_header(&bs.bytes).unwrap();
    assert_eq!((hs.rev, hs.key.as_str(), hs.sim.as_str()), (2, "sim8", "2222222222222222"));
    assert_eq!(hs.players, base_players);
    // (3) both: ONE rev 2 with the key sim8 and the newcomer
    let mut both = sim.clone();
    both.joined = vec![newcomer.clone()];
    let bb = rs::build_file(&both, 1_800_000_130).unwrap();
    let lb = header_line(&bb);
    assert!(lb.starts_with("BLT2SRP2 {\"format\":2,\"rev\":2,\"key\":\"sim8\","), "{}", lb);
    assert!(lb.contains("\"Yeni1\"") && lb.contains("\"sim\":\"2222222222222222\""), "{}", lb);
    let (hb, _) = rs::parse_header(&bb.bytes).unwrap();
    assert_eq!((hb.rev, hb.key.as_str(), hb.sim.as_str()), (2, "sim8", "2222222222222222"));
    assert_eq!(hb.players, hg.players);
    // (4) neither: rev 1, watch8, byte for byte the B5-FMT2 line
    let lp = header_line(&rs::build_file(&plain, 1_800_000_130).unwrap());
    assert!(lp.starts_with("BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",") && !lp.contains("\"sim\"") && !lp.contains("Yeni1"), "{}", lp);
    // the same match id and records in every form (neither the key nor the names are in the id)
    for b in [&bg, &bs, &bb] {
        assert_eq!(b.id, rs::build_file(&plain, 1_800_000_130).unwrap().id);
        assert_eq!(rs::parse_file(&b.bytes).unwrap().records.len(), rs::parse_file(&rs::build_file(&plain, 1_800_000_130).unwrap().bytes).unwrap().records.len());
    }
    // stored and listed: the GEC-1 file without `sim`, the combined one with it; both name the newcomer
    for (cap, want_sim) in [(&gec, None), (&both, Some("2222222222222222"))] {
        let dir = scratch(if want_sim.is_some() { "mgec_both" } else { "mgec_gec" });
        let store = store_at(&dir, |_| {});
        let Outcome::Stored(_) = store.ingest(cap, 1_800_000_000) else { panic!() };
        let (items, _, _) = store.list(0);
        assert_eq!(items.len(), 1);
        assert_eq!(items[0].sim.as_deref(), want_sim);
        assert!(items[0].players.contains(&newcomer), "{:?}", items[0].players);
    }
}

#[test]
fn the_lobby_line_carries_sim_after_take() {
    let req = ClientRequest::CreateRoom {
        room_name: "Oda".into(),
        player_name: "Ali".into(),
        client_ip_override: None,
        client_build: Some("u3-app-3.5".into()),
        net_proto: Some(2),
    };
    let sim = "9".repeat(64);
    let mut ext = RequestExt { watch: Some("8".repeat(64)), take: true, ..RequestExt::default() };
    let no_sim = request_line(&req, &ext);
    ext.sim = Some(sim.clone());
    let line = request_line(&req, &ext);
    assert_eq!(line, format!("{},\"sim\":\"{}\"}}}}", &no_sim[..no_sim.len() - 2], sim));
    let back = request_ext(&line);
    assert_eq!(back.sim.as_deref(), Some(sim.as_str()));
    assert_eq!(request_ext(&no_sim).sim, None);
    // a malformed sim reads as absent
    assert_eq!(request_ext(&line.replace(&sim, "12")).sim, None);
}

// ------------------------------------------------------------------ 3.6 DURUM-TEKRAR: round points beside the file

/// A B2DZ-shaped round-start container (the header fields `replay_points` reads; the body a pattern).
fn point_box(kind: u8, key: (u32, u32), base: Option<((u32, u32), u8)>, state: u8, body: usize) -> Vec<u8> {
    let mut b = vec![0u8; 112 + body];
    b[..4].copy_from_slice(b"B2DZ");
    b[4..6].copy_from_slice(&1u16.to_le_bytes());
    b[8] = kind;
    b[9] = blt2_net::seed_wire::point::R;
    b[12..16].copy_from_slice(&key.0.to_le_bytes());
    b[16..20].copy_from_slice(&key.1.to_le_bytes());
    b[24..56].copy_from_slice(&[state; 32]);
    if let Some((k, s)) = base {
        b[56..60].copy_from_slice(&k.0.to_le_bytes());
        b[60..64].copy_from_slice(&k.1.to_le_bytes());
        b[64..96].copy_from_slice(&[s; 32]);
    }
    let t = b.len() as u32;
    b[108..112].copy_from_slice(&t.to_le_bytes());
    for (i, x) in b[112..].iter_mut().enumerate() {
        *x = (i as u8) ^ state;
    }
    b
}

/// G-SUNUCU-NOKTA: stream `pts` to `store` as the relay's points of `room` and name the stream in the capture.
fn with_points(store: &Store, room: u32, cap: &Capture, pts: &[blt2_net::replay_points::PointBox]) -> Capture {
    for p in pts {
        store.point(room, p);
    }
    let mut c = cap.clone();
    c.points_room = Some(room);
    c
}

/// The relay's order of a match's points: a full one, then deltas each against the one before (state bytes 1, 2, ...).
fn chain_points(e: u32, ns: &[u32], full_body: usize, delta_body: usize) -> Vec<blt2_net::replay_points::PointBox> {
    use blt2_net::replay_points as rp;
    let mut v = Vec::new();
    for (i, n) in ns.iter().enumerate() {
        let st = i as u8 + 1;
        let data = if i == 0 {
            point_box(rp::KIND_FULL, (e, *n), None, st, full_body)
        } else {
            point_box(rp::KIND_DELTA, (e, *n), Some(((e, ns[i - 1]), st - 1)), st, delta_body)
        };
        v.push(rp::PointBox { ds_epoch: e, n: *n, data: Arc::new(data) });
    }
    v
}

/// Seed off (no points in the capture): no `.b5p`, and the `.b5r` is byte for byte the file without the feature; with
/// points: the same `.b5r`, a `.b5p` beside it that reads back, and both leave together.
#[test]
fn round_points_go_beside_the_file_and_never_change_it() {
    use blt2_net::replay_points as rp;
    let plain = synth(3000, 1400, 4, None);
    let e = 3000;
    let pts = vec![
        rp::PointBox { ds_epoch: e, n: 99, data: Arc::new(point_box(rp::KIND_FULL, (e, 99), None, 1, 40_000)) },
        rp::PointBox { ds_epoch: e, n: 700, data: Arc::new(point_box(rp::KIND_DELTA, (e, 700), Some(((e, 99), 1)), 2, 3_000)) },
        rp::PointBox { ds_epoch: e, n: 1300, data: Arc::new(point_box(rp::KIND_DELTA, (e, 1300), Some(((e, 99), 1)), 3, 3_000)) },
    ];
    let d0 = scratch("points-off");
    let d1 = scratch("points-on");
    let s0 = store_at(&d0, |_| {});
    let s1 = store_at(&d1, |_| {});
    let Outcome::Stored(id) = s0.ingest(&plain, 1_800_000_000) else { panic!() };
    let with = with_points(&s1, 5, &plain, &pts);
    assert_eq!(s1.ingest(&with, 1_800_000_000), Outcome::Stored(id));
    let name = format!("{}.b5r", blt2_net::util::hex(&id));
    let pname = format!("{}.b5p", blt2_net::util::hex(&id));
    assert_eq!(std::fs::read(d0.join(&name)).unwrap(), std::fs::read(d1.join(&name)).unwrap(), "the .b5r is unchanged");
    assert_eq!(std::fs::read(d0.join(&name)).unwrap(), rs::build_file(&plain, 1_800_000_000).unwrap().bytes);
    assert!(!d0.join(&pname).exists());
    assert!(s0.read_points(&id).is_none());
    let (b, p) = s1.read_points(&id).expect("points");
    assert_eq!(p.entries.len(), 3);
    for (i, q) in pts.iter().enumerate() {
        assert_eq!(rp::container(&b, &p, i), &q.data[..]);
    }
    assert_eq!(p.chain(2), vec![0, 2]);
    assert_eq!(s1.counters.points_written.load(std::sync::atomic::Ordering::Relaxed), 1);
    assert_eq!(s1.streams_usage(), (0, 0), "the stream left the writer with its capture");
    // H-322: the points count in the store's bytes
    let e1 = s1.entry(&id).unwrap();
    assert_eq!(e1.points.unwrap().0, b.len() as u64);
    assert_eq!(s1.usage().1, e1.bytes + b.len() as u64);
    // only `.b5r` files are listed; the store reopens with the same index (and the same points)
    assert_eq!(files_in(&d1), vec![name.clone()]);
    drop(s1);
    let s1 = store_at(&d1, |_| {});
    assert_eq!(s1.usage(), (1, e1.bytes + b.len() as u64));
    assert_eq!(s1.entry(&id).unwrap().points, e1.points);
    assert!(s1.read_points(&id).is_some());
    // the owner deletes the .b5r: its .b5p goes at the next scan
    std::fs::remove_file(d1.join(&name)).unwrap();
    s1.rescan();
    assert!(!d1.join(&pname).exists());
    // a stored file aged out takes its .b5p along
    let d2 = scratch("points-age");
    let s2 = store_at(&d2, |c| c.max_age_days = 1);
    assert_eq!(s2.ingest(&with_points(&s2, 5, &plain, &pts), 1_000), Outcome::Stored(id));
    assert!(d2.join(&pname).exists());
    s2.sweep(1_000 + 3 * 86_400);
    assert!(!d2.join(&name).exists() && !d2.join(&pname).exists());
    // a damaged .b5p is not served; a .b5p that is not ours for the id is removed at the next load, the .b5r stays
    let d3 = scratch("points-bad");
    let s3 = store_at(&d3, |_| {});
    assert_eq!(s3.ingest(&with_points(&s3, 5, &plain, &pts), 1_800_000_000), Outcome::Stored(id));
    let mut g = std::fs::read(d3.join(&pname)).unwrap();
    g[200] ^= 1;
    std::fs::write(d3.join(&pname), &g).unwrap();
    assert!(s3.read_points(&id).is_none());
    let l = g.len();
    g[l - 50] ^= 1; // the trailer's match id
    std::fs::write(d3.join(&pname), &g).unwrap();
    drop(s3);
    let s3 = store_at(&d3, |_| {});
    assert!(!d3.join(&pname).exists(), "a foreign .b5p is removed");
    assert!(d3.join(&name).exists() && s3.entry(&id).unwrap().points.is_none());
    assert_eq!(s3.counters.points_bad_files.load(std::sync::atomic::Ordering::Relaxed), 1);
}

/// G-SUNUCU-NOKTA (H-322): eviction counts and removes the `.b5r` and the `.b5p` together; a capture without room for
/// both keeps the `.b5r` alone; a longer recording without points keeps the earlier `.b5p`; a stream of a capture that
/// is not stored is dropped.
#[test]
fn round_points_count_in_the_store_cap_and_leave_with_their_file() {
    let a = synth(1000, 1300, 1, None);
    let b = synth(2000, 1300, 2, None);
    let size = rs::build_file(&a, 10).unwrap().bytes.len() as u64;
    let size_b = rs::build_file(&b, 20).unwrap().bytes.len() as u64;
    let big = |e| chain_points(e, &[64, 400, 800, 1200], 300_000, 20_000);
    let pts_bytes = {
        let (f, _) = blt2_net::replay_points::build(&[0; 32], &big(1000));
        f.unwrap().len() as u64
    };
    // room for two `.b5r`, but only one `.b5r` with its points: storing b with points evicts a (and its points)
    let dir = scratch("points-cap");
    let st = store_at(&dir, |c| c.max_bytes = size + pts_bytes + size / 2);
    let Outcome::Stored(ia) = st.ingest(&with_points(&st, 1, &a, &big(1000)), 10) else { panic!() };
    assert_eq!(st.usage(), (1, size + pts_bytes));
    let Outcome::Stored(ib) = st.ingest(&with_points(&st, 2, &b, &big(2000)), 20) else { panic!() };
    assert_eq!(st.usage(), (1, size_b + pts_bytes), "a went with its points");
    let hex = blt2_net::util::hex;
    assert!(!dir.join(format!("{}.b5r", hex(&ia))).exists() && !dir.join(format!("{}.b5p", hex(&ia))).exists());
    assert!(dir.join(format!("{}.b5p", hex(&ib))).exists());
    assert_eq!(st.counters.evicted_cap.load(std::sync::atomic::Ordering::Relaxed), 1);
    // a store that cannot hold even one `.b5r` with its points keeps the `.b5r` alone (the stream is dropped)
    let dir2 = scratch("points-cap-small");
    let st2 = store_at(&dir2, |c| c.max_bytes = size + pts_bytes / 2);
    let Outcome::Stored(ia2) = st2.ingest(&with_points(&st2, 1, &a, &big(1000)), 10) else { panic!() };
    assert_eq!(st2.entry(&ia2).unwrap().points, None);
    assert_eq!(st2.usage(), (1, size));
    assert_eq!(st2.streams_usage(), (0, 0));
    assert_eq!(std::fs::read_dir(dir2.join("tmp")).unwrap().count(), 0, "the dropped stream left no file");
    // the same match again: Exists drops the new stream, the stored points stay
    let dir3 = scratch("points-again");
    let st3 = store_at(&dir3, |_| {});
    let Outcome::Stored(i3) = st3.ingest(&with_points(&st3, 1, &a, &big(1000)), 10) else { panic!() };
    let had = st3.entry(&i3).unwrap().points;
    assert!(had.is_some());
    assert_eq!(st3.ingest(&with_points(&st3, 1, &a, &chain_points(1000, &[64], 1000, 0)), 11), Outcome::Exists(i3));
    assert_eq!(st3.entry(&i3).unwrap().points, had);
    assert_eq!(st3.streams_usage(), (0, 0));
    assert_eq!(std::fs::read_dir(dir3.join("tmp")).unwrap().count(), 0);
    // a stream of another session than the capture's is dropped, the capture stored without points
    let dir4 = scratch("points-epoch");
    let st4 = store_at(&dir4, |_| {});
    let Outcome::Stored(i4) = st4.ingest(&with_points(&st4, 1, &a, &big(1001)), 10) else { panic!() };
    assert_eq!(st4.entry(&i4).unwrap().points, None);
    assert_eq!(st4.counters.streams_aborted.load(std::sync::atomic::Ordering::Relaxed), 1);
}

/// G-SUNUCU-NOKTA crash safety and memory: every point is on disk as soon as the writer has it (the stream file grows by
/// exactly that point; the writer keeps no container), a server stopped mid-match leaves only the stream in `tmp/`,
/// which the next start removes without touching a stored file; a stream cut anywhere reads back up to its last whole
/// point.
#[test]
fn round_point_streams_write_through_and_a_crash_leaves_no_trace() {
    use blt2_net::replay_points as rp;
    let dir = scratch("points-crash");
    let st = store_at(&dir, |_| {});
    let a = synth(1000, 1300, 1, None);
    let Outcome::Stored(ia) = st.ingest(&a, 1_800_000_000) else { panic!() };
    let pts = chain_points(7, &(1..=40).map(|k| k * 600).collect::<Vec<_>>(), 200_000, 15_000);
    let mut on_disk = rp::HEAD as u64;
    for p in &pts {
        st.point(9, p);
        on_disk += (rp::RECORD + p.data.len()) as u64;
        assert_eq!(st.streams_usage(), (1, on_disk));
        let part: Vec<_> = std::fs::read_dir(dir.join("tmp")).unwrap().flatten().collect();
        assert_eq!(part.len(), 1);
        assert_eq!(part[0].metadata().unwrap().len(), on_disk, "the point is in the file");
    }
    // the cut stream (the server stopped here) reads back every whole point
    let part = std::fs::read_dir(dir.join("tmp")).unwrap().flatten().next().unwrap().path();
    let raw = std::fs::read(&part).unwrap();
    let cut = raw.len() - 1000;
    let q = rp::parse_partial(&raw[..cut]).unwrap();
    assert_eq!(q.entries.len(), pts.len() - 1);
    assert_eq!(rp::parse_partial(&raw).unwrap().entries.len(), pts.len());
    // the next start removes the stream; the stored file and its listing are untouched
    let before = std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&ia)))).unwrap();
    drop(st);
    let st = store_at(&dir, |_| {});
    assert!(!part.exists());
    assert_eq!(st.usage().0, 1);
    assert_eq!(std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&ia)))).unwrap(), before);
    // an abort removes the stream at once
    st.point(3, &pts[0]);
    assert_eq!(st.streams_usage().0, 1);
    st.point_abort(3);
    assert_eq!(st.streams_usage(), (0, 0));
    assert_eq!(std::fs::read_dir(dir.join("tmp")).unwrap().count(), 0);
}

/// G-SUNUCU-NOKTA: the list names the points' size, GetReplay `points` serves the `.b5p` in parts (its own total and
/// the hash its trailer announces), a match without points answers NOT_FOUND for them; the replay's own parts are as
/// before.
#[test]
fn round_points_download_in_parts() {
    let dir = scratch("points-dl");
    let st = store_at(&dir, |_| {});
    let a = synth(1000, 1300, 1, None);
    let b = synth(2000, 1300, 2, None);
    let pts = chain_points(1000, &[64, 500, 900, 1250], 40_000, 9_000);
    let Outcome::Stored(ia) = st.ingest(&with_points(&st, 1, &a, &pts), 10) else { panic!() };
    let Outcome::Stored(ib) = st.ingest(&b, 20) else { panic!() };
    let srv = lobby_with(Some(st.clone()));
    let items = list_all(&srv);
    let hex = blt2_net::util::hex;
    let ita = items.iter().find(|i| i.id == hex(&ia)).unwrap();
    let itb = items.iter().find(|i| i.id == hex(&ib)).unwrap();
    let pfile = std::fs::read(dir.join(format!("{}.b5p", hex(&ia)))).unwrap();
    assert_eq!(ita.points, Some(pfile.len() as u64));
    assert_eq!(itb.points, None);
    let line = serde_json::to_string(itb).unwrap();
    assert!(!line.contains("points"), "an item without points is the item as before: {line}");
    assert_eq!(download(&srv, &hex(&ia)), std::fs::read(dir.join(format!("{}.b5r", hex(&ia)))).unwrap());
    let mut out = Vec::new();
    loop {
        match req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: out.len() as u64, points: true, talk: false }) {
            ServerResponseExt::ReplayPart { offset, total, sha256, data, .. } => {
                assert_eq!((offset, total), (out.len() as u64, pfile.len() as u64));
                assert_eq!(sha256, hex(&pfile[pfile.len() - 32..]));
                out.extend(blt2_net::util::unhex(&data).unwrap());
                if out.len() as u64 >= total {
                    break;
                }
            }
            ref o if code_of(o) == Some(REPLAY_BUSY) => std::thread::sleep(std::time::Duration::from_millis(250)),
            o => panic!("{o:?}"),
        }
    }
    assert_eq!(out, pfile);
    let p = blt2_net::replay_points::parse(&out).unwrap();
    assert_eq!(hex(&blt2_net::lobby_chan::sha256(&[&out[..out.len() - 32]])), hex(&out[out.len() - 32..]));
    assert_eq!(p.match_id, Some(ia));
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ib), offset: 0, points: true, talk: false })), Some(REPLAY_NOT_FOUND));
    assert_eq!(
        code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: pfile.len() as u64, points: true, talk: false })),
        Some(REPLAY_BAD)
    );
    // the request line: `points` only when true
    let l0 = serde_json::to_string(&ClientRequest::GetReplay { id: "5f".repeat(32), offset: 0, points: false, talk: false }).unwrap();
    let l1 = serde_json::to_string(&ClientRequest::GetReplay { id: "5f".repeat(32), offset: 0, points: true, talk: false }).unwrap();
    assert!(!l0.contains("points") && l1.contains("\"points\":true"));
}

/// 3.6 G-ONE-CIKAN-2: the list names the voice markers' size, GetReplay `talk` serves the `.b5t` in parts (its own total,
/// the hash its trailer announces), a match without markers answers NOT_FOUND for them, `points` and `talk` together are
/// REPLAY_BAD, a damaged `.b5t` is not served; an item without markers and the request lines are as before.
#[test]
fn talk_markers_download_in_parts() {
    let dir = scratch("talk-dl");
    let st = store_at(&dir, |_| {});
    let mut a = synth(1000, 1300, 1, None);
    // enough entries for several parts (5 bytes each, 12 KiB parts)
    a.talk = (0..6000u32).map(|i| (i / 5, (i % 3) as u8)).collect();
    let b = synth(2000, 1300, 2, None);
    let Outcome::Stored(ia) = st.ingest(&a, 10) else { panic!() };
    let Outcome::Stored(ib) = st.ingest(&b, 20) else { panic!() };
    let srv = lobby_with(Some(st.clone()));
    let hex = blt2_net::util::hex;
    let tfile = std::fs::read(dir.join(format!("{}.b5t", hex(&ia)))).unwrap();
    let items = list_all(&srv);
    let ita = items.iter().find(|i| i.id == hex(&ia)).unwrap();
    let itb = items.iter().find(|i| i.id == hex(&ib)).unwrap();
    assert_eq!(ita.talk, Some(tfile.len() as u64));
    assert_eq!(itb.talk, None);
    let line = serde_json::to_string(itb).unwrap();
    assert!(!line.contains("talk"), "an item without markers is the item as before: {line}");
    let mut out = Vec::new();
    let mut parts = 0;
    loop {
        match req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: out.len() as u64, points: false, talk: true }) {
            ServerResponseExt::ReplayPart { offset, total, sha256, data, .. } => {
                assert_eq!((offset, total), (out.len() as u64, tfile.len() as u64));
                assert_eq!(sha256, hex(&tfile[tfile.len() - 32..]));
                out.extend(blt2_net::util::unhex(&data).unwrap());
                parts += 1;
                if out.len() as u64 >= total {
                    break;
                }
            }
            ref o if code_of(o) == Some(REPLAY_BUSY) => std::thread::sleep(std::time::Duration::from_millis(250)),
            o => panic!("{o:?}"),
        }
    }
    assert!(parts >= 3, "{parts} parts");
    assert_eq!(out, tfile);
    assert_eq!(blt2_net::replay_talk::parse(&out, &ia), Some((1000, a.talk.clone())));
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ib), offset: 0, points: false, talk: true })), Some(REPLAY_NOT_FOUND));
    assert_eq!(
        code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: tfile.len() as u64, points: false, talk: true })),
        Some(REPLAY_BAD)
    );
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: 0, points: true, talk: true })), Some(REPLAY_BAD));
    // the replay itself is unchanged by its markers
    assert_eq!(download(&srv, &hex(&ia)), std::fs::read(dir.join(format!("{}.b5r", hex(&ia)))).unwrap());
    // a damaged .b5t (same length, one byte changed): listed by its size, never served
    let mut bad = tfile.clone();
    bad[60] ^= 1;
    std::fs::write(dir.join(format!("{}.b5t", hex(&ia))), &bad).unwrap();
    assert_eq!(code_of(&req(&srv, &ClientRequest::GetReplay { id: hex(&ia), offset: 0, points: false, talk: true })), Some(REPLAY_NOT_FOUND));
    // a .b5t of an impossible length is not listed
    std::fs::write(dir.join(format!("{}.b5t", hex(&ia))), &tfile[..tfile.len() - 1]).unwrap();
    let items = list_all(&srv);
    assert_eq!(items.iter().find(|i| i.id == hex(&ia)).unwrap().talk, None);
    // the request line: `talk` only when true (a 3.5 / early-3.6 line is unchanged)
    let l0 = serde_json::to_string(&ClientRequest::GetReplay { id: "5f".repeat(32), offset: 0, points: false, talk: false }).unwrap();
    let l1 = serde_json::to_string(&ClientRequest::GetReplay { id: "5f".repeat(32), offset: 0, points: false, talk: true }).unwrap();
    assert_eq!(l0, format!("{{\"GetReplay\":{{\"id\":\"{}\",\"offset\":0}}}}", "5f".repeat(32)));
    assert!(!l0.contains("talk") && l1.ends_with(",\"talk\":true}}"));
    // an early-3.6 / 3.5 server reads the new line as before (serde ignores the unknown key) and an older app's item
    // parse ignores the `talk` field: checked in the app's test_b5_server_replays
    let back: ClientRequest = serde_json::from_str(&l1).unwrap();
    assert!(matches!(back, ClientRequest::GetReplay { talk: true, points: false, .. }));
}

/// DURUM-TEKRAR: the `.b5r` bytes are those of v36/int (26f6cb22; digests computed there with the same captures), with
/// and without round points in the capture, through `build_file` and through the store's writer.
#[test]
fn b5r_bytes_equal_v36_int_with_and_without_points() {
    use blt2_net::replay_points as rp;
    let want = [
        (3000u32, 1400u32, 4u8, None, "1fa96c4cc6da314c84daf63f7283f885d2b2e4f51dc06acdf9856272551d4d4c"),
        (1000, 1300, 1, None, "d8c4e44630da90150f2732e900d34cb41c6bd978822ee0ec1508a147a3e350fb"),
        (2000, 1500, 2, Some(800u32), "a0e47b5762aaf81a8e10fe19be2258fe0bd0af5922d8d41f2fd438e518e74734"),
    ];
    for (k, (e, n, s, d, sha)) in want.into_iter().enumerate() {
        let plain = synth(e, n, s, d);
        let pts = vec![rp::PointBox { ds_epoch: e, n: 64, data: Arc::new(point_box(rp::KIND_FULL, (e, 64), None, 7, 5_000)) }];
        for on in [false, true] {
            let dir = scratch(&format!("v36-bytes-{k}-{}", on as u8));
            let store = store_at(&dir, |_| {});
            let c = if on { with_points(&store, 4, &plain, &pts) } else { plain.clone() };
            let b = rs::build_file(&c, 1_800_000_000).unwrap().bytes;
            assert_eq!(blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[&b])), sha, "capture {k}");
            let Outcome::Stored(id) = store.ingest(&c, 1_800_000_000) else { panic!() };
            let f = std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&id)))).unwrap();
            assert_eq!(blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[&f])), sha, "stored capture {k}");
            assert_eq!(dir.join(format!("{}.b5p", blt2_net::util::hex(&id))).exists(), on);
        }
    }
}

// ------------------------------------------------------------------ 3.7 P-YEREL: a LAN match uploaded to the server

/// The real lobby with the store AND uploads (`--replay-upload on`).
fn lobby_with_uploads(store: Arc<Store>) -> (Srv, Arc<blt2_net::replay_upload::Uploads>) {
    let mut cfg = LobbyConfig::new(mode::DEDICATED, "127.0.0.1".into());
    let ups = blt2_net::replay_upload::Uploads::new(store.clone(), blt2_net::replay_upload::UploadConfig::new(store.cfg.file_max, store.cfg.max_bytes));
    cfg.replays = Some(store);
    cfg.replay_uploads = Some(ups.clone());
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    (Srv { addr }, ups)
}

/// Upload `file` through the real lobby (ReplayUpBegin, then ReplayUpPart of part_max bytes): (match id, stored).
fn upload(s: &Srv, file: &[u8], by: &str) -> Result<(String, bool), String> {
    upload_with_points(s, file, &[], by).map(|x| (x.0, x.1))
}

/// 3.7 Y-LANESIT: `upload` with the match's round points after the file (empty = none): (match id, stored, points kept).
fn upload_with_points(s: &Srv, file: &[u8], points: &[u8], by: &str) -> Result<(String, bool, bool), String> {
    let all = [file, points].concat();
    let file = &all[..];
    let sha = blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[file]));
    let r = req(s, &ClientRequest::ReplayUpBegin { total: file.len() as u64, sha256: sha, src: "lan".into(), by: by.into(), points: points.len() as u64 });
    let (up, part_max) = match r {
        ServerResponseExt::ReplayUpReady { up, part_max, .. } => (up, part_max as usize),
        ServerResponseExt::Error { code, .. } => return Err(code.unwrap_or_default()),
        other => panic!("{:?}", other),
    };
    let mut off = 0usize;
    loop {
        let n = part_max.min(file.len() - off);
        let r = req(s, &ClientRequest::ReplayUpPart { up: up.clone(), offset: off as u64, data: blt2_net::util::hex(&file[off..off + n]) });
        match r {
            ServerResponseExt::ReplayUpAck { next, .. } => off = next as usize,
            ServerResponseExt::ReplayUpDone { id, stored, points, .. } => return Ok((id, stored, points)),
            ServerResponseExt::Error { code, .. } => return Err(code.unwrap_or_default()),
            other => panic!("{:?}", other),
        }
    }
}

/// A 3-station LAN match (the desktop host's child: `--mode lan --rejoin on --replays on`), no spectator.
fn play_lan_match(frames: usize) -> Net {
    play_lan_match_forged(frames, 0, 0)
}

/// `play_lan_match(frames)`, then `extra` more frames whose inputs are changed by `alt` (P-YEREL review: a forged
/// match with the same id as the real one: the id covers only the setup block and sets 64..663)
fn play_lan_match_forged(frames: usize, extra: usize, alt: u8) -> Net {
    let mut net = Net::new_with(3, true, true);
    assert!(net.relay.replays_on(), "a LAN relay with the set store records (P-YEREL)");
    net.parent_state(1, parent_state::STARTED, [0xA0, 1, 2, 3, 4, 5]);
    net.associate(1, 1, 1, 0x11);
    net.associate(2, 1, 2, 0x12);
    let block = game_block(&["Ali", "Bea", "Cem"]);
    net.clients[0].send_r(&Record::DsOpen(DsOpen { ds_epoch: 1_793_914_251, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 1, k: 0, j: 0 }), true);
    net.run(10_000);
    net.play(20);
    net.round(1, 10, vec![setup_frame(&block)]);
    net.play(frames);
    net.play_alt(extra, alt);
    net.clients[0].send_r(&Record::DsClose(DsClose { ds_epoch: 1_793_914_251, aid: 0, reason: 0, final_n: None }), true);
    net.play(5);
    net
}

#[test]
fn p_yerel_a_lan_relay_records_only_with_the_set_store() {
    // a LAN relay without --rejoin (no set store) never records; a dedicated one with spectate does, as before
    let mut c = RelayConfig::lan();
    c.spectate = true;
    let mut r = Relay::new_seeded(c, 3);
    r.replays_enable(true);
    assert!(!r.replays_on());
    let mut c = RelayConfig::lan();
    c.spectate = true;
    c.rejoin = true;
    let mut r = Relay::new_seeded(c, 3);
    r.replays_enable(true);
    assert!(r.replays_on());
    let mut c = RelayConfig::dedicated();
    c.spectate = true;
    let mut r = Relay::new_seeded(c, 3);
    r.replays_enable(true);
    assert!(r.replays_on());
}

#[test]
fn p_yerel_a_lan_match_is_recorded_uploaded_listed_and_served_record_for_record() {
    let mut net = play_lan_match(760);
    let caps = net.relay.take_replay_captures();
    assert_eq!(caps.len(), 1, "the LAN host's child captured the session at its CLOSE");
    // the host's own folder (the app's <data>/lan_replays)
    let lan_dir = scratch("p_yerel_lan");
    let lan = store_at(&lan_dir, |_| {});
    let Outcome::Stored(lan_id) = lan.ingest(&caps[0], 1_800_000_000) else { panic!() };
    let lan_hex = blt2_net::util::hex(&lan_id);
    let host_file = std::fs::read(lan_dir.join(format!("{}.b5r", lan_hex))).unwrap();
    let host = rs::parse_file(&host_file).expect("the host's file parses strictly");
    assert!(host.header.src.is_empty(), "the host's own file is a plain B5 file");
    // the internet server takes it
    let srv_dir = scratch("p_yerel_srv");
    let store = store_at(&srv_dir, |_| {});
    let (srv, ups) = lobby_with_uploads(store.clone());
    let (id, stored) = upload(&srv, &host_file, "Ali").expect("upload");
    assert!(stored);
    assert_eq!(id, lan_hex, "the server computes the same match id");
    assert_eq!(ups.counters().stored, 1);
    // listed with its source and uploader; ReplayList says the server takes uploads
    let line = blt2_net::lobby_chan::line_roundtrip(srv.addr, br#"{"ListReplays":{"page":0}}"#, std::time::Duration::from_secs(5)).unwrap();
    assert!(line.contains(r#""upload":true"#), "{}", line);
    let items = list_all(&srv);
    assert_eq!(items.len(), 1);
    assert_eq!(items[0].src.as_deref(), Some("lan"));
    assert_eq!(items[0].by.as_deref(), Some("Ali"));
    assert_eq!(items[0].watch, blt2_net::util::hex(&WATCH));
    let names: Vec<(u8, &str)> = items[0].players.iter().map(|p| (p.aid, p.name.as_str())).collect();
    assert_eq!(names, vec![(0, "Ali"), (1, "Bea"), (2, "Cem")]);
    // what others download: every record byte-identical to the host's file (the rebuild's whole input), the header the server's
    let got = download(&srv, &id);
    let p = rs::parse_file(&got).expect("strict parse");
    assert_eq!(p.records, host.records, "record for record");
    let bodies = |v: &[SpectRecord]| v.iter().map(|r| (r.rtype(), r.encode_body())).collect::<Vec<_>>();
    assert_eq!(bodies(&p.records), bodies(&host.records), "byte for byte");
    assert_eq!(rs::decode_sets(&p.records).unwrap(), rs::decode_sets(&host.records).unwrap());
    let mut h = p.header.clone();
    assert_eq!((h.src.as_str(), h.by.as_str()), ("lan", "Ali"));
    h.src.clear();
    h.by.clear();
    h.created_unix = host.header.created_unix;
    assert_eq!(h, host.header, "only created_unix, src and by differ");
    // no token, no real MAC reached the server
    for mac in [[0xA0u8, 1, 2, 3, 4, 5], [2, 0, 0, 0, 1, 1], [2, 0, 0, 0, 1, 2]] {
        assert!(!got.windows(6).any(|w| w == mac), "a real MAC in the file");
    }
    // the same upload again: nothing replaced
    assert_eq!(upload(&srv, &host_file, "Mallory"), Ok((id.clone(), false)));
    assert_eq!(download(&srv, &id), got);
    assert_eq!(list_all(&srv)[0].by.as_deref(), Some("Ali"));
}

/// 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA): a LAN match goes up with its round points (the host child's `<id>.b5p`); the
/// server keeps them beside the uploaded file and serves them as its own recordings' points. Points of another match, a
/// damaged tail, points of another session or points sent with a match the server already holds are never kept: the file
/// is stored alone (or not at all, as before). A server without `upload_points` refuses a `points` begin.
#[test]
fn y_lanesit_an_uploaded_lan_match_carries_its_round_points() {
    use blt2_net::replay_points as rp;
    let cap = play_lan_match(900).relay.take_replay_captures().pop().unwrap();
    let e = cap.open.ds_epoch;
    let lan_dir = scratch("y_lanesit_lan");
    let lan = store_at(&lan_dir, |_| {});
    let pts = chain_points(e, &[64, 400, 800], 30_000, 2_000);
    let Outcome::Stored(id) = lan.ingest(&with_points(&lan, 9, &cap, &pts), 1_800_000_000) else { panic!() };
    let hexid = blt2_net::util::hex(&id);
    let file = std::fs::read(lan_dir.join(format!("{hexid}.b5r"))).unwrap();
    let b5p = std::fs::read(lan_dir.join(format!("{hexid}.b5p"))).unwrap();
    assert!(rp::parse(&b5p).is_ok());
    // the server says it takes points; the upload keeps them
    let srv_dir = scratch("y_lanesit_srv");
    let store = store_at(&srv_dir, |_| {});
    let (srv, ups) = lobby_with_uploads(store.clone());
    let line = blt2_net::lobby_chan::line_roundtrip(srv.addr, br#"{"ListReplays":{"page":0}}"#, std::time::Duration::from_secs(5)).unwrap();
    assert!(line.contains(r#""upload":true,"upload_points":true"#), "{}", line);
    assert_eq!(upload_with_points(&srv, &file, &b5p, "Ali"), Ok((hexid.clone(), true, true)));
    assert_eq!(ups.counters().points_stored, 1);
    assert_eq!(std::fs::read(srv_dir.join(format!("{hexid}.b5p"))).unwrap(), b5p, "the points byte for byte");
    let (b, p) = store.read_points(&id).expect("served points");
    assert_eq!(p.entries.len(), 3);
    for (i, q) in pts.iter().enumerate() {
        assert_eq!(rp::container(&b, &p, i), &q.data[..]);
    }
    let en = store.entry(&id).unwrap();
    assert!(en.upload && en.points.unwrap().0 == b5p.len() as u64);
    assert_eq!(store.usage().1, en.bytes + b5p.len() as u64, "the points count in the store's bytes");
    // the downloaded file is the plain upload (the points never reach the .b5r)
    let got = download(&srv, &hexid);
    assert_eq!(rs::parse_file(&got).unwrap().records, rs::parse_file(&file).unwrap().records);
    // the same upload again: nothing replaced, the points not taken twice
    assert_eq!(upload_with_points(&srv, &file, &b5p, "Mallory"), Ok((hexid.clone(), false, false)));
    // hostile tails: another match's id, a flipped byte, points of another session -> the file alone
    let other_id = [0x5au8; 32];
    let foreign = rp::build(&other_id, &pts).0.unwrap();
    let mut flipped = b5p.clone();
    flipped[300] ^= 1;
    let other_session = rp::build(&id, &chain_points(e + 1, &[64, 400], 30_000, 2_000)).0.unwrap();
    for (k, tail) in [foreign, flipped, other_session].into_iter().enumerate() {
        let d = scratch(&format!("y_lanesit_bad{k}"));
        let st = store_at(&d, |_| {});
        let (sv, u) = lobby_with_uploads(st.clone());
        assert_eq!(upload_with_points(&sv, &file, &tail, "Ali"), Ok((hexid.clone(), true, false)), "tail {k}");
        assert!(!d.join(format!("{hexid}.b5p")).exists() && st.entry(&id).unwrap().points.is_none(), "tail {k}");
        assert_eq!(u.counters().points_dropped, 1, "tail {k}");
    }
    // a points length that leaves no file, or points over the cap: refused before a byte is taken
    let sha = blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[&file[..]]));
    let bad = |total: u64, points: u64| {
        match req(&srv, &ClientRequest::ReplayUpBegin { total, sha256: sha.clone(), src: "lan".into(), by: String::new(), points }) {
            ServerResponseExt::Error { code, .. } => code.unwrap_or_default(),
            other => panic!("{:?}", other),
        }
    };
    assert_eq!(bad(file.len() as u64, file.len() as u64), "REPLAY_UP_BAD");
    assert_eq!(bad(file.len() as u64 + (9 << 20), 9 << 20), "REPLAY_UP_TOO_BIG");
    // a server with uploads but without points: no `upload_points`, a `points` begin is REPLAY_UP_BAD, a plain one works
    let d = scratch("y_lanesit_nopts");
    let st = store_at(&d, |_| {});
    let mut cfg = LobbyConfig::new(mode::DEDICATED, "127.0.0.1".into());
    let mut ucfg = blt2_net::replay_upload::UploadConfig::new(st.cfg.file_max, st.cfg.max_bytes);
    ucfg.points = false;
    cfg.replay_uploads = Some(blt2_net::replay_upload::Uploads::new(st.clone(), ucfg));
    cfg.replays = Some(st.clone());
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = l.local_addr().unwrap();
    let lb = Arc::new(Mutex::new(Lobby::new(cfg, None)));
    let chan = lobby::channel_for(&lb);
    blt2_net::lobby_chan::remember_key(addr, chan.keys().publics()[0]);
    std::thread::spawn(move || lobby::serve_with(l, lb, chan));
    let sv = Srv { addr };
    let line = blt2_net::lobby_chan::line_roundtrip(addr, br#"{"ListReplays":{"page":0}}"#, std::time::Duration::from_secs(5)).unwrap();
    assert!(line.contains(r#""upload":true"#) && !line.contains("upload_points"), "{}", line);
    assert_eq!(upload_with_points(&sv, &file, &b5p, "Ali"), Err("REPLAY_UP_BAD".into()));
    assert_eq!(upload(&sv, &file, "Ali"), Ok((hexid.clone(), true)));
    assert!(!d.join(format!("{hexid}.b5p")).exists());
}

#[test]
fn p_yerel_an_upload_never_replaces_or_extends_a_server_recording() {
    let mut net = play_lan_match(900);
    let cap = net.relay.take_replay_captures().pop().unwrap();
    // the server holds a SHORTER recording of the same match (its first sets): a longer upload must not extend it
    let mut short = cap.clone();
    let keep = short.records.iter().position(|r| matches!(r, SpectRecord::Sets(s) if s.first_n + s.count as u32 >= 700)).unwrap();
    short.records.truncate(keep + 1);
    let last = match &short.records[keep] {
        SpectRecord::Sets(s) => s.first_n + s.count as u32 - 1,
        _ => unreachable!(),
    };
    short.last_n = Some(last);
    short.end = rs::END_ROOM_CLOSED;
    let srv_dir = scratch("p_yerel_noext");
    let store = store_at(&srv_dir, |_| {});
    let Outcome::Stored(id) = store.ingest(&short, 1_800_000_000) else { panic!() };
    let before = std::fs::read(srv_dir.join(format!("{}.b5r", blt2_net::util::hex(&id)))).unwrap();
    let full = rs::build_file(&cap, 1_800_000_100).unwrap();
    assert_eq!(full.id, id, "the same match");
    let (srv, _) = lobby_with_uploads(store.clone());
    assert_eq!(upload(&srv, &full.bytes, "Eve"), Ok((blt2_net::util::hex(&id), false)));
    let after = std::fs::read(srv_dir.join(format!("{}.b5r", blt2_net::util::hex(&id)))).unwrap();
    assert_eq!(after, before, "the server's recording is untouched");
    assert!(list_all(&srv)[0].src.is_none());
    // the server's own (longer) recording still extends an uploaded one: the server is the authority
    let dir2 = scratch("p_yerel_ext2");
    let s2 = store_at(&dir2, |_| {});
    let short_file = rs::build_file(&short, 1_800_000_000).unwrap();
    let (srv2, _) = lobby_with_uploads(s2.clone());
    assert_eq!(upload(&srv2, &short_file.bytes, "Ali").map(|x| x.1), Ok(true));
    assert_eq!(list_all(&srv2)[0].src.as_deref(), Some("lan"));
    assert_eq!(s2.ingest(&cap, 1_800_000_200), Outcome::Stored(id), "the uploaded file is deleted, the server's stored in its place");
    let it = &list_all(&srv2)[0];
    assert!(it.src.is_none() && it.by.is_none(), "the server's recording replaced the upload");
    assert_eq!(s2.upload_usage(), (0, 0));
}

#[test]
fn p_yerel_the_servers_own_recording_always_replaces_a_forged_upload() {
    // review round 1 (P1 x E5): a spectator of an internet room knows every id input after ~11 s; it uploads a forged
    // match with the same id before the room closes. The server's own capture must still win, whatever the forged
    // file's length or suffix.
    let real = play_lan_match(900).relay.take_replay_captures().pop().unwrap();
    let real_file = rs::build_file(&real, 1_800_000_300).unwrap();
    let longer = play_lan_match_forged(900, 300, 0).relay.take_replay_captures().pop().unwrap(); // more sets, same prefix
    let other = play_lan_match_forged(700, 500, 0x5A).relay.take_replay_captures().pop().unwrap(); // longer, another suffix
    let same_len = play_lan_match_forged(700, 200, 0x33).relay.take_replay_captures().pop().unwrap(); // same length, another suffix
    for (name, forged) in [("longer", longer), ("other", other), ("same_len", same_len)] {
        let f = rs::build_file(&forged, 1_800_000_000).unwrap();
        assert_eq!(f.id, real_file.id, "{}: the forged file carries the real match's id", name);
        assert_ne!(f.bytes, real_file.bytes, "{}: and different content", name);
        let dir = scratch(&format!("p_yerel_forged_{}", name));
        let store = store_at(&dir, |_| {});
        let (srv, _) = lobby_with_uploads(store.clone());
        assert_eq!(upload(&srv, &f.bytes, "Mallory").map(|x| x.1), Ok(true), "{}: the forged upload is taken first", name);
        assert_eq!(list_all(&srv)[0].src.as_deref(), Some("lan"));
        // the room closes: the relay ingests its real capture (up = None)
        assert_eq!(store.ingest(&real, 1_800_000_300), Outcome::Stored(real_file.id), "{}: the real recording wins", name);
        let items = list_all(&srv);
        assert_eq!(items.len(), 1, "{}", name);
        assert!(items[0].src.is_none() && items[0].by.is_none(), "{}: no longer listed as an upload", name);
        assert_eq!(store.upload_usage(), (0, 0), "{}: the upload's share is freed", name);
        let on_disk = std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&real_file.id)))).unwrap();
        assert_eq!(on_disk, real_file.bytes, "{}: everyone downloads the real match", name);
        // and a second upload of the forged file never displaces it again
        assert_eq!(upload(&srv, &f.bytes, "Mallory").map(|x| x.1), Ok(false), "{}", name);
        assert_eq!(std::fs::read(dir.join(format!("{}.b5r", blt2_net::util::hex(&real_file.id)))).unwrap(), real_file.bytes);
    }
}

#[test]
fn p_yerel_a_server_without_uploads_answers_as_before() {
    let dir = scratch("p_yerel_off");
    let store = store_at(&dir, |_| {});
    let srv = lobby_with(Some(store));
    let line = blt2_net::lobby_chan::line_roundtrip(srv.addr, br#"{"ListReplays":{"page":0}}"#, std::time::Duration::from_secs(5)).unwrap();
    assert_eq!(line.trim_end(), r#"{"ReplayList":{"items":[],"page":0,"more":false,"total":0}}"#, "no `upload` key: the 3.6 answer byte for byte");
    let r = req(&srv, &ClientRequest::ReplayUpBegin { total: 1000, sha256: "0".repeat(64), src: "lan".into(), by: String::new(), points: 0 });
    assert!(matches!(r, ServerResponseExt::Error { code: Some(ref c), .. } if c == REPLAY_UP_OFF), "{:?}", r);
}
