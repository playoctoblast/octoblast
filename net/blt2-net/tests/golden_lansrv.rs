//! V3 F4 drift contract (docs/V3_HOST_ROUNDOK_PLAN.md §3 F4, §6 stage 2
//! commit 5): golden vectors for the C++ LAN server (`app20/lansrv`),
//! generated from this crate and checked by both `cargo test` (here) and
//! the C++ `ctest` (`lansrv_*`). Format: `tests/golden/lansrv/README.md`.
//!
//! - `seq_vectors.json`: DataSharing sequencer scripts (operations and the
//!   exact composed sets, hashes, errors, final state): plain lockstep,
//!   input edge cases, K1 child statues, V22 driven members, the F2 host
//!   statue with lead changes, its party and refusal cases; plus the record
//!   recipes and `set_hash`.
//! - `l_vectors.json`: automatic L (`relay::compute_l_explained`, the
//!   session rule `relay::session_l`, `dsseq::l_from_rtt_quantile`).
//! - `lobby_transcripts.json`: lobby request / response lines, relay events,
//!   heartbeats and the relay commands the lobby sends, with tokens and
//!   tickets as placeholders: caps, the match parent, elect_host during a
//!   match, HostStatue / ParentLost, rehome_of, ROOM_MOVED; and the same
//!   script with host migration off.
//!
//! `BLT2_GOLDEN_REGEN=1 cargo test --test golden_lansrv` rewrites the files
//! (review the diff: any change is a behaviour change the C++ port must
//! follow); without it the test fails on any difference.

use std::collections::BTreeMap;
use std::net::IpAddr;
use std::path::PathBuf;
use std::sync::mpsc::{self, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime};

use serde_json::{json, Value};

use blt2_net::dsseq::{self, ComposedSet, Sequencer};
use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::{self, LInput, Relay, RelayConfig, RelayEvent, SessMember};
use blt2_net::rng::Rng;
use blt2_net::server::RelayCmd;

const FORMAT: u32 = 1;

fn dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/golden/lansrv")
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{:02x}", x)).collect()
}

fn check_or_write(name: &str, v: &Value) {
    let path = dir().join(name);
    let text = serde_json::to_string_pretty(v).unwrap() + "\n";
    if std::env::var("BLT2_GOLDEN_REGEN").ok().as_deref() == Some("1") {
        std::fs::create_dir_all(dir()).unwrap();
        std::fs::write(&path, &text).unwrap();
        return;
    }
    let have = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {} (BLT2_GOLDEN_REGEN=1 writes it)", path.display(), e));
    if have != text {
        let (a, b): (Vec<&str>, Vec<&str>) = (have.lines().collect(), text.lines().collect());
        let first = a.iter().zip(b.iter()).position(|(x, y)| x != y).unwrap_or(a.len().min(b.len()));
        panic!(
            "{} differs from the code at line {}:\n  file: {}\n  code: {}\n(a behaviour change: regenerate with BLT2_GOLDEN_REGEN=1 and port it to app20/lansrv)",
            path.display(),
            first + 1,
            a.get(first).unwrap_or(&"<eof>"),
            b.get(first).unwrap_or(&"<eof>")
        );
    }
}

// ------------------------------------------------------------------ sequencer

/// A BLT2-like record of station `aid`, input `i`: TP block with the aid and
/// the index (so a recipe record is told apart), keys, flag 0x09 with the
/// message bit every 7th and the barrier bit every 11th input, flag2 on the
/// parent, the RNG word of input i (equal on every station) and a message
/// when bit 1 is set.
fn rec(aid: u8, i: u64, flag2: u8) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[0] = 0x10 + aid;
    v[1] = (i & 0xFF) as u8;
    v[2] = (i >> 8) as u8;
    v[4] = (i % 3) as u8;
    v[6] = 3;
    let keys: u16 = if i % 5 == 0 { 0x0001 << (aid % 10) } else { 0 };
    v[8..10].copy_from_slice(&keys.to_le_bytes());
    let mut flag = 0x09u8;
    if i % 7 == 3 {
        flag |= 0x02;
    }
    if i % 11 == 5 {
        flag |= 0x04;
    }
    v[0x0A] = flag;
    v[0x0B] = if aid == 0 { flag2 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58_A3C1).to_le_bytes());
    if flag & 0x02 != 0 {
        for k in 0..16 {
            v[0x10 + k] = 0xC0 ^ (k as u8) ^ (i as u8);
        }
    }
    v
}

fn sets_json(sets: &[ComposedSet]) -> Value {
    Value::Array(
        sets.iter()
            .map(|s| json!({"n": s.n, "bitmap": s.recv_bitmap, "data": hex(&s.data), "hash": format!("{:016x}", s.hash)}))
            .collect(),
    )
}

fn err_name(e: &dsseq::SeqError) -> String {
    format!("{:?}", e)
}

/// Records one sequencer script: every operation with its result.
struct Script {
    s: Sequencer,
    ops: Vec<Value>,
}

impl Script {
    fn open(l: u32, bitmap: u16, data_len: usize, initial: &[u8]) -> Script {
        let (s, out) = Sequencer::open(l, bitmap, data_len, initial, false);
        let ops = vec![json!({"op": "open", "l": l, "aid_bitmap": bitmap, "data_len": data_len, "initial": initial, "sets": sets_json(&out)})];
        Script { s, ops }
    }
    fn input(&mut self, aid: u8, first_i: u64, recs: &[Vec<u8>]) {
        let items: Vec<&[u8]> = recs.iter().map(|r| r.as_slice()).collect();
        let r = self.s.add_inputs(aid, first_i, &items);
        let mut o = json!({"op": "input", "aid": aid, "first_i": first_i, "records": recs.iter().map(|r| hex(r)).collect::<Vec<_>>()});
        match r {
            Ok(sets) => o["sets"] = sets_json(&sets),
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    /// One input per station for index `i` (parent's flag2 = `f2`).
    fn round(&mut self, aids: &[u8], i: u64, f2: u8) {
        for &a in aids {
            self.input(a, i, &[rec(a, i, f2)]);
        }
    }
    fn set_statue(&mut self, aid: u8) {
        let r = self.s.set_statue(aid);
        let mut o = json!({"op": "set_statue", "aid": aid});
        match r {
            Ok(sets) => o["sets"] = sets_json(&sets),
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    fn set_host_statue(&mut self, min_live: usize) {
        let r = self.s.set_host_statue(min_live);
        let mut o = json!({"op": "set_host_statue", "min_live": min_live});
        match r {
            Ok((sets, f2)) => {
                o["sets"] = sets_json(&sets);
                o["flag2"] = f2.into();
            }
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    fn party_owner(&mut self, owner: u8, nv: u8) {
        self.s.set_party_owner(owner, nv);
        self.ops.push(json!({"op": "set_party_owner", "owner": owner, "nv": nv}));
    }
    fn driven(&mut self, aid: u8, owner: u8, idx: u8) {
        let r = self.s.set_driven(aid, owner, idx);
        let mut o = json!({"op": "set_driven", "aid": aid, "owner": owner, "idx": idx});
        match r {
            Ok(sets) => o["sets"] = sets_json(&sets),
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    fn keys(&mut self, owner: u8, first_i: u64, nv: u8, keys: &[u16]) {
        let r = self.s.add_party_keys(owner, first_i, nv, keys);
        let mut o = json!({"op": "party_keys", "owner": owner, "first_i": first_i, "nv": nv, "keys": keys});
        match r {
            Ok(n) => o["taken"] = n.into(),
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    fn join(&mut self, aid: u8) {
        let r = self.s.join(aid);
        let mut o = json!({"op": "join", "aid": aid});
        match r {
            Ok((k, j)) => {
                o["k"] = k.into();
                o["j"] = j.into();
            }
            Err(e) => o["err"] = err_name(&e).into(),
        }
        self.ops.push(o);
    }
    fn leave(&mut self, aid: u8) {
        self.s.leave(aid);
        self.ops.push(json!({"op": "leave", "aid": aid}));
    }
    fn done(self, name: &str, what: &str) -> Value {
        let s = &self.s;
        let a = &s.asserts;
        let st = serde_json::to_value(&s.stats).unwrap();
        json!({
            "name": name,
            "what": what,
            "ops": self.ops,
            "final": {
                "next_n": s.next_n(),
                "l": s.l,
                "halted": s.is_halted(),
                "members_bitmap": s.members_bitmap(),
                "statues_bitmap": s.statues_bitmap(),
                "driven_bitmap": s.driven_bitmap(),
                "lead_aid": s.lead_aid(),
                "host_statue_flag2": s.host_statue_flag2(),
                "asserts": {"i1": a.i1, "i2": a.i2, "i3": a.i3},
                "stats": st,
            }
        })
    }
}

fn seq_cases() -> Vec<Value> {
    let mut cases = Vec::new();

    // 1. plain lockstep, 3 stations, L = 2
    let mut t = Script::open(2, 0x07, 32, &[0, 1, 2]);
    for i in 0..8 {
        t.round(&[0, 1, 2], i, 0x07);
    }
    cases.push(t.done("lockstep_3", "three stations, L 2, inputs 0..7 each"));

    // 2. input edge cases: out of order, duplicate, re-send that differs,
    // causality, out of the window, a late joiner, a member lost (halt)
    let mut t = Script::open(3, 0x0F, 32, &[0, 1]);
    t.input(0, 1, &[rec(0, 1, 0x07)]);
    t.input(0, 0, &[rec(0, 0, 0x07)]);
    t.input(1, 0, &[rec(1, 0, 0), rec(1, 1, 0)]);
    t.input(1, 1, &[rec(1, 1, 0)]);
    t.input(1, 1, &[rec(1, 9, 0)]);
    t.input(0, 50, &[rec(0, 50, 0x07)]);
    t.join(2);
    t.join(2);
    t.join(4);
    for i in 2..9 {
        t.round(&[0, 1], i, 0x07);
        if i >= 6 {
            t.input(2, i - 6, &[rec(2, i - 6, 0)]);
        }
    }
    t.leave(1);
    t.input(0, 9, &[rec(0, 9, 0x07)]);
    cases.push(t.done("input_edges_late_join_halt", "out of order, duplicate, differing re-send (I3), causality (I1), late join, halt"));

    // 3. K1 child statue (parent real): aid 2 sends input 5 then is gone
    let mut t = Script::open(2, 0x07, 32, &[0, 1, 2]);
    for i in 0..5 {
        t.round(&[0, 1, 2], i, 0x07);
    }
    t.input(2, 5, &[rec(2, 5, 0)]);
    t.input(2, 7, &[rec(2, 7, 0)]);
    for i in 5..8 {
        t.round(&[0, 1], i, 0x07);
    }
    t.set_statue(2);
    t.set_statue(0);
    for i in 8..24 {
        t.round(&[0, 1], i, 0x07);
    }
    t.input(2, 30, &[rec(2, 30, 0)]);
    cases.push(t.done("k1_child_statue", "a child statue from the parent's record: 8 released, then neutral; aid 0 refused; no real input after"));

    // 4. V22 driven members: owner child aid 1 with aids 2, 3 joining late
    let mut t = Script::open(2, 0x0F, 32, &[0, 1]);
    t.party_owner(1, 2);
    for i in 0..3 {
        t.keys(1, i, 2, &[0x0100 + i as u16, 0x0200 + i as u16]);
        t.round(&[0, 1], i, 0x0F);
    }
    t.join(2);
    t.join(3);
    t.driven(2, 1, 0);
    t.driven(3, 1, 1);
    for i in 3..14 {
        if i != 7 {
            t.keys(1, i, 2, &[0x0100 + i as u16, 0x0200 + i as u16]);
        }
        t.round(&[0, 1], i, 0x0F);
    }
    t.keys(1, 2, 2, &[1, 2]);
    t.keys(1, 15, 3, &[1, 2, 3]);
    t.set_statue(1);
    for i in 14..22 {
        t.round(&[0], i, 0x0F);
    }
    cases.push(t.done("v22_driven_members", "driven members with the owner's keys of the same set (missing keys = 0), late keys, nv mismatch, the owner's statue takes them"));

    // 5. F2 host statue with lead changes, 4 stations
    let mut t = Script::open(2, 0x0F, 32, &[0, 1, 2, 3]);
    for i in 0..6 {
        t.round(&[0, 1, 2, 3], i, 0x0F);
    }
    t.input(0, 6, &[rec(0, 6, 0x0F)]);
    t.input(0, 8, &[rec(0, 8, 0x0F)]);
    for i in 6..8 {
        t.round(&[1, 2, 3], i, 0x0F);
    }
    t.set_host_statue(2);
    t.set_host_statue(2);
    t.input(0, 9, &[rec(0, 9, 0x0F)]);
    for i in 8..20 {
        t.round(&[1, 2, 3], i, 0x0F);
    }
    t.set_statue(1);
    for i in 20..30 {
        t.round(&[2, 3], i, 0x0F);
    }
    t.set_statue(2);
    for i in 30..40 {
        t.round(&[3], i, 0x0F);
    }
    t.set_statue(3);
    t.leave(3);
    cases.push(t.done(
        "host_statue_lead_changes",
        "the parent's input past a gap dropped; flag2 = member set | 1; lead 1 -> 2 -> 3; the last live member refused; then a native halt",
    ));

    // 6. F2 host statue with party and a K1 statue: the parent owns aid 1;
    // aid 2 owns aid 3; aid 4 is a K1 statue before
    let mut t = Script::open(2, 0x1F, 32, &[0, 1, 2, 3, 4]);
    t.party_owner(0, 1);
    t.party_owner(2, 1);
    t.driven(1, 0, 0);
    t.driven(3, 2, 0);
    for i in 0..4 {
        t.keys(0, i, 1, &[0x0040 + i as u16]);
        t.keys(2, i, 1, &[0x0400 + i as u16]);
        t.round(&[0, 2, 4], i, 0x1F);
    }
    t.set_statue(4);
    t.set_host_statue(1);
    for i in 4..20 {
        t.keys(2, i, 1, &[0x0400 + i as u16]);
        t.round(&[2], i, 0x1F);
    }
    cases.push(t.done("host_statue_party", "the parent's driven station becomes a statue with it; aid 3 keeps its owner's keys; every recipe from the lead (aid 2)"));

    // 7. refusals change nothing
    let mut t = Script::open(2, 0x07, 32, &[0, 1, 2]);
    for i in 0..3 {
        t.round(&[0, 1, 2], i, 0x07);
    }
    t.set_host_statue(3);
    t.set_statue(2);
    t.set_host_statue(2);
    t.set_host_statue(0);
    for i in 3..12 {
        t.round(&[1], i, 0x07);
    }
    cases.push(t.done("host_statue_refusals", "min_live 3 and 2 refused (a K1 statue is not live), min_live 0 counts as 1"));
    // 7b. QC-PARTY (3.5): players, not devices: aid 1 owns the driven aids 2 and 3 (3 live players, 1 real child)
    let mut t = Script::open(2, 0x0F, 32, &[0, 1, 2, 3]);
    t.party_owner(1, 2);
    t.driven(2, 1, 0);
    t.driven(3, 1, 1);
    for i in 0..4 {
        t.keys(1, i, 2, &[0x0100 + i as u16, 0x0200 + i as u16]);
        t.round(&[0, 1], i, 0x0F);
    }
    t.set_host_statue(4);
    t.set_host_statue(3);
    for i in 4..14 {
        t.keys(1, i, 2, &[0x0100 + i as u16, 0x0200 + i as u16]);
        t.round(&[1], i, 0x0F);
    }
    cases.push(t.done("host_statue_players", "min_live counts players: aid 1 + its driven aids 2, 3 = 3: min_live 4 refused, 3 accepted; aid 1 leads"));
    // the parent's own stations do not count: one real child + a station of aid 0 = 1 player
    let mut t = Script::open(2, 0x07, 32, &[0, 1, 2]);
    t.party_owner(0, 1);
    t.driven(2, 0, 0);
    for i in 0..3 {
        t.keys(0, i, 1, &[0x0100 + i as u16]);
        t.round(&[0, 1], i, 0x07);
    }
    t.set_host_statue(2);
    t.set_host_statue(1);
    for i in 3..10 {
        t.round(&[1], i, 0x07);
    }
    cases.push(t.done("host_statue_players_parent_station", "a station of the parent is not a live player: min_live 2 refused, 1 accepted"));
    let mut t = Script::open(2, 0x07, 16, &[0, 1, 2]);
    t.set_host_statue(1);
    t.leave(2);
    t.set_host_statue(1);
    cases.push(t.done("host_statue_refused_short_and_halted", "16-byte records, then halted"));

    // 8. the lead of a set must be due in it (late joiner)
    let mut t = Script::open(2, 0x07, 32, &[0, 2]);
    for i in 0..4 {
        t.round(&[0, 2], i, 0x07);
    }
    t.join(1);
    t.round(&[0, 2], 4, 0x07);
    t.set_host_statue(1);
    for i in 5..14 {
        t.input(2, i, &[rec(2, i, 0)]);
        t.input(1, i - 5, &[rec(1, i - 5, 0)]);
    }
    cases.push(t.done("host_statue_late_joiner_lead", "sets before the late joiner is due take aid 2 as the lead, later ones aid 1"));
    cases
}

fn seq_vectors() -> Value {
    // the recipes and the hash on their own
    let src = rec(1, 3, 0);
    let host = rec(0, 3, 0x0F);
    let recipes = json!([
        {"fn": "k1_statue_record", "src": hex(&host), "released": true, "out": hex(&dsseq::k1_statue_record(&host, true))},
        {"fn": "k1_statue_record", "src": hex(&host), "released": false, "out": hex(&dsseq::k1_statue_record(&host, false))},
        {"fn": "party_record", "src": hex(&host), "keys": 0x3FFF, "out": hex(&dsseq::party_record(&host, 0x3FFF))},
        {"fn": "host_statue_record", "src": hex(&src), "released": true, "flag2": 0x0F, "out": hex(&dsseq::host_statue_record(&src, true, 0x0F))},
        {"fn": "host_statue_record", "src": hex(&src), "released": false, "flag2": 0x07, "out": hex(&dsseq::host_statue_record(&src, false, 0x07))},
        {"fn": "record_is_idle", "src": hex(&rec(1, 1, 0)), "out": dsseq::record_is_idle(&rec(1, 1, 0))},
        {"fn": "record_is_idle", "src": hex(&rec(1, 5, 0)), "out": dsseq::record_is_idle(&rec(1, 5, 0))},
    ]);
    let hashes: Vec<Value> = [(0u64, 0u16, vec![]), (7, 0x07, rec(2, 9, 0)), (1 << 33, 0xFF, [rec(0, 1, 0xFF), rec(5, 2, 0)].concat())]
        .iter()
        .map(|(n, b, d)| json!({"n": n, "bitmap": b, "data": hex(d), "hash": format!("{:016x}", dsseq::set_hash(*n, *b, d))}))
        .collect();
    json!({
        "format": FORMAT,
        "doc": "tests/golden/lansrv/README.md",
        "constants": {
            "K1_RECORD_LEN": dsseq::K1_RECORD_LEN,
            "K1_RELEASE_RECORDS": dsseq::K1_RELEASE_RECORDS,
            "RESEND_WINDOW": dsseq::RESEND_WINDOW,
            "INPUT_WINDOW": dsseq::INPUT_WINDOW,
            "L_MIN": dsseq::L_MIN,
            "L_MAX": dsseq::L_MAX,
            "HOSTMIG_MIN_LIVE": relay::HOSTMIG_MIN_LIVE,
            "K1_DROP_US": relay::K1_DROP_US,
            "FRAME_US": blt2_net::FRAME_US,
        },
        "recipes": recipes,
        "set_hash": hashes,
        "cases": seq_cases(),
    })
}

#[test]
fn golden_seq_vectors() {
    check_or_write("seq_vectors.json", &seq_vectors());
}

// ------------------------------------------------------------------ L choice

/// A member's RTT series: one sample every 50 ms over `secs`, `base` ms
/// plus jitter, a spike of `spike` ms every `every` samples (rounded to 0.1
/// ms); `gap` = every 40th sample missing (None).
fn series(seed: u64, secs: f64, base: f64, jitter: f64, spike: f64, every: u64, gap: bool) -> Vec<(f64, Option<f64>)> {
    let mut r = Rng::new(seed);
    let n = (secs * 20.0) as u64;
    (0..n)
        .map(|k| {
            let t = (k * 50) as f64;
            if gap && k % 40 == 39 {
                return (t, None);
            }
            let mut v = base + jitter * (r.below(1000) as f64 / 1000.0);
            if every > 0 && k % every == every - 1 {
                v += spike;
            }
            (t, Some((v * 10.0).round() / 10.0))
        })
        .collect()
}

fn l_input(members: Vec<Vec<(f64, Option<f64>)>>, span_ok: bool) -> LInput {
    let all: Vec<f64> = members.iter().flatten().filter_map(|x| x.1).collect();
    let m = members
        .iter()
        .enumerate()
        .map(|(i, s)| (i as u8, s.len(), s.len(), s.last().map_or(0.0, |x| x.0 / 1000.0)))
        .collect();
    LInput { series: members, all_rtt: all, span_ok, members: m, spikes: Vec::new() }
}

fn l_vectors() -> Value {
    let mut cases = Vec::new();
    let mut add = |name: &str, input: LInput, min: u32, max: u32| {
        let (l, why) = relay::compute_l_explained(&input, min, max);
        // one string per member: the samples at t = k * 50 ms, "-" = none
        let series: Vec<Value> = input
            .series
            .iter()
            .map(|s| {
                assert!(s.iter().enumerate().all(|(k, x)| x.0 == (k * 50) as f64));
                let v: Vec<String> = s.iter().map(|x| x.1.map_or("-".to_string(), |r| format!("{:.1}", r))).collect();
                Value::from(v.join(" "))
            })
            .collect();
        cases.push(json!({
            "name": name, "min": min, "max": max, "span_ok": input.span_ok, "step_ms": 50,
            "members": input.members.iter().map(|m| json!([m.0, m.1, m.2, m.3])).collect::<Vec<_>>(),
            "series": series, "l": l, "why": why,
        }));
    };
    add("no_history", l_input(vec![], false), 2, 9);
    add("short_history_quantile", l_input(vec![series(1, 3.0, 4.0, 3.0, 30.0, 17, false), series(2, 3.0, 5.0, 2.0, 0.0, 0, false)], false), 2, 9);
    add("calm_lan_60s", l_input((0..4).map(|k| series(10 + k, 60.0, 2.0, 2.0, 0.0, 0, false)).collect(), true), 2, 9);
    add("wifi_spikes_60s", l_input((0..3).map(|k| series(20 + k, 60.0, 6.0, 8.0, 90.0, 23, true)).collect(), true), 2, 9);
    add("partial_20s_8_members", l_input((0..8).map(|k| series(30 + k, 20.0, 15.0, 10.0, 40.0, 31, k % 2 == 0)).collect(), true), 2, 9);
    add("bad_internet_capped", l_input((0..2).map(|k| series(40 + k, 60.0, 70.0, 60.0, 200.0, 7, false)).collect(), true), 2, 9);
    add("fixed_range_3_5", l_input((0..2).map(|k| series(50 + k, 30.0, 25.0, 5.0, 0.0, 0, false)).collect(), true), 3, 5);
    let sm = |slot: u8, p50: f64, q: f64, total: f64, matched: f64| SessMember { slot, p50_ms: p50, q_ms: q, total_s: total, match_s: matched };
    let sess_cases = vec![
        ("calm_lan", vec![sm(0, 3.0, 6.0, 300.0, 200.0), sm(1, 3.0, 5.0, 300.0, 200.0)]),
        ("short_lobby_x2", vec![sm(0, 10.0, 40.0, 12.0, 0.0), sm(1, 4.0, 9.0, 12.0, 0.0)]),
        ("little_match_x1_5", vec![sm(0, 20.0, 60.0, 90.0, 30.0)]),
        ("long_session_x1", vec![sm(0, 20.0, 60.0, 900.0, 600.0), sm(3, 30.0, 130.0, 900.0, 600.0)]),
        ("empty", vec![]),
    ];
    let sess: Vec<Value> = sess_cases
        .into_iter()
        .map(|(name, m)| {
            let r = relay::session_l(&m, 2, 9);
            json!({
                "name": name,
                "members": m.iter().map(|x| json!({"slot": x.slot, "p50_ms": x.p50_ms, "q_ms": x.q_ms, "total_s": x.total_s, "match_s": x.match_s})).collect::<Vec<_>>(),
                "min": 2, "max": 9,
                "l": r.as_ref().map(|x| x.0), "why": r.map(|x| x.1),
            })
        })
        .collect();
    let q: Vec<Value> = [0.0, 8.0, 25.0, 33.4, 50.0, 100.0, 142.0, 400.0]
        .iter()
        .map(|ms| json!({"rtt_q_ms": ms, "l": dsseq::l_from_rtt_quantile(*ms), "uncapped": dsseq::l_from_rtt_quantile_uncapped(*ms)}))
        .collect();
    json!({
        "format": FORMAT,
        "doc": "tests/golden/lansrv/README.md",
        "constants": {"L_NO_HISTORY": relay::L_NO_HISTORY, "SESS_Q": relay::SESS_Q, "DS_FRAME_HZ": blt2_net::DS_FRAME_HZ},
        "compute_l": cases,
        "session_l": sess,
        "l_from_rtt_quantile": q,
    })
}

#[test]
fn golden_l_vectors() {
    check_or_write("l_vectors.json", &l_vectors());
}

// ------------------------------------------------------------------ lobby transcripts

/// The relay side of the lobby: answers OpenRoom with relay rooms 7, 8, ...
/// and logs every command; a Snapshot is the test's barrier (FIFO).
fn relay_stub() -> (Sender<RelayCmd>, Arc<Mutex<Vec<Value>>>) {
    let log: Arc<Mutex<Vec<Value>>> = Arc::new(Mutex::new(Vec::new()));
    let l = log.clone();
    let (tx, rx) = mpsc::channel::<RelayCmd>();
    std::thread::spawn(move || {
        let mut next = 7u32;
        for cmd in rx {
            match cmd {
                RelayCmd::OpenRoom { name, members, ttl_us, dev, hostmig, reply } => {
                    let m: Vec<Value> = members.iter().map(|(_, s, r)| json!([s, r])).collect();
                    l.lock().unwrap().push(json!({"OpenRoom": {"name": name, "members": m, "ttl_us": ttl_us, "dev": dev, "hostmig": hostmig, "reply": next}}));
                    let _ = reply.send(next);
                    next += 1;
                }
                RelayCmd::CloseRoom(id) => l.lock().unwrap().push(json!({"CloseRoom": id})),
                RelayCmd::SetVirtuals { room, virtuals } => {
                    let v: Vec<Value> = virtuals.iter().map(|x| json!({"slot": x.slot, "owner_slot": x.owner_slot, "name": x.name, "color": x.color})).collect();
                    l.lock().unwrap().push(json!({"SetVirtuals": {"room": room, "virtuals": v}}));
                }
                RelayCmd::Snapshot(tx) => {
                    let _ = tx.send(Relay::new(RelayConfig::lan()).snapshot());
                }
                RelayCmd::SetRoomLMax { room, l_max } => l.lock().unwrap().push(json!({"SetRoomLMax": {"room": room, "l_max": l_max}})),
                // SEY-5: never sent by the LAN lobby (spectators are dedicated-only)
                RelayCmd::SetSpect { .. } | RelayCmd::SetSpectSim { .. } | RelayCmd::AddSpectator { .. } | RelayCmd::RemoveSpectator { .. } | RelayCmd::AddRejoiner { .. } | RelayCmd::TakerName { .. } | RelayCmd::SeedRole { .. } | RelayCmd::SeedAnswer { .. } | RelayCmd::VoiceTalk { .. } | RelayCmd::CastSource { .. } => {}
            }
        }
    });
    (tx, log)
}

/// Runs a lobby script and records the transcript. Tokens and tickets the
/// server hands out are replaced by `$T<n>` / `$K<n>` (n = order of first
/// appearance); a request may name a token as `$T<n>`.
struct Run {
    l: Lobby,
    tx: Sender<RelayCmd>,
    log: Arc<Mutex<Vec<Value>>>,
    toks: BTreeMap<String, String>,
    tickets: BTreeMap<String, String>,
    steps: Vec<Value>,
    t0: Instant,
    w0: SystemTime,
}

impl Run {
    fn new(cfg: LobbyConfig) -> Run {
        let (tx, log) = relay_stub();
        let l = Lobby::new(cfg, Some(tx.clone()));
        Run { l, tx, log, toks: BTreeMap::new(), tickets: BTreeMap::new(), steps: Vec::new(), t0: Instant::now(), w0: SystemTime::now() }
    }
    fn barrier(&self) -> Vec<Value> {
        let (stx, srx) = mpsc::channel();
        self.tx.send(RelayCmd::Snapshot(stx)).unwrap();
        srx.recv_timeout(Duration::from_secs(5)).unwrap();
        std::mem::take(&mut *self.log.lock().unwrap())
    }
    fn normalize(&mut self, line: &str) -> String {
        // SEC-3: a seat's voice key is random (per room and match, on both servers): written as "$V"
        let masked;
        let line = match line.find("\"voice_key\":\"") {
            Some(i) => {
                masked = format!("{}$V{}", &line[..i + 13], &line[i + 13 + 32..]);
                masked.as_str()
            }
            None => line,
        };
        let v: Value = serde_json::from_str(line).unwrap();
        let mut found_t = Vec::new();
        let mut found_k = Vec::new();
        fn walk(v: &Value, t: &mut Vec<String>, k: &mut Vec<String>) {
            match v {
                Value::Object(m) => {
                    for (key, x) in m {
                        if key == "player_token" {
                            if let Some(s) = x.as_str() {
                                t.push(s.to_string());
                            }
                        }
                        if key == "ticket" {
                            if let Some(s) = x.as_str() {
                                k.push(s.to_string());
                            }
                        }
                        walk(x, t, k);
                    }
                }
                Value::Array(a) => a.iter().for_each(|x| walk(x, t, k)),
                _ => {}
            }
        }
        walk(&v, &mut found_t, &mut found_k);
        for t in found_t {
            let n = self.toks.len() + 1;
            self.toks.entry(t).or_insert_with(|| format!("$T{}", n));
        }
        for k in found_k {
            let n = self.tickets.len() + 1;
            self.tickets.entry(k).or_insert_with(|| format!("$K{}", n));
        }
        let mut s = line.to_string();
        for (real, ph) in self.toks.iter().chain(self.tickets.iter()) {
            s = s.replace(real.as_str(), ph);
        }
        s
    }
    fn req(&mut self, line: &str) {
        let mut real = line.to_string();
        for (t, ph) in self.toks.iter() {
            real = real.replace(&format!("\"{}\"", ph), &format!("\"{}\"", t));
        }
        let req: ClientRequest = serde_json::from_str(&real).unwrap_or_else(|e| panic!("{}: {}", real, e));
        // as handle_conn: the V3-HOSTMIG fields only when on; the v3.1 LCAP ones always (the lobby checks its flag)
        let mut ext = request_ext(&real);
        if !self.l.cfg.hostmig {
            ext.caps = None;
            ext.rehome_of = None;
        }
        let ip: IpAddr = "192.168.1.20".parse().unwrap();
        let seat = blt2_net::lobby::voice_seat(&req);
        let r = self.l.handle_ext(req, ext, ip);
        // as process_request: the seat's own voice key (SEC-3)
        let mut x = self.l.extend(r);
        self.l.extend_voice(&mut x, seat);
        let out = serde_json::to_string(&x).unwrap();
        let resp = self.normalize(&out);
        let relay = self.barrier();
        self.steps.push(json!({"req": line, "peer": "192.168.1.20", "resp": resp, "relay": relay}));
    }
    fn event(&mut self, ev: RelayEvent, j: Value) {
        self.l.on_relay_event(&ev);
        let relay = self.barrier();
        self.steps.push(json!({"relay_event": j, "relay": relay}));
    }
    fn heartbeat(&mut self, mono_ms: u64, wall_ms: u64) {
        let moved = self.l.heartbeat_at(self.t0 + Duration::from_millis(mono_ms), self.w0 + Duration::from_millis(wall_ms));
        let relay = self.barrier();
        self.steps.push(json!({"heartbeat": {"mono_ms": mono_ms, "wall_ms": wall_ms}, "moved": moved, "relay": relay}));
    }
    fn done(self, name: &str, what: &str, cfg: Value) -> Value {
        json!({"name": name, "what": what, "config": cfg, "steps": self.steps})
    }
}

const CAPS_DESK: &str = r#""caps":{"parent":true,"lan_server":true,"lan_port":26790,"hostmig":true}"#;
const CAPS_SWITCH: &str = r#""caps":{"parent":false,"lan_server":false,"hostmig":true}"#;

fn create(name: &str, caps: &str, rehome: Option<&str>) -> String {
    let mut extra = String::new();
    if !caps.is_empty() {
        extra.push(',');
        extra.push_str(caps);
    }
    if let Some(r) = rehome {
        extra.push_str(&format!(",\"rehome_of\":\"{}\"", r));
    }
    format!(r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3","net_proto":2{}}}}}"#, name, extra)
}

fn join(room: &str, name: &str, caps: &str) -> String {
    let extra = if caps.is_empty() { String::new() } else { format!(",{}", caps) };
    format!(r#"{{"JoinRoom":{{"room_id":"{}","player_name":"{}","client_ip_override":null,"client_build":"v3","net_proto":2{}}}}}"#, room, name, extra)
}

fn poll(room: &str, slot: u8, tok: &str) -> String {
    format!(r#"{{"PollRoom":{{"room_id":"{}","slot":{},"player_token":"{}"}}}}"#, room, slot, tok)
}

fn start(room: &str, slot: u8, tok: &str) -> String {
    format!(r#"{{"StartGame":{{"room_id":"{}","slot":{},"player_token":"{}"}}}}"#, room, slot, tok)
}

fn leave(room: &str, slot: u8, tok: &str) -> String {
    format!(r#"{{"LeaveRoom":{{"room_id":"{}","slot":{},"player_token":"{}"}}}}"#, room, slot, tok)
}

/// The LAN script: a v3 room (caps, rehome_of, a Switch, a legacy desktop,
/// a desktop with a local second player), the match with HostStatue,
/// ParentLost, the owner leaving in the match, RoomEmpty and the next
/// match; a capless room next to it; then the server's suspension.
fn lan_script(hostmig: bool) -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = hostmig;
    cfg.party = true;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    r.req(&create("Ali", CAPS_DESK, Some("ODA-007@192.168.1.9:26790")));
    r.req(&join(a, "Swi", CAPS_SWITCH));
    r.req(&join(a, "Leg", ""));
    r.req(&join(a, "Des", CAPS_DESK));
    r.req(&format!(
        r#"{{"SetLocalPlayers":{{"room_id":"{}","slot":3,"player_token":"$T4","players":[{{"name":"Ikinci","game_name":"Ikinci","color":5}}]}}}}"#,
        a
    ));
    r.req(&create("Bob", "", None));
    r.req(&join("ODA-002", "Cem", CAPS_DESK));
    r.req("\"ListRooms\"");
    r.req(&format!(r#"{{"SetReady":{{"room_id":"{}","slot":1,"ready":true,"player_token":"$T2"}}}}"#, a));
    r.req(&start(a, 1, "$T2"));
    r.req(&start(a, 0, "$T1"));
    for s in [0u8, 1, 2, 3] {
        r.event(RelayEvent::MemberState { room: 7, slot: s, state: "connected", rtt_ms: 10 + s as u32 }, json!({"MemberState": {"room": 7, "slot": s, "state": "connected", "rtt_ms": 10 + s as u32}}));
    }
    r.req(&poll(a, 2, "$T3"));
    r.event(RelayEvent::MemberState { room: 7, slot: 0, state: "gone", rtt_ms: 0 }, json!({"MemberState": {"room": 7, "slot": 0, "state": "gone", "rtt_ms": 0}}));
    r.event(RelayEvent::HostStatue { room: 7, slot: 0 }, json!({"HostStatue": {"room": 7, "slot": 0}}));
    r.req(&poll(a, 1, "$T2"));
    r.req(&poll(a, 3, "$T4"));
    r.req(&leave(a, 2, "$T3"));
    r.req(&poll(a, 0, "$T1"));
    r.event(RelayEvent::ParentLost { room: 7, slot: 0 }, json!({"ParentLost": {"room": 7, "slot": 0}}));
    r.req(&poll(a, 3, "$T4"));
    r.event(RelayEvent::RoomEmpty(7), json!({"RoomEmpty": 7}));
    r.req(&poll(a, 1, "$T2"));
    r.req(&start(a, 3, "$T4"));
    r.req(&start(a, 1, "$T2"));
    r.req(&poll(a, 3, "$T4"));
    r.req(&start("ODA-002", 0, "$T5"));
    r.event(RelayEvent::HostStatue { room: 9, slot: 0 }, json!({"HostStatue": {"room": 9, "slot": 0}}));
    r.req(&poll("ODA-002", 1, "$T6"));
    r.req("\"ListRooms\"");
    r.heartbeat(0, 0);
    r.heartbeat(1000, 1000);
    r.heartbeat(1020, 7000);
    r.req(&poll(a, 1, "$T2"));
    r.req(&join(a, "Yeni", CAPS_DESK));
    r.req(&poll("ODA-002", 0, "$T5"));
    r.req("\"ListRooms\"");
    let name = if hostmig { "lan_hostmig" } else { "lan_hostmig_off" };
    let what = if hostmig {
        "a v3 room (caps, rehome_of, Switch skipped, virtual player never elected) and a capless room on one LAN server with host migration on"
    } else {
        "the same script with host migration off: every room answers as before stage 2"
    };
    r.done(name, what, json!({"mode": "lan", "hostmig": hostmig, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000}))
}

/// v3.1 LCAP + B10 (lobby_lcap.rs): rooms created with and without
/// `l_max` (one above the stepper), the room list, the apps' pings and the
/// live recommendation, SetRoomOptions (refused for a joiner, a room without
/// a pick and during the match; taken from the owner), StartGame's
/// SetRoomLMax (also 83 ms for the room without a pick), the relay's
/// MatchLcap summary with the names and the session round trips, a leave
/// that forgets the seat; with `lcap` off the same requests answer as before.
fn lcap_script(on: bool) -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.lcap = on;
    cfg.l_max_bound = 9;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let create_l = |name: &str, l: &str| {
        format!(
            r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3.1","net_proto":2,"l_max":{}}}}}"#,
            name, l
        )
    };
    let opts = |room: &str, slot: u8, tok: &str, l: u32| {
        format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":{},"player_token":"{}","l_max":{}}}}}"#, room, slot, tok, l)
    };
    let ping = |room: &str, slot: u8, tok: &str, ms: u32| {
        format!(r#"{{"PollRoom":{{"room_id":"{}","slot":{},"player_token":"{}","ping_ms":{}}}}}"#, room, slot, tok, ms)
    };
    r.req(&create_l("Ali", "7"));
    r.req(&create("Bob", "", None));
    r.req(&create_l("Can", "12"));
    r.req(&create_l("Dan", "\"x\""));
    r.req("\"ListRooms\"");
    r.req(&join(a, "Veli", ""));
    r.req(&ping(a, 1, "$T5", 40));
    r.req(&ping(a, 0, "$T1", 12));
    r.req(&ping("ODA-002", 0, "$T2", 30));
    r.req(&opts(a, 1, "$T5", 6));
    r.req(&opts(a, 0, "$T1", 4));
    r.req(&opts("ODA-002", 0, "$T2", 6));
    r.req(&start(a, 0, "$T1"));
    r.req(&opts(a, 0, "$T1", 8));
    let sum = MatchLcap {
        secs: 300,
        slow_pct: 23,
        l_used: 4,
        l_max: 4,
        wanted_l: 9,
        cause: "link".into(),
        slots: vec![1],
        names: Vec::new(),
        rec_l: 4,
        late_fill: false,
    };
    let rtt = vec![
        blt2_net::lcap::SlotRtt { slot: 0, p50_ms: 20, q_ms: 30, hist_s: 320, match_s: 300 },
        blt2_net::lcap::SlotRtt { slot: 1, p50_ms: 45, q_ms: 132, hist_s: 320, match_s: 300 },
    ];
    let rtt_j: Vec<Value> =
        rtt.iter().map(|x| json!({"slot": x.slot, "p50_ms": x.p50_ms, "q_ms": x.q_ms, "hist_s": x.hist_s, "match_s": x.match_s})).collect();
    r.event(
        RelayEvent::MatchLcap { room: 7, sum: sum.clone(), rtt: rtt.clone() },
        json!({"MatchLcap": {"room": 7, "sum": serde_json::to_value(&sum).unwrap(), "rtt": rtt_j}}),
    );
    r.event(RelayEvent::RoomEmpty(7), json!({"RoomEmpty": 7}));
    r.req(&poll(a, 0, "$T1"));
    r.req(&start("ODA-002", 0, "$T2"));
    r.req(&start("ODA-003", 0, "$T3"));
    r.req(&leave(a, 1, "$T5"));
    r.req(&ping(a, 0, "$T1", 15));
    r.req("\"ListRooms\"");
    let (name, what) = if on {
        ("lcap", "v3.1 LCAP + B10: the room's key-delay ceiling, SetRoomOptions, SetRoomLMax, the live recommendation and the match summary")
    } else {
        ("lcap_off", "the same requests with --lcap off: l_max and ping_ms ignored, SetRoomOptions refused")
    };
    r.done(
        name,
        what,
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "lcap": on, "l_max_bound": 9}),
    )
}

/// 3.6 C-PAY-ODA (lobby_lcap.rs): the room's "Yetişme payı": CreateRoom `cush` (4, CUSH_PLAYER, 3 = no choice, a string = absent,
/// and a room without `l_max`), the joiner's state, SetRoomOptions `cush` (refused for a joiner, taken from the owner: a number,
/// CUSH_PLAYER, a value outside the choices = unchanged, the ceiling alone = cush unchanged), refused during the match.
fn cush_script() -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.l_max_bound = 9;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let create_c = |name: &str, l: Option<&str>, c: &str| {
        let lm = l.map_or(String::new(), |l| format!(r#","l_max":{}"#, l));
        format!(
            r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3.6","net_proto":2{},"cush":{}}}}}"#,
            name, lm, c
        )
    };
    let opts = |slot: u8, tok: &str, l: Option<u32>, c: &str| {
        let lm = l.map_or(String::new(), |l| format!(r#","l_max":{}"#, l));
        format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":{},"player_token":"{}"{},"cush":{}}}}}"#, a, slot, tok, lm, c)
    };
    r.req(&create_c("Ali", Some("5"), "4"));
    r.req(&create_c("Bob", Some("5"), "255"));
    r.req(&create_c("Can", Some("5"), "3"));
    r.req(&create_c("Dan", Some("5"), "\"4\""));
    r.req(&create_c("Ece", None, "4"));
    r.req(&join(a, "Veli", ""));
    r.req(&opts(1, "$T6", None, "0"));
    r.req(&opts(0, "$T1", None, "0"));
    r.req(&opts(0, "$T1", None, "7"));
    r.req(&opts(0, "$T1", Some(3), "2"));
    r.req(&format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":0,"player_token":"$T1","l_max":6}}}}"#, a));
    r.req(&opts(0, "$T1", None, "255"));
    r.req(&opts(0, "$T1", None, "1"));
    r.req(&poll(a, 1, "$T6"));
    r.req(&start(a, 0, "$T1"));
    r.req(&opts(0, "$T1", None, "4"));
    r.req(&poll(a, 1, "$T6"));
    r.done(
        "cush",
        "3.6 C-PAY-ODA: the room's Yetisme payi (CreateRoom / SetRoomOptions cush, RoomLcap.cush)",
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "lcap": true, "l_max_bound": 9}),
    )
}

/// 3.6 TURBO-BOMBA (lobby_lcap.rs): the room's turbo bomb key: CreateRoom `turbo` (2, 0 = off, 9 = no choice, a string = absent,
/// a room without `l_max`, next to `cush`), the joiner's state, SetRoomOptions `turbo` (refused for a joiner, taken from the owner:
/// on, off, a value outside the choices = unchanged, the ceiling alone = turbo unchanged), refused during the match.
fn turbo_script() -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.l_max_bound = 9;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let create_t = |name: &str, l: Option<&str>, extra: &str| {
        let lm = l.map_or(String::new(), |l| format!(r#","l_max":{}"#, l));
        format!(
            r#"{{"CreateRoom":{{"room_name":"Oda","player_name":"{}","client_ip_override":null,"client_build":"v3.6","net_proto":2{}{}}}}}"#,
            name, lm, extra
        )
    };
    let opts = |slot: u8, tok: &str, l: Option<u32>, t: &str| {
        let lm = l.map_or(String::new(), |l| format!(r#","l_max":{}"#, l));
        format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":{},"player_token":"{}"{},"turbo":{}}}}}"#, a, slot, tok, lm, t)
    };
    r.req(&create_t("Ali", Some("5"), r#","turbo":2"#));
    r.req(&create_t("Bob", Some("5"), r#","turbo":0"#));
    r.req(&create_t("Can", Some("5"), r#","turbo":9"#));
    r.req(&create_t("Dan", Some("5"), r#","turbo":"2""#));
    r.req(&create_t("Ece", None, r#","turbo":2"#));
    r.req(&create_t("Fil", Some("5"), r#","cush":4,"turbo":1"#));
    r.req(&join(a, "Veli", ""));
    r.req(&opts(1, "$T7", None, "0"));
    r.req(&opts(0, "$T1", None, "0"));
    r.req(&opts(0, "$T1", None, "5"));
    r.req(&opts(0, "$T1", Some(3), "3"));
    r.req(&format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":0,"player_token":"$T1","l_max":6}}}}"#, a));
    r.req(&format!(r#"{{"SetRoomOptions":{{"room_id":"{}","slot":0,"player_token":"$T1","cush":2,"turbo":4}}}}"#, a));
    r.req(&poll(a, 1, "$T7"));
    r.req(&start(a, 0, "$T1"));
    r.req(&opts(0, "$T1", None, "0"));
    r.req(&poll(a, 1, "$T7"));
    r.done(
        "turbo",
        "3.6 TURBO-BOMBA: the room's turbo bomb key (CreateRoom / SetRoomOptions turbo, RoomLcap.turbo)",
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "lcap": true, "l_max_bound": 9}),
    )
}

/// v3.1 B13 Oluler Bahsi (lobby_bets.rs): SetBet refused before a match, the empty `bets` list as the capability,
/// picks from two players (the last pick of a round wins, a second round next to the first, a third drops the oldest,
/// a withdrawal), refusals (a pick outside 0..7, points outside 1..8, no round key, a wrong token), a leaving
/// player's picks going with it, the relay's RoomEmpty clearing the list; with `bets` off the same requests are refused
/// and no response carries the field.
fn bets_script(on: bool) -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.bets = on;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let bet = |slot: u8, tok: &str, body: &str| format!(r#"{{"SetBet":{{"room_id":"{}","slot":{},"player_token":"{}"{}}}}}"#, a, slot, tok, body);
    r.req(&create("Ali", "", None));
    r.req(&join(a, "Veli", ""));
    r.req(&join(a, "Ayse", ""));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":5,"rnd":256"#));
    r.req(&start(a, 0, "$T1"));
    r.req(&poll(a, 2, "$T3"));
    r.req(&bet(1, "$T2", r#","pick":3,"pts":5,"rnd":256"#));
    r.req(&bet(2, "$T3", r#","pick":3,"pts":4,"rnd":256"#));
    r.req(&poll(a, 0, "$T1"));
    r.req(&bet(1, "$T2", r#","pick":5,"pts":3,"rnd":256"#));
    r.req(&bet(1, "$T2", r#","pick":0,"pts":6,"rnd":257"#));
    r.req(&bet(1, "$T2", r#","pick":7,"pts":8,"rnd":258"#));
    r.req(&bet(1, "$T2", r#","rnd":257"#));
    r.req(&bet(1, "$T2", r#","pick":8,"pts":3,"rnd":259"#));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":0,"rnd":259"#));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":9,"rnd":259"#));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":3"#));
    r.req(&bet(1, "$T3", r#","pick":2,"pts":3,"rnd":259"#));
    r.req(&poll(a, 1, "$T2"));
    r.req(&leave(a, 1, "$T2"));
    r.req(&poll(a, 0, "$T1"));
    r.event(RelayEvent::RoomEmpty(7), json!({"RoomEmpty": 7}));
    r.req(&poll(a, 0, "$T1"));
    r.req(&start(a, 0, "$T1"));
    r.req(&poll(a, 2, "$T3"));
    let (name, what) = if on {
        ("bets", "v3.1 B13 Oluler Bahsi: SetBet, the empty list as the capability, last pick wins, two rounds per slot, withdrawal, refusals, clear at the match end")
    } else {
        ("bets_off", "the same requests with bets off: SetBet refused, no `bets` field anywhere")
    };
    r.done(
        name,
        what,
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "bets": on}),
    )
}

/// v3.1 BAHIS2 (lobby_bets.rs, slot_op_as): a V22 party guest (a virtual seat) bets for its own seat with the OWNER's
/// token; another device's token and the host's token are refused; the guest's picks are listed with everybody's, a
/// withdrawal and a replacement touch only that seat, and the owner's leave takes the guests' picks with it. New lines only
/// (the `bets` and `bets_off` transcripts above are unchanged).
fn bets_party_script() -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.bets = true;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let bet = |slot: u8, tok: &str, body: &str| format!(r#"{{"SetBet":{{"room_id":"{}","slot":{},"player_token":"{}"{}}}}}"#, a, slot, tok, body);
    r.req(&create("Ali", "", None));
    r.req(&join(a, "Veli", ""));
    r.req(&join(a, "Ayse", ""));
    r.req(&format!(
        r#"{{"SetLocalPlayers":{{"room_id":"{}","slot":1,"player_token":"$T2","players":[{{"name":"Konuk","game_name":"Konuk","color":5}},{{"name":"Misafir","game_name":"Misafir","color":6}}]}}}}"#,
        a
    ));
    r.req(&bet(3, "$T2", r#","pick":0,"pts":5,"rnd":256"#));
    r.req(&start(a, 0, "$T1"));
    r.req(&bet(3, "$T2", r#","pick":0,"pts":5,"rnd":256"#));
    r.req(&bet(4, "$T2", r#","pick":2,"pts":4,"rnd":256"#));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":4,"rnd":256"#));
    r.req(&poll(a, 0, "$T1"));
    r.req(&bet(3, "$T2", r#","pick":1,"pts":3,"rnd":256"#));
    r.req(&bet(4, "$T2", r#","rnd":256"#));
    r.req(&bet(3, "$T3", r#","pick":1,"pts":3,"rnd":257"#));
    r.req(&bet(3, "$T1", r#","pick":1,"pts":3,"rnd":257"#));
    r.req(&bet(2, "$T2", r#","pick":1,"pts":3,"rnd":257"#));
    r.req(&bet(3, "$T2", r#","pick":8,"pts":3,"rnd":257"#));
    r.req(&poll(a, 2, "$T3"));
    r.req(&leave(a, 1, "$T2"));
    r.req(&poll(a, 0, "$T1"));
    r.done(
        "bets_party",
        "v3.1 BAHIS2: a party guest bets for its own seat with the owner's token; other tokens refused; the owner's leave takes the guests' picks",
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "bets": true}),
    )
}

/// v3.1 BAHIS2 (ruling 115a): `SetBet.alive`; a pick whose seat died is lost (new pick and withdrawal refused, the pick stays
/// listed), the next round is open. New lines only.
fn bets_out_script() -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.bets = true;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let bet = |slot: u8, tok: &str, body: &str| format!(r#"{{"SetBet":{{"room_id":"{}","slot":{},"player_token":"{}"{}}}}}"#, a, slot, tok, body);
    r.req(&create("Ali", "", None));
    r.req(&join(a, "Veli", ""));
    r.req(&start(a, 0, "$T1"));
    r.req(&bet(1, "$T2", r#","pick":3,"pts":4,"rnd":256,"alive":60"#));
    r.req(&bet(1, "$T2", r#","pick":4,"pts":3,"rnd":256,"alive":28"#));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":2,"rnd":256,"alive":12"#));
    r.req(&bet(1, "$T2", r#","rnd":256,"alive":12"#));
    r.req(&poll(a, 0, "$T1"));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":2,"rnd":257,"alive":12"#));
    r.done(
        "bets_out",
        "v3.1 BAHIS2: SetBet.alive; a pick whose seat died is lost for the round (refused), the next round is open",
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "bets": true}),
    )
}

/// 3.6 D-KAHIN (O-035): `SetBet.at`; a 3.6 request meets the lock (a pick made at 3 or fewer alive, or a sender who sees 3 or
/// fewer alive: no change, no withdrawal; the same pick again a no-op), a first pick at 3 alive is taken; `at` is listed with
/// the pick; a request without `at` is judged as before. New lines only.
fn bets_lock_script() -> Value {
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".into());
    cfg.hostmig = false;
    cfg.party = true;
    cfg.bets = true;
    let mut r = Run::new(cfg);
    let a = "ODA-001";
    let bet = |slot: u8, tok: &str, body: &str| format!(r#"{{"SetBet":{{"room_id":"{}","slot":{},"player_token":"{}"{}}}}}"#, a, slot, tok, body);
    r.req(&create("Ali", "", None));
    r.req(&join(a, "Veli", ""));
    r.req(&join(a, "Ayse", ""));
    r.req(&start(a, 0, "$T1"));
    r.req(&bet(1, "$T2", r#","pick":3,"pts":6,"rnd":256,"alive":252,"at":40"#));
    r.req(&bet(1, "$T2", r#","pick":4,"pts":5,"rnd":256,"alive":248,"at":90"#));
    r.req(&bet(1, "$T2", r#","pick":6,"pts":3,"rnd":256,"alive":112,"at":200"#));
    r.req(&bet(1, "$T2", r#","rnd":256,"alive":112,"at":201"#));
    r.req(&bet(1, "$T2", r#","pick":4,"pts":5,"rnd":256,"alive":112,"at":202"#));
    r.req(&bet(2, "$T3", r#","pick":6,"pts":3,"rnd":256,"alive":112,"at":250"#));
    r.req(&bet(2, "$T3", r#","pick":4,"pts":4,"rnd":256,"alive":120,"at":260"#));
    r.req(&bet(2, "$T3", r#","pick":5,"pts":3,"rnd":256,"alive":112"#));
    r.req(&poll(a, 0, "$T1"));
    r.req(&bet(1, "$T2", r#","pick":2,"pts":8,"rnd":257,"alive":255,"at":3"#));
    r.req(&poll(a, 2, "$T3"));
    r.done(
        "bets_lock",
        "3.6 D-KAHIN: SetBet.at; the lock at 3 alive (no change, no withdrawal, the same pick a no-op), a first pick at 3 taken, a request without at as before",
        json!({"mode": "lan", "hostmig": false, "party": true, "local_ip": "192.168.1.5", "host_absent_secs": 6, "suspend_us": 5_000_000, "bets": true}),
    )
}

fn lobby_transcripts() -> Value {
    json!({
        "format": FORMAT,
        "doc": "tests/golden/lansrv/README.md",
        "transcripts": [lan_script(true), lan_script(false), lcap_script(true), lcap_script(false), cush_script(), turbo_script(), bets_script(true), bets_script(false), bets_party_script(), bets_out_script(), bets_lock_script()],
    })
}

#[test]
fn golden_lobby_transcripts() {
    check_or_write("lobby_transcripts.json", &lobby_transcripts());
}
