//! SEC-4 r3 (3.5): every decoder of this crate that reads bytes from the
//! network or a stored file, under a deterministic mutator (fixed seed, no new
//! crate: `cargo-fuzz` is not installed and nothing is downloaded). The seeds
//! are the tree's synthetic golden files and our own encoders. A panic is a
//! failure (the live server is built with `panic = "abort"`); each decoder
//! that accepts an input must also round-trip it where the format is
//! canonical. `SEC4_FUZZ_ITERS` (default 20000 per test) is the long mode.
//!
//! The relay, lobby and voice hub as state machines are SEC-5's
//! `tests/fuzz_live.rs`; the record codecs' proptests are
//! `tests/proptest_codec.rs` / `tests/proptest_spect.rs`. This file adds the
//! pure decoders those do not reach: the datagram header, HELLO and the
//! sealed datagram, SPLR, the server replay file, the B2L/3 frame and record,
//! the lobby JSON both ways, the voice wire, tickets and LAN discovery.

use blt2_net::discovery::Discovery;
use blt2_net::lobby_chan;
use blt2_net::proto::lobby::{ClientRequest, ServerResponse};
use blt2_net::proto::wire::*;
use blt2_net::proto::Ticket;
use blt2_net::replay_store;
use blt2_net::spect_wire;
use blt2_net::splr;
use blt2_net::voice;
use std::net::SocketAddr;

const GOLDEN: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/golden");

fn iters() -> u64 {
    std::env::var("SEC4_FUZZ_ITERS").ok().and_then(|v| v.parse().ok()).unwrap_or(20_000)
}

/// splitmix64, as app20/tests/fuzz/fz_main.cpp
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }
    fn below(&mut self, n: usize) -> usize {
        if n == 0 {
            0
        } else {
            (self.next() % n as u64) as usize
        }
    }
}

const INTERESTING: [u32; 16] = [0, 1, 7, 8, 15, 16, 127, 128, 255, 256, 511, 512, 1200, 0xFFFF, 0x8000_0000, 0xFFFF_FFFF];

fn mutate(r: &mut Rng, b: &mut Vec<u8>, seeds: &[Vec<u8>], cap: usize) {
    for _ in 0..1 + r.below(8) {
        match r.below(9) {
            0 if !b.is_empty() => {
                let i = r.below(b.len());
                b[i] ^= 1 << r.below(8);
            }
            1 if !b.is_empty() => {
                let i = r.below(b.len());
                b[i] = r.next() as u8;
            }
            2 if b.len() >= 2 => {
                let v = INTERESTING[r.below(INTERESTING.len())];
                let w = if b.len() >= 4 && r.below(2) == 0 { 4 } else { 2 };
                let at = r.below(b.len() - w + 1);
                for k in 0..w {
                    b[at + k] = (v >> (8 * k)) as u8;
                }
            }
            3 => {
                let at = r.below(b.len() + 1);
                let k = 1 + r.below(16);
                let ins: Vec<u8> = (0..k).map(|_| r.next() as u8).collect();
                b.splice(at..at, ins);
            }
            4 if !b.is_empty() => {
                let at = r.below(b.len());
                let k = 1 + r.below((b.len() - at).min(16));
                b.drain(at..at + k);
            }
            5 if !b.is_empty() => {
                let n = r.below(b.len());
                b.truncate(n);
            }
            6 if !seeds.is_empty() => {
                let o = &seeds[r.below(seeds.len())];
                let a = r.below(b.len() + 1);
                let c = r.below(o.len() + 1);
                b.truncate(a);
                b.extend_from_slice(&o[c..]);
            }
            7 if b.len() >= 2 => {
                let (f, t) = (r.below(b.len()), r.below(b.len()));
                let k = 1 + r.below((b.len() - f).min(b.len() - t));
                b.copy_within(f..f + k, t);
            }
            _ => {
                let k = 1 + r.below(8);
                for _ in 0..k {
                    b.push(r.next() as u8);
                }
            }
        }
    }
    b.truncate(cap);
}

/// Runs `one` on every seed, then on `iters()` mutated inputs; returns how many it accepted.
fn run(label: u64, seeds: &[Vec<u8>], cap: usize, mut one: impl FnMut(&[u8]) -> bool) -> u64 {
    assert!(!seeds.is_empty());
    let mut r = Rng(0x5EC4_0000 ^ label);
    let mut acc = 0u64;
    for s in seeds {
        acc += one(s) as u64;
    }
    for _ in 0..iters() {
        let mut b = if r.below(16) == 0 {
            (0..r.below(cap.min(512) + 1)).map(|_| r.next() as u8).collect()
        } else {
            seeds[r.below(seeds.len())].clone()
        };
        mutate(&mut r, &mut b, seeds, cap);
        acc += one(&b) as u64;
    }
    eprintln!("sec4_decoders {label}: {} seeds + {} inputs, {acc} accepted, 0 panics", seeds.len(), iters());
    acc
}

fn golden(file: &str) -> Vec<String> {
    std::fs::read_to_string(format!("{GOLDEN}/{file}"))
        .unwrap_or_default()
        .lines()
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
        .map(|l| l.to_string())
        .collect()
}

fn unhex(s: &str) -> Vec<u8> {
    let d: Vec<u8> = s.bytes().filter(|c| c.is_ascii_hexdigit()).collect();
    d.chunks(2)
        .filter(|c| c.len() == 2)
        .map(|c| u8::from_str_radix(std::str::from_utf8(c).unwrap(), 16).unwrap())
        .collect()
}

fn keys() -> blt2_net::proto::SessionKeys {
    let t = Ticket::parse(
        "b2t1.000102030405060708090a0b0c0d0e0f.a0a1a2a3a4a5a6a7a8a9aaabacadaeafb0b1b2b3b4b5b6b7b8b9babbbcbdbebf",
    )
    .unwrap();
    t.session_keys(0x1122_3344_5566_7788)
}

/// B2W/3: header, HELLO, the sealed datagram, records behind the tag (the decoders a relay and a client run before
/// anything else), with the canonical round trip.
#[test]
fn wire_datagrams() {
    let k = keys();
    let mut seeds = Vec::new();
    for l in golden("b2w2_vectors.txt") {
        if let Some(h) = l.strip_prefix("hex = ") {
            seeds.push(unhex(h));
        }
        if let Some(p) = l.strip_prefix("plain = ") {
            let mut v = vec![1u8];
            v.extend(unhex(p));
            seeds.push(v);
        }
    }
    let acc = run(1, &seeds, MAX_DATAGRAM + 32, |b| {
        let _ = Header::decode(b);
        for key in [&k.c2s, &k.s2c] {
            let _ = key.open_datagram(b);
        }
        // the plaintext form (a malicious relay seals anything): header + records
        if b.len() > 1 + HEADER_LEN + TAG_LEN && b[0] == 1 {
            let d = &b[1..];
            let ok = Header::decode(d).is_ok();
            if d[3] & 0x0F == 1 {
                let _ = Hello::decode(&d[HEADER_LEN..d.len() - TAG_LEN]);
            }
            if let Ok(fr) = parse_records(&d[HEADER_LEN..d.len() - TAG_LEN]) {
                assert_eq!(reencode_payload(&fr), d[HEADER_LEN..d.len() - TAG_LEN].to_vec(), "canonical records");
                return ok;
            }
        }
        false
    });
    assert!(acc > 0, "no input reached the record decoders");
}

/// SPLR v1 (the spectator's set stream, server replays): no panic; an accepted record yields exactly `count` sets.
#[test]
fn splr_stream() {
    let mut seeds = Vec::new();
    let mut sets = 0usize;
    for l in golden("splr_v1_vectors.txt") {
        if let Some(n) = l.strip_prefix("SETS ") {
            sets = n.trim().parse().unwrap_or(0);
        }
        if let Some(e) = l.strip_prefix("ENCODED ") {
            if (1..=600).contains(&sets) {
                let mut v = vec![(sets - 1) as u8, ((sets - 1) >> 8) as u8];
                v.extend(unhex(e));
                seeds.push(v);
            }
        }
    }
    let acc = run(2, &seeds, 64 * 1024, |b| {
        if b.len() < 2 {
            return false;
        }
        let count = 1 + (usize::from(b[0]) | usize::from(b[1]) << 8) % 600;
        let mut d = splr::Decoder::new();
        let mut out = Vec::new();
        let ok = d.decode(&b[2..], count, &mut out).is_ok();
        if ok {
            assert_eq!(out.len(), count);
        }
        ok
    });
    assert!(acc > 0);
}

/// A synthetic capture of `n` sets of 4 seats (tests/replays.rs synth_with, sparse keys), written as a stored file.
fn synth_file(epoch: u32, n: u32, seed: u8) -> Vec<u8> {
    use blt2_net::spect_wire::*;
    let mut sets = Vec::new();
    let mut rng = 0x1234_5678u32 ^ seed as u32;
    for i in 0..n {
        rng = splr::lcg(rng);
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
    let open = SpecOpen {
        ds_epoch: epoch, bss_epoch: 2, port: 15, l: 2, aid_bitmap: 0x0F, data_len: 32, ds_flags: 0, host_engine: host_engine::JIT_A64,
        spec_flags: 0, codec: CODEC_SPLR1, first_n: 0, live_n: 0,
    };
    let mut entries = [([0u8; 6], [0u8; 30]); 8];
    for (a, e) in entries.iter_mut().enumerate().take(4) {
        *e = ([0xAA, 0, 0, 0, 0, a as u8], [0x55; 30]);
    }
    let mut records = vec![SpectRecord::Assoc(SpecAssoc { ds_epoch: epoch, at_n: 0, tables: vec![AssocTable { bss_epoch: 2, aid_mask: 0x0F, kind: table_kind::MATCH, entries }] })];
    let mut block = vec![0u8; SETUP_BYTES];
    for (aid, name) in ["Ali", "Bea", "Cem", "Dov"].iter().enumerate() {
        let o = replay_store::SETUP_ENTRY * aid;
        block[o] = 0x10 + aid as u8;
        block[o + 1] = 2;
        for (i, u) in name.encode_utf16().take(replay_store::SETUP_NAME_UNITS).enumerate() {
            block[o + replay_store::SETUP_NAME_OFF + 2 * i..o + replay_store::SETUP_NAME_OFF + 2 * i + 2].copy_from_slice(&u.to_le_bytes());
        }
    }
    block[replay_store::SETUP_MEMBERS_OFF] = 0x0F;
    for (i, (first_n, count, flags, data)) in batches.into_iter().enumerate() {
        records.push(SpectRecord::Sets(SpecSets { ds_epoch: epoch, first_n, count, flags, codec: CODEC_SPLR1, t_us: first_n as u64 * 16_715, live_n: 0, data }));
        if i == 0 {
            records.push(SpectRecord::Setup(SpecSetup { ds_epoch: epoch, at_n: count as u32, block: block.clone() }));
        }
    }
    records.push(SpectRecord::Event(SpecEvent { ds_epoch: epoch, n: n - 1, kind: ev::CLOSE, aid: ev::NO_AID, reason: 0, arg: 0 }));
    let bytes = records.iter().map(|r| r.encode_body().len() + 64).sum();
    let cap = replay_store::Capture { open, records, last_n: Some(n - 1), end: replay_store::END_CLOSE, watch8: *b"WATCH-B5", sim8: None, bytes, joined: Vec::new(), points_room: None, talk: Vec::new() };
    replay_store::build_file(&cap, 1_800_000_000).map(|b| b.bytes).unwrap_or_default()
}

/// The server replay file (B5) and the spectator lane's record bodies it holds.
#[test]
fn server_replay_files_and_spect_records() {
    let mut seeds: Vec<Vec<u8>> = Vec::new();
    for (e, n, s) in [(1u32, 700u32, 3u8), (7, 1300, 9)] {
        let f = synth_file(e, n, s);
        assert!(!f.is_empty() && replay_store::parse_file(&f).is_ok(), "the synthetic file is valid");
        seeds.push(f);
    }
    for l in golden("splr_v1_vectors.txt").iter().filter(|l| l.starts_with("ENCODED ")).take(3) {
        seeds.push(unhex(&l[8..]));
    }
    seeds.push(b"BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\",\"match_id\":\"00\",\"sets\":700}\n".to_vec());
    seeds.push(b"BLT2SRP1 {\"format\":1}\n\x0b\x20\x00".to_vec());
    let acc = run(3, &seeds, 64 * 1024, |raw| {
        // most inputs get a correct trailer (00 20 00 + SHA-256 of the bytes before it), so the checks behind the hash run
        let mut fixed = raw.to_vec();
        if fixed.len() > 35 && fixed[0] != 0xFF {
            use sha2::Digest;
            let at = fixed.len() - 35;
            let h = sha2::Sha256::digest(&fixed[..at]);
            fixed[at..at + 3].copy_from_slice(&[0x00, 0x20, 0x00]);
            fixed[at + 3..].copy_from_slice(&h);
        }
        let b = &fixed[..];
        let _ = replay_store::parse_header(raw);
        let f = replay_store::parse_file(b);
        if let Ok(f) = &f {
            let _ = replay_store::decode_sets(&f.records);
        }
        for t in 0x08u8..0x12 {
            let _ = spect_wire::SpectRecord::decode_body(t, b);
        }
        let _ = spect_wire::RejoinReady::decode_body(b);
        let _ = spect_wire::TakeReady::decode_body(b);
        let _ = spect_wire::RejoinKeys::decode_body(b);
        let _ = spect_wire::parse_uplink(b);
        let _ = spect_wire::parse_downlink(b);
        let _ = spect_wire::decode_spect_welcome(b);
        let _ = spect_wire::decode_spect_hello(b);
        f.is_ok()
    });
    assert!(acc > 0);
}

/// B2L/3: the frame header and a sealed record under a fixed key.
#[test]
fn lobby_channel_frames() {
    let mut seeds: Vec<Vec<u8>> = Vec::new();
    for l in golden("lobby_chan_v1.txt") {
        if let Some((_, h)) = l.split_once(' ') {
            let b = unhex(h);
            if !b.is_empty() {
                seeds.push(b);
            }
        }
    }
    let key = [7u8; 32];
    let acc = run(4, &seeds, 8 * 1024, |b| {
        let h = lobby_chan::parse_header(b);
        for kind in [0x05u8, 0x06] {
            let _ = lobby_chan::open_record(kind, &key, b);
        }
        h.is_some()
    });
    let _ = acc;
}

/// The lobby JSON both ways (a relay reads requests; the crate's clients and tools read answers), with serde's own
/// round trip.
#[test]
fn lobby_json_lines() {
    let mut seeds = Vec::new();
    for f in ["lobby_bets.txt", "lobby_events.txt", "lobby_hostmig.txt", "lobby_lcap.txt", "lobby_leave.txt", "lobby_logs.txt", "lobby_private.txt", "lobby_replays.txt", "lobby_seats.txt", "lobby_spect.txt", "lobby_spiker.txt"] {
        for l in golden(f) {
            if let Some(at) = l.find(['{', '"']) {
                seeds.push(l[at..].as_bytes().to_vec());
            }
        }
    }
    let acc = run(5, &seeds, 64 * 1024, |b| {
        let Ok(s) = std::str::from_utf8(b) else { return false };
        let mut ok = false;
        if let Ok(q) = serde_json::from_str::<ClientRequest>(s) {
            let back: ClientRequest = serde_json::from_str(&serde_json::to_string(&q).unwrap()).unwrap();
            assert_eq!(back, q);
            ok = true;
        }
        if let Ok(r) = serde_json::from_str::<ServerResponse>(s) {
            let back: ServerResponse = serde_json::from_str(&serde_json::to_string(&r).unwrap()).unwrap();
            assert_eq!(back, r);
            ok = true;
        }
        let _ = Ticket::parse(s);
        ok
    });
    assert!(acc > 0);
}

/// The voice wire (B2V/2): header, open, every body decoder, on raw bytes and sealed under a fixed key.
#[test]
fn voice_wire() {
    let k = voice::keys("0123456789abcdef0123456789abcdef", "ODA-7", 3, 0x1122_3344_5566_7788);
    let mut seeds = Vec::new();
    for l in golden("b2v1_vectors.txt") {
        if let Some((_, v)) = l.split_once(" = ") {
            let b = unhex(v);
            if b.len() >= 32 && b[0] == 0xB2 {
                seeds.push(b);
            }
        }
    }
    let acc = run(6, &seeds, 1024, |b| {
        let h = voice::parse_header(b);
        let _ = voice::open(b, &k.c2s);
        let _ = voice::open(b, &k.s2c);
        let _ = voice::Hello::decode(b);
        let _ = voice::Welcome::decode(b);
        let _ = voice::Frame::decode(b);
        let _ = voice::decode_fwd(b);
        let _ = voice::decode_ping(b);
        let _ = voice::decode_pong(b);
        let _ = voice::decode_code(b);
        if b.len() > 1 {
            let sealed = voice::seal(1 + b[0] % 8, 0x1122_3344_5566_7788, 5, &b[1..], &k.s2c);
            if let Some(opened) = voice::open(&sealed, &k.s2c) {
                let body = voice::body(&opened);
                let _ = voice::Frame::decode(body);
                let _ = voice::decode_fwd(body);
                let _ = voice::Welcome::decode(body);
            } else {
                assert!(sealed.len() > 640, "a sealed datagram of {} bytes does not open", sealed.len());
            }
        }
        h.is_some()
    });
    assert!(acc > 0);
}

/// LAN discovery: any datagram from a private address; an answer is short and well-formed.
#[test]
fn lan_discovery_queries() {
    let seeds = vec![b"BLT2_DISCOVER_V1".to_vec(), b"BLT2_DISCOVER_V2 0011aabbccdd".to_vec(), b"BLT2_DISCOVER_V2  \xc4\xb1\xff".to_vec()];
    let mut d = Discovery::new("10.9.0.1".into(), 26790);
    let mut now = 0u64;
    let src: SocketAddr = "192.168.1.20:40000".parse().unwrap();
    let acc = run(7, &seeds, 2048, |b| {
        now += 1_000_000;
        match d.handle(now, src, b, 3) {
            Some(a) => {
                assert!(a.len() < 512, "a discovery answer of {} bytes", a.len());
                true
            }
            None => false,
        }
    });
    assert!(acc > 0);
}
