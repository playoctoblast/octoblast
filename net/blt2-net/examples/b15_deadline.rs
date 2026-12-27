//! B15 stage 1 (PLAN §8.1 ruling 103): the deadline-closing experiments of
//! `docs/v31/w1_B15_design.md`, through `replaysim::deadline::run_deadline`.
//!
//! ```text
//! cargo run --offline --release --example b15_deadline -- calib [--secs 600] [--seeds 3]
//! cargo run --offline --release --example b15_deadline -- matrix [--secs 600] [--seeds 3] [--json]
//! cargo run --offline --release --example b15_deadline -- one --scenario ekin --l 4 --policy slack:0 \
//!     [--catchup 2] [--max-run 30] [--carry full|press|off] [--stale] [--keys FILE --keys-col N] [--json]
//! ```
//!
//! Scenarios (7 stations; the late ones are the last):
//! - `calm`: six good stations, RTT p50 25-45 ms, and a seventh like them.
//! - `ekin`: the six good stations and one Ekin-like station: RTT 45 ms, in a
//!   30-s window every 120 s clusters of +75-95 ms RTT (the 6 Nov live
//!   profile, CANLI30-SLOW: p50 45, p95 ~125, p99 ~132 ms; room ~0.80 in
//!   those windows under lockstep at L = 5).
//! - `harsh`: as `ekin` with +47-136 ms clusters (the 92-181 ms of the
//!   ping test) lasting up to 3 s.
//! - `ping`: the late station replays the 58 one-second server pings of the
//!   6 Nov ping test (RTT/2 each way, cyclic).
//! - `two`: two Ekin-like stations, independent schedules.
//! - `all`: all seven stations Ekin-like, independent schedules.
//! - `hold`: every uplink held 150-400 ms at once every ~10 s (a hiccup
//!   between the relay and everyone).
//! - `jitter`: as `ekin`, the good stations with 3 ms (exponential, each
//!   way) jitter and a +20-60 ms bump every ~20 s.
//!
//! `--keys FILE --keys-col N`: the late station's key stream from a CSV
//! column (one u16 per input, header line), e.g. a local extract of a
//! replay's composed keys. Such extracts are input traces: never commit one.

use blt2_net::replaysim::deadline::{
    rtt_quantiles, run_deadline, Carry, CatchupRule, ClosePolicy, DeadlineCfg, DeadlineResult, RttEst,
    SpikeProfile, SpikyLink,
};
use blt2_net::replaysim::{DelayModel, Pacing, ReplayCfg, SeriesLink};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

/// RTT p50 of the six good stations (the brief: about 25-45 ms).
const GOOD_RTT: [f64; 6] = [25.0, 29.0, 33.0, 37.0, 41.0, 45.0];
/// The late station's normal RTT.
const LATE_RTT: f64 = 45.0;
/// One-way jitter, exponential mean (ms), every station.
const JIT: f64 = 0.7;
/// The 6 Nov ping test to the server (one sample per second, ms).
const PING: [f64; 58] = [
    48.3, 46.3, 44.1, 46.4, 46.5, 44.8, 46.2, 46.1, 46.0, 45.7, 44.2, 46.6, 46.2, 45.9, 45.9, 46.3, 44.6, 42.2, 46.5,
    46.3, 52.2, 47.9, 46.2, 46.4, 46.3, 45.8, 46.0, 46.6, 43.7, 44.0, 46.0, 109.0, 113.0, 44.0, 48.0, 92.0, 93.0, 46.0,
    42.0, 46.0, 152.9, 99.3, 43.0, 46.0, 42.0, 45.0, 55.0, 103.0, 104.0, 44.0, 46.0, 45.0, 46.0, 45.0, 43.0, 44.0, 46.0,
    46.0,
];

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

fn harsh(rng: &mut Rng) -> SpikeProfile {
    SpikeProfile { extra_ms: (47.0, 136.0), cluster_s: (0.3, 3.0), gap_s: 1.0, ..ekin(rng) }
}

struct Room {
    ups: Vec<Box<dyn DelayModel>>,
    downs: Vec<Box<dyn DelayModel>>,
    est: Vec<f64>,
    late: Vec<usize>,
}

fn good_link(rng: &mut Rng, rtt: f64) -> (Box<dyn DelayModel>, Box<dyn DelayModel>) {
    (
        Box::new(SpikyLink::new(rng, rtt / 2.0, JIT, Vec::new(), 0.5)),
        Box::new(SpikyLink::new(rng, rtt / 2.0, JIT, Vec::new(), 0.5)),
    )
}

fn spiky_link(rng: &mut Rng, rtt: f64, prof: &SpikeProfile, horizon: f64, up_frac: f64) -> (Box<dyn DelayModel>, Box<dyn DelayModel>) {
    let sched = prof.schedule(rng, horizon);
    (
        Box::new(SpikyLink::new(rng, rtt / 2.0, JIT, sched.clone(), up_frac)),
        Box::new(SpikyLink::new(rng, rtt / 2.0, JIT, sched, 1.0 - up_frac)),
    )
}

fn build(scenario: &str, seed: u64, secs: f64, up_frac: f64) -> Room {
    let mut rng = Rng::derive(seed, 0xb15);
    let horizon = secs * 1000.0 + 5000.0;
    let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
    let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
    let mut est: Vec<f64> = Vec::new();
    let mut late = Vec::new();
    let hold: Vec<(f64, f64, f64)> = if scenario == "hold" {
        let mut v = Vec::new();
        let mut t = rng.exp(10_000.0);
        while t < horizon {
            let d = rng.uniform(150.0, 400.0);
            v.push((t, t + 1.0, d));
            t += d + rng.exp(10_000.0);
        }
        v
    } else {
        Vec::new()
    };
    let n_late = match scenario {
        "calm" | "hold" => 0,
        "two" => 2,
        "all" => 7,
        _ => 1,
    };
    for (k, &rtt) in GOOD_RTT.iter().chain(std::iter::once(&LATE_RTT)).enumerate() {
        let is_late = k >= 7 - n_late;
        let (u, d) = if scenario == "hold" {
            // one held instant (t, t + 1 ms) per hiccup on every uplink: the
            // in-order link then releases everything sent until t + d at once
            (
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, JIT, hold.iter().map(|x| (x.0, x.0 + 17.0, x.2)).collect(), 1.0))
                    as Box<dyn DelayModel>,
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, JIT, Vec::new(), 0.0)) as Box<dyn DelayModel>,
            )
        } else if !is_late && scenario == "jitter" {
            let bumps = SpikeProfile {
                period_s: 1.0,
                window_s: 1.0,
                phase_s: 0.0,
                cluster_s: (0.02, 0.06),
                gap_s: 20.0,
                extra_ms: (20.0, 60.0),
            };
            let sched = bumps.schedule(&mut rng, horizon);
            (
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, 3.0, sched.clone(), 0.5)) as Box<dyn DelayModel>,
                Box::new(SpikyLink::new(&mut rng, rtt / 2.0, 3.0, sched, 0.5)) as Box<dyn DelayModel>,
            )
        } else if !is_late {
            good_link(&mut rng, rtt)
        } else if scenario == "ping" {
            let s: Vec<(f64, Option<f64>)> = PING.iter().enumerate().map(|(i, r)| (i as f64 * 1000.0, Some(r / 2.0))).collect();
            let off = rng.uniform(0.0, 58_000.0);
            (Box::new(SeriesLink::new(&s, off)) as Box<dyn DelayModel>, Box::new(SeriesLink::new(&s, off)) as Box<dyn DelayModel>)
        } else {
            let prof = if scenario == "harsh" { harsh(&mut rng) } else { ekin(&mut rng) };
            spiky_link(&mut rng, rtt, &prof, horizon, up_frac)
        };
        if is_late {
            late.push(k);
        }
        ups.push(u);
        downs.push(d);
        // the relay's estimate: the station's normal RTT (its mean), not its spikes
        est.push(rtt + 2.0 * if scenario == "jitter" && !is_late { 3.0 } else { JIT });
    }
    Room { ups, downs, est, late }
}

fn parse_policy(s: &str) -> ClosePolicy {
    let (k, v) = s.split_once(':').unwrap_or((s, "0"));
    let v: f64 = v.parse().unwrap_or(0.0);
    match k {
        "lockstep" => ClosePolicy::Lockstep,
        "first" => ClosePolicy::First { delta_ms: v },
        "slack" => ClosePolicy::Slack { margin_ms: v },
        _ => {
            eprintln!("policy: lockstep | first:DELTA_MS | slack:MARGIN_MS");
            std::process::exit(2)
        }
    }
}

fn parse_carry(s: &str) -> Carry {
    match s {
        "off" => Carry::Off,
        "press" => Carry::Press,
        _ => Carry::Full,
    }
}

fn read_keys(path: &str, col: usize) -> Vec<u16> {
    let text = std::fs::read_to_string(path).unwrap_or_else(|e| {
        eprintln!("{}: {}", path, e);
        std::process::exit(2)
    });
    text.lines()
        .skip(1)
        .filter_map(|l| l.split(',').nth(col).and_then(|x| x.trim().parse::<u16>().ok()))
        .collect()
}

#[allow(clippy::too_many_arguments)]
fn one(scenario: &str, l: u32, secs: f64, seed: u64, dc: &DeadlineCfg, up_frac: f64, keys: &Option<Vec<u16>>, bias: f64) -> (DeadlineResult, Vec<usize>) {
    let mut room = build(scenario, seed, secs, up_frac);
    let mut dc = dc.clone();
    dc.rtt_est_ms = room.est.iter().map(|e| e + bias).collect();
    dc.key_seed = seed;
    if let Some(k) = keys {
        dc.keys = vec![Vec::new(); 7];
        for &s in &room.late {
            dc.keys[s] = k.clone();
        }
    }
    let cfg = ReplayCfg { n: 7, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
    (run_deadline(&cfg, &dc, &mut room.ups, &mut room.downs), room.late)
}

#[derive(Default, Clone, Copy)]
struct Agg {
    good_speed: f64,
    good_win_min: f64,
    good_win_p10: f64,
    good_below98: f64,
    good_subst_min: f64,
    late_speed: f64,
    subst_min: f64,
    freeze: u64,
    behind_max: f64,
    behind_mean: f64,
    lost_a: u64,
    presses_a: u64,
    hidden_a: u64,
    lost_all: u64,
    presses_all: u64,
    spurious: u64,
    a_delay: f64,
    age_mean: f64,
    age_max: u64,
    run_mean: f64,
    run_max: u64,
    cap_waits: u64,
    relay_max: f64,
    bad: u64,
    runs: u64,
}

fn agg(rs: &[(DeadlineResult, Vec<usize>)]) -> Agg {
    let mut a = Agg { good_win_min: f64::INFINITY, ..Default::default() };
    let (mut ng, mut nl) = (0.0, 0.0);
    for (r, late) in rs {
        a.runs += 1;
        a.cap_waits += r.cap_waits;
        a.relay_max = a.relay_max.max(r.relay_speed);
        a.bad += r.seq_asserts + r.seq_errors + r.subst_seed_bad + r.all_substitute_sets;
        for (s, x) in r.stations.iter().enumerate() {
            if late.contains(&s) {
                nl += 1.0;
                a.late_speed += x.speed;
                a.subst_min += x.subst_per_min;
                a.freeze = a.freeze.max(x.longest_freeze);
                a.behind_max = a.behind_max.max(x.behind_ms_max);
                a.behind_mean += x.behind_ms_mean;
                a.lost_a += x.lost_a;
                a.presses_a += x.presses_a;
                a.hidden_a += x.hidden_a;
                a.lost_all += x.lost_all;
                a.presses_all += x.presses_all;
                a.a_delay += x.a_delay_mean;
                a.age_mean += x.subst_age_mean;
                a.age_max = a.age_max.max(x.subst_age_max);
                a.run_mean += x.subst_run_mean;
                a.run_max = a.run_max.max(x.subst_run_max);
            } else {
                ng += 1.0;
                a.good_speed += x.speed;
                a.good_win_min = a.good_win_min.min(x.win_min);
                a.good_win_p10 += x.win_p10;
                a.good_below98 += x.win_below98;
                a.good_subst_min += x.subst_per_min;
                if late.is_empty() {
                    a.freeze = a.freeze.max(x.longest_freeze);
                }
            }
            a.spurious += x.spurious_all;
        }
    }
    if ng > 0.0 {
        a.good_speed /= ng;
        a.good_win_p10 /= ng;
        a.good_below98 /= ng;
        a.good_subst_min /= ng;
    } else {
        a.good_win_min = f64::NAN;
    }
    if nl > 0.0 {
        a.late_speed /= nl;
        a.subst_min /= nl;
        a.behind_mean /= nl;
        a.a_delay /= nl;
        a.age_mean /= nl;
        a.run_mean /= nl;
    }
    a
}

fn header() {
    println!(
        "{:<7} {:<9} {:>2} {:<10} {:>4} {:<5} {:>7} {:>7} {:>7} {:>6} {:>6} | {:>7} {:>8} {:>6} {:>8} {:>8} {:>8} {:>7} {:>7} {:>6} {:>4} {:>4}",
        "scen", "variant", "L", "policy", "cu", "carry", "g.speed", "g.wmin", "g.wp10", "g<.98", "g.sub", "l.speed", "subst/min",
        "freeze", "behind", "bh.mean", "age", "lostA", "hidA", "lost*", "wait", "bad"
    );
}

fn pol(p: &ClosePolicy) -> String {
    match p {
        ClosePolicy::Lockstep => "lockstep".into(),
        ClosePolicy::First { delta_ms } => format!("first:{}", delta_ms),
        ClosePolicy::Slack { margin_ms } => format!("slack:{}", margin_ms),
    }
}

fn row(scen: &str, var: &str, l: u32, dc: &DeadlineCfg, a: &Agg) {
    println!(
        "{:<7} {:<9} {:>2} {:<10} {:>4} {:<5} {:>7.4} {:>7.4} {:>7.4} {:>6.3} {:>6.1} | {:>7.4} {:>8.1} {:>6} {:>8.0} {:>8.0} {:>4.1}/{:<3} {:>3}/{:<3} {:>7} {:>3}/{:<3} {:>4} {:>4}",
        scen,
        var,
        l,
        pol(&dc.policy),
        dc.catchup,
        format!("{:?}", dc.carry).to_lowercase(),
        a.good_speed,
        a.good_win_min,
        a.good_win_p10,
        a.good_below98,
        a.good_subst_min,
        a.late_speed,
        a.subst_min,
        a.freeze,
        a.behind_max,
        a.behind_mean,
        a.age_mean,
        a.age_max,
        a.lost_a,
        a.presses_a,
        a.hidden_a,
        a.lost_all,
        a.presses_all,
        a.cap_waits,
        a.bad
    );
}

fn calib(secs: f64, seeds: u64) {
    println!("RTT quantiles (time-sampled every 13.7 ms) and lockstep windows at L = 5:");
    for scen in ["ekin", "harsh", "ping"] {
        for seed in 1..=seeds {
            let mut room = build(scen, seed, secs, 0.5);
            let s = room.late[0];
            let (mut u, mut d) = (room.ups.remove(s), room.downs.remove(s));
            let (p50, p95, p99) = rtt_quantiles(u.as_mut(), d.as_mut(), secs);
            let dc = DeadlineCfg::lockstep();
            let (r, _) = one(scen, 5, secs, seed, &dc, 0.5, &None, 0.0);
            println!(
                "  {:<6} seed {}: late RTT p50 {:6.1} p95 {:6.1} p99 {:6.1} ms | lockstep L=5 relay speed {:.3}, window min {:.3} p10 {:.3}",
                scen, seed, p50, p95, p99, r.relay_speed, r.relay_win_min, r.relay_win_p10
            );
        }
    }
}

fn matrix(secs: f64, seeds: u64, json: bool, keys: &Option<Vec<u16>>) {
    let base = DeadlineCfg::recommended(Vec::new());
    let mut variants: Vec<(&str, DeadlineCfg, f64)> = Vec::new();
    variants.push(("lockstep", DeadlineCfg::lockstep(), 0.0));
    variants.push(("rec", base.clone(), 0.0));
    for (name, m) in [("slack-10", -10.0), ("slack0", 0.0), ("slack+5", 5.0)] {
        variants.push((name, DeadlineCfg { policy: ClosePolicy::Slack { margin_ms: m }, ..base.clone() }, 0.0));
    }
    for (name, d) in [("first15", 15.0), ("first30", 30.0), ("first45", 45.0)] {
        variants.push((name, DeadlineCfg { policy: ClosePolicy::First { delta_ms: d }, ..base.clone() }, 0.0));
    }
    for (name, c) in [("cu1", 1.0), ("cu1.25", 1.25), ("cu1.5", 1.5)] {
        variants.push((name, DeadlineCfg { catchup: c, ..base.clone() }, 0.0));
    }
    variants.push(("behind", DeadlineCfg { catchup_rule: CatchupRule::Behind, ..base.clone() }, 0.0));
    variants.push(("start0", DeadlineCfg { debt_start_frames: 0.0, ..base.clone() }, 0.0));
    variants.push(("leak.2%", DeadlineCfg { debt_leak: 0.002, ..base.clone() }, 0.0));
    variants.push(("carryoff", DeadlineCfg { carry: Carry::Off, ..base.clone() }, 0.0));
    variants.push(("carrypr", DeadlineCfg { carry: Carry::Press, ..base.clone() }, 0.0));
    variants.push(("last", DeadlineCfg { fresh: false, ..base.clone() }, 0.0));
    variants.push(("last-off", DeadlineCfg { fresh: false, carry: Carry::Off, ..base.clone() }, 0.0));
    variants.push(("stale6", DeadlineCfg { max_stale: 6, ..base.clone() }, 0.0));
    variants.push(("stale12", DeadlineCfg { max_stale: 12, ..base.clone() }, 0.0));
    variants.push(("stale90", DeadlineCfg { max_stale: 90, ..base.clone() }, 0.0));
    variants.push(("static", DeadlineCfg { est: RttEst::Static, ..base.clone() }, 0.0));
    variants.push(("est+10", DeadlineCfg { est: RttEst::Static, ..base.clone() }, 10.0));
    variants.push(("est-10", DeadlineCfg { est: RttEst::Static, ..base.clone() }, -10.0));
    for (name, k) in [("srtt", 0.0), ("srtt+v", 1.0)] {
        variants.push((name, DeadlineCfg { est: RttEst::Smoothed { k }, ..base.clone() }, 0.0));
    }

    header();
    let mut out = Vec::new();
    for scen in ["calm", "ekin", "harsh", "ping", "jitter", "two", "all", "hold"] {
        for l in 2..=5u32 {
            for (name, dc, bias) in &variants {
                // the full variant list on ekin; the others: lockstep and rec
                if scen != "ekin" && *name != "lockstep" && *name != "rec" {
                    continue;
                }
                let rs: Vec<(DeadlineResult, Vec<usize>)> =
                    (1..=seeds).map(|seed| one(scen, l, secs, seed, dc, 0.5, keys, *bias)).collect();
                let a = agg(&rs);
                row(scen, name, l, dc, &a);
                if json {
                    out.push(js(scen, name, l, dc, 0.5, &a));
                }
            }
        }
        // up/down split of the spikes (ekin, rec, L = 4 and 5)
        if scen == "ekin" {
            for l in [4u32, 5] {
                for (name, fr) in [("down-only", 0.0), ("up-only", 1.0)] {
                    let rs: Vec<(DeadlineResult, Vec<usize>)> =
                        (1..=seeds).map(|seed| one(scen, l, secs, seed, &base, fr, keys, 0.0)).collect();
                    let a = agg(&rs);
                    row(scen, name, l, &base, &a);
                    if json {
                        out.push(js(scen, name, l, &base, fr, &a));
                    }
                }
            }
        }
    }
    if json {
        println!("{}", serde_json::to_string(&out).unwrap());
    }
}

fn js(scen: &str, name: &str, l: u32, dc: &DeadlineCfg, up: f64, a: &Agg) -> serde_json::Value {
    serde_json::json!({
        "scenario": scen, "l": l, "variant": name, "policy": pol(&dc.policy), "catchup": dc.catchup,
        "carry": format!("{:?}", dc.carry), "max_stale": dc.max_stale, "fresh": dc.fresh, "up_share": up,
        "good_speed": a.good_speed, "good_win_min": a.good_win_min, "good_win_p10": a.good_win_p10,
        "good_below98": a.good_below98, "good_subst_per_min": a.good_subst_min,
        "late_speed": a.late_speed, "late_subst_per_min": a.subst_min, "late_freeze_frames": a.freeze,
        "late_behind_ms_max": a.behind_max, "late_behind_ms_mean": a.behind_mean,
        "lost_a": a.lost_a, "presses_a": a.presses_a, "hidden_a": a.hidden_a,
        "lost_all": a.lost_all, "presses_all": a.presses_all, "spurious": a.spurious,
        "a_delay_sets": a.a_delay, "subst_age_mean": a.age_mean, "subst_age_max": a.age_max,
        "subst_run_mean": a.run_mean, "subst_run_max": a.run_max,
        "waits": a.cap_waits, "relay_speed_max": a.relay_max, "invariant_failures": a.bad,
    })
}

fn main() {
    let args = Args::from_env();
    let secs: f64 = args.parse("--secs", 600.0);
    let seeds: u64 = args.parse("--seeds", 3);
    let json = args.has("--json");
    let keys = args.get("--keys").map(|p| read_keys(&p, args.parse("--keys-col", 1)));
    let mode = std::env::args().nth(1).unwrap_or_default();
    match mode.as_str() {
        "calib" => calib(secs, seeds),
        "matrix" => matrix(secs, seeds, json, &keys),
        "one" => {
            let scen = args.get("--scenario").unwrap_or_else(|| "ekin".into());
            let l: u32 = args.parse("--l", 4);
            let dc = DeadlineCfg {
                policy: parse_policy(&args.get("--policy").unwrap_or_else(|| "slack:-5".into())),
                catchup: args.parse("--catchup", 2.0),
                max_stale: args.parse("--max-stale", 30),
                carry: parse_carry(&args.get("--carry").unwrap_or_else(|| "full".into())),
                fresh: !args.has("--stale"),
                debt_start_frames: args.parse("--debt-start", 2.0),
                debt_leak: args.parse("--debt-leak", 0.0),
                catchup_rule: if args.has("--behind") { CatchupRule::Behind } else { CatchupRule::Replaced },
                est: match args.get("--est").as_deref() {
                    Some("static") => RttEst::Static,
                    Some(k) => RttEst::Smoothed { k: k.parse().unwrap_or(2.0) },
                    None => RttEst::Smoothed { k: 2.0 },
                },
                ..DeadlineCfg::recommended(Vec::new())
            };
            let up: f64 = args.parse("--up-share", 0.5);
            header();
            let bias: f64 = args.parse("--est-bias", 0.0);
            let rs: Vec<(DeadlineResult, Vec<usize>)> =
                (1..=seeds).map(|seed| one(&scen, l, secs, seed, &dc, up, &keys, bias)).collect();
            row(&scen, "one", l, &dc, &agg(&rs));
            if json {
                for (r, _) in &rs {
                    println!("{}", serde_json::to_string(r).unwrap());
                }
            }
        }
        _ => {
            eprintln!("modes: calib | matrix | one (see the doc comment)");
            std::process::exit(2)
        }
    }
}
