//! slow.txt (3.5 LANSRV-OZET): the pure rules of the slow-player mark (B9) and the match summary (B10) in randomised cases,
//! Rust's answer for each; the C++ port (src/relay_slow.cpp) must give the same, f64 results compared as IEEE bits
//! (ctest lansrv_slow). The relay-level transcripts relay_slow_*.txt (relay_vec.rs) cover the rules in a running relay.
//!   tick <from> <to> <cross 0|1> <times comma list> -> <ratio bits> <bursts> <n> <active_us> <long_gaps> <long_us> <pauses> <pause_us>
//!       ladapt::tick_stats
//!   credit <prev>|<aid>:<t>,..;<prev>|<aid>:<t>,.. -> <aid>:<last>/<wait_us>/<wait_max_us>/<w1>/<w3> ...
//!       slowlog::WinAcc::credit applied in turn, the members that were last at least once
//!   mark <window>;<window>;... -> <changed><level of aid 0..7 as digits>;...
//!       <window> = <ratio bits|-> / <wait_us of aid 0..7 comma> / <active of aid 0..7 as 0/1 digits> / <subst of aid 0..7 comma|->
//!       slowmark::MarkTracker::window; after each window `changed` (0/1) and the levels
//!   acc <window>;<window>;... -> <judged> <slow> <wait_ms bits x8> <wait_slow_ms bits x8> <w1 x8> <w3 x8>
//!       <window> = <judged 0|1> <ratio bits> <slot>:<us>:<w1>:<w3>,...  (relay_lcap::DsAcc::window)
//!   rec <judged> <slow> <secs> <l_used> <ceiling> <late_fill> <members> -> none | <slow_pct> <wanted_l> <rec_l> <cause> <slots|->
//!       <members> = <slot>:<p50 bits>:<q bits>:<hist_s bits>:<match_s bits>:<wait_ms bits>:<wait_slow_ms bits>:<w1>:<w3>:<subst>,...
//!       lcap::recommend

use std::collections::VecDeque;

use blt2_net::lcap::{recommend, MatchIn, MemberIn};
use blt2_net::relay::ladapt::tick_stats;
use blt2_net::relay::relay_lcap::DsAcc;
use blt2_net::relay::slowlog::WinAcc;
use blt2_net::relay::slowmark::{MarkTracker, WinIn};
use blt2_net::rng::Rng;

use crate::Out;

fn join(v: impl Iterator<Item = String>, sep: &str) -> String {
    v.collect::<Vec<_>>().join(sep)
}

/// Composition times: about 60 Hz with now and then a held-and-released burst, a pause (the game's own), a long gap.
fn times(r: &mut Rng) -> Vec<u64> {
    let f = 16_715u64;
    let n = 10 + r.below(50) as usize;
    let mut t = 1_000_000 + r.below(500_000);
    let mut v = vec![t];
    for _ in 0..n {
        let g = match r.below(20) {
            0 => 300 + r.below(1500),            // a burst: inputs a held link released together
            1 => f * (4 + r.below(8)),           // a 4-11 frame stall
            2 => 200_000 + r.below(300_000),     // beyond 200 ms
            3 => f + r.below(30_000),
            _ => f + r.below(200) - 100,
        };
        t += g;
        v.push(t);
    }
    v
}

fn gen_tick(o: &mut Out, r: &mut Rng) {
    for _ in 0..160 {
        let ts = times(r);
        let first = ts[0];
        let last = *ts.last().unwrap();
        let from = first.saturating_sub(r.below(2_000_000)) + r.below((last - first) / 2 + 1);
        let to = if r.chance(0.2) { u64::MAX } else { from + r.below(last - from + 3_000_000) };
        let cross = r.chance(0.7);
        let dq: VecDeque<u64> = ts.iter().copied().collect();
        let w = tick_stats(&dq, from, to, cross);
        o.line(&format!(
            "tick {} {} {} {} -> {} {} {} {} {} {} {} {}",
            from,
            to,
            cross as u8,
            join(ts.iter().map(|x| x.to_string()), ","),
            w.ratio.to_bits(),
            w.bursts,
            w.n,
            w.active_us,
            w.long_gaps,
            w.long_us,
            w.pauses,
            w.pause_us
        ));
    }
}

fn gen_credit(o: &mut Out, r: &mut Rng) {
    for _ in 0..300 {
        let mut w = WinAcc::new(0);
        let mut spec = Vec::new();
        let mut prev = r.below(50_000);
        for _ in 0..(1 + r.below(12)) {
            let k = r.below(6) as usize; // 0..5 arrivals (fewer than two blame nobody)
            let mut arr: Vec<(u8, u64)> = Vec::new();
            for _ in 0..k {
                let a = r.below(9) as u8; // 8 is an aid the rule refuses
                if arr.iter().any(|x| x.0 == a) {
                    continue;
                }
                let t = if r.chance(0.2) && !arr.is_empty() { arr[0].1 } else { prev + r.below(400_000) };
                arr.push((a, t));
            }
            w.credit(&arr, prev);
            spec.push(format!("{}|{}", prev, join(arr.iter().map(|(a, t)| format!("{}:{}", a, t)), ",")));
            prev += r.below(60_000);
        }
        let rows = join(
            w.m.iter().enumerate().filter(|(_, m)| m.last > 0).map(|(a, m)| format!("{}:{}/{}/{}/{}/{}", a, m.last, m.wait_us, m.wait_max_us, m.w1, m.w3)),
            " ",
        );
        o.line(&format!("credit {} -> {}", join(spec.iter().cloned(), ";"), if rows.is_empty() { "-".to_string() } else { rows }));
    }
}

fn gen_mark(o: &mut Out, r: &mut Rng) {
    for _ in 0..250 {
        let mut t = MarkTracker::new();
        let mut spec = Vec::new();
        let mut res = Vec::new();
        let n = 3 + r.below(14);
        // a culprit that is hot most of the time, with calm stretches
        let culprit = r.below(8) as usize;
        let mut active = [true; 8];
        for a in 4..8 {
            active[a] = r.chance(0.6);
        }
        for _ in 0..n {
            if r.chance(0.1) {
                active[r.below(8) as usize] = r.chance(0.5);
            }
            let ratio = if r.chance(0.15) { None } else { Some(if r.chance(0.6) { 0.5 + 0.45 * r.f64() } else { 0.95 + 0.05 * r.f64() }) };
            let mut w = WinIn { ratio, ..Default::default() };
            for a in 0..8 {
                w.wait_us[a] = if a == culprit && r.chance(0.8) { 400_000 + r.below(4_000_000) } else { r.below(700_000) };
                if r.chance(0.05) {
                    w.wait_us[a] = w.wait_us[culprit];
                }
            }
            if r.chance(0.2) {
                let mut s = [0u64; 8];
                for a in 0..8 {
                    s[a] = if r.chance(0.3) { r.below(100) } else { 0 };
                }
                w.subst = Some(s);
            }
            let changed = t.window(&w, &active);
            spec.push(format!(
                "{}/{}/{}/{}",
                w.ratio.map_or("-".to_string(), |x| x.to_bits().to_string()),
                join(w.wait_us.iter().map(|x| x.to_string()), ","),
                join(active.iter().map(|x| (*x as u8).to_string()), ""),
                w.subst.map_or("-".to_string(), |s| join(s.iter().map(|x| x.to_string()), ","))
            ));
            res.push(format!("{}{}", changed as u8, join(t.levels().iter().map(|x| x.to_string()), "")));
        }
        o.line(&format!("mark {} -> {}", join(spec.iter().cloned(), ";"), join(res.iter().cloned(), ";")));
    }
}

fn gen_acc(o: &mut Out, r: &mut Rng) {
    for _ in 0..120 {
        let mut a = DsAcc::default();
        let mut spec = Vec::new();
        for _ in 0..(1 + r.below(10)) {
            let judged = r.chance(0.8);
            let ratio = 0.6 + 0.4 * r.f64();
            let waits: Vec<(u8, u64, u32, u32)> = (0..r.below(6)).map(|_| (r.below(10) as u8, r.below(3_000_000), r.below(20) as u32, r.below(10) as u32)).collect();
            a.window(judged, ratio, &waits);
            spec.push(format!(
                "{} {} {}",
                judged as u8,
                ratio.to_bits(),
                if waits.is_empty() { "-".to_string() } else { join(waits.iter().map(|(s, us, w1, w3)| format!("{}:{}:{}:{}", s, us, w1, w3)), ",") }
            ));
        }
        o.line(&format!(
            "acc {} -> {} {} {} {} {} {}",
            join(spec.iter().cloned(), ";"),
            a.judged,
            a.slow,
            join(a.wait_ms.iter().map(|x| x.to_bits().to_string()), " "),
            join(a.wait_slow_ms.iter().map(|x| x.to_bits().to_string()), " "),
            join(a.w1.iter().map(|x| x.to_string()), " "),
            join(a.w3.iter().map(|x| x.to_string()), " ")
        ));
    }
}

fn gen_rec(o: &mut Out, r: &mut Rng) -> std::collections::BTreeMap<String, u32> {
    let mut causes: std::collections::BTreeMap<String, u32> = Default::default();
    for _ in 0..1000 {
        let n = 1 + r.below(8) as usize;
        let judged = if r.chance(0.05) { r.below(3) as u32 } else { 3 + r.below(30) as u32 };
        let slow = if judged == 0 { 0 } else { r.below(judged as u64 + 1) as u32 };
        let ceiling = 2 + r.below(8) as u32;
        let late = r.chance(0.3);
        let mut slots: Vec<u8> = (0..8).collect();
        let mut members = Vec::new();
        for _ in 0..n {
            let slot = slots.remove(r.below(slots.len() as u64) as usize);
            let p50 = if r.chance(0.2) { 60.0 + 100.0 * r.f64() } else { 2.0 + 60.0 * r.f64() };
            let tail = match r.below(4) {
                0 => 0.0,
                1 => 100.0 * r.f64(),
                2 => 60.0 + 100.0 * r.f64(),
                _ => 20.0 * r.f64(),
            };
            let blamed = r.chance(0.35);
            let ws = if blamed { r.below(20_000) as f64 } else { r.below(1_000) as f64 };
            members.push(MemberIn {
                slot,
                p50_ms: p50,
                q_ms: p50 + tail,
                hist_s: if r.chance(0.05) { 1.0 } else if r.chance(0.2) { 5.0 + 30.0 * r.f64() } else { 300.0 },
                match_s: if r.chance(0.3) { 20.0 * r.f64() } else { 100.0 + 200.0 * r.f64() },
                wait_ms: ws + r.below(500) as f64,
                wait_slow_ms: if r.chance(0.1) { 0.0 } else { ws },
                w1: r.below(1000) as u32,
                w3: r.below(1000) as u32,
                subst: if late && blamed { r.below(20_000) } else { r.below(200) },
            });
        }
        let x = MatchIn { judged, slow, secs: judged * 10, l_used: 2 + r.below(8) as u32, ceiling, late_fill: late, members };
        let res = match recommend(&x) {
            None => "none".to_string(),
            Some(rec) => {
                *causes.entry(format!("{}{}", rec.cause, if late { "+late" } else { "" })).or_default() += 1;
                format!(
                    "{} {} {} {} {}",
                    rec.slow_pct,
                    rec.wanted_l,
                    rec.rec_l,
                    rec.cause,
                    if rec.slots.is_empty() { "-".to_string() } else { join(rec.slots.iter().map(|s| s.to_string()), ",") }
                )
            }
        };
        o.line(&format!(
            "rec {} {} {} {} {} {} {} -> {}",
            x.judged,
            x.slow,
            x.secs,
            x.l_used,
            x.ceiling,
            x.late_fill as u8,
            join(
                x.members.iter().map(|m| format!(
                    "{}:{}:{}:{}:{}:{}:{}:{}:{}:{}",
                    m.slot,
                    m.p50_ms.to_bits(),
                    m.q_ms.to_bits(),
                    m.hist_s.to_bits(),
                    m.match_s.to_bits(),
                    m.wait_ms.to_bits(),
                    m.wait_slow_ms.to_bits(),
                    m.w1,
                    m.w3,
                    m.subst
                )),
                ","
            ),
            res
        ));
    }
    causes
}

pub fn gen() -> Out {
    let mut o = Out::new("slow", "the rules of the slow-player mark and the match summary (slowlog blame, slowmark, DsAcc, lcap::recommend, ladapt::tick_stats)");
    let mut r = Rng::new(0x510_7A6);
    gen_tick(&mut o, &mut r);
    gen_credit(&mut o, &mut r);
    gen_mark(&mut o, &mut r);
    gen_acc(&mut o, &mut r);
    let causes = gen_rec(&mut o, &mut r);
    // every branch of the recommendation is reached (the answers are in the file; this guards the generator's coverage)
    for c in ["none", "link", "ceiling", "network", "player", "hiccup", "link+late", "ceiling+late", "player+late", "hiccup+late", "none+late"] {
        assert!(causes.get(c).copied().unwrap_or(0) > 0, "cause {} never generated: {:?}", c, causes);
    }
    eprintln!("slow.txt causes: {:?}", causes);
    o
}
