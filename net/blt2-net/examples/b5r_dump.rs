//! b5r_dump: read a stored server match replay (`<match_id>.b5r`, B5 format 1 or 2) and print what is in it
//! (C-AKIS-1, row B5R-ARAC-YOK / A-038). A tool only: nothing in the relay or the apps calls it.
//!
//! ```text
//! cargo run --offline --release --example b5r_dump -- PATH [--names] [--sets FROM..TO] [--aid A] [--subst AID] [--rng]
//! ```
//!
//! - always: the header (player names only with `--names`; otherwise aids), SPEC_OPEN (L, aids, record length), the
//!   association tables (aid masks, epochs), every SPEC_EVENT (kind, aid, set), a per-seat summary and the count of
//!   "busy" sets (a record with flag bit 1 or 2, where the relay's late fill refuses with `set_busy`);
//! - `--sets FROM..TO`: every set in the range, one line per present seat: the 32-byte record in hex and its fields
//!   (TP block, keys, flag, flag2, RNG word, message); `--aid A` limits the lines to one seat;
//! - `--subst AID`: for seat AID, every record that could be a late-fill substitute (`dsseq_late.rs` late_substitute):
//!   flag 0x08 | bit 0, no message, TP block and flag2 equal to one of the seat's records of the 60 inputs before (or the
//!   8 after), and the RNG word of another seat of the same set; with `--sets` only inside the range;
//! - `--rng`: sets whose seats do not all carry the same RNG word (+0x0C), counted and the first ones listed.
//!
//! The file is checked strictly first (`replay_store::parse_file`: magic, header, every record, the SPLR stream, the
//! header's counts and hashes, the trailer). Player names appear only with `--names`: keep them out of reports.
use std::collections::BTreeMap;

use blt2_net::replay_store::{decode_sets, parse_file};
use blt2_net::spect_wire::{ev, SpectRecord};

fn usage() -> ! {
    eprintln!("usage: b5r_dump PATH [--names] [--sets FROM..TO] [--aid A] [--subst AID] [--rng]");
    std::process::exit(2)
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{:02x}", x)).collect()
}

fn ev_name(k: u8) -> &'static str {
    match k {
        ev::CLOSE => "CLOSE",
        ev::JOIN => "JOIN",
        ev::LEFT => "LEFT",
        ev::K1 => "K1",
        ev::HOST_STATUE => "HOST_STATUE",
        ev::PARENT_LOST => "PARENT_LOST",
        ev::ROOM_END => "ROOM_END",
        ev::NO_HISTORY => "NO_HISTORY",
        ev::REJOIN_LIVE => "REJOIN_LIVE",
        ev::REJOIN_REFUSED => "REJOIN_REFUSED",
        _ => "?",
    }
}

/// The records of one set by aid (aid order of the bitmap).
fn seats(bitmap: u16, data_len: usize, data: &[u8]) -> Vec<(u8, &[u8])> {
    let mut out = Vec::new();
    let mut k = 0usize;
    for a in 0..8u8 {
        if bitmap & (1 << a) != 0 {
            if (k + 1) * data_len <= data.len() {
                out.push((a, &data[k * data_len..(k + 1) * data_len]));
            }
            k += 1;
        }
    }
    out
}

fn fields(r: &[u8]) -> String {
    if r.len() < 32 {
        return format!("len {}", r.len());
    }
    let keys = u16::from_le_bytes([r[8], r[9]]);
    let touch = u16::from_le_bytes([r[4], r[5]]);
    let rng = u32::from_le_bytes([r[12], r[13], r[14], r[15]]);
    let msg = r[16..32].iter().any(|b| *b != 0);
    format!(
        "tp {} touch {:04x} keys {:04x} flag {:02x} flag2 {:02x} rng {:08x}{}",
        hex(&r[0..8]),
        touch,
        keys,
        r[10],
        r[11],
        rng,
        if msg { format!(" msg {}", hex(&r[16..32])) } else { String::new() }
    )
}

/// `host` equals late_substitute(`newest`, RNG word `seed`) with the keys left out (spect_own_check.h is_substitute_of).
fn substitute_of(host: &[u8], newest: &[u8], seed: &[u8]) -> bool {
    host.len() == 32
        && newest.len() == 32
        && host[0..8] == newest[0..8]
        && host[10] == (0x08 | (newest[10] & 0x01))
        && host[11] == newest[11]
        && host[12..16] == seed[12..16]
        && host[16..32].iter().all(|b| *b == 0)
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() || args[0].starts_with("--") {
        usage();
    }
    let path = &args[0];
    let has = |f: &str| args.iter().any(|a| a == f);
    let val = |f: &str| args.iter().position(|a| a == f).and_then(|i| args.get(i + 1)).cloned();
    let names = has("--names");
    let range: Option<(u32, u32)> = val("--sets").map(|s| {
        let (a, b) = s.split_once("..").unwrap_or_else(|| usage());
        (a.parse().unwrap_or_else(|_| usage()), b.parse().unwrap_or_else(|_| usage()))
    });
    let only_aid: Option<u8> = val("--aid").map(|s| s.parse().unwrap_or_else(|_| usage()));
    let subst_aid: Option<u8> = val("--subst").map(|s| s.parse().unwrap_or_else(|_| usage()));
    let bytes = std::fs::read(path).unwrap_or_else(|e| {
        eprintln!("{}: {}", path, e);
        std::process::exit(2)
    });
    let pf = parse_file(&bytes).unwrap_or_else(|e| {
        eprintln!("{}: not a valid replay: {}", path, e);
        std::process::exit(1)
    });
    let h = &pf.header;
    println!(
        "header: format {} rev {} key {} sets {} duration_ms {} engine {} end {} records {} ds_epoch {} sim {} watch {}",
        h.format, h.rev, h.key, h.sets, h.duration_ms, h.engine, h.end, h.records, h.ds_epoch, h.sim, h.watch
    );
    for p in &h.players {
        if names {
            println!("player: aid {} name {}", p.aid, p.name);
        } else {
            println!("player: aid {}", p.aid);
        }
    }
    let mut l = 0u32;
    let mut set_t: BTreeMap<u32, u64> = BTreeMap::new();
    for r in &pf.records {
        match r {
            SpectRecord::Open(o) => {
                l = o.l as u32;
                println!(
                    "open: L {} aid_bitmap {:#06x} data_len {} ds_flags {:#04x} host_engine {} live_n {}",
                    o.l, o.aid_bitmap, o.data_len, o.ds_flags, o.host_engine, o.live_n
                );
            }
            SpectRecord::Assoc(a) => {
                let t: Vec<String> = a.tables.iter().map(|t| format!("kind {} mask {:#04x} bss {}", t.kind, t.aid_mask, t.bss_epoch)).collect();
                println!("assoc: at_n {} [{}]", a.at_n, t.join("; "));
            }
            SpectRecord::Setup(s) => println!("setup: at_n {} block {} bytes", s.at_n, s.block.len()),
            SpectRecord::Event(e) => {
                println!("event: n {} {} aid {} reason {} arg {}", e.n, ev_name(e.kind), e.aid, e.reason, e.arg)
            }
            SpectRecord::Sets(s) => {
                set_t.insert(s.first_n, s.t_us);
            }
            SpectRecord::Req(_) => {}
        }
    }
    let sets = decode_sets(&pf.records).unwrap_or_else(|e| {
        eprintln!("SPLR: {}", e);
        std::process::exit(1)
    });
    println!("sets decoded: {} (n {}..{})", sets.len(), sets.first().map_or(0, |s| s.n), sets.last().map_or(0, |s| s.n));
    let in_range = |n: u32| range.map_or(true, |(a, b)| n >= a && n <= b);
    // per-seat summary: sets present, records with a message, touching records
    let mut present: BTreeMap<u8, (u64, u64, u64)> = BTreeMap::new();
    for s in &sets {
        for (a, r) in seats(s.bitmap, s.data_len as usize, &s.data) {
            let e = present.entry(a).or_default();
            e.0 += 1;
            if r.len() >= 32 && r[16..32].iter().any(|b| *b != 0) {
                e.1 += 1;
            }
            if r.len() >= 32 && u16::from_le_bytes([r[4], r[5]]) != 0 && r[10] & 1 != 0 {
                e.2 += 1;
            }
        }
    }
    for (a, (n, m, t)) in &present {
        println!("seat aid {}: in {} sets, {} with a message, {} touching", a, n, m, t);
    }
    // sets the relay's late fill refuses as `set_busy` (dsseq_late.rs close_late): a record with flag bit 1 (message) or
    // bit 2 (barrier / RNG sync); counted over every set (a late member's own record is among them, so this is an upper bound)
    let (mut busy, mut runs, mut run, mut longest) = (0u64, 0u64, 0u64, 0u64);
    for s in &sets {
        if seats(s.bitmap, s.data_len as usize, &s.data).iter().any(|(_, r)| r.len() >= 32 && r[10] & 0x06 != 0) {
            busy += 1;
            if run == 0 {
                runs += 1;
            }
            run += 1;
            longest = longest.max(run);
        } else {
            run = 0;
        }
    }
    println!("busy sets (a record with flag bit 1 or 2: no late fill): {} of {} in {} runs, longest {}", busy, sets.len(), runs, longest);
    // the room's pace in busy and in other sets: the batches' t_us spread evenly over the sets of each batch, against the
    // DS frame (1 / 59.8261 s): game time / wall time per class (1.0 = real time)
    let busy_n: std::collections::HashSet<u32> = sets
        .iter()
        .filter(|s| seats(s.bitmap, s.data_len as usize, &s.data).iter().any(|(_, r)| r.len() >= 32 && r[10] & 0x06 != 0))
        .map(|s| s.n)
        .collect();
    let bt: Vec<(u32, u64)> = set_t.iter().map(|(n, t)| (*n, *t)).collect();
    let (mut wall_b, mut wall_o, mut n_b, mut n_o) = (0f64, 0f64, 0u64, 0u64);
    for w in bt.windows(2) {
        let (n0, t0) = w[0];
        let (n1, t1) = w[1];
        if n1 <= n0 || t1 < t0 {
            continue;
        }
        let per = (t1 - t0) as f64 / (n1 - n0) as f64;
        for n in n0..n1 {
            if busy_n.contains(&n) {
                wall_b += per;
                n_b += 1;
            } else {
                wall_o += per;
                n_o += 1;
            }
        }
    }
    const FRAME_US: f64 = 1e6 / 59.8261;
    let ratio = |n: u64, w: f64| if w > 0.0 { n as f64 * FRAME_US / w } else { 0.0 };
    println!(
        "pace: busy sets {} in {:.1} s wall (game/wall {:.3}); other sets {} in {:.1} s wall (game/wall {:.3})",
        n_b, wall_b / 1e6, ratio(n_b, wall_b), n_o, wall_o / 1e6, ratio(n_o, wall_o)
    );
    if let Some((a, b)) = range {
        for s in sets.iter().filter(|s| s.n >= a && s.n <= b) {
            let t = set_t.get(&s.n).map(|t| format!(" (batch t_us {})", t)).unwrap_or_default();
            println!("set {} bitmap {:#06x}{}", s.n, s.bitmap, t);
            for (aid, r) in seats(s.bitmap, s.data_len as usize, &s.data) {
                if only_aid.map_or(true, |x| x == aid) {
                    println!("  aid {} input {:>6} {}  {}", aid, (s.n as i64) - (l as i64), hex(r), fields(r));
                }
            }
        }
    }
    if has("--rng") {
        let mut diff = 0u64;
        let mut shown = 0;
        for s in &sets {
            let ws: Vec<&[u8]> = seats(s.bitmap, s.data_len as usize, &s.data).into_iter().map(|(_, r)| &r[12..16]).collect();
            if ws.windows(2).any(|w| w[0] != w[1]) {
                diff += 1;
                if shown < 20 && in_range(s.n) {
                    shown += 1;
                    let v: Vec<String> = seats(s.bitmap, s.data_len as usize, &s.data).into_iter().map(|(a, r)| format!("{}:{}", a, hex(&r[12..16]))).collect();
                    println!("rng differs in set {}: {}", s.n, v.join(" "));
                }
            }
        }
        println!("sets whose seats carry different RNG words: {} of {}", diff, sets.len());
    }
    if let Some(aid) = subst_aid {
        // the seat's records by input index (input = n - L), and the RNG words of the other seats per set
        let mut own: BTreeMap<u32, Vec<u8>> = BTreeMap::new();
        for s in &sets {
            for (a, r) in seats(s.bitmap, s.data_len as usize, &s.data) {
                if a == aid && s.n >= l {
                    own.insert(s.n - l, r.to_vec());
                }
            }
        }
        let mut found = 0u64;
        let mut lines = 0;
        for s in &sets {
            if s.n < l || !in_range(s.n) {
                continue;
            }
            let i = s.n - l;
            let recs = seats(s.bitmap, s.data_len as usize, &s.data);
            let Some((_, me)) = recs.iter().find(|(a, _)| *a == aid) else { continue };
            if me.len() < 32 || me[10] & 0x08 == 0 || me[16..32].iter().any(|b| *b != 0) {
                continue;
            }
            let others: Vec<&[u8]> = recs.iter().filter(|(a, _)| *a != aid).map(|(_, r)| *r).collect();
            let lo = i.saturating_sub(60);
            let mut src = None;
            for (j, r) in own.range(lo..=i + 8) {
                if *j == i {
                    continue;
                }
                if others.iter().any(|o| substitute_of(me, r, o)) {
                    src = Some(*j);
                    break;
                }
            }
            if let Some(j) = src {
                found += 1;
                if lines < 40 {
                    lines += 1;
                    println!("substitute-shaped: set {} input {} of aid {} = late_substitute(input {}, rng of another seat)", s.n, i, aid, j);
                }
            }
        }
        println!("aid {}: {} records shaped like a substitute of an earlier/later own record{}", aid, found, if range.is_some() { " (in the range)" } else { "" });
    }
}
