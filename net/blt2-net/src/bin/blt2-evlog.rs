//! blt2-evlog: read the v2.1 per-room event log of `blt2-server`
//! (`blt2-2.0/docs/SERVER_EVLOG.md`).
//!
//! ```text
//! blt2-evlog [FILE...] [--rooms | --ticks | --members | --room ODA-007 [--run ID]] [--kind a,b]
//!            [--since UNIX_MS] [--until UNIX_MS] [--json]
//! ```
//! Input: the files in order; a FILE whose rotated set exists (FILE.1,
//! FILE.2, ...) is read as that set, oldest first. Without files (or with
//! `-`) stdin is read, e.g. `journalctl -u <unit> -o cat | blt2-evlog
//! --rooms`. Lines that are not event log records (`[relay] ...`,
//! `[blt2-server] ...`) are skipped.
//!
//! Output: without `--rooms` a UTC timeline of the selected records (all
//! rooms, or one with `--room`); `--rooms` one line per run and room
//! (created, matches, players, max L, drops, statues, halts, rejects, and
//! the U3I-7 tick ratio: the lowest and p10 window over the room's
//! matches, L changes inside matches); `--ticks` one line per match
//! (DataSharing session) with its tick-ratio summary (U3I-7, PLAN §8.1
//! ruling 53: windows, min / p10 / mean, windows below 0.95, L from the
//! open to the close, changes, rounds and what the round mode would have
//! done), from its `tick_match` record or, when that is missing (a server
//! that did not close the match), from its `tick_ratio` lines. `--json`
//! prints the selected records (or the room / match summaries) as JSON
//! lines instead.
//!
//! `--members` (SLOWLOG, 3.1): per match (DataSharing session) a per-player
//! table from the `tick_member` records (RTT p50 / p95 / max, how often the
//! player's input arrived last and the summed and longest wait it caused,
//! waits above 1 and 3 frames, duplicate / early inputs, stalls), the
//! "who did the room wait for" ranking (share of the summed waits), and
//! every window whose room speed (`ratio`, the tick ratio without pauses)
//! was below 0.95 with the player blamed most in it. Names come from the
//! room's `join` records. `--json` prints one object per match.
//!
//! CILA2 (rows v2 of a 3.1 relay): `--members` also shows each player's
//! uplink datagrams received / lost and the loss, and the waits above 200 ms
//! (`w>200ms`); a window with such a wait is listed even when its `ratio`
//! (which skips gaps that long) is not below 0.95 ("LONG window").
//! `--ticks` names the player with the highest uplink loss of the match.
//! Rows of an older relay (v1) show `-` there.

use std::collections::{BTreeMap, BTreeSet};
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};

use serde::de::{Deserialize, Deserializer, MapAccess, Visitor};
use serde_json::Value;

/// A JSON object with its keys in document order.
struct Ordered(Vec<(String, Value)>);

impl<'de> Deserialize<'de> for Ordered {
    fn deserialize<D: Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
        struct V;
        impl<'de> Visitor<'de> for V {
            type Value = Ordered;
            fn expecting(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
                f.write_str("a JSON object")
            }
            fn visit_map<A: MapAccess<'de>>(self, mut m: A) -> Result<Ordered, A::Error> {
                let mut v = Vec::new();
                while let Some((k, x)) = m.next_entry::<String, Value>()? {
                    v.push((k, x));
                }
                Ok(Ordered(v))
            }
        }
        d.deserialize_map(V)
    }
}

/// One event log record.
struct Rec {
    t: u64,
    run: String,
    room: Option<String>,
    rr: Option<u64>,
    ev: String,
    /// keys after the leading ones, in order
    f: Vec<(String, Value)>,
    line: String,
}

impl Rec {
    fn get(&self, k: &str) -> Option<&Value> {
        self.f.iter().find(|(x, _)| x == k).map(|(_, v)| v)
    }
    fn str(&self, k: &str) -> Option<&str> {
        self.get(k).and_then(|v| v.as_str())
    }
}

fn parse(line: &str) -> Option<Rec> {
    let line = line.trim();
    if !line.starts_with('{') {
        return None;
    }
    let Ordered(kv) = serde_json::from_str(line).ok()?;
    let mut t = None;
    let mut v = None;
    let mut run = String::new();
    let mut room = None;
    let mut rr = None;
    let mut ev = None;
    let mut f = Vec::new();
    for (k, x) in kv {
        match k.as_str() {
            "v" => v = x.as_u64(),
            "t" => t = x.as_u64(),
            "run" => run = x.as_str().unwrap_or("").to_string(),
            "room" => room = x.as_str().map(|s| s.to_string()),
            "rr" => rr = x.as_u64(),
            "ev" => ev = x.as_str().map(|s| s.to_string()),
            _ => f.push((k, x)),
        }
    }
    if v != Some(1) {
        return None;
    }
    Some(Rec {
        t: t?,
        run,
        room,
        rr,
        ev: ev?,
        f,
        line: line.to_string(),
    })
}

/// FILE, or its rotated set oldest first (FILE.N .. FILE.1, FILE).
fn expand(p: &Path) -> Vec<PathBuf> {
    let mut v = Vec::new();
    for i in (1..=64).rev() {
        let mut q = p.as_os_str().to_owned();
        q.push(format!(".{}", i));
        let q = PathBuf::from(q);
        if q.exists() {
            v.push(q);
        }
    }
    v.push(p.to_path_buf());
    v
}

fn read_lines<R: Read>(r: R, out: &mut Vec<Rec>) {
    for line in BufReader::new(r).lines() {
        let Ok(line) = line else {
            continue; // invalid UTF-8 (not ours)
        };
        if let Some(rec) = parse(&line) {
            out.push(rec);
        }
    }
}

/// Days since 1970-01-01 -> (year, month, day) (proleptic Gregorian).
fn civil(days: i64) -> (i64, u32, u32) {
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    let y = yoe as i64 + era * 400 + if m <= 2 { 1 } else { 0 };
    (y, m, d)
}

/// `2026-10-20 18:49:03.123Z`
fn utc(ms: u64) -> String {
    let s = ms / 1000;
    let (y, mo, d) = civil((s / 86_400) as i64);
    let r = s % 86_400;
    format!("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03}Z", y, mo, d, r / 3600, r / 60 % 60, r % 60, ms % 1000)
}

fn show(v: &Value) -> String {
    match v {
        Value::String(s) if !s.is_empty() && !s.contains(|c: char| c.is_whitespace() || c == '"' || c == '=') => s.clone(),
        _ => v.to_string(),
    }
}

fn timeline_line(r: &Rec) -> String {
    let fields: Vec<String> = r.f.iter().map(|(k, v)| format!("{}={}", k, show(v))).collect();
    format!(
        "{}  {:<8} {:<6} {:<13} {}",
        utc(r.t),
        r.room.as_deref().unwrap_or("-"),
        r.rr.map_or("-".to_string(), |x| format!("rr{}", x)),
        r.ev,
        fields.join(" ")
    )
}

#[derive(Default, serde::Serialize)]
struct RoomSum {
    run: String,
    room: String,
    created: Option<u64>,
    first: u64,
    last: u64,
    matches: u64,
    players: usize,
    max_l: Option<u64>,
    drops: u64,
    statues: u64,
    halts: u64,
    rejects: u64,
    /// U3I-7: L changes inside matches; the lowest and p10 judged window
    l_changes: u64,
    tick_min: Option<f64>,
    tick_p10: Option<f64>,
    #[serde(skip)]
    slots: BTreeSet<u64>,
    #[serde(skip)]
    ratios: Vec<f64>,
}

fn rooms(recs: &[Rec]) -> Vec<RoomSum> {
    let mut m: BTreeMap<(String, String), RoomSum> = BTreeMap::new();
    for r in recs {
        let Some(room) = r.room.as_ref() else {
            continue;
        };
        let s = m.entry((r.run.clone(), room.clone())).or_insert_with(|| RoomSum {
            run: r.run.clone(),
            room: room.clone(),
            first: r.t,
            ..Default::default()
        });
        s.first = s.first.min(r.t);
        s.last = s.last.max(r.t);
        let slot = r.get("slot").and_then(|v| v.as_u64());
        match r.ev.as_str() {
            "room_create" => {
                s.created = Some(r.t);
                s.slots.extend(slot);
            }
            "join" => s.slots.extend(slot),
            "start" => {
                if let Some(Value::Array(ms)) = r.get("members") {
                    s.slots.extend(ms.iter().filter_map(|x| x["slot"].as_u64()));
                }
            }
            "ds_open" => {
                s.matches += 1;
                if let Some(l) = r.get("l").and_then(|v| v.as_u64()) {
                    s.max_l = Some(s.max_l.map_or(l, |x| x.max(l)));
                }
            }
            // U3I-7: L changed inside a running match
            "l_change" => {
                s.l_changes += 1;
                if let Some(l) = r.get("to").and_then(|v| v.as_u64()) {
                    s.max_l = Some(s.max_l.map_or(l, |x| x.max(l)));
                }
            }
            // U3I-7: a judged tick-ratio window
            "tick_ratio" => {
                if let Some(x) = judged_ratio(r) {
                    s.ratios.push(x);
                }
            }
            "drop" => {
                if !matches!(r.str("why"), Some("left") | Some("replaced") | Some("room_closed")) {
                    s.drops += 1;
                }
            }
            "k1_statue" => s.statues += 1,
            "ds_halt" => s.halts += 1,
            "reject" => s.rejects += 1,
            "room_close" => {
                if let Some(Value::Object(o)) = r.get("rejects") {
                    s.rejects += o.values().filter_map(|v| v.as_u64()).sum::<u64>();
                }
            }
            _ => {}
        }
        s.players = s.slots.len();
    }
    for s in m.values_mut() {
        let (min, p10, _) = stats(&mut s.ratios);
        s.tick_min = min;
        s.tick_p10 = p10;
    }
    let mut v: Vec<RoomSum> = m.into_values().collect();
    v.sort_by_key(|s| (s.created.unwrap_or(s.first), s.run.clone(), s.room.clone()));
    v
}

/// U3I-7: a `tick_ratio` line's ratio when the window is judged (at least
/// 6 s counted, as the relay's summary).
fn judged_ratio(r: &Rec) -> Option<f64> {
    let x = r.get("ratio").and_then(|v| v.as_f64())?;
    (r.get("act").and_then(|v| v.as_f64()).unwrap_or(0.0) >= 6.0).then_some(x)
}

fn r3(x: f64) -> f64 {
    (x * 1000.0).round() / 1000.0
}

/// (min, p10, mean) of `v` (sorted in place), as the relay computes them.
fn stats(v: &mut [f64]) -> (Option<f64>, Option<f64>, Option<f64>) {
    if v.is_empty() {
        return (None, None, None);
    }
    v.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let p10 = v[((v.len() - 1) as f64 * 0.1).floor() as usize];
    let mean = v.iter().sum::<f64>() / v.len() as f64;
    (Some(r3(v[0])), Some(r3(p10)), Some(r3(mean)))
}

/// U3I-7: one match (DataSharing session) of `--ticks`.
#[derive(Default, serde::Serialize)]
struct MatchSum {
    run: String,
    room: String,
    rr: Option<u64>,
    ds: u64,
    start: u64,
    secs: Option<u64>,
    /// from the relay's `tick_match` (true) or rebuilt from the windows
    summary: bool,
    windows: u64,
    judged: u64,
    min: Option<f64>,
    p10: Option<f64>,
    mean: Option<f64>,
    below95: u64,
    l_open: Option<u64>,
    l_min: Option<u64>,
    l_max: Option<u64>,
    l_last: Option<u64>,
    raises: u64,
    lowers: u64,
    rounds: u64,
    would_up: u64,
    would_down: u64,
    /// CILA2 SLOWLOG-LOSS: the member with the highest uplink loss over the
    /// match (from `tick_member` rows v2; none without them), percent
    uplink_loss_max: Option<f64>,
    uplink_loss_slot: Option<u64>,
    #[serde(skip)]
    ratios: Vec<f64>,
    /// slot -> (received, lost) from the `tick_member` rows
    #[serde(skip)]
    uplink: BTreeMap<u64, (u64, u64)>,
}

fn ticks(recs: &[Rec]) -> Vec<MatchSum> {
    let mut m: BTreeMap<(String, String, Option<u64>, u64), MatchSum> = BTreeMap::new();
    let u = |r: &Rec, k: &str| r.get(k).and_then(|v| v.as_u64());
    for r in recs {
        let (Some(room), Some(ds)) = (r.room.as_ref(), u(r, "ds")) else {
            continue;
        };
        if !matches!(r.ev.as_str(), "ds_open" | "tick_ratio" | "tick_round" | "tick_match" | "l_change" | "tick_member") {
            continue;
        }
        let s = m.entry((r.run.clone(), room.clone(), r.rr, ds)).or_insert_with(|| MatchSum {
            run: r.run.clone(),
            room: room.clone(),
            rr: r.rr,
            ds,
            start: r.t,
            ..Default::default()
        });
        s.start = s.start.min(r.t);
        let note_l = |s: &mut MatchSum, l: Option<u64>| {
            if let Some(l) = l {
                s.l_min = Some(s.l_min.map_or(l, |x| x.min(l)));
                s.l_max = Some(s.l_max.map_or(l, |x| x.max(l)));
                s.l_last = Some(l);
            }
        };
        match r.ev.as_str() {
            "ds_open" => {
                s.l_open = u(r, "l");
                note_l(s, u(r, "l"));
            }
            "tick_ratio" if !s.summary => {
                s.windows += 1;
                if let Some(x) = judged_ratio(r) {
                    s.ratios.push(x);
                }
                note_l(s, u(r, "l"));
            }
            "tick_round" if !s.summary => {
                s.rounds += 1;
                match r.str("verdict") {
                    Some("up") => s.would_up += 1,
                    Some("down") => s.would_down += 1,
                    _ => {}
                }
            }
            "tick_round" => match r.str("verdict") {
                Some("up") => s.would_up += 1,
                Some("down") => s.would_down += 1,
                _ => {}
            },
            "l_change" if !s.summary => {
                let (from, to) = (u(r, "from").unwrap_or(0), u(r, "to").unwrap_or(0));
                if to > from {
                    s.raises += 1;
                } else {
                    s.lowers += 1;
                }
                note_l(s, Some(to));
            }
            "tick_match" => {
                s.summary = true;
                s.secs = u(r, "secs");
                s.windows = u(r, "windows").unwrap_or(0);
                s.judged = u(r, "judged").unwrap_or(0);
                s.min = r.get("min").and_then(|v| v.as_f64());
                s.p10 = r.get("p10").and_then(|v| v.as_f64());
                s.mean = r.get("mean").and_then(|v| v.as_f64());
                s.below95 = u(r, "below95").unwrap_or(0);
                s.l_open = u(r, "l_open").or(s.l_open);
                s.l_min = u(r, "l_min");
                s.l_max = u(r, "l_max");
                s.l_last = u(r, "l_last");
                s.raises = u(r, "raises").unwrap_or(0);
                s.lowers = u(r, "lowers").unwrap_or(0);
                s.rounds = u(r, "rounds").unwrap_or(0);
            }
            "tick_member" => {
                for c in r.get("m").and_then(|v| v.as_array()).into_iter().flatten() {
                    let c: Vec<u64> = c.as_array().map(|a| a.iter().map(|y| y.as_u64().unwrap_or(0)).collect()).unwrap_or_default();
                    if c.len() > COL_WL {
                        let e = s.uplink.entry(c[COL_SLOT]).or_default();
                        e.0 += c[COL_RX];
                        e.1 += c[COL_LOST];
                    }
                }
            }
            _ => {}
        }
    }
    let mut v: Vec<MatchSum> = m.into_values().collect();
    for s in v.iter_mut().filter(|s| !s.summary) {
        s.judged = s.ratios.len() as u64;
        s.below95 = s.ratios.iter().filter(|x| **x < 0.95).count() as u64;
        let (min, p10, mean) = stats(&mut s.ratios);
        (s.min, s.p10, s.mean) = (min, p10, mean);
    }
    for s in v.iter_mut() {
        // the worst member's uplink loss (a member with fewer than 100 datagrams is too short to judge)
        let worst = s.uplink.iter().filter(|(_, (rx, lost))| rx + lost >= 100).map(|(slot, (rx, lost))| (loss_pct(*rx, *lost), *slot)).fold(
            None,
            |a: Option<(f64, u64)>, x| match a {
                Some(b) if b.0 >= x.0 => Some(b),
                _ => Some(x),
            },
        );
        s.uplink_loss_max = worst.map(|w| w.0);
        s.uplink_loss_slot = worst.map(|w| w.1);
    }
    v.retain(|s| s.windows > 0 || s.summary);
    v.sort_by_key(|s| (s.start, s.run.clone(), s.room.clone()));
    v
}


/// SLOWLOG: a window is flagged below this room speed.
const SLOW_BELOW: f64 = 0.95;

/// Columns of a `tick_member` row (relay `slowlog::MEMBER_COLS`).
const COL_SLOT: usize = 0;
const COL_AID: usize = 1;
const COL_N: usize = 2;
const COL_P50: usize = 3;
const COL_P95: usize = 4;
const COL_MAX: usize = 5;
const COL_LAST: usize = 6;
const COL_WAIT: usize = 7;
const COL_WMAX: usize = 8;
const COL_W1: usize = 9;
const COL_W3: usize = 10;
const COL_DUP: usize = 11;
const COL_OOO: usize = 12;
const COL_STALL: usize = 13;
/// CILA2 rows v2 (`mv` 2): uplink datagrams received and lost, waits above 200 ms
const COL_RX: usize = 14;
const COL_LOST: usize = 15;
const COL_WL: usize = 16;

/// The uplink loss of `lost` of `rx + lost` datagrams, percent (one decimal).
fn loss_pct(rx: u64, lost: u64) -> f64 {
    if rx + lost == 0 {
        0.0
    } else {
        (lost as f64 / (rx + lost) as f64 * 1000.0).round() / 10.0
    }
}

#[derive(Default, serde::Serialize)]
struct MemberRow {
    slot: u64,
    aid: u64,
    name: Option<String>,
    windows: u64,
    rtt_samples: u64,
    /// sample-weighted mean of the windows' p50 / p95 (ms)
    rtt_p50: f64,
    rtt_p95: f64,
    rtt_max: u64,
    last: u64,
    wait_ms: u64,
    wait_max_ms: u64,
    /// share of the match's summed waits, 0..1
    share: f64,
    /// summed wait inside the slow windows (ratio < 0.95) and its share
    slow_wait_ms: u64,
    slow_share: f64,
    w1: u64,
    w3: u64,
    dup: u64,
    ooo: u64,
    stall: u64,
    /// CILA2 (rows v2; absent from v1 rows): uplink datagrams received and
    /// lost, the loss in percent, waits above 200 ms
    rx: Option<u64>,
    lost: Option<u64>,
    loss_pct: Option<f64>,
    wl: Option<u64>,
    #[serde(skip)]
    p50_acc: f64,
    #[serde(skip)]
    p95_acc: f64,
}

#[derive(serde::Serialize)]
struct SlowWin {
    w: u64,
    t0: u64,
    /// null in a window flagged only for its waits above 200 ms
    ratio: Option<f64>,
    /// CILA2 SLOWLOG-LONG: waits above 200 ms in the window (all members)
    long_waits: u64,
    speed: f64,
    l: u64,
    sets: u64,
    /// the member with the largest summed wait in the window
    blamed_slot: Option<u64>,
    blamed_name: Option<String>,
    blamed_wait_ms: u64,
    blamed_share: f64,
    blamed_rtt_p95: u64,
    window_wait_ms: u64,
}

#[derive(serde::Serialize)]
struct MemberMatch {
    run: String,
    room: String,
    rr: Option<u64>,
    ds: u64,
    start: u64,
    windows: u64,
    flagged: u64,
    members: Vec<MemberRow>,
    slow: Vec<SlowWin>,
}

fn members_report(recs: &[Rec]) -> Vec<MemberMatch> {
    let u = |r: &Rec, k: &str| r.get(k).and_then(|v| v.as_u64());
    let mut names: BTreeMap<(String, String), BTreeMap<u64, String>> = BTreeMap::new();
    let mut by: BTreeMap<(String, String, Option<u64>, u64), (MemberMatch, BTreeMap<u64, String>)> = BTreeMap::new();
    for r in recs {
        let Some(room) = r.room.as_ref() else {
            continue;
        };
        match r.ev.as_str() {
            "room_create" | "join" => {
                if let (Some(slot), Some(n)) = (u(r, "slot"), r.str("name")) {
                    names.entry((r.run.clone(), room.clone())).or_default().insert(slot, n.to_string());
                }
            }
            "tick_member" => {
                let Some(ds) = u(r, "ds") else {
                    continue;
                };
                let key = (r.run.clone(), room.clone(), r.rr, ds);
                let nm = names.get(&(r.run.clone(), room.clone())).cloned().unwrap_or_default();
                let (m, nm) = by.entry(key).or_insert_with(|| {
                    (
                        MemberMatch { run: r.run.clone(), room: room.clone(), rr: r.rr, ds, start: r.t, windows: 0, flagged: 0, members: Vec::new(), slow: Vec::new() },
                        nm,
                    )
                });
                m.start = m.start.min(r.t);
                m.windows += 1;
                let rows: Vec<Vec<u64>> = r
                    .get("m")
                    .and_then(|v| v.as_array())
                    .map(|a| a.iter().map(|x| x.as_array().map(|c| c.iter().map(|y| y.as_u64().unwrap_or(0)).collect()).unwrap_or_default()).collect())
                    .unwrap_or_default();
                let mut win_wait = 0u64;
                let mut win_long = 0u64;
                let mut top: Option<(u64, u64, u64)> = None; // slot, wait_ms, p95
                let mut win_waits: Vec<(usize, u64)> = Vec::new();
                for c in rows.iter().filter(|c| c.len() > COL_STALL) {
                    let (slot, aid) = (c[COL_SLOT], c[COL_AID]);
                    let row = match m.members.iter().position(|x| x.slot == slot && x.aid == aid) {
                        Some(i) => &mut m.members[i],
                        None => {
                            m.members.push(MemberRow { slot, aid, name: nm.get(&slot).cloned(), ..Default::default() });
                            m.members.last_mut().unwrap()
                        }
                    };
                    row.windows += 1;
                    row.rtt_samples += c[COL_N];
                    row.p50_acc += (c[COL_P50] * c[COL_N]) as f64;
                    row.p95_acc += (c[COL_P95] * c[COL_N]) as f64;
                    row.rtt_max = row.rtt_max.max(c[COL_MAX]);
                    row.last += c[COL_LAST];
                    row.wait_ms += c[COL_WAIT];
                    row.wait_max_ms = row.wait_max_ms.max(c[COL_WMAX]);
                    row.w1 += c[COL_W1];
                    row.w3 += c[COL_W3];
                    row.dup += c[COL_DUP];
                    row.ooo += c[COL_OOO];
                    row.stall += c[COL_STALL];
                    if c.len() > COL_WL {
                        row.rx = Some(row.rx.unwrap_or(0) + c[COL_RX]);
                        row.lost = Some(row.lost.unwrap_or(0) + c[COL_LOST]);
                        row.wl = Some(row.wl.unwrap_or(0) + c[COL_WL]);
                        win_long += c[COL_WL];
                    }
                    win_wait += c[COL_WAIT];
                    let ix = m.members.iter().position(|x| x.slot == slot && x.aid == aid).unwrap();
                    win_waits.push((ix, c[COL_WAIT]));
                    if top.map_or(true, |t| c[COL_WAIT] > t.1) {
                        top = Some((slot, c[COL_WAIT], c[COL_P95]));
                    }
                }
                let ratio = r.get("ratio").and_then(|v| v.as_f64());
                // CILA2 SLOWLOG-LONG: a wait above 200 ms flags the window too (`ratio` skips such gaps)
                if ratio.map_or(false, |x| x < SLOW_BELOW) || win_long > 0 {
                    m.flagged += 1;
                    for (ix, w) in &win_waits {
                        m.members[*ix].slow_wait_ms += w;
                    }
                    m.slow.push(SlowWin {
                        w: u(r, "w").unwrap_or(0),
                        t0: u(r, "t0").unwrap_or(0),
                        ratio,
                        long_waits: win_long,
                        speed: r.get("speed").and_then(|v| v.as_f64()).unwrap_or(0.0),
                        l: u(r, "l").unwrap_or(0),
                        sets: u(r, "sets").unwrap_or(0),
                        blamed_slot: top.filter(|t| t.1 > 0).map(|t| t.0),
                        blamed_name: top.filter(|t| t.1 > 0).and_then(|t| nm.get(&t.0).cloned()),
                        blamed_wait_ms: top.map_or(0, |t| t.1),
                        blamed_share: if win_wait > 0 { top.map_or(0.0, |t| t.1 as f64 / win_wait as f64) } else { 0.0 },
                        blamed_rtt_p95: top.map_or(0, |t| t.2),
                        window_wait_ms: win_wait,
                    });
                }
            }
            _ => {}
        }
    }
    let mut v: Vec<MemberMatch> = by.into_values().map(|(m, _)| m).collect();
    for m in v.iter_mut() {
        let total: u64 = m.members.iter().map(|x| x.wait_ms).sum();
        let slow_total: u64 = m.members.iter().map(|x| x.slow_wait_ms).sum();
        for x in m.members.iter_mut() {
            x.slow_share = if slow_total > 0 { (x.slow_wait_ms as f64 / slow_total as f64 * 1000.0).round() / 1000.0 } else { 0.0 };
            if x.rtt_samples > 0 {
                x.rtt_p50 = (x.p50_acc / x.rtt_samples as f64 * 10.0).round() / 10.0;
                x.rtt_p95 = (x.p95_acc / x.rtt_samples as f64 * 10.0).round() / 10.0;
            }
            x.share = if total > 0 { (x.wait_ms as f64 / total as f64 * 1000.0).round() / 1000.0 } else { 0.0 };
            if let (Some(rx), Some(lost)) = (x.rx, x.lost) {
                x.loss_pct = Some(loss_pct(rx, lost));
            }
        }
        m.members.sort_by_key(|x| (std::cmp::Reverse(x.wait_ms), x.slot));
    }
    v.sort_by_key(|m| (m.start, m.run.clone(), m.room.clone()));
    v
}

fn print_members(m: &MemberMatch) {
    println!(
        "== {} {} {} ds {}  {}  windows {}  slow windows (ratio < {} or a wait > 200 ms): {}",
        m.run,
        m.room,
        m.rr.map_or("-".to_string(), |x| format!("rr{}", x)),
        m.ds,
        utc(m.start),
        m.windows,
        SLOW_BELOW,
        m.flagged
    );
    println!("slot aid name           rtt p50   p95   max |  last  wait_s  share  wmax_ms    w>1f   w>3f w>200ms |  dup  early  stall | uplink rx  lost  loss");
    for x in &m.members {
        let opt_u = |v: Option<u64>| v.map_or("-".to_string(), |n| n.to_string());
        println!(
            "{:>4} {:>3} {:<14} {:>7.1} {:>5.1} {:>5} | {:>5} {:>7.1} {:>5.1}% {:>8} {:>7} {:>6} {:>7} | {:>4} {:>6} {:>6} | {:>9} {:>5} {:>5}",
            x.slot,
            x.aid,
            x.name.as_deref().unwrap_or("-").chars().take(14).collect::<String>(),
            x.rtt_p50,
            x.rtt_p95,
            x.rtt_max,
            x.last,
            x.wait_ms as f64 / 1000.0,
            x.share * 100.0,
            x.wait_max_ms,
            x.w1,
            x.w3,
            opt_u(x.wl),
            x.dup,
            x.ooo,
            x.stall,
            opt_u(x.rx),
            opt_u(x.lost),
            x.loss_pct.map_or("-".to_string(), |p| format!("{:.1}%", p))
        );
    }
    let total: u64 = m.members.iter().map(|x| x.wait_ms).sum();
    println!("who did the room wait for (summed waits {:.1} s):", total as f64 / 1000.0);
    for (i, x) in m.members.iter().filter(|x| x.wait_ms > 0).take(3).enumerate() {
        println!(
            "  {}. slot {} {} {:.1} s ({:.0}%), longest {} ms, {} waits above 3 frames, rtt p95 {:.0} ms",
            i + 1,
            x.slot,
            x.name.as_deref().map_or(String::new(), |n| format!("({})", n)),
            x.wait_ms as f64 / 1000.0,
            x.share * 100.0,
            x.wait_max_ms,
            x.w3,
            x.rtt_p95
        );
    }
    if m.flagged > 0 {
        let mut v: Vec<&MemberRow> = m.members.iter().filter(|x| x.slow_wait_ms > 0).collect();
        v.sort_by_key(|x| (std::cmp::Reverse(x.slow_wait_ms), x.slot));
        let t: u64 = v.iter().map(|x| x.slow_wait_ms).sum();
        println!("who did the room wait for while it was slow ({} windows, summed waits {:.1} s):", m.flagged, t as f64 / 1000.0);
        for (i, x) in v.iter().take(3).enumerate() {
            println!(
                "  {}. slot {} {} {:.1} s ({:.0}%)",
                i + 1,
                x.slot,
                x.name.as_deref().map_or(String::new(), |n| format!("({})", n)),
                x.slow_wait_ms as f64 / 1000.0,
                x.slow_share * 100.0
            );
        }
    }
    for w in &m.slow {
        println!(
            "  {} window {:>3} (+{} s)  ratio {}  speed {:.3}  L {}  sets {}{}  room waited for slot {} {} {} ms ({:.0}% of {} ms), its rtt p95 {} ms",
            if w.ratio.map_or(false, |x| x < SLOW_BELOW) { "SLOW" } else { "LONG" },
            w.w,
            w.t0,
            w.ratio.map_or("-".to_string(), |x| format!("{:.3}", x)),
            w.speed,
            w.l,
            w.sets,
            if w.long_waits > 0 { format!("  waits > 200 ms {}", w.long_waits) } else { String::new() },
            w.blamed_slot.map_or("-".to_string(), |s| s.to_string()),
            w.blamed_name.as_deref().map_or(String::new(), |n| format!("({})", n)),
            w.blamed_wait_ms,
            w.blamed_share * 100.0,
            w.window_wait_ms,
            w.blamed_rtt_p95
        );
    }
}

fn opt(x: Option<f64>) -> String {
    x.map_or("-".into(), |x| format!("{:.3}", x))
}

fn optu(x: Option<u64>) -> String {
    x.map_or("-".into(), |x| x.to_string())
}

fn usage() -> ! {
    eprintln!(
        "usage: blt2-evlog [FILE...] [--rooms | --ticks | --members | --room ODA-007 [--run ID]] [--kind a,b]\n\
         \x20                 [--since UNIX_MS] [--until UNIX_MS] [--json]\n\
         Reads FILE (with its rotated set FILE.N.. FILE.1 oldest first) or stdin."
    );
    std::process::exit(2)
}

fn main() {
    // CILA2 W1-F-EVLOGPIPE: `blt2-evlog ... | head` ends quietly when the
    // reader goes away (the default SIGPIPE action, as for cat or grep)
    // instead of a println! panic on EPIPE (Rust starts with SIGPIPE ignored)
    #[cfg(unix)]
    // SAFETY: `signal` with the constant SIG_DFL installs no handler code; it only restores the default disposition.
    unsafe {
        libc::signal(libc::SIGPIPE, libc::SIG_DFL);
    }
    let mut files: Vec<String> = Vec::new();
    let (mut want_rooms, mut want_ticks, mut want_members, mut json) = (false, false, false, false);
    let (mut room, mut run, mut kinds, mut since, mut until): (Option<String>, Option<String>, Option<Vec<String>>, u64, u64) =
        (None, None, None, 0, u64::MAX);
    let mut it = std::env::args().skip(1);
    while let Some(a) = it.next() {
        let mut val = || it.next().unwrap_or_else(|| usage());
        match a.as_str() {
            "--rooms" => want_rooms = true,
            "--ticks" => want_ticks = true,
            "--members" => want_members = true,
            "--json" => json = true,
            "--room" => room = Some(val()),
            "--run" => run = Some(val()),
            "--kind" => kinds = Some(val().split(',').map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).collect()),
            "--since" => since = val().parse().unwrap_or_else(|_| usage()),
            "--until" => until = val().parse().unwrap_or_else(|_| usage()),
            "-h" | "--help" => usage(),
            x if x.starts_with("--") => usage(),
            _ => files.push(a),
        }
    }
    let mut recs: Vec<Rec> = Vec::new();
    if files.is_empty() {
        files.push("-".into());
    }
    for f in &files {
        if f == "-" {
            read_lines(std::io::stdin().lock(), &mut recs);
            continue;
        }
        for p in expand(Path::new(f)) {
            match std::fs::File::open(&p) {
                Ok(h) => read_lines(h, &mut recs),
                Err(e) => eprintln!("blt2-evlog: {}: {}", p.display(), e),
            }
        }
    }
    recs.retain(|r| {
        r.t >= since
            && r.t <= until
            && room.as_ref().map_or(true, |x| r.room.as_ref() == Some(x))
            && run.as_ref().map_or(true, |x| &r.run == x)
            && kinds.as_ref().map_or(true, |k| k.iter().any(|x| x == &r.ev))
    });
    recs.sort_by_key(|r| r.t);
    if want_rooms {
        for s in rooms(&recs) {
            if json {
                println!("{}", serde_json::to_string(&s).unwrap_or_default());
            } else {
                println!(
                    "{} {:<8} created {}  matches {}  players {}  max L {}  drops {}  statues {}  halts {}  rejects {}  tick min {} p10 {}  L changes {}",
                    s.run,
                    s.room,
                    utc(s.created.unwrap_or(s.first)),
                    s.matches,
                    s.players,
                    s.max_l.map_or("-".into(), |l| l.to_string()),
                    s.drops,
                    s.statues,
                    s.halts,
                    s.rejects,
                    opt(s.tick_min),
                    opt(s.tick_p10),
                    s.l_changes
                );
            }
        }
        return;
    }
    if want_members {
        for m in members_report(&recs) {
            if json {
                println!("{}", serde_json::to_string(&m).unwrap_or_default());
            } else {
                print_members(&m);
            }
        }
        return;
    }
    if want_ticks {
        for s in ticks(&recs) {
            if json {
                println!("{}", serde_json::to_string(&s).unwrap_or_default());
            } else {
                println!(
                    "{} {:<8} {:<5} ds {}  {}  {}  windows {} (judged {})  ratio min {} p10 {} mean {}  below95 {}  L {} -> {} ({}..{})  changes +{} -{}  rounds {} (would: up {} down {}){}{}",
                    s.run,
                    s.room,
                    s.rr.map_or("-".to_string(), |x| format!("rr{}", x)),
                    s.ds,
                    utc(s.start),
                    s.secs.map_or("open".to_string(), |x| format!("{} s", x)),
                    s.windows,
                    s.judged,
                    opt(s.min),
                    opt(s.p10),
                    opt(s.mean),
                    s.below95,
                    optu(s.l_open),
                    optu(s.l_last),
                    optu(s.l_min),
                    optu(s.l_max),
                    s.raises,
                    s.lowers,
                    s.rounds,
                    s.would_up,
                    s.would_down,
                    match (s.uplink_loss_max, s.uplink_loss_slot) {
                        (Some(p), Some(slot)) => format!("  uplink loss max {:.1}% (slot {})", p, slot),
                        _ => String::new(),
                    },
                    if s.summary { "" } else { "  [no tick_match: from the windows]" }
                );
            }
        }
        return;
    }
    let runs: BTreeSet<&str> = recs.iter().filter(|r| r.room.is_some()).map(|r| r.run.as_str()).collect();
    if room.is_some() && run.is_none() && runs.len() > 1 {
        eprintln!(
            "blt2-evlog: room ids restart with every server run; {} runs here ({}), pick one with --run",
            runs.len(),
            runs.iter().copied().collect::<Vec<_>>().join(", ")
        );
    }
    let mut cur_run: Option<&str> = None;
    for r in &recs {
        if json {
            println!("{}", r.line);
            continue;
        }
        if cur_run != Some(r.run.as_str()) {
            cur_run = Some(r.run.as_str());
            println!("# run {}", r.run);
        }
        println!("{}", timeline_line(r));
    }
}
