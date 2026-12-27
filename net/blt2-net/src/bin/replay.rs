//! replay: feed latency time series through the DataSharing sequencer
//! (PLAN §3.6 / §4.2) and report ticks/s, stall histogram and the
//! recommended L.
//!
//! ```text
//! replay --csv FILE [--stations N] [--l 2-9|N] [--pacing even|paired]
//!        [--secs S] [--aligned] [--delta-ms 8] [--seed N] [--json]
//! replay --synthetic BASE_MS,JIT_MS,OUTAGE_HZ [--stations N] [--l ...] [--seeds 3] ...
//! replay --dump-csv FILE --synthetic ... [--secs S]     (write the synthetic series)
//! replay --model-check [--seeds 10] [--secs 120]        (plan / [R3] figures)
//! replay --l-table                                      (RTT quantile -> L table)
//! ```
//!
//! The recommended L is capped at `dsseq::L_MAX` = 9 (150 ms ceiling,
//! PLAN §8.1); `--l 2-12` still lists the uncapped L values for analysis.
//!
//! CSV format (header required; `#` comments allowed):
//! `station,t_ms,up_ms,down_ms` or `station,t_ms,rtt_ms` (one-way = rtt/2);
//! `station` is optional (one series replicated to N stations with random
//! cyclic offsets). Empty, `nan` or negative delay = lost datagram.

use std::collections::BTreeMap;

use blt2_net::dsseq::{l_from_rtt_quantile_uncapped, L_MAX, L_MIN};
use blt2_net::replaysim::{self, frame_ms, DelayModel, Pacing, ReplayCfg, SeriesLink, SynthLink};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

fn usage() -> ! {
    eprintln!("see the doc comment in src/bin/replay.rs");
    std::process::exit(2)
}

type Series = Vec<(f64, Option<f64>)>;

fn read_csv(path: &str) -> (BTreeMap<u32, (Series, Series)>, usize) {
    let text = std::fs::read_to_string(path).unwrap_or_else(|e| {
        eprintln!("{}: {}", path, e);
        std::process::exit(2)
    });
    let mut lines = text.lines().filter(|l| !l.trim().is_empty() && !l.trim_start().starts_with('#'));
    let header: Vec<String> = lines
        .next()
        .unwrap_or_else(|| usage())
        .split(',')
        .map(|s| s.trim().to_lowercase())
        .collect();
    let col = |n: &str| header.iter().position(|h| h == n);
    let c_st = col("station");
    let c_t = col("t_ms").unwrap_or_else(|| {
        eprintln!("CSV needs a t_ms column");
        std::process::exit(2)
    });
    let c_up = col("up_ms");
    let c_dn = col("down_ms");
    let c_rtt = col("rtt_ms");
    if c_rtt.is_none() && (c_up.is_none() || c_dn.is_none()) {
        eprintln!("CSV needs up_ms+down_ms or rtt_ms");
        std::process::exit(2);
    }
    let parse = |s: Option<&str>| -> Option<f64> {
        let v: f64 = s?.trim().parse().ok()?;
        if v.is_finite() && v >= 0.0 {
            Some(v)
        } else {
            None
        }
    };
    let mut out: BTreeMap<u32, (Series, Series)> = BTreeMap::new();
    let mut rows = 0usize;
    for l in lines {
        let f: Vec<&str> = l.split(',').collect();
        let st: u32 = c_st.and_then(|c| f.get(c)?.trim().parse().ok()).unwrap_or(0);
        let Some(t) = f.get(c_t).and_then(|x| x.trim().parse::<f64>().ok()) else {
            continue;
        };
        let (u, d) = match c_rtt {
            Some(c) if c_up.is_none() => {
                let r = parse(f.get(c).copied());
                (r.map(|x| x / 2.0), r.map(|x| x / 2.0))
            }
            _ => (
                parse(c_up.and_then(|c| f.get(c).copied())),
                parse(c_dn.and_then(|c| f.get(c).copied())),
            ),
        };
        let e = out.entry(st).or_default();
        e.0.push((t, u));
        e.1.push((t, d));
        rows += 1;
    }
    (out, rows)
}

fn print_result(r: &replaysim::ReplayResult, json: bool) {
    if json {
        println!("{}", serde_json::to_string(r).unwrap());
        return;
    }
    println!(
        "L={:2}  speed(slowest) {:6.2}%  mean {:6.2}%  ticks/s(slowest) {:5.2}  stall frames {}  longest {}  stalls[1,2,3-5,6-10,11-30,31-60,61+]={:?}  P(loop>L*F)={:.4}  asserts={}",
        r.l,
        r.speed_min * 100.0,
        r.speed_mean * 100.0,
        r.ticks_per_s_min,
        r.stall_frames,
        r.longest_stall,
        r.stall_hist,
        r.p_loop_exceed,
        r.seq_asserts
    );
}

fn synth_links(
    n: usize,
    base: f64,
    jit: f64,
    rate: f64,
    secs: f64,
    seed: u64,
) -> (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
    let mut rng = Rng::new(seed);
    let h = secs * 1000.0 + 2000.0;
    let ups: Vec<SynthLink> = (0..n)
        .map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h))
        .collect();
    let mut downs: Vec<SynthLink> = (0..n)
        .map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h))
        .collect();
    // one Wi-Fi link: both directions share the outage schedule (cseq_sim)
    for i in 0..n {
        downs[i].set_outages(ups[i].outages().to_vec());
    }
    (
        ups.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
        downs.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
    )
}

/// cseq_sim.py p99_rtt: RTT p99/p50 of a link pair sampled every frame.
fn p99_rtt(base: f64, jit: f64, rate: f64, seed: u64) -> (f64, f64) {
    let n = 20_000;
    let f = frame_ms();
    let mut rng = Rng::new(seed);
    let h = n as f64 * f + 2000.0;
    let mut u = SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h);
    let mut d = SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h);
    d.set_outages(u.outages().to_vec());
    let mut r: Vec<f64> = (0..n)
        .map(|i| {
            let t = i as f64 * f;
            let a = u.arrival(t);
            d.arrival(a) - t
        })
        .collect();
    r.sort_by(|a, b| a.partial_cmp(b).unwrap());
    (r[(0.99 * n as f64) as usize], r[n / 2])
}

fn model_check(seeds: u64, secs: f64) -> bool {
    // [R3] cseq_sim.py profiles (PLAN §1.5 figures come from these)
    let profiles: [(&str, f64, f64, f64); 3] = [
        ("wifi_lan(base2,jit3,no outage)", 2.0, 3.0, 0.0),
        ("wifi_lan+outage 1/20s", 2.0, 3.0, 1.0 / 20.0),
        ("inet50(base22,jit4,outage1/30s)", 22.0, 4.0, 1.0 / 30.0),
    ];
    let mut table: BTreeMap<(usize, &str, usize, u32), f64> = BTreeMap::new();
    for (pi, (name, base, jit, rate)) in profiles.iter().enumerate() {
        let (p99, p50) = p99_rtt(*base, *jit, *rate, 1);
        let lplan = ((p99 + 8.0) / frame_ms()).ceil().clamp(L_MIN as f64, L_MAX as f64) as u32;
        println!("\n{}: RTT p50={:.1} p99={:.1} ms -> plan L={}", name, p50, p99, lplan);
        for pacing in [Pacing::Even, Pacing::Paired] {
            let pname = if pacing == Pacing::Even { "even" } else { "paired" };
            for n in [2usize, 8] {
                let mut ls: Vec<u32> = vec![2, 3, 4, lplan];
                ls.sort();
                ls.dedup();
                for l in ls {
                    let mut sp = Vec::new();
                    for s in 0..seeds {
                        let (mut u, mut d) = synth_links(n, *base, *jit, *rate, secs, 100 + s);
                        let cfg = ReplayCfg {
                            n,
                            l,
                            pacing,
                            seconds: secs,
                            phases: None,
                            seed: 100 + s,
                            delta_ms: 8.0,
                        };
                        sp.push(replaysim::run(&cfg, &mut u, &mut d).speed_min * 100.0);
                    }
                    let mean = sp.iter().sum::<f64>() / sp.len() as f64;
                    table.insert((pi, pname, n, l), mean);
                    println!(
                        "  pacing={:6} N={} L={:2}  speed(slowest), {} seeds: mean {:6.2}%  [{}]",
                        pname,
                        n,
                        l,
                        seeds,
                        mean,
                        sp.iter().map(|x| format!("{:.1}", x)).collect::<Vec<_>>().join(" ")
                    );
                }
            }
        }
    }
    // figures quoted in PLAN §1.5 (means of the [R3] runs)
    let refs: [(&str, (usize, &str, usize, u32), f64); 5] = [
        ("PLAN §1.5: 2 stations, L=3, outage 1/20s", (1, "even", 2, 3), 97.8),
        ("PLAN §1.5: 8 stations, L=3, outage 1/20s", (1, "even", 8, 3), 92.6),
        ("PLAN §1.5: 8 stations, L=4, outage 1/20s", (1, "even", 8, 4), 93.4),
        ("PLAN §1.5: 8 stations, L=2, clean LAN, one frame per burst", (0, "even", 8, 2), 97.5),
        ("PLAN §1.5: 8 stations, L=2, clean LAN, paired bursts (82-85%)", (0, "paired", 8, 2), 83.5),
    ];
    println!("\n---- comparison with the plan's model figures (tolerance +-2 points) ----");
    let mut ok = true;
    for (name, key, want) in refs {
        let got = table.get(&key).copied().unwrap_or(f64::NAN);
        let pass = (got - want).abs() <= 2.0;
        ok &= pass;
        println!("[{}] {}: plan {:.1}%  replay {:.2}%  diff {:+.2}", if pass { "PASS" } else { "FAIL" }, name, want, got, got - want);
    }
    ok
}

fn l_table() -> bool {
    // PLAN §3.6 table: RTT_q -> L (RTT quantile + 8 ms). The 150 ms ceiling
    // (L_MAX = 9) caps the last row: there the targets cannot be met and the
    // game waits (stalls) instead of adding more input delay.
    let rows = [(25.0, 2u32), (40.0, 3), (60.0, 5), (80.0, 6), (100.0, 7), (150.0, 10)];
    let mut ok = true;
    println!("RTT_q  plan L  formula L  capped L  replay L (<= {})  targets met  speed@replay L  speed@plan L", L_MAX);
    for (rtt, plan) in rows {
        let secs = 20.0;
        let mut mk = |l: u32| {
            let (u, d) = synth_links(8, rtt / 2.0, 0.0, 0.0, secs, 1);
            (
                ReplayCfg {
                    n: 8,
                    l,
                    pacing: Pacing::Even,
                    seconds: secs,
                    phases: Some(vec![0.0; 8]),
                    seed: 1,
                    delta_ms: 8.0,
                },
                u,
                d,
            )
        };
        let rec = replaysim::recommend_l(&mut mk, L_MIN, L_MAX);
        let raw = l_from_rtt_quantile_uncapped(rtt);
        let capped = plan.min(L_MAX);
        let speed = |l: u32, mk: &mut dyn FnMut(u32) -> (ReplayCfg, Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>)| {
            let (c, mut u, mut d) = mk(l);
            replaysim::run(&c, &mut u, &mut d).speed_min * 100.0
        };
        let s_rec = speed(rec.l, &mut mk);
        let s_plan = speed(plan, &mut mk);
        let pass = raw == plan && rec.l == capped && rec.met_targets == (plan <= L_MAX);
        ok &= pass;
        println!(
            "{:5.0}  {:6}  {:9}  {:8}  {:15}  {:11}  {:13.2}%  {:11.2}%  [{}]{}",
            rtt,
            plan,
            raw,
            capped,
            rec.l,
            rec.met_targets,
            s_rec,
            s_plan,
            if pass { "PASS" } else { "FAIL" },
            if plan > L_MAX { "  (targets unreachable under the 150 ms ceiling: stations wait for sets instead of adding delay)" } else { "" }
        );
    }
    ok
}

fn main() {
    let args = Args::from_env();
    if args.has("--help") || args.has("-h") {
        usage();
    }
    if args.has("--model-check") {
        let seeds: u64 = args.parse("--seeds", 10u64);
        let secs: f64 = args.parse("--secs", 120.0);
        let ok = model_check(seeds, secs);
        std::process::exit(if ok { 0 } else { 1 });
    }
    if args.has("--l-table") {
        std::process::exit(if l_table() { 0 } else { 1 });
    }
    let n: usize = args.parse("--stations", 8usize).clamp(1, 8);
    let secs_arg: Option<f64> = args.get("--secs").and_then(|s| s.parse().ok());
    let pacing = match args.get("--pacing").as_deref() {
        None | Some("even") => Pacing::Even,
        Some("paired") => Pacing::Paired,
        _ => usage(),
    };
    let aligned = args.has("--aligned");
    let delta: f64 = args.parse("--delta-ms", 8.0);
    let seed: u64 = args.parse("--seed", 1u64);
    let seeds: u64 = args.parse("--seeds", 1u64);
    let json = args.has("--json");
    let lspec = args.get("--l").unwrap_or_else(|| format!("{}-{}", L_MIN, L_MAX));
    let (lmin, lmax) = match lspec.split_once('-') {
        Some((a, b)) => (a.parse().unwrap_or(L_MIN), b.parse::<u32>().unwrap_or(L_MAX).min(16)),
        None => {
            let l: u32 = lspec.parse().unwrap_or_else(|_| usage());
            (l, l)
        }
    };
    let synthetic = args.get("--synthetic");
    let csv = args.get("--csv");
    let dump = args.get("--dump-csv");
    let unknown = args.unused();
    if !unknown.is_empty() {
        eprintln!("unknown arguments: {:?}", unknown);
        usage();
    }
    let phases = if aligned { Some(vec![0.0; n]) } else { None };

    if let Some(spec) = synthetic {
        let v: Vec<f64> = spec.split(',').filter_map(|x| x.trim().parse().ok()).collect();
        if v.len() != 3 {
            usage();
        }
        let secs = secs_arg.unwrap_or(120.0);
        if let Some(p) = dump {
            // 60 Hz probe series per station (send time, one-way delays)
            let mut out = String::from("# synthetic series written by replay --dump-csv\nstation,t_ms,up_ms,down_ms\n");
            let (mut u, mut d) = synth_links(n, v[0], v[1], v[2], secs, seed);
            let f = frame_ms();
            let frames = (secs * 1000.0 / f) as u64;
            for s in 0..n {
                for k in 0..frames {
                    let t = k as f64 * f;
                    let up = u[s].sample_delay(t);
                    let dn = d[s].sample_delay(t);
                    out.push_str(&format!("{},{:.3},{:.3},{:.3}\n", s, t, up, dn));
                }
            }
            std::fs::write(&p, out).expect("write csv");
            println!("wrote {} ({} stations x {} samples)", p, n, frames);
            return;
        }
        println!(
            "synthetic: base {} ms, exp jitter {} ms, outages {} Hz (100-300 ms), N={}, pacing {:?}, {} s, {} seed(s)",
            v[0], v[1], v[2], n, pacing, secs, seeds
        );
        for l in lmin..=lmax {
            let mut acc: Vec<replaysim::ReplayResult> = Vec::new();
            for s in 0..seeds {
                let (mut u, mut d) = synth_links(n, v[0], v[1], v[2], secs, seed + s);
                let cfg = ReplayCfg {
                    n,
                    l,
                    pacing,
                    seconds: secs,
                    phases: phases.clone(),
                    seed: seed + s,
                    delta_ms: delta,
                };
                acc.push(replaysim::run(&cfg, &mut u, &mut d));
            }
            for r in &acc {
                print_result(r, json);
            }
        }
        let mut mk = |l: u32| {
            let (u, d) = synth_links(n, v[0], v[1], v[2], secs, seed);
            (
                ReplayCfg {
                    n,
                    l,
                    pacing,
                    seconds: secs,
                    phases: phases.clone(),
                    seed,
                    delta_ms: delta,
                },
                u,
                d,
            )
        };
        let rec = replaysim::recommend_l(&mut mk, lmin.max(L_MIN), lmax.min(L_MAX).max(L_MIN));
        println!(
            "recommended L = {} ({})",
            rec.l,
            if rec.met_targets {
                "speed >= 99.5% and P(loop > L*F) <= 0.5%"
            } else {
                "targets unreachable; smallest L within 0.5% of the best speed"
            }
        );
        return;
    }
    let Some(path) = csv else {
        usage();
    };
    let (series, rows) = read_csv(&path);
    let n_series = series.len();
    let mut rng = Rng::new(seed);
    let first = series.values().next().unwrap_or_else(|| usage());
    let span = SeriesLink::new(&first.0, 0.0).span_ms();
    let secs = secs_arg.unwrap_or((span / 1000.0 - 1.0).max(1.0));
    println!(
        "csv {}: {} rows, {} station series, span {:.1} s; replaying {} stations for {:.1} s, pacing {:?}",
        path,
        rows,
        n_series,
        span / 1000.0,
        n,
        secs,
        pacing
    );
    // per station: its own series, or a random cyclic offset into series 0
    let offsets: Vec<f64> = (0..n)
        .map(|s| if s < n_series { 0.0 } else { rng.uniform(0.0, span) })
        .collect();
    let keys: Vec<u32> = series.keys().copied().collect();
    let make = |l: u32| -> (ReplayCfg, Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
        let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
        let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
        for s in 0..n {
            let k = if s < n_series { keys[s] } else { keys[0] };
            let (u, d) = &series[&k];
            ups.push(Box::new(SeriesLink::new(u, offsets[s])));
            downs.push(Box::new(SeriesLink::new(d, offsets[s])));
        }
        (
            ReplayCfg {
                n,
                l,
                pacing,
                seconds: secs,
                phases: phases.clone(),
                seed,
                delta_ms: delta,
            },
            ups,
            downs,
        )
    };
    for l in lmin..=lmax {
        let (cfg, mut u, mut d) = make(l);
        print_result(&replaysim::run(&cfg, &mut u, &mut d), json);
    }
    let mut mk = |l: u32| make(l);
    let rec = replaysim::recommend_l(&mut mk, lmin.max(L_MIN), lmax.min(L_MAX).max(L_MIN));
    println!(
        "recommended L = {} ({})",
        rec.l,
        if rec.met_targets {
            "speed >= 99.5% and P(loop > L*F) <= 0.5%"
        } else {
            "targets unreachable; smallest L within 0.5% of the best speed"
        }
    );
}
