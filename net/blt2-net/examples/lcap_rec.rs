//! v3.1 B10 (PLAN §8.1 rulings 93, 101; `blt2_net::lcap`): validation of the
//! ceiling recommendation with `replaysim` (lockstep and the B15 deadline
//! mode) on the 6 Nov-like profiles of `examples/b15_deadline.rs`, plus
//! three steady ones.
//!
//! ```text
//! cargo run --offline --release --example lcap_rec -- [--secs 300] [--seeds 3] [--json]
//! ```
//!
//! Per profile, mode (lockstep = today; late = B15 late fill, the design's
//! recommended configuration) and seed:
//! 1. the stations' round-trip quantiles (p50 / p95 / p99.5, sampled every
//!    13.7 ms like the relay) and the automatic L the relay would choose at
//!    the default ceiling (83 ms): the session rule's need, at most 5;
//! 2. the "observed match" at that L, folded the relay's way (10-s windows,
//!    slow below 0.95, the SLOWLOG blame per station, replaced inputs) into
//!    a `lcap::MatchIn`, and `lcap::recommend` on it;
//! 3. the check: the same room at every ceiling C = 2..9 (L = min(C, need); 2 = 33 ms since ruling 111);
//!    L* = the smallest C at which the room is smooth (less than 5 % slow
//!    windows; with late fill also at most 120 replaced inputs per minute,
//!    `lcap::LATE_OK_PER_MIN`, for every station that is not late). Any other
//!    recommendation passes when it is L* or one step above, and names nobody
//!    in a profile with a late station; when nothing is smooth, when it says
//!    150 ms or no ceiling helps (`hiccup`, `network`). A `link` recommendation
//!    passes when it names the
//!    late station(s) and the others are served at the recommendation: in
//!    lockstep the room is smooth with the late links calm (their spikes stall
//!    everyone whatever the ceiling: the table also shows the room at 150 ms
//!    with them), with late fill the room as it is (the spiky player pushes
//!    the automatic L up to the ceiling) replaces nobody else more than
//!    `lcap::LATE_OK_PER_MIN`.
//!
//! Profiles (7 stations; the late ones last):
//! - `calm`, `ekin`, `harsh`, `ping`, `two`, `all`, `hold`, `jitter`: as in
//!   `b15_deadline.rs` (good stations 25-45 ms; Ekin-like: 45 ms with
//!   +68-86 ms clusters in a 30-s window every 120 s, the 6 Nov live profile);
//! - `far`: six good stations and one steady 100 ms station;
//! - `wide`: everyone steady, 60-90 ms;
//! - `lan`: everyone 2-6 ms;
//! - `good` (LCAP33, ruling 111): everyone steady and short, 6-10 ms with the usual jitter, so the
//!   33-ms ceiling (L = 2) is enough and is what the rule recommends.

use blt2_net::lcap::{self, MatchIn, MemberIn};
use blt2_net::replaysim::deadline::{run_deadline, DeadlineCfg, DeadlineResult, SpikeProfile, SpikyLink};
use blt2_net::replaysim::{DelayModel, Pacing, ReplayCfg, SeriesLink};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

const GOOD_RTT: [f64; 6] = [25.0, 29.0, 33.0, 37.0, 41.0, 45.0];
const LATE_RTT: f64 = 45.0;
const JIT: f64 = 0.7;
const PING: [f64; 58] = [
    48.3, 46.3, 44.1, 46.4, 46.5, 44.8, 46.2, 46.1, 46.0, 45.7, 44.2, 46.6, 46.2, 45.9, 45.9, 46.3, 44.6, 42.2, 46.5,
    46.3, 52.2, 47.9, 46.2, 46.4, 46.3, 45.8, 46.0, 46.6, 43.7, 44.0, 46.0, 109.0, 113.0, 44.0, 48.0, 92.0, 93.0, 46.0,
    42.0, 46.0, 152.9, 99.3, 43.0, 46.0, 42.0, 45.0, 55.0, 103.0, 104.0, 44.0, 46.0, 45.0, 46.0, 45.0, 43.0, 44.0, 46.0,
    46.0,
];
const PROFILES: [&str; 12] = ["calm", "good", "lan", "wide", "far", "jitter", "ekin", "harsh", "ping", "two", "all", "hold"];

fn ekin(rng: &mut Rng) -> SpikeProfile {
    SpikeProfile {
        period_s: 120.0,
        window_s: 30.0,
        phase_s: rng.uniform(0.0, 120.0),
        cluster_s: (0.3, 3.0),
        gap_s: 1.2,
        extra_ms: (68.0, 86.0),
    }
}

type Links = (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>);

fn pair(rng: &mut Rng, rtt: f64, jit: f64, sched: Vec<(f64, f64, f64)>, up: f64) -> (Box<dyn DelayModel>, Box<dyn DelayModel>) {
    (
        Box::new(SpikyLink::new(rng, rtt / 2.0, jit, sched.clone(), up)),
        Box::new(SpikyLink::new(rng, rtt / 2.0, jit, sched, 1.0 - up)),
    )
}

fn rtts(profile: &str) -> Vec<f64> {
    match profile {
        "wide" => vec![60.0, 65.0, 70.0, 75.0, 80.0, 85.0, 90.0],
        "lan" => vec![2.0, 3.0, 3.0, 4.0, 4.0, 5.0, 6.0],
        "good" => vec![6.0, 7.0, 8.0, 8.0, 9.0, 10.0, 10.0],
        "far" => GOOD_RTT.iter().copied().chain(std::iter::once(100.0)).collect(),
        _ => GOOD_RTT.iter().copied().chain(std::iter::once(LATE_RTT)).collect(),
    }
}

/// The late stations of a profile (the ones a `link` cause should name).
fn late_of(profile: &str) -> Vec<u8> {
    match profile {
        "ekin" | "harsh" | "ping" | "jitter" => vec![6],
        "two" => vec![5, 6],
        _ => Vec::new(),
    }
}

/// The room; `calm_late`: the late stations on calm links at their base round trip.
fn build(profile: &str, seed: u64, secs: f64, calm_late: bool) -> Links {
    let mut rng = Rng::derive(seed, 0xb10);
    let horizon = secs * 1000.0 + 5000.0;
    let n_late = match profile {
        "two" => 2,
        "all" => 7,
        "ekin" | "harsh" | "ping" | "jitter" => 1,
        _ => 0,
    };
    let hold: Vec<(f64, f64, f64)> = if profile == "hold" {
        let mut v = Vec::new();
        let mut t = rng.exp(10_000.0);
        while t < horizon {
            let d = rng.uniform(150.0, 400.0);
            v.push((t, t + 17.0, d));
            t += d + rng.exp(10_000.0);
        }
        v
    } else {
        Vec::new()
    };
    let (mut ups, mut downs): Links = (Vec::new(), Vec::new());
    for (k, &rtt) in rtts(profile).iter().enumerate() {
        let is_late = k >= 7 - n_late;
        let (u, d) = if profile == "hold" {
            (
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, JIT, hold.clone(), 1.0)) as Box<dyn DelayModel>,
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, JIT, Vec::new(), 0.0)) as Box<dyn DelayModel>,
            )
        } else if profile == "lan" {
            pair(&mut rng, rtt, 0.3, Vec::new(), 0.5)
        } else if !is_late && profile == "jitter" {
            let bumps = SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.02, 0.06), gap_s: 20.0, extra_ms: (20.0, 60.0) };
            let sched = bumps.schedule(&mut rng, horizon);
            pair(&mut rng, rtt, 3.0, sched, 0.5)
        } else if !is_late || calm_late {
            pair(&mut rng, rtt, JIT, Vec::new(), 0.5)
        } else if profile == "ping" {
            let s: Vec<(f64, Option<f64>)> = PING.iter().enumerate().map(|(i, r)| (i as f64 * 1000.0, Some(r / 2.0))).collect();
            let off = rng.uniform(0.0, 58_000.0);
            (Box::new(SeriesLink::new(&s, off)) as Box<dyn DelayModel>, Box::new(SeriesLink::new(&s, off)) as Box<dyn DelayModel>)
        } else {
            let prof = if profile == "harsh" {
                SpikeProfile { extra_ms: (47.0, 136.0), cluster_s: (0.3, 3.0), gap_s: 1.0, ..ekin(&mut rng) }
            } else {
                ekin(&mut rng)
            };
            let sched = prof.schedule(&mut rng, horizon);
            pair(&mut rng, rtt, JIT, sched, 0.5)
        };
        ups.push(u);
        downs.push(d);
    }
    (ups, downs)
}

/// p50 / p95 / p99.5 of each station's round trip, sampled every 13.7 ms.
fn quantiles(links: &mut Links, secs: f64) -> Vec<(f64, f64, f64)> {
    let (ups, downs) = links;
    let mut out = Vec::new();
    for s in 0..ups.len() {
        let mut v = Vec::new();
        let mut t = 0.0;
        while t < secs * 1000.0 {
            v.push(ups[s].sample_delay(t) + downs[s].sample_delay(t));
            t += 13.7;
        }
        v.sort_by(|a, b| a.partial_cmp(b).unwrap());
        let q = |p: f64| v[((v.len() - 1) as f64 * p).round() as usize];
        out.push((q(0.5), q(0.95), q(0.995)));
    }
    out
}

fn members(q: &[(f64, f64, f64)], secs: f64) -> Vec<MemberIn> {
    q.iter()
        .enumerate()
        .map(|(s, &(p50, _p95, q995))| MemberIn {
            slot: s as u8,
            p50_ms: p50,
            q_ms: q995,
            hist_s: secs,
            match_s: secs,
            ..Default::default()
        })
        .collect()
}

/// The automatic L's need over the stations (the session rule, k = 1).
fn need(ms: &[MemberIn], skip: &[u8]) -> u32 {
    ms.iter().filter(|m| !skip.contains(&m.slot)).map(|m| lcap::member_l(m, 1.0)).max().unwrap_or(2).max(2)
}

fn run(profile: &str, seed: u64, secs: f64, l: u32, late_fill: bool, calm_late: bool) -> DeadlineResult {
    let mut links = build(profile, seed, secs, calm_late);
    let est: Vec<f64> = rtts(profile).iter().map(|r| r + 2.0 * JIT).collect();
    let mut dc = if late_fill { DeadlineCfg::recommended(est) } else { DeadlineCfg::lockstep() };
    dc.key_seed = seed;
    let cfg = ReplayCfg { n: 7, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
    run_deadline(&cfg, &dc, &mut links.0, &mut links.1)
}

/// The relay's fold of a run: judged windows, slow ones, blame, replaced inputs.
fn fold(r: &DeadlineResult, mut ms: Vec<MemberIn>, l: u32, ceiling: u32, late_fill: bool, secs: f64) -> MatchIn {
    let slow: Vec<bool> = r.relay_wins.iter().map(|w| *w < lcap::SLOW_RATIO).collect();
    for m in ms.iter_mut() {
        let b = &r.blame_ms[m.slot as usize];
        m.wait_ms = b.iter().sum();
        m.wait_slow_ms = b.iter().zip(&slow).filter(|(_, s)| **s).map(|(x, _)| *x).sum();
        m.subst = r.stations[m.slot as usize].substituted;
        (m.w1, m.w3) = r.blame_w1w3[m.slot as usize];
    }
    MatchIn {
        judged: r.relay_wins.len() as u32,
        slow: slow.iter().filter(|s| **s).count() as u32,
        secs: secs as u32,
        l_used: l,
        ceiling,
        late_fill,
        members: ms,
    }
}

fn slow_pct(r: &DeadlineResult) -> f64 {
    if r.relay_wins.is_empty() {
        return 0.0;
    }
    100.0 * r.relay_wins.iter().filter(|w| **w < lcap::SLOW_RATIO).count() as f64 / r.relay_wins.len() as f64
}

/// Smooth: < 5 % slow windows; with late fill also at most
/// `lcap::LATE_OK_PER_MIN` replaced inputs per minute for every station that
/// is not one of `late`.
fn smooth(r: &DeadlineResult, late: &[u8], late_fill: bool) -> bool {
    let ok_subst = !late_fill
        || r.stations.iter().enumerate().filter(|(s, _)| !late.contains(&(*s as u8))).all(|(_, st)| st.subst_per_min <= lcap::LATE_OK_PER_MIN);
    slow_pct(r) < lcap::SLOW_PCT_MIN as f64 && ok_subst
}

#[derive(serde::Serialize)]
struct Row {
    profile: String,
    mode: &'static str,
    seed: u64,
    l_obs: u32,
    slow_obs: f64,
    cause: &'static str,
    named: Vec<u8>,
    rec_l: u32,
    l_star: Option<u32>,
    pass: bool,
    slow_at_9: f64,
    note: String,
}

fn main() {
    let args = Args::from_env();
    let secs: f64 = args.parse("--secs", 300.0);
    let seeds: u64 = args.parse("--seeds", 3);
    let json = args.has("--json");
    let only = args.get("--profile");
    let mut rows = Vec::new();
    for profile in PROFILES {
        if only.as_deref().map_or(false, |p| p != profile) {
            continue;
        }
        for (late_fill, mode) in [(false, "lockstep"), (true, "late")] {
            for seed in 1..=seeds {
                let mut sample = build(profile, seed, secs, false);
                let q = quantiles(&mut sample, secs);
                let ms = members(&q, secs);
                let need_all = need(&ms, &[]);
                // the observed match at the default ceiling
                let l_obs = need_all.min(lcap::CEIL_DEFAULT);
                let r = run(profile, seed, secs, l_obs, late_fill, false);
                let x = fold(&r, ms.clone(), l_obs, lcap::CEIL_DEFAULT, late_fill, secs);
                let rec = lcap::recommend(&x).expect("a long match has a summary");
                let late = late_of(profile);
                // the scan over the ceilings
                let mut l_star = None;
                let mut slow_at_9 = 0.0;
                for c in lcap::CEIL_MIN..=lcap::CEIL_MAX {
                    let rr = run(profile, seed, secs, need_all.min(c), late_fill, false);
                    if c == lcap::CEIL_MAX {
                        slow_at_9 = slow_pct(&rr);
                    }
                    if l_star.is_none() && smooth(&rr, &late, late_fill) {
                        l_star = Some(c);
                    }
                }
                let (pass, note) = if rec.cause == "link" {
                    let named_ok = rec.slots == late;
                    // lockstep: the others with the late links calm (the spikes stall everyone whatever the
                    // ceiling); late fill: the room as it is (the spiky player still pushes the automatic L up to
                    // the ceiling), the others' keys replaced at most LATE_OK_PER_MIN
                    let rr = if late_fill {
                        run(profile, seed, secs, need_all.min(rec.rec_l), true, false)
                    } else {
                        run(profile, seed, secs, need(&ms, &rec.slots).min(rec.rec_l), false, true)
                    };
                    let rest_ok = smooth(&rr, if late_fill { &late } else { &[] }, late_fill);
                    let subst_max = rr
                        .stations
                        .iter()
                        .enumerate()
                        .filter(|(i, _)| !late.contains(&(*i as u8)))
                        .map(|(_, s)| s.subst_per_min)
                        .fold(0.0, f64::max);
                    (
                        named_ok && rest_ok,
                        format!(
                            "named {:?} (late {:?}); the others at {} ms{}: {:.1} % slow{}",
                            rec.slots,
                            late,
                            lcap::shown_ms(rec.rec_l),
                            if late_fill { "" } else { " with the late links calm" },
                            slow_pct(&rr),
                            if late_fill { format!(", replaced at most {:.0}/min", subst_max) } else { String::new() }
                        ),
                    )
                } else {
                    // nothing smooth: no ceiling helps; the rule must not promise one (or says 150)
                    let ok = match l_star {
                        Some(s) => rec.rec_l >= s && rec.rec_l <= s + 1,
                        None => rec.rec_l == lcap::CEIL_MAX || rec.cause == "hiccup" || rec.cause == "network",
                    };
                    // a room without a late station names nobody
                    (ok && late.is_empty() && rec.slots.is_empty(), String::new())
                };
                rows.push(Row {
                    profile: profile.to_string(),
                    mode,
                    seed,
                    l_obs,
                    slow_obs: slow_pct(&r),
                    cause: rec.cause,
                    named: rec.slots.clone(),
                    rec_l: rec.rec_l,
                    l_star,
                    pass,
                    slow_at_9,
                    note,
                });
                if !json {
                    let r = rows.last().unwrap();
                    println!(
                        "| {} | {} | {} | {} ms | {:.0} % | {} | {:?} | {} ms | {} | {} | {:.0} % | {} |",
                        r.profile,
                        r.mode,
                        r.seed,
                        lcap::shown_ms(r.l_obs),
                        r.slow_obs,
                        r.cause,
                        r.named,
                        lcap::shown_ms(r.rec_l),
                        r.l_star.map_or("none".to_string(), |s| format!("{} ms", lcap::shown_ms(s))),
                        if r.pass { "PASS" } else { "FAIL" },
                        r.slow_at_9,
                        r.note
                    );
                }
            }
        }
    }
    let failed = rows.iter().filter(|r| !r.pass).count();
    if json {
        println!("{}", serde_json::to_string_pretty(&rows).unwrap());
    } else {
        println!("{} rows, {} failed", rows.len(), failed);
    }
    if failed > 0 {
        std::process::exit(1);
    }
}
