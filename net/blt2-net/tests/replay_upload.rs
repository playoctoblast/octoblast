//! 3.7 P-YEREL (docs/v37/P-YEREL.md; B5_PROTOCOL §B.9): uploads of LAN matches into the server's replay store
//! (`replay_upload`, `lobby_replay::answer_upload_at`). The end-to-end run (a LAN relay records, the real lobby takes the
//! upload, the download equals the host's file record for record) is in `tests/replays.rs` (`p_yerel_*`).
//!
//! Here: every request field as hostile input, the hash, the strict reader (garbage, cut and flipped files never panic and
//! are refused), the rate and concurrency limits, the idle expiry, the uploads' share of the store (only uploads are
//! evicted for it), and the header keys `src` / `by` (written only for uploads, refused where they do not belong).

use std::net::{IpAddr, Ipv4Addr};
use std::path::PathBuf;
use std::sync::Arc;

use blt2_net::lobby_replay;
use blt2_net::proto::lobby::*;
use blt2_net::replay_store::{self as rs, Capture, Outcome, Store, StoreConfig};
use blt2_net::replay_upload::{self as ru, PartOut, UpErr, UploadConfig, Uploads};
use blt2_net::spect_wire::*;

fn scratch(name: &str) -> PathBuf {
    let base = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("p_yerel_up");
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

fn block(names: &[&str]) -> Vec<u8> {
    let mut b = vec![0u8; SETUP_BYTES];
    for (aid, name) in names.iter().enumerate() {
        let o = rs::SETUP_ENTRY * aid;
        b[o] = 0x10 + aid as u8;
        for (i, u) in name.encode_utf16().take(rs::SETUP_NAME_UNITS).enumerate() {
            b[o + rs::SETUP_NAME_OFF + 2 * i..o + rs::SETUP_NAME_OFF + 2 * i + 2].copy_from_slice(&u.to_le_bytes());
        }
        for t in 0..rs::SETUP_TOKEN_LEN {
            b[o + rs::SETUP_TOKEN_OFF + t] = 0xC0 | t as u8;
        }
    }
    b[rs::SETUP_MEMBERS_OFF] = ((1u16 << names.len()) - 1) as u8;
    b[rs::SETUP_RULE_OFF..rs::SETUP_RULE_OFF + 2].copy_from_slice(&[0x44, 0x36]);
    b[rs::SETUP_SEED_OFF..rs::SETUP_SEED_OFF + 4].copy_from_slice(&0x0000_A8DCu32.to_le_bytes());
    b
}

/// A 4-seat session of `n` sets (epoch makes the match id).
fn synth(epoch: u32, n: u32, seed: u8) -> Capture {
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
    let open = SpecOpen {
        ds_epoch: epoch, bss_epoch: 2, port: 15, l: 2, aid_bitmap: 0x0F, data_len: 32, ds_flags: 0, host_engine: host_engine::JIT_A64,
        spec_flags: 0, codec: CODEC_SPLR1, first_n: 0, live_n: 0,
    };
    let mut entries = [([0u8; 6], [0u8; 30]); 8];
    for a in 0..4 {
        entries[a] = (rs::stable_mac(a as u16 + 1), [0u8; 30]);
    }
    let mut records = vec![SpectRecord::Assoc(SpecAssoc { ds_epoch: epoch, at_n: 0, tables: vec![AssocTable { bss_epoch: 2, aid_mask: 0x0F, kind: table_kind::MATCH, entries }] })];
    let blk = block(&["Ali", "Bea", "Cem", "Dov"]);
    for (i, (first_n, count, flags, data)) in batches.into_iter().enumerate() {
        records.push(SpectRecord::Sets(SpecSets { ds_epoch: epoch, first_n, count, flags, codec: CODEC_SPLR1, t_us: first_n as u64 * 16_715, live_n: 0, data }));
        if i == 0 {
            records.push(SpectRecord::Setup(SpecSetup { ds_epoch: epoch, at_n: count as u32, block: blk.clone() }));
        }
    }
    records.push(SpectRecord::Event(SpecEvent { ds_epoch: epoch, n: n - 1, kind: ev::CLOSE, aid: ev::NO_AID, reason: 0, arg: 0 }));
    let bytes = records.iter().map(|r| r.encode_body().len() + 64).sum();
    Capture { open, records, last_n: Some(n - 1), end: rs::END_CLOSE, watch8: *b"WATCH-B5", sim8: None, bytes, joined: Vec::new(), points_room: None, talk: Vec::new() }
}

fn file_of(epoch: u32, n: u32, seed: u8) -> Vec<u8> {
    rs::build_file(&synth(epoch, n, seed), 1_800_000_000).unwrap().bytes
}

fn sha_hex(b: &[u8]) -> String {
    blt2_net::util::hex(&blt2_net::lobby_chan::sha256(&[b]))
}

const T0: u64 = 1_900_000_000_000; // ms

fn ip(n: u8) -> Option<IpAddr> {
    Some(IpAddr::V4(Ipv4Addr::new(10, 1, 0, n)))
}

/// One whole upload through the API: Ok((id, stored)) or the refusal.
fn send(u: &Uploads, file: &[u8], src: Option<IpAddr>, now_ms: u64) -> Result<(String, bool), UpErr> {
    send_by(u, file, "Ali", src, now_ms)
}

fn send_by(u: &Uploads, file: &[u8], by: &str, src: Option<IpAddr>, now_ms: u64) -> Result<(String, bool), UpErr> {
    let up = u.begin(file.len() as u64, &sha_hex(file), "lan", by, src, now_ms)?;
    let mut off = 0usize;
    loop {
        let n = ru::PART_MAX.min(file.len() - off);
        match u.part(&up, off as u64, &blt2_net::util::hex(&file[off..off + n]), now_ms)? {
            PartOut::Ack(next) => off = next as usize,
            PartOut::Done { id, stored, .. } => return Ok((id, stored)),
        }
    }
}

fn uploads(store: &Arc<Store>, tweak: impl FnOnce(&mut UploadConfig)) -> Arc<Uploads> {
    let mut c = UploadConfig::new(store.cfg.file_max, store.cfg.max_bytes);
    tweak(&mut c);
    Uploads::new(store.clone(), c)
}

#[test]
fn an_upload_is_stored_with_src_and_by_and_the_store_reads_it_back() {
    let dir = scratch("basic");
    let store = store_at(&dir, |_| {});
    let u = uploads(&store, |_| {});
    let f = file_of(11, 2000, 1);
    let (id, stored) = send(&u, &f, ip(1), T0).unwrap();
    assert!(stored);
    let (items, _, _) = store.list(0);
    assert_eq!(items[0].id, id);
    assert_eq!((items[0].src.as_deref(), items[0].by.as_deref()), (Some("lan"), Some("Ali")));
    assert_eq!(store.upload_usage().0, 1);
    // the header line keeps the server's format and only adds the two keys at the end
    let disk = std::fs::read(dir.join(format!("{}.b5r", id))).unwrap();
    let nl = disk.iter().position(|b| *b == b'\n').unwrap();
    let head = std::str::from_utf8(&disk[..nl]).unwrap();
    assert!(head.starts_with("BLT2SRP2 {\"format\":2,\"rev\":1,\"key\":\"watch8\""), "{}", head);
    assert!(head.ends_with(",\"src\":\"lan\",\"by\":\"Ali\"}"), "{}", head);
    // a restart reads the upload flag back from the header
    let again = store_at(&dir, |_| {});
    assert_eq!(again.upload_usage(), store.upload_usage());
    assert_eq!(again.list(0).0, items);
    // a server recording's header has neither key (byte for byte as before)
    let own = rs::build_file(&synth(12, 2000, 2), 1_800_000_000).unwrap();
    let nl = own.bytes.iter().position(|b| *b == b'\n').unwrap();
    let h = std::str::from_utf8(&own.bytes[..nl]).unwrap();
    assert!(!h.contains("\"src\"") && !h.contains("\"by\""), "{}", h);
}

#[test]
fn hostile_begin_and_part_fields_are_refused() {
    let dir = scratch("hostile");
    let store = store_at(&dir, |_| {});
    let u = uploads(&store, |_| {});
    let f = file_of(21, 1000, 3);
    let sha = sha_hex(&f);
    let t = f.len() as u64;
    for (total, sha, src, by, want) in [
        (0u64, sha.as_str(), "lan", "", UpErr::Bad),
        (10, sha.as_str(), "lan", "", UpErr::Bad),
        (t, "00", "lan", "", UpErr::Bad),
        (t, &"G".repeat(64), "lan", "", UpErr::Bad),
        (t, &sha.to_uppercase(), "lan", "", UpErr::Bad),
        (t, sha.as_str(), "internet", "", UpErr::Bad),
        (t, sha.as_str(), "", "", UpErr::Bad),
        (t, sha.as_str(), "lan", &"x".repeat(ru::BY_RAW_MAX + 1), UpErr::Bad),
        ((8 << 20) + 1, sha.as_str(), "lan", "", UpErr::TooBig),
        (u64::MAX, sha.as_str(), "lan", "", UpErr::TooBig),
    ] {
        assert_eq!(u.begin(total, sha, src, by, None, T0).err(), Some(want), "{} {} {}", total, src, by.len());
    }
    // parts: an unknown upload, odd / upper-case / non-hex data, empty, too long, a gap, more than announced
    let up = u.begin(t, &sha, "lan", "<b>\u{202e}Ali\n", None, T0).unwrap();
    assert_eq!(u.part(&"0".repeat(32), 0, "00", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part("../../etc", 0, "00", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part(&up, 0, "0", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part(&up, 0, "AB", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part(&up, 0, "zz", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part(&up, 0, "", T0).err(), Some(UpErr::Bad));
    assert_eq!(u.part(&up, 0, &"00".repeat(ru::PART_MAX + 1), T0).err(), Some(UpErr::Bad));
    assert_eq!(u.active(), 1, "refusals before the upload is found leave it alone");
    assert_eq!(u.part(&up, 5, "00", T0).err(), Some(UpErr::Bad), "a gap ends the upload");
    assert_eq!(u.active(), 0);
    let up = u.begin(10_000, &sha, "lan", "", None, T0).unwrap();
    let _ = u.part(&up, 0, &"00".repeat(9_000), T0).unwrap();
    assert_eq!(u.part(&up, 9_000, &"00".repeat(1_001), T0).err(), Some(UpErr::Bad), "more than announced");
    // a resent part is answered with where to go on
    let up = u.begin(t, &sha, "lan", "", None, T0).unwrap();
    let n = ru::PART_MAX.min(f.len() / 2);
    let first = blt2_net::util::hex(&f[..n]);
    assert!(matches!(u.part(&up, 0, &first, T0), Ok(PartOut::Ack(x)) if x == n as u64));
    assert!(matches!(u.part(&up, 0, &first, T0), Ok(PartOut::Ack(x)) if x == n as u64));
    // the name is cleaned (control characters, bidi marks, a leading '[' never reach the header) and cut
    let (id, _) = send_by(&u, &f, "[\u{202e}A\nli\u{0007}", None, T0).unwrap();
    let it = store.list(0).0.into_iter().find(|i| i.id == id).unwrap();
    let by = it.by.unwrap_or_default();
    assert!(!by.is_empty() && !by.starts_with('[') && by.chars().all(|c| !c.is_control() && c != '\u{202e}'), "{:?}", by);
    let (id2, _) = send_by(&u, &file_of(22, 1000, 4), &"Ş".repeat(40), None, T0).unwrap();
    let it = store.list(0).0.into_iter().find(|i| i.id == id2).unwrap();
    assert!(it.by.unwrap().chars().count() <= ru::BY_MAX);
}

#[test]
fn a_wrong_hash_or_a_file_that_is_not_a_match_is_refused_and_never_panics() {
    let dir = scratch("invalid");
    let store = store_at(&dir, |_| {});
    let u = uploads(&store, |c| {
        c.active_max = 64;
        c.global_burst = 1e9;
    });
    let f = file_of(31, 1000, 5);
    // the announced hash differs
    let up = u.begin(f.len() as u64, &"ab".repeat(32), "lan", "", None, T0).unwrap();
    let mut off = 0;
    let mut last = Ok(PartOut::Ack(0));
    while off < f.len() {
        let n = ru::PART_MAX.min(f.len() - off);
        last = u.part(&up, off as u64, &blt2_net::util::hex(&f[off..off + n]), T0);
        off += n;
    }
    assert_eq!(last.err(), Some(UpErr::Bad));
    // garbage with a right hash
    assert_eq!(send(&u, &vec![0x42; 5000], None, T0).err(), Some(UpErr::Invalid));
    // a local replay file's magic, a short session (< 664 sets), a session without its setup block
    let mut fake = b"BLT2RPL1".to_vec();
    fake.extend_from_slice(&[0; 200]);
    assert_eq!(send(&u, &fake, None, T0).err(), Some(UpErr::Invalid));
    assert!(rs::build_file(&synth(32, 600, 6), 1_800_000_000).is_err(), "the store itself never writes a short one");
    let mut nosetup = synth(33, 1000, 7);
    nosetup.records.retain(|r| !matches!(r, SpectRecord::Setup(_)));
    // a hand-built file with a good structure but no setup block: the strict reader takes it, the store refuses it
    let p = {
        let ok = rs::build_file(&synth(33, 1000, 7), 1_800_000_000).unwrap();
        let mut pf = rs::parse_file(&ok.bytes).unwrap();
        pf.records.retain(|r| !matches!(r, SpectRecord::Setup(_)));
        pf
    };
    assert!(rs::capture_of_upload(&p, 1000).is_ok());
    assert!(matches!(store.ingest_upload(&rs::capture_of_upload(&p, 1000).unwrap(), &rs::UploadMeta { src: "lan".into(), by: String::new() }, 1, 1 << 30, 10),
        Outcome::Refused(rs::Refuse::NoSetup)));
    // cut files: every cut is refused (Invalid), never a panic
    for cut in [1usize, 9, 40, 200, f.len() / 2, f.len() - 36, f.len() - 1] {
        assert_eq!(send(&u, &f[..cut.max(ru::MIN_UPLOAD as usize).min(f.len() - 1)], None, T0).err().is_some(), true, "cut {}", cut);
    }
    // flipped bytes (the trailer recomputed, so only the strict reader stands in the way): refused or, when the byte sits in a
    // field the server recomputes anyway, stored as the same match or another valid one; never a panic, never a wrong file
    let mut seen_ok = 0;
    let mut k = 0x9E37_79B9u32;
    for i in 0..300 {
        let mut m = f.clone();
        k = blt2_net::splr::lcg(k);
        let at = (k as usize) % (m.len() - 35);
        m[at] ^= 1 << (i % 8);
        let tr = m.len() - 35;
        let sha: [u8; 32] = blt2_net::lobby_chan::sha256(&[&m[..tr]]);
        m[tr + 3..].copy_from_slice(&sha);
        match send(&u, &m, None, T0) {
            Ok((id, _)) => {
                seen_ok += 1;
                let disk = std::fs::read(dir.join(format!("{}.b5r", id))).unwrap();
                rs::parse_file(&disk).expect("whatever was stored parses strictly");
            }
            Err(e) => assert!(matches!(e, UpErr::Invalid | UpErr::Bad | UpErr::TooBig), "{:?}", e),
        }
    }
    eprintln!("flipped files stored: {} of 300", seen_ok);
    // a header with a src the server does not know, a by without src, or a src in a format-1 header: refused by the reader
    let ok = rs::build_file(&synth(34, 1000, 8), 1_800_000_000).unwrap();
    let nl = ok.bytes.iter().position(|b| *b == b'\n').unwrap();
    let json = std::str::from_utf8(&ok.bytes[9..nl]).unwrap().to_string();
    for (magic, add) in [("BLT2SRP2", ",\"src\":\"internet\"}"), ("BLT2SRP2", ",\"by\":\"x\"}"), ("BLT2SRP1", ",\"src\":\"lan\"}")] {
        let j = format!("{}{}", &json[..json.len() - 1], add);
        let mut b = format!("{} {}\n", magic, j).into_bytes();
        b.extend_from_slice(&ok.bytes[nl + 1..ok.bytes.len() - 35]);
        let sha = blt2_net::lobby_chan::sha256(&[&b]);
        b.extend_from_slice(&[0, 32, 0]);
        b.extend_from_slice(&sha);
        assert!(rs::parse_file(&b).is_err(), "{} {}", magic, add);
        assert_eq!(send(&u, &b, None, T0).err(), Some(UpErr::Invalid));
    }
}

#[test]
fn rate_concurrency_and_idle_limits_hold() {
    let dir = scratch("limits");
    let store = store_at(&dir, |_| {});
    let u = uploads(&store, |_| {});
    let f = file_of(41, 700, 9);
    let sha = sha_hex(&f);
    let t = f.len() as u64;
    drop(u);
    // per source: 10 per hour, then LIMIT; another source still gets through; an exempt source (loopback harness) too
    let u = uploads(&store, |c| {
        c.active_max = 1000;
        c.active_per_source = 1000;
        c.inflight_max = u64::MAX / 4;
    });
    for _ in 0..ru::SRC_BURST as usize {
        assert!(u.begin(t, &sha, "lan", "", ip(1), T0).is_ok());
    }
    assert_eq!(u.begin(t, &sha, "lan", "", ip(1), T0).err(), Some(UpErr::Limit));
    assert!(u.begin(t, &sha, "lan", "", ip(2), T0).is_ok());
    assert!(u.begin(t, &sha, "lan", "", None, T0).is_ok());
    // an IPv6 source is its /64 (the lobby passes the connection's limit key)
    let v6 = |x: u16| Some(blt2_net::util::limit_key(IpAddr::V6(std::net::Ipv6Addr::new(0x2001, 0xdb8, 1, 2, 0, 0, 0, x))));
    for k in 0..ru::SRC_BURST as u16 {
        assert!(u.begin(t, &sha, "lan", "", v6(k), T0).is_ok());
    }
    assert_eq!(u.begin(t, &sha, "lan", "", v6(999), T0).err(), Some(UpErr::Limit));
    // six minutes later (10 per hour) one token came back
    assert!(u.begin(t, &sha, "lan", "", ip(1), T0 + 361_000).is_ok());
    // concurrency: 2 per source, 4 in all, 16 MiB announced in all
    let d2 = scratch("conc");
    let s2 = store_at(&d2, |_| {});
    let u2 = uploads(&s2, |_| {});
    assert!(u2.begin(t, &sha, "lan", "", ip(5), T0).is_ok());
    assert!(u2.begin(t, &sha, "lan", "", ip(5), T0).is_ok());
    assert_eq!(u2.begin(t, &sha, "lan", "", ip(5), T0).err(), Some(UpErr::Busy));
    assert!(u2.begin(t, &sha, "lan", "", ip(6), T0).is_ok());
    assert!(u2.begin(t, &sha, "lan", "", None, T0).is_ok());
    assert_eq!(u2.begin(t, &sha, "lan", "", ip(7), T0).err(), Some(UpErr::Busy), "4 at once");
    // idle: after IDLE_SECS they are gone
    assert!(u2.begin(t, &sha, "lan", "", ip(7), T0 + ru::IDLE_SECS * 1000 + 1).is_ok());
    assert_eq!(u2.active(), 1);
    assert_eq!(u2.counters().expired, 4);
    let d3 = scratch("inflight");
    let s3 = store_at(&d3, |_| {});
    let u3 = uploads(&s3, |_| {});
    assert!(u3.begin(8 << 20, &sha, "lan", "", None, T0).is_ok());
    assert!(u3.begin(8 << 20, &sha, "lan", "", None, T0).is_ok());
    assert_eq!(u3.begin(1000, &sha, "lan", "", None, T0).err(), Some(UpErr::Busy), "16 MiB announced in all");
    // server-wide: 60 per hour for everybody (exempt sources included)
    let d4 = scratch("global");
    let s4 = store_at(&d4, |_| {});
    let u4 = uploads(&s4, |c| c.active_max = 1000);
    let mut n = 0;
    while u4.begin(100, &sha, "lan", "", None, T0).is_ok() {
        n += 1;
        assert!(n <= 1000);
    }
    assert_eq!(n, ru::GLOBAL_BURST as usize);
}

#[test]
fn the_uploads_share_evicts_only_uploads() {
    let dir = scratch("share");
    let store = store_at(&dir, |_| {});
    // three server recordings
    for e in 0..3u32 {
        assert!(matches!(store.ingest(&synth(100 + e, 1000, e as u8), 1_800_000_000 + e as u64), Outcome::Stored(_)));
    }
    let one = file_of(200, 1000, 50).len() as u64;
    let u = uploads(&store, |c| {
        c.max_bytes = one * 2 + one / 2; // room for two uploads
        c.global_burst = 1e9;
        c.src_burst = 1e9;
    });
    let mut ids = Vec::new();
    for e in 0..5u32 {
        let (id, stored) = send(&u, &file_of(200 + e, 1000, 50 + e as u8), None, T0 + e as u64 * 1000).unwrap();
        assert!(stored);
        ids.push(id);
    }
    let (n_up, b_up) = store.upload_usage();
    assert_eq!(n_up, 2);
    assert!(b_up <= one * 2 + one / 2);
    let (items, _, total) = store.list(0);
    assert_eq!(total, 5, "3 recordings + the 2 newest uploads");
    assert_eq!(items.iter().filter(|i| i.src.is_none()).count(), 3, "no server recording was evicted for the uploads");
    let up_ids: Vec<&str> = items.iter().filter(|i| i.src.is_some()).map(|i| i.id.as_str()).collect();
    assert!(up_ids.contains(&ids[3].as_str()) && up_ids.contains(&ids[4].as_str()));
    // the file count of the share too
    let d2 = scratch("share_files");
    let s2 = store_at(&d2, |_| {});
    let u2 = uploads(&s2, |c| {
        c.max_files = 1;
        c.global_burst = 1e9;
    });
    send(&u2, &file_of(300, 1000, 1), None, T0).unwrap();
    send(&u2, &file_of(301, 1000, 2), None, T0).unwrap();
    assert_eq!(s2.upload_usage().0, 1);
    // one upload above the share: TOO_BIG (nothing evicted)
    let u3 = uploads(&s2, |c| {
        c.max_bytes = one / 2;
        c.global_burst = 1e9;
    });
    assert_eq!(send(&u3, &file_of(302, 1000, 3), None, T0).err(), Some(UpErr::TooBig));
    assert_eq!(s2.upload_usage().0, 1);
}

#[test]
fn the_lobby_answers_upload_requests_with_their_codes() {
    let dir = scratch("lobby");
    let store = store_at(&dir, |_| {});
    let u = uploads(&store, |_| {});
    let peer = IpAddr::V4(Ipv4Addr::new(10, 2, 0, 1));
    let f = file_of(51, 1000, 11);
    let ans = |r: &ClientRequest, now: u64| lobby_replay::answer_upload_at(r, Some(&u), peer, false, now).unwrap();
    // not an upload request: None
    assert!(lobby_replay::answer_upload_at(&ClientRequest::ListReplays { page: 0 }, Some(&u), peer, false, T0).is_none());
    // off
    let off = lobby_replay::answer_upload_at(&ClientRequest::ReplayUpPart { up: "0".repeat(32), offset: 0, data: "00".into() }, None, peer, false, T0).unwrap();
    assert!(matches!(off, ServerResponseExt::Error { code: Some(ref c), .. } if c == REPLAY_UP_OFF));
    let r = ans(&ClientRequest::ReplayUpBegin { total: f.len() as u64, sha256: sha_hex(&f), src: "lan".into(), by: "Ali".into(), points: 0 }, T0);
    let ServerResponseExt::ReplayUpReady { up, part_max, max_bytes } = r else { panic!("{:?}", r) };
    assert_eq!(part_max as usize, ru::PART_MAX);
    assert_eq!(max_bytes, 8 << 20);
    let mut off = 0usize;
    let mut done = None;
    while off < f.len() {
        let n = ru::PART_MAX.min(f.len() - off);
        match ans(&ClientRequest::ReplayUpPart { up: up.clone(), offset: off as u64, data: blt2_net::util::hex(&f[off..off + n]) }, T0) {
            ServerResponseExt::ReplayUpAck { next, .. } => off = next as usize,
            ServerResponseExt::ReplayUpDone { id, stored, .. } => {
                done = Some((id, stored));
                break;
            }
            other => panic!("{:?}", other),
        }
    }
    let (id, stored) = done.unwrap();
    assert!(stored && rs::id_valid(&id));
    // the answers serialise as the protocol lines (B5_PROTOCOL §B.9)
    let j = serde_json::to_string(&ServerResponseExt::ReplayUpDone { up: "ab".repeat(16), id: "5f".repeat(32), stored: true, points: false }).unwrap();
    assert_eq!(j, format!("{{\"ReplayUpDone\":{{\"up\":\"{}\",\"id\":\"{}\",\"stored\":true}}}}", "ab".repeat(16), "5f".repeat(32)));
    let q: ClientRequest = serde_json::from_str(r#"{"ReplayUpBegin":{"total":5,"sha256":"aa","src":"lan"}}"#).unwrap();
    assert!(matches!(q, ClientRequest::ReplayUpBegin { ref by, .. } if by.is_empty()), "by is optional");
    // the codes
    for (e, c) in [
        (UpErr::Bad, REPLAY_UP_BAD),
        (UpErr::TooBig, REPLAY_UP_TOO_BIG),
        (UpErr::Limit, REPLAY_UP_LIMIT),
        (UpErr::Busy, REPLAY_UP_BUSY),
        (UpErr::Invalid, REPLAY_UP_INVALID),
    ] {
        assert!(matches!(lobby_replay::up_refusal(e), ServerResponseExt::Error { code: Some(ref x), .. } if x == c));
    }
}
